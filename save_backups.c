/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <compat/strl.h>
#include <encodings/crc32.h>
#if defined(HAVE_CRYPTO)
#include <crypto/kdf.h>
#endif
#include <file/file_path.h>
#include <formats/rjson.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#if defined(HAVE_COMPRESSION)
#include <streams/rzip_stream.h>
#endif
#include <string/stdstring.h>
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>

#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#include "save_backups.h"

/* A whole name stays under this many bytes. */
#define SAVE_BACKUPS_NAME_MAX    200
/* Room kept in every name for the longest reason word, so the game is
 * cut the same way for all of one file's copies. */
#define SAVE_BACKUPS_REASON_ROOM 17
/* And for a copy's number at its widest and its device's tag:
 * " - ", 9 digits, "-" and 4 letters */
#define SAVE_BACKUPS_SEQ_ROOM    17
#define SAVE_BACKUPS_TAG_LEN     4
/* Past it, a number is no copy's */
#define SAVE_BACKUPS_SEQ_MAX     999999999u
/* Numbers a copy tries past taken names before it fails */
#define SAVE_BACKUPS_SEQ_TRIES   99
/* Most a cut steps back from the limit, to a UTF-8 boundary. */
#define SAVE_BACKUPS_CUT_ROOM    3
#define SAVE_BACKUPS_TIME_LEN    19
/* Names dated before it are from a clock never set */
#define SAVE_BACKUPS_TIME_FLOOR  "2026-01-01 00-00-00"
/* A copy is written through "<path>.tmp" */
#define SAVE_BACKUPS_TEMP_LEN    4
#define SAVE_BACKUPS_RECORD_EXT  ".json"
/* A copy of a file is read and written this much at a time. */
#define SAVE_BACKUPS_COPY_PIECE  (1024 * 1024)
/* Ends a game cut to fit its path, so retention can tell, wherever the
 * copy is later. */
#define SAVE_BACKUPS_CUT_MARK    '~'

#ifndef SAVE_BACKUPS_PATH_MAX
#if defined(_WIN32) && !defined(_XBOX)
/* MAX_PATH less its NUL, in UTF-16 units: Win32 opens and UWP renames
 * take plain paths. */
#define SAVE_BACKUPS_PATH_MAX    259
#endif
#endif

enum save_backups_root
{
   SAVE_BACKUPS_ROOT_SAVEFILE = 0,
   SAVE_BACKUPS_ROOT_SAVESTATE,
   SAVE_BACKUPS_ROOT_CONTENT,
   SAVE_BACKUPS_ROOT_SYSTEM,
   SAVE_BACKUPS_ROOT_CONFIG,
   SAVE_BACKUPS_ROOT_APP_DATA,
   SAVE_BACKUPS_ROOT_CORE,
   SAVE_BACKUPS_ROOT_LAST
};

static const char *const save_backups_reasons[SAVE_BACKUP_REASON_LAST] =
{
   "before-state-load",
   "unreadable",
   "cut",
   "changed-elsewhere",
   "not-loaded",
   "core-changed",
   "other-content",
   "blanked",
   "unsaved",
   "replaced",
   "deleted",
   "previous-session",
   "mid-save"
};

static char *save_backups_roots[SAVE_BACKUPS_ROOT_LAST];

/* A device's tag: Crockford's base32 letters, lowercase, so it never
 * reads as a number nor changes on a case-blind drive */
static const char save_backups_tag_letters[] = "abcdefghjkmnpqrstvwxyz";
/* This device's tag, its letters packed; 0 until read or made */
static retro_atomic_int_t save_backups_device;
/* That tag is save_folders.json's */
static bool save_backups_device_kept;
/* save_backups_set_retention()'s values in one word, read whole by a
 * copy made meanwhile: mode, keep from bit 2, maximum age from bit 12
 * and SAVE_BACKUPS_RETENTION_SET. 0 until set. */
static retro_atomic_int_t save_backups_policy;
#define SAVE_BACKUPS_RETENTION_SET (1 << 24)
/* save_backups_changed() calls */
static retro_atomic_int_t save_backups_change_count
   = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Set for each name being written, by its hash. A writer passes over a
 * name another holds, and never waits for it. */
#define SAVE_BACKUPS_CLAIMS 64
static retro_atomic_int_t save_backups_claims[SAVE_BACKUPS_CLAIMS];

/* The copies of a file in a folder, as a copy's name and retention
 * read them */
struct save_backups_copies
{
   struct dir_listing *list;
   struct save_backup_name *names;
   bool *mine;
   char *field;
   const char *base;
   const char *ext;
   size_t base_len;
   size_t game_len;
   size_t newest;   /* (size_t)-1 when none */
   long dir_units;
   unsigned seq;    /* the next number, past SAVE_BACKUPS_SEQ_MAX when
                     * none is left */
   bool mark;
   char stamp[SAVE_BACKUPS_TIME_LEN + 1];
   char device[SAVE_BACKUPS_TAG_LEN + 1];
};

enum save_record_key
{
   SAVE_RECORD_VERSION = 0,
   SAVE_RECORD_SAVE,
   SAVE_RECORD_CONTENT,
   SAVE_RECORD_CORE,
   SAVE_RECORD_FIRST_WRITTEN,
   SAVE_RECORD_LAST_WRITTEN,
   SAVE_RECORD_DECLINED,
   SAVE_RECORD_TYPE,
   SAVE_RECORD_CRC32,
   SAVE_RECORD_PATH,
   SAVE_RECORD_SIZE,
   SAVE_RECORD_MTIME,
   SAVE_RECORD_NAME,
   SAVE_RECORD_SYSTEM,
   SAVE_RECORD_ID,
   SAVE_RECORD_FORMAT,
   SAVE_RECORD_CUT_FORMAT,
   SAVE_RECORD_CUT_SIZE,
   SAVE_RECORD_STORAGE,
   SAVE_RECORD_DEVICE,
   SAVE_RECORD_KEY_LAST
};

static const char *const save_record_keys[SAVE_RECORD_KEY_LAST] =
{
   "version", "save", "content", "core", "first_written", "last_written",
   "declined", "type", "crc32", "path", "size", "mtime", "name", "system",
   "id", "format", "cut_format", "cut_size", "storage", "device"
};

enum save_folders_key
{
   SAVE_FOLDERS_DEVICE = 0,
   SAVE_FOLDERS_SAVES,
   SAVE_FOLDERS_STATES,
   SAVE_FOLDERS_FIRST_SEEN,
   SAVE_FOLDERS_LAST_SEEN,
   SAVE_FOLDERS_CONFIGURED,
   SAVE_FOLDERS_USED,
   SAVE_FOLDERS_TIME,
   SAVE_FOLDERS_ROOT,
   SAVE_FOLDERS_KEY_LAST
};

static const char *const save_folders_keys[SAVE_FOLDERS_KEY_LAST] =
{
   "device", "saves", "states", "first_seen", "last_seen", "configured",
   "used", "time", "root"
};

struct save_folders_entry
{
   char *v[SAVE_FOLDERS_KEY_LAST];
};

struct save_folders_list
{
   struct save_folders_entry *e;
   size_t n;
   size_t cap;
};

/* What save_backups_note_folders() read and wrote at this load */
static struct save_folders_list save_folders_kept;
/* Its fallback notes, each once */
static struct save_folders_note *save_folders_notes;
static size_t save_folders_num_notes;
/* The used folders whose notes the next load drops */
static struct string_list *save_folders_gone;

/* @t starts with a device's tag */
static bool save_backups_is_tag(const char *t)
{
   unsigned i;
   for (i = 0; i < SAVE_BACKUPS_TAG_LEN; i++)
      if (!t[i] || !strchr(save_backups_tag_letters, t[i]))
         return false;
   return true;
}

static int save_backups_tag_pack(const char *t)
{
   return (int)t[0] | (int)t[1] << 8 | (int)t[2] << 16 | (int)t[3] << 24;
}

/* This device's tag into @s: as read, else one made now, which the
 * next save_backups_note_folders() keeps */
static void save_backups_device_get(char *s)
{
   unsigned i;
   int v = retro_atomic_load_acquire_int(&save_backups_device);
   if (!v)
   {
      unsigned char r[SAVE_BACKUPS_TAG_LEN];
      bool got = false;
      char t[SAVE_BACKUPS_TAG_LEN];
#if defined(HAVE_CRYPTO)
      got = crypto_random_bytes(r, sizeof(r)) == 0;
#endif
      if (!got)
      {
         unsigned x = (unsigned)time(NULL) ^ ((unsigned)clock() << 16)
            ^ (unsigned)(size_t)&v;
         for (i = 0; i < SAVE_BACKUPS_TAG_LEN; i++)
         {
            x    = x * 1103515245u + 12345u;
            r[i] = (unsigned char)(x >> 16);
         }
      }
      for (i = 0; i < SAVE_BACKUPS_TAG_LEN; i++)
         t[i] = save_backups_tag_letters[r[i]
            % (sizeof(save_backups_tag_letters) - 1)];
      /* Another thread's may be in first */
      v = save_backups_tag_pack(t);
      if (!retro_atomic_cas_int(&save_backups_device, 0, v))
         v = retro_atomic_load_acquire_int(&save_backups_device);
   }
   for (i = 0; i < SAVE_BACKUPS_TAG_LEN; i++)
      s[i] = (char)((unsigned)v >> (8 * i) & 0xFF);
   s[SAVE_BACKUPS_TAG_LEN] = '\0';
}

/* Every file this helper writes goes through here. */
static bool save_backups_write_file(const char *path,
      const void *data, int64_t len, bool sync)
{
   if (sync)
      return filestream_write_file_atomic_synced(path, data, len);
   return filestream_write_file_atomic(path, data, len);
}

bool save_backups_copy_synced_if(const char *path, const char *to,
      bool (*publish)(void *), void *userdata)
{
   int ret;
   int64_t got;
   bool ok      = false;
   void *buf    = malloc(SAVE_BACKUPS_COPY_PIECE);
   /* First: it may hold the name already */
   RFILE *out   = filestream_open_atomic(to);
   RFILE *in    = buf && out ? filestream_open(path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK) : NULL;
   if (out)
   {
      if (in)
      {
         int64_t left = filestream_get_size(in);
         bool known   = left >= 0;
         /* An unavailable size already sets the error flag. These
          * fresh streams report read errors in the read result. */
         while ((got = filestream_read(in, buf, SAVE_BACKUPS_COPY_PIECE)) >= 0)
         {
            if (known && (filestream_error(in) || got > left))
               break;
            if (!got)
            {
               ok = !known || left == 0;
               break;
            }
            if (filestream_write(out, buf, got) != got)
               break;
            if (known)
               left -= got;
         }
         if (filestream_close(in) != 0)
            ok = false;
      }
      if (ok && publish && filestream_sync(out) != 0)
         ok = false;
      if (filestream_close(out) != 0)
         ok = false;
      if (ok && publish)
         ok = publish(userdata);
      ret = publish ? filestream_finish_atomic_rename_synced(to, ".tmp", ok)
                    : filestream_finish_atomic_synced(to, ok);
      /* Written but not renamed into place */
      if (ret == 1)
      {
         size_t _len = strlen(to) + SAVE_BACKUPS_TEMP_LEN + 1;
         char *temp  = (char*)malloc(_len);
         if (temp && filestream_atomic_temp_name(temp, _len, to))
            filestream_delete(temp);
         free(temp);
      }
      ok = ret == 0;
   }
   free(buf);
   return ok;
}

bool save_backups_copy_synced(const char *path, const char *to)
{
   return save_backups_copy_synced_if(path, to, NULL, NULL);
}

bool save_backups_move_finish(const char *path, const char *to)
{
   if (filestream_delete(path) != 0 && path_is_valid(path))
   {
      filestream_delete(to);
      save_backups_changed();
      return false;
   }
   return true;
}

size_t save_backups_held_name(char *s, size_t len, const char *path,
      unsigned n)
{
   size_t _len;
   char *base;
   if (n < 1 || n > SAVE_BACKUPS_HELD_MAX || !len
         || !(base = (char*)malloc(len)))
      return 0;
   _len = strlcpy(base, path, len);
   if (_len < len)
      _len += strlcpy(base + _len, ".not-loaded", len - _len);
   _len = _len < len ? fill_pathname_aside(s, base, n, len) : 0;
   free(base);
   return _len;
}

bool save_backups_held(const char *path)
{
   unsigned n;
   char *s;
   bool found = false;
   size_t _len = strlen(path);
   if (     _len < STRLEN_CONST(".state.auto")
         || !string_is_equal(path + _len - STRLEN_CONST(".state.auto"),
            ".state.auto")
         || !(s = (char*)malloc(PATH_MAX_LENGTH)))
      return false;
   for (n = 1; !found && n <= SAVE_BACKUPS_HELD_MAX; n++)
      found =    save_backups_held_name(s, PATH_MAX_LENGTH, path, n)
              && path_is_valid(s);
   free(s);
   return found;
}

void save_backups_set_roots(const char *savefile_dir,
      const char *savestate_dir, const char *content_dir,
      const char *system_dir, const char *config_dir,
      const char *app_data_dir, const char *core)
{
   unsigned i;
   const char *in[SAVE_BACKUPS_ROOT_LAST];
   in[SAVE_BACKUPS_ROOT_SAVEFILE]  = string_is_empty(savefile_dir)
      ? content_dir : savefile_dir;
   in[SAVE_BACKUPS_ROOT_SAVESTATE] = savestate_dir;
   in[SAVE_BACKUPS_ROOT_CONTENT]   = content_dir;
   in[SAVE_BACKUPS_ROOT_SYSTEM]    = system_dir;
   in[SAVE_BACKUPS_ROOT_CONFIG]    = config_dir;
   in[SAVE_BACKUPS_ROOT_APP_DATA]  = app_data_dir;
   in[SAVE_BACKUPS_ROOT_CORE]      = core;
   for (i = 0; i < SAVE_BACKUPS_ROOT_LAST; i++)
   {
      free(save_backups_roots[i]);
      save_backups_roots[i] = string_is_empty(in[i]) ? NULL : strdup(in[i]);
   }
   save_backups_device_load(config_dir);
}

void save_backups_set_retention(enum save_backups_retention mode,
      unsigned keep, unsigned max_age_days)
{
   if ((unsigned)mode > SAVE_BACKUPS_RETAIN_THIN)
      return;
   if (keep < 1)
      keep = 1;
   else if (keep > 0x3FF)
      keep = 0x3FF;
   if (max_age_days > 0xFFF)
      max_age_days = 0xFFF;
   retro_atomic_store_release_int(&save_backups_policy,
         SAVE_BACKUPS_RETENTION_SET | ((int)mode & 3) | (int)keep << 2
         | (int)max_age_days << 12);
}

/* The part of @path below @root, or NULL when it is not under it. */
static const char *save_backups_below(const char *root, const char *path)
{
   size_t i;
   if (!root)
      return NULL;
   for (i = 0; root[i]; i++)
      if (     root[i] != path[i]
            && !(PATH_CHAR_IS_SLASH(root[i]) && PATH_CHAR_IS_SLASH(path[i])))
         return NULL;
   if (!PATH_CHAR_IS_SLASH(root[i - 1]))
   {
      if (!PATH_CHAR_IS_SLASH(path[i]))
         return NULL;
      i++;
   }
   while (PATH_CHAR_IS_SLASH(path[i]))
      i++;
   return path + i;
}

/* Whether @rest, below a root, has a ".." folder: it can lead out of it */
static bool save_backups_climbs(const char *rest)
{
   const char *s = rest;
   while ((s = strstr(s, "..")))
   {
      if (     (s == rest || PATH_CHAR_IS_SLASH(s[-1]))
            && PATH_CHAR_IS_SLASH(s[2]))
         return true;
      s += 2;
   }
   return false;
}

/* The root @path's copies are placed by, its part below it in *@rest;
 * -1 for none */
static int save_backups_root_of(const char *path, const char **rest)
{
   unsigned i;
   size_t root_len = 0;
   int which       = -1;
   for (i = SAVE_BACKUPS_ROOT_SAVEFILE; i <= SAVE_BACKUPS_ROOT_SYSTEM; i++)
   {
      const char *below = save_backups_below(save_backups_roots[i], path);
      if (     below && !save_backups_climbs(below)
            && strlen(save_backups_roots[i]) > root_len)
      {
         root_len = strlen(save_backups_roots[i]);
         *rest    = below;
         which    = (int)i;
      }
   }
   if (which == SAVE_BACKUPS_ROOT_SYSTEM
         && !save_backups_roots[SAVE_BACKUPS_ROOT_SAVEFILE])
      which = -1;
   return which;
}

/* Adds to folder @s, @_len long, the folders between a root and the
 * file @rest below it */
static size_t save_backups_join_rest(char *s, size_t len, size_t _len,
      const char *rest)
{
   const char *base = path_basename_nocompression(rest);
   if (base > rest)
   {
      size_t n = (size_t)(base - rest);
      _len     = fill_pathname_slash(s, len);
      if (_len + n >= len)
         return 0;
      memcpy(s + _len, rest, n);
      _len    += n;
      while (_len && PATH_CHAR_IS_SLASH(s[_len - 1]))
         _len--;
      s[_len]  = '\0';
   }
   return _len < len ? _len : 0;
}

size_t save_backups_dir(char *s, size_t len, const char *path)
{
   size_t _len;
   int which;
   const char *rest = NULL;

   s[0] = '\0';
   if (string_is_empty(path))
      return 0;
   if ((which = save_backups_root_of(path, &rest)) < 0)
   {
      fill_pathname_basedir(s, path, len);
      _len = fill_pathname_join(s, s, SAVE_BACKUPS_DIR, len);
      return _len < len ? _len : 0;
   }

   if (which == SAVE_BACKUPS_ROOT_SYSTEM)
   {
      fill_pathname_join(s, save_backups_roots[SAVE_BACKUPS_ROOT_SAVEFILE],
            SAVE_BACKUPS_DIR, len);
      _len = fill_pathname_join(s, s, SAVE_BACKUPS_SYSTEM_DIR, len);
   }
   else
      _len = fill_pathname_join(s, save_backups_roots[which],
            SAVE_BACKUPS_DIR, len);

   /* The folders between the root and the file */
   return save_backups_join_rest(s, len, _len, rest);
}

/* The extension of @name: from its last '.', and a final ".auto"
 * takes the one before it too. */
static const char *save_backups_ext(const char *name)
{
   const char *ext = strrchr(name, '.');
   const char *p;
   if (!ext)
      return name + strlen(name);
   if (ext == name || !string_is_equal(ext, ".auto"))
      return ext;
   p = ext;
   while (p > name && p[-1] != '.')
      p--;
   return p > name ? p - 1 : ext;
}

/* The last " - " that ends at or before @end, or NULL. */
static const char *save_backups_sep(const char *name, const char *end)
{
   const char *p;
   if (end - name < 3)
      return NULL;
   for (p = end - 3; ; p--)
   {
      if (p[0] == ' ' && p[1] == '-' && p[2] == ' ')
         return p;
      if (p == name)
         return NULL;
   }
}

const char *save_backups_reason_name(enum save_backup_reason reason)
{
   return (unsigned)reason < SAVE_BACKUP_REASON_LAST
      ? save_backups_reasons[reason] : "";
}

/* @t starts with a time "YYYY-MM-DD HH-MM-SS" */
static bool save_backups_time(const char *t)
{
   unsigned i;
   for (i = 0; i < SAVE_BACKUPS_TIME_LEN; i++)
   {
      char c = t[i];
      if (i == 4 || i == 7 || i == 13 || i == 16)
      {
         if (c != '-')
            return false;
      }
      else if (i == 10)
      {
         if (c != ' ')
            return false;
      }
      else if (c < '0' || c > '9')
         return false;
   }
   return true;
}

/* The @n digits at @t as a number from 1 to SAVE_BACKUPS_SEQ_MAX; 0
 * when they are not one */
static unsigned save_backups_seq(const char *t, size_t n)
{
   size_t i;
   unsigned v = 0;
   if (n > 9)
      return 0;
   for (i = 0; i < n; i++)
   {
      if (t[i] < '0' || t[i] > '9')
         return 0;
      v = v * 10 + (unsigned)(t[i] - '0');
   }
   return v;
}

bool save_backups_parse(const char *name, struct save_backup_name *out)
{
   unsigned i, reason;
   size_t n;
   const char *sep3, *sep2, *sep1, *sep0, *rest, *t;
   const char *end = name + strlen(name);

   if (!(sep3 = save_backups_sep(name, end)))
      return false;
   if (!(sep2 = save_backups_sep(name, sep3)))
      return false;
   if (!(sep1 = save_backups_sep(name, sep2)))
      return false;

   rest = sep3 + 3;
   for (reason = 0; reason < SAVE_BACKUP_REASON_LAST; reason++)
   {
      n = strlen(save_backups_reasons[reason]);
      if (!strncmp(rest, save_backups_reasons[reason], n)
            && (!rest[n] || rest[n] == '.'))
         break;
   }
   if (reason == SAVE_BACKUP_REASON_LAST)
      return false;
   rest += n;
   /* What the name rule makes, never a temp's ".srm.tmp" */
   if (*rest && save_backups_ext(rest) != rest)
      return false;

   if (sep3 == sep2 + 3)
      return false;

   t              = sep1 + 3;
   n              = (size_t)(sep2 - t);
   out->number    = 1;
   out->seq       = 0;
   out->device[0] = '\0';
   if (     n > SAVE_BACKUPS_TAG_LEN + 1
         && t[n - SAVE_BACKUPS_TAG_LEN - 1] == '-'
         && save_backups_is_tag(t + n - SAVE_BACKUPS_TAG_LEN)
         && (out->seq = save_backups_seq(t,
               n - SAVE_BACKUPS_TAG_LEN - 1)))
   {
      memcpy(out->device, t + n - SAVE_BACKUPS_TAG_LEN,
            SAVE_BACKUPS_TAG_LEN);
      out->device[SAVE_BACKUPS_TAG_LEN] = '\0';
      if (     !(sep0 = save_backups_sep(name, sep1))
            || sep1 - (sep0 + 3) != SAVE_BACKUPS_TIME_LEN
            || !save_backups_time(sep0 + 3))
         return false;
      t    = sep0 + 3;
      sep1 = sep0;
   }
   else if (n < SAVE_BACKUPS_TIME_LEN || !save_backups_time(t))
      return false;
   else if (n > SAVE_BACKUPS_TIME_LEN)
   {
      unsigned long num = 0;
      if (     n > SAVE_BACKUPS_TIME_LEN + 10
            || t[SAVE_BACKUPS_TIME_LEN] != '-'
            || t[SAVE_BACKUPS_TIME_LEN + 1] < '1'
            || t[SAVE_BACKUPS_TIME_LEN + 1] > '9')
         return false;
      for (i = SAVE_BACKUPS_TIME_LEN + 1; i < n; i++)
      {
         if (t[i] < '0' || t[i] > '9')
            return false;
         num = num * 10 + (unsigned long)(t[i] - '0');
      }
      if (num < 2)
         return false;
      out->number = (unsigned)num;
   }

   memcpy(out->time, t, SAVE_BACKUPS_TIME_LEN);
   out->time[SAVE_BACKUPS_TIME_LEN] = '\0';
   memcpy(out->eff, out->time, sizeof(out->eff));
   out->game_len = (size_t)(sep1 - name);
   out->core_off = (size_t)(sep2 + 3 - name);
   out->core_len = (size_t)(sep3 - (sep2 + 3));
   out->ext_off  = (size_t)(rest - name);
   out->reason   = (enum save_backup_reason)reason;
   return true;
}

/* @core as a name field: no characters a file system refuses and no
 * " - ", so the name still reads from the right. */
static char *save_backups_core_field(const char *core)
{
   size_t i, n = 0;
   char *s;
   if (string_is_empty(core))
      core = "unknown";
   if (!(s = (char*)malloc(strlen(core) + 1)))
      return NULL;
   for (i = 0; core[i]; i++)
   {
      unsigned char c = (unsigned char)core[i];
      /* " - " becomes "-", checked on the output so none is left */
      if (c == ' ' && n > 1 && s[n - 2] == ' ' && s[n - 1] == '-')
      {
         s[n - 2] = '-';
         n--;
      }
      else if (c < 0x20 || strchr("<>:\"/\\|?*", c))
         s[n++] = '_';
      else
         s[n++] = (char)c;
   }
   if (s[0] == '-')
      s[0] = '_';
   s[n] = '\0';
   return s;
}

/* The longest game a name with this core and extension keeps, so the
 * whole name stays under the limit. */
static size_t save_backups_game_max(size_t core_len, size_t ext_len)
{
   size_t fixed = 3 + SAVE_BACKUPS_TIME_LEN + SAVE_BACKUPS_SEQ_ROOM + 3
      + core_len + 3 + SAVE_BACKUPS_REASON_ROOM + ext_len;
   return fixed + 2 < SAVE_BACKUPS_NAME_MAX
      ? SAVE_BACKUPS_NAME_MAX - 1 - fixed : 1;
}

/* How much of @game a name keeps. A cut game is never more than
 * SAVE_BACKUPS_CUT_ROOM bytes under the limit. */
static size_t save_backups_game_len(const char *game, size_t game_len,
      size_t core_len, size_t ext_len)
{
   unsigned i;
   size_t limit = save_backups_game_max(core_len, ext_len);
   if (game_len <= limit)
      return game_len;
   for (i = 0; i < SAVE_BACKUPS_CUT_ROOM && limit
         && ((unsigned char)game[limit] & 0xC0) == 0x80; i++)
      limit--;
   return limit;
}

#ifdef SAVE_BACKUPS_PATH_MAX
/* UTF-16 units in the first @len bytes of @s */
static size_t save_backups_units(const char *s, size_t len)
{
   size_t i, n = 0;
   for (i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)s[i];
      if ((c & 0xC0) != 0x80)
         n += c >= 0xF0 ? 2 : 1;
   }
   return n;
}

/* The most UTF-16 units a game keeps in a name with this core and
 * extension, so the copy's temporary fits in a folder @dir_units long;
 * below 0 when not even an empty game fits. */
static long save_backups_game_room(size_t dir_units, const char *core,
      const char *ext)
{
   size_t fixed = dir_units + 3 + SAVE_BACKUPS_TIME_LEN
      + SAVE_BACKUPS_SEQ_ROOM + 3
      + save_backups_units(core, strlen(core))
      + 3 + SAVE_BACKUPS_REASON_ROOM + save_backups_units(ext, strlen(ext))
      + SAVE_BACKUPS_TEMP_LEN;
   return (long)SAVE_BACKUPS_PATH_MAX - (long)fixed;
}
#endif

/* Where a copy's path has a limit, the UTF-16 units of @dir's full
 * path and the slash before a copy's name; else -1. */
static long save_backups_dir_units(const char *dir)
{
#ifdef SAVE_BACKUPS_PATH_MAX
   size_t _len        = strlen(dir);
   long n             = _len && !PATH_CHAR_IS_SLASH(dir[_len - 1]);
   const char *scheme = strstr(dir, "://");
   bool whole         = path_is_absolute(dir);
   char *full         = NULL;
   /* A VFS URL, not a drive's "C://" */
   if (scheme && scheme - dir > 1)
      return -1;
#ifdef _WIN32
   /* "/dir" is on the working folder's drive */
   if (PATH_CHAR_IS_SLASH(dir[0]) && !PATH_CHAR_IS_SLASH(dir[1]))
      whole = false;
#endif
   if (!whole && (full = (char*)malloc(PATH_MAX_LENGTH)))
   {
      strlcpy(full, dir, PATH_MAX_LENGTH);
      if (path_resolve_realpath(full, PATH_MAX_LENGTH, false))
      {
         dir  = full;
         _len = strlen(full);
      }
   }
   n += (long)save_backups_units(dir, _len);
   free(full);
   return n;
#else
   return -1;
#endif
}

/* How much of @game a name keeps in a folder @dir_units long: as
 * save_backups_game_len(), and when that does not fit the path, what
 * fits beside a SAVE_BACKUPS_CUT_MARK, so possibly none; *@mark tells
 * which. */
static size_t save_backups_game_fit(long dir_units, const char *game,
      size_t game_len, const char *core, const char *ext, bool *mark)
{
   size_t n = save_backups_game_len(game, game_len, strlen(core),
         strlen(ext));
#ifdef SAVE_BACKUPS_PATH_MAX
   size_t i;
   long room;
#endif
   *mark    = false;
#ifdef SAVE_BACKUPS_PATH_MAX
   if (dir_units < 0)
      return n;
   room = save_backups_game_room((size_t)dir_units, core, ext);
   if (!n || (long)save_backups_units(game, n) <= room)
      return n;
   *mark = true;
   room--;
   for (i = 0; i < n; i++)
   {
      unsigned char c = (unsigned char)game[i];
      if ((c & 0xC0) != 0x80 && (room -= c >= 0xF0 ? 2 : 1) < 0)
         return i;
   }
#endif
   return n;
}

/* Ends folder @s, @_len long, with @path's record name: 0 when that is
 * longer than a copy's name may be, or than a path may be with the
 * atomic write's temporary */
static size_t save_backups_record_name(char *s, size_t len, size_t _len,
      const char *path)
{
   const char *name = path_basename_nocompression(path);
   size_t n         = strlen(name);
#ifdef SAVE_BACKUPS_PATH_MAX
   long units;
#endif
   if (     !_len || !n
         || n + STRLEN_CONST(SAVE_BACKUPS_RECORD_EXT) >= SAVE_BACKUPS_NAME_MAX)
      return 0;
#ifdef SAVE_BACKUPS_PATH_MAX
   if (     (units = save_backups_dir_units(s)) >= 0
         && units + (long)save_backups_units(name, n)
            + (long)STRLEN_CONST(SAVE_BACKUPS_RECORD_EXT)
            + SAVE_BACKUPS_TEMP_LEN > (long)SAVE_BACKUPS_PATH_MAX)
      return 0;
#endif
   _len = fill_pathname_slash(s, len);
   if (_len + n + STRLEN_CONST(SAVE_BACKUPS_RECORD_EXT) >= len)
      return 0;
   memcpy(s + _len, name, n);
   _len += n;
   memcpy(s + _len, SAVE_BACKUPS_RECORD_EXT, sizeof(SAVE_BACKUPS_RECORD_EXT));
   return _len + STRLEN_CONST(SAVE_BACKUPS_RECORD_EXT);
}

/* <root>/backups/records[/system]/<the folders of @rest>/<name>.json;
 * @root may be @s */
static size_t save_backups_record_at(char *s, size_t len, const char *root,
      bool system, const char *rest, const char *path)
{
   size_t _len;
   fill_pathname_join(s, root, SAVE_BACKUPS_DIR, len);
   _len = fill_pathname_join(s, s, SAVE_BACKUPS_RECORDS_DIR, len);
   if (system)
      _len = fill_pathname_join(s, s, SAVE_BACKUPS_SYSTEM_DIR, len);
   if (_len >= len)
      return 0;
   return save_backups_record_name(s, len,
         save_backups_join_rest(s, len, _len, rest), path);
}

/* The record of a file under no root is beside it */
static size_t save_backups_record_beside(char *s, size_t len,
      const char *path)
{
   fill_pathname_basedir(s, path, len);
   return save_backups_record_at(s, len, s, false,
         path_basename_nocompression(path), path);
}

size_t save_backups_record_path(char *s, size_t len, const char *path)
{
   int which;
   const char *rest = NULL;

   s[0] = '\0';
   if (string_is_empty(path))
      return 0;
   if ((which = save_backups_root_of(path, &rest)) < 0)
      return save_backups_record_beside(s, len, path);
   return save_backups_record_at(s, len,
         save_backups_roots[which == SAVE_BACKUPS_ROOT_SYSTEM
            ? SAVE_BACKUPS_ROOT_SAVEFILE : which],
         which == SAVE_BACKUPS_ROOT_SYSTEM, rest, path);
}

size_t save_backups_record_path_in(char *s, size_t len, const char *root,
      const char *path)
{
   const char *rest;
   s[0] = '\0';
   if (     string_is_empty(root) || string_is_empty(path)
         || !(rest = save_backups_below(root, path)))
      return 0;
   if (save_backups_climbs(rest))
      return save_backups_record_beside(s, len, path);
   return save_backups_record_at(s, len, root, false, rest, path);
}

/* Seconds from 1970-01-01 00-00-00 to the name time @time, counted
 * as on a calendar: no time zone, no leap seconds */
static int64_t save_backups_secs(const char *time)
{
   unsigned i, n  = 0;
   int64_t f[6]   = {0};
   int64_t y, era, yoe, doy, doe;
   for (i = 0; i < SAVE_BACKUPS_TIME_LEN && n < 6; i++)
   {
      if (time[i] >= '0' && time[i] <= '9')
         f[n] = f[n] * 10 + (time[i] - '0');
      else
         n++;
   }
   /* Days from the date, in years that start in March */
   y   = f[0] - (f[1] <= 2);
   era = y / 400;
   yoe = y - era * 400;
   doy = (153 * (f[1] + (f[1] > 2 ? -3 : 9)) + 2) / 5 + f[2] - 1;
   doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
   return (era * 146097 + doe - 719468) * 86400
      + f[3] * 3600 + f[4] * 60 + f[5];
}

/* A name with no number (a renamed copy's) sorts before every numbered
 * one. On one device by number, so a clock set back keeps the order;
 * between devices by time, each device's held at its latest (eff), so
 * the order never loops. Then by number, device and time. */
static int save_backups_cmp(const struct save_backup_name *a,
      const struct save_backup_name *b)
{
   int c;
   if (!a->seq != !b->seq)
      return a->seq ? 1 : -1;
   if ((c = memcmp(a->eff, b->eff, SAVE_BACKUPS_TIME_LEN)))
      return c;
   if (a->seq != b->seq)
      return a->seq < b->seq ? -1 : 1;
   if ((c = strcmp(a->device, b->device)))
      return c;
   if ((c = memcmp(a->time, b->time, SAVE_BACKUPS_TIME_LEN)))
      return c;
   return a->number < b->number ? -1 : a->number > b->number;
}

/* What a caller holds a copy by: its number; at the last number,
 * which copies share, a value above every number from its time */
static unsigned save_backups_record(unsigned seq, const char *time)
{
   unsigned i, h = 0;
   if (seq < SAVE_BACKUPS_SEQ_MAX)
      return seq;
   for (i = 0; i < SAVE_BACKUPS_TIME_LEN; i++)
      h = h * 31 + (unsigned char)time[i];
   /* Up to INT_MAX, as callers keep it in an int */
   return SAVE_BACKUPS_SEQ_MAX + 1 + h % (0x7FFFFFFFu - SAVE_BACKUPS_SEQ_MAX);
}

/* @name (a basename) is a copy of the file named @base, whose game
 * field is its first @game_len bytes, then the cut mark when @mark, and
 * whose extension is @ext. */
static bool save_backups_of(const char *name, struct save_backup_name *out,
      const char *base, size_t game_len, bool mark, const char *ext)
{
   return save_backups_parse(name, out)
      && out->game_len == game_len + (mark ? 1 : 0)
      && !memcmp(name, base, game_len)
      && (!mark || name[game_len] == SAVE_BACKUPS_CUT_MARK)
      && string_is_equal(name + out->ext_off, ext);
}

bool save_backups_copy_of(const char *name, const char *path)
{
   struct save_backup_name parsed;
   const char *base = path_basename_nocompression(path);
   const char *ext  = save_backups_ext(base);
   return save_backups_of(name, &parsed, base, (size_t)(ext - base), false,
         ext);
}

/* Lists the copies of @path in @dir, named with @core (NULL: the
 * roots' core). save_backups_free_copies() after, whatever it returns. */
static bool save_backups_list_copies(struct save_backups_copies *c,
      const char *dir, const char *path, const char *core)
{
   size_t i, j;
   time_t now;
   struct tm tm_;
   bool there;

   memset(c, 0, sizeof(*c));
   c->newest = (size_t)-1;
   c->base   = path_basename_nocompression(path);
   c->ext    = save_backups_ext(c->base);
   c->field  = save_backups_core_field(
         core ? core : save_backups_roots[SAVE_BACKUPS_ROOT_CORE]);
   if (!c->field || string_is_empty(dir))
      return false;
   c->base_len  = (size_t)(c->ext - c->base);
   c->dir_units = save_backups_dir_units(dir);
   c->game_len  = save_backups_game_fit(c->dir_units, c->base, c->base_len,
         c->field, c->ext, &c->mark);

   /* rtime_localtime leaves tm_ unwritten when localtime() fails */
   memset(&tm_, 0, sizeof(tm_));
   time(&now);
   rtime_localtime(&now, &tm_);
   if (!strftime(c->stamp, sizeof(c->stamp), "%Y-%m-%d %H-%M-%S", &tm_))
      return false;
   save_backups_device_get(c->device);

   /* Before the listing: another writer may make it meanwhile. */
   there = path_is_directory(dir);
   if ((c->list = dir_paths_new(dir, NULL, false, true, false, false))
         && c->list->size)
   {
      c->names = (struct save_backup_name*)malloc(
            c->list->size * sizeof(*c->names));
      c->mine  = (bool*)calloc(c->list->size, sizeof(*c->mine));
      if (!c->names || !c->mine)
         return false;
   }
   /* Not listed, the copy's number would be a guess */
   else if (!c->list && there)
      return false;
   for (i = 0; c->names && i < c->list->size; i++)
   {
      const char *name = path_basename_nocompression(c->list->entries[i].name);
      if (!save_backups_of(name, &c->names[i], c->base, c->game_len,
               c->mark, c->ext))
         continue;
      c->mine[i] = true;
      if (c->names[i].seq > c->seq)
         c->seq = c->names[i].seq;
   }
   c->seq++;
   /* Numbers on one device never go down: a copy's time is held up to
    * its device's latest at a number no higher, all reasons' */
   for (i = 0; c->names && i < c->list->size; i++)
      for (j = 0; c->mine[i] && c->names[i].seq && j < c->list->size; j++)
         if (     c->mine[j]
               && c->names[j].seq
               && c->names[j].seq <= c->names[i].seq
               && string_is_equal(c->names[j].device, c->names[i].device)
               && memcmp(c->names[j].time, c->names[i].eff,
                  SAVE_BACKUPS_TIME_LEN) > 0)
            memcpy(c->names[i].eff, c->names[j].time,
                  SAVE_BACKUPS_TIME_LEN);
   for (i = 0; c->names && i < c->list->size; i++)
      if (     c->mine[i]
            && (c->newest == (size_t)-1
               || save_backups_cmp(&c->names[i], &c->names[c->newest]) > 0))
         c->newest = i;
   return true;
}

static void save_backups_free_copies(struct save_backups_copies *c)
{
   free(c->names);
   free(c->mine);
   if (c->list)
      dir_listing_free(c->list);
   free(c->field);
}

/* The claim on name @s, whatever its case; -1 when another holds it */
static int save_backups_claim(const char *s)
{
   uint32_t hash = 5381;
   for (; *s; s++)
      hash = hash * 33 + (unsigned char)TOLOWER(*s);
   hash %= SAVE_BACKUPS_CLAIMS;
   return retro_atomic_cas_int(&save_backups_claims[hash], 0, 1)
      ? (int)hash : -1;
}

void save_backups_unclaim(int claim)
{
   if (claim >= 0)
      retro_atomic_store_release_int(&save_backups_claims[claim], 0);
}

/* A free name in @dir for a copy for @reason into @s, the folder made,
 * its number in *@seq, *@claim held until the name is on the disk. With
 * none left, the last again: its time orders it among those. *@no_room:
 * no name fits. */
static bool save_backups_free_name(char *s, size_t len, const char *dir,
      const struct save_backups_copies *c, enum save_backup_reason reason,
      unsigned *seq, bool *no_room, int *claim)
{
   size_t _len, name_off;
   unsigned i;
   *claim = -1;
   if (!path_mkdir(dir))
      return false;
   name_off = fill_pathname_join(s, dir, "", len);
   if (name_off + c->game_len + (c->mark ? 1 : 0) >= len)
      return false;
   memcpy(s + name_off, c->base, c->game_len);
   _len    = name_off + c->game_len;
   if (c->mark)
      s[_len++] = SAVE_BACKUPS_CUT_MARK;
   s[_len] = '\0';
   /* Never over another file, whatever its name's case, nor over a
    * copy still being written to that name. */
   for (i = 0; i < SAVE_BACKUPS_SEQ_TRIES; i++)
   {
      size_t name_len;
      unsigned number = c->seq + i;
      if (number > SAVE_BACKUPS_SEQ_MAX)
         number = SAVE_BACKUPS_SEQ_MAX;
      snprintf(s + _len, len - _len, " - %s - %04u-%s - %s - %s%s",
            c->stamp, number, c->device, c->field,
            save_backups_reasons[reason], c->ext);
      if ((name_len = strlen(s)) + SAVE_BACKUPS_TEMP_LEN + 1 >= len)
         break;
#ifdef SAVE_BACKUPS_PATH_MAX
      if (     c->dir_units >= 0
            &&   (size_t)c->dir_units + SAVE_BACKUPS_TEMP_LEN
               + save_backups_units(s + name_off, strlen(s + name_off))
               > SAVE_BACKUPS_PATH_MAX)
         break;
#endif
      /* Claimed before the look: a writer done with it has it on the disk */
      if ((*claim = save_backups_claim(s)) >= 0)
      {
         if (!path_is_valid(s))
         {
            bool writing;
            memcpy(s + name_len, ".tmp", SAVE_BACKUPS_TEMP_LEN + 1);
            writing     = path_is_valid(s);
            s[name_len] = '\0';
            if (!writing)
            {
               *seq = number;
               return true;
            }
         }
         save_backups_unclaim(*claim);
         *claim = -1;
      }
      if (number == SAVE_BACKUPS_SEQ_MAX)
         return false;
   }
   if (no_room && i < SAVE_BACKUPS_SEQ_TRIES)
      *no_room = true;
   return false;
}

/* Whether @reason's copies are in a backups folder's timeline. A cut
 * name may be another file's too. */
static bool save_backups_retained(const struct save_backups_copies *c,
      enum save_backup_reason reason)
{
   return c->names
      && c->game_len == c->base_len
      && (  reason == SAVE_BACKUP_BEFORE_STATE_LOAD
         || reason == SAVE_BACKUP_REPLACED
         || reason == SAVE_BACKUP_DELETED
         || reason == SAVE_BACKUP_PREVIOUS_SESSION
         || reason == SAVE_BACKUP_MID_SAVE
         || (  reason == SAVE_BACKUP_NOT_LOADED
            && string_is_equal(c->ext, ".state.auto")));
}

/* A copy Use This Save made of the save or auto state it replaced
 * (named with @core): never pruned, outside every timeline */
static bool save_backups_kept_replaced(enum save_backup_reason reason,
      const char *core, size_t core_len)
{
   return reason == SAVE_BACKUP_REPLACED
      && !(  core_len == STRLEN_CONST(SAVE_BACKUPS_CORE_CLOUD_SYNC)
          && !memcmp(core, SAVE_BACKUPS_CORE_CLOUD_SYNC, core_len));
}

/* Deletes copy @i of @c, or with @due adds it to *@due (a new list when
 * NULL) instead, deleting it only when it can't. False when a delete
 * failed. */
static bool save_backups_prune(struct save_backups_copies *c, size_t i,
      struct string_list **due)
{
   union string_list_elem_attr attr;
   attr.i     = 0;
   c->mine[i] = false;
   if (     !due
         || (!*due && !(*due = string_list_new()))
         || !string_list_append(*due, c->list->entries[i].name, attr))
   {
      if (filestream_delete(c->list->entries[i].name) != 0)
         return false;
      save_backups_changed();
   }
   return true;
}

/* Thin Over Time over @c's timeline: per bucket the newest stays, the
 * made file, at @now, holding its own; under an hour the oldest too,
 * what was there before a burst; past @max_age days (0: never) none
 * stays. @guarded, an index, never goes. A name at or past @now
 * (the clock went back or stands still) stops it; names before
 * SAVE_BACKUPS_TIME_FLOOR take no part. */
static bool save_backups_thin(struct save_backups_copies *c,
      const char *now, unsigned max_age, size_t guarded,
      struct string_list **due)
{
   static const int64_t width[] = { 30, 3600, 86400, 7 * 86400 };
   size_t i, j;
   int prev_band;
   int64_t secs, prev_bucket;
   struct save_backup_name *names = c->names;
   size_t n                       = 0;
   size_t *order                  = NULL;
   int64_t *t                     = NULL;
   bool ok                        = true;

   for (i = 0; i < c->list->size; i++)
   {
      if (!c->mine[i])
         continue;
      if (memcmp(names[i].time, SAVE_BACKUPS_TIME_FLOOR,
               SAVE_BACKUPS_TIME_LEN) < 0)
         c->mine[i] = false;
      else if (memcmp(names[i].time, now, SAVE_BACKUPS_TIME_LEN) >= 0)
         return true;
      else
         n++;
   }
   if (!n)
      return true;
   if (     !(order = (size_t*)malloc(n * sizeof(*order)))
         || !(t = (int64_t*)malloc(n * sizeof(*t))))
   {
      free(order);
      return false;
   }
   /* Newest first: by time, then as save_backups_cmp() orders */
   for (i = 0, n = 0; i < c->list->size; i++)
   {
      int64_t at;
      if (!c->mine[i])
         continue;
      at = save_backups_secs(names[i].time);
      for (j = n++; j > 0 && (t[j - 1] < at || (t[j - 1] == at
               && save_backups_cmp(&names[order[j - 1]], &names[i]) < 0));
            j--)
      {
         t[j]     = t[j - 1];
         order[j] = order[j - 1];
      }
      t[j]     = at;
      order[j] = i;
   }
   secs        = save_backups_secs(now);
   prev_band   = 0;
   prev_bucket = secs / width[0];
   for (j = 0; j < n; j++)
   {
      int64_t age  = secs - t[j];
      int band     = age < 3600 ? 0 : age < 86400 ? 1
         : age < 30 * 86400 ? 2 : 3;
      /* Kept unless too old or a newer one holds its bucket */
      if (     (!max_age || age <= (int64_t)max_age * 86400)
            && (band != prev_band || t[j] / width[band] != prev_bucket))
      {
         prev_band   = band;
         prev_bucket = t[j] / width[band];
      }
      else if (!band && (j + 1 == n || secs - t[j + 1] >= 3600
               || t[j + 1] / width[0] != prev_bucket))
         continue;
      else if (order[j] != guarded && !save_backups_prune(c, order[j], due))
         ok = false;
   }
   free(order);
   free(t);
   return ok;
}

/* Prunes @c's timeline: cloud sync's copies of @reason; with UNSAVED,
 * the recovery files; else the reasons save_backups_retained() names.
 * The copy held by @keep, this device's, and those whose game may be a
 * longer name's cut are outside it, as is the made file. Keep
 * Everything prunes nothing; Keep Newest leaves the setting's newest N,
 * the made file counted (cloud sync: SAVE_BACKUPS_KEEP); Thin Over Time
 * thins by age from @now. Never @guard; @due as in
 * save_backups_prune(). False when a delete failed. */
static bool save_backups_retain(struct save_backups_copies *c,
      enum save_backup_reason reason, unsigned keep, const char *now,
      const char *guard, struct string_list **due)
{
   size_t i;
   struct dir_listing *list       = c->list;
   struct save_backup_name *names = c->names;
   size_t ext_len                 = strlen(c->ext);
   size_t count                   = 0;
   size_t guarded                 = list->size;
   bool cloud                     = string_is_equal(c->field,
         SAVE_BACKUPS_CORE_CLOUD_SYNC);
   /* Loaded once, so mode, N and age are one setter call's */
   int policy                     = cloud ? 0
      : retro_atomic_load_acquire_int(&save_backups_policy);
   int mode                       = policy ? (policy & 3)
      : SAVE_BACKUPS_RETAIN_NEWEST;
   unsigned most                  = policy
      ? (unsigned)(policy >> 2 & 0x3FF) : SAVE_BACKUPS_KEEP;
   bool ok                        = true;

   if (mode == SAVE_BACKUPS_RETAIN_ALL)
      return true;
   for (i = 0; i < list->size; i++)
   {
      bool in;
      const char *name;
      if (!c->mine[i])
         continue;
      name = path_basename_nocompression(list->entries[i].name);
      if (save_backups_kept_replaced(names[i].reason,
               name + names[i].core_off, names[i].core_len))
         in = false;
      else if (cloud)
         in = names[i].reason == reason;
      else if (reason == SAVE_BACKUP_UNSAVED)
         in = names[i].reason == SAVE_BACKUP_UNSAVED;
      else
         in = save_backups_retained(c, names[i].reason);
      if (!in)
      {
         c->mine[i] = false;
         continue;
      }
      if (     keep
            && save_backups_record(names[i].seq, names[i].time) == keep
            && string_is_equal(names[i].device, c->device))
         c->mine[i] = false;
      /* Cloud sync's with no number: never pruned */
      else if (!names[i].seq
            && (   names[i].reason == SAVE_BACKUP_REPLACED
                || names[i].reason == SAVE_BACKUP_DELETED))
         c->mine[i] = false;
      else if (names[i].game_len + SAVE_BACKUPS_CUT_ROOM
               < save_backups_game_max(names[i].core_len, ext_len)
            && (  !names[i].game_len
               || name[names[i].game_len - 1] != SAVE_BACKUPS_CUT_MARK))
      {
         count++;
         /* Counted, never deleted */
         if (guard && string_is_equal(name,
                  path_basename_nocompression(guard)))
            guarded = i;
      }
      /* Near its limit or marked, the game may be a longer name's cut:
       * never pruned */
      else
         c->mine[i] = false;
   }
   if (mode == SAVE_BACKUPS_RETAIN_THIN)
      return save_backups_thin(c, now, (unsigned)(policy >> 12 & 0xFFF),
            guarded, due);
   while (count + 1 > most)
   {
      size_t oldest = list->size;
      for (i = 0; i < list->size; i++)
         if (     c->mine[i]
               && i != guarded
               && (oldest == list->size
                  || save_backups_cmp(&names[i], &names[oldest]) < 0))
            oldest = i;
      if (oldest == list->size)
         break;
      if (!save_backups_prune(c, oldest, due))
         ok = false;
      count--;
   }
   return ok;
}

/* Whether copy @i in @c's list is named for @c's core */
static bool save_backups_core_is(const struct save_backups_copies *c,
      size_t i)
{
   const char *name = path_basename_nocompression(c->list->entries[i].name);
   return c->names[i].core_len == strlen(c->field)
      && !memcmp(name + c->names[i].core_off, c->field,
            c->names[i].core_len);
}

/* Whether the copy @copy holds @data, compressed or not: @data is the
 * file @file's bytes, or with NULL an image. */
static bool save_backups_holds(const char *copy, const void *data,
      size_t len, const char *file)
{
#if defined(HAVE_COMPRESSION)
   bool same;
   void *plain = NULL;
   int64_t n   = 0;
#endif
   if (filestream_matches_buf(copy, data, len))
      return true;
#if defined(HAVE_COMPRESSION)
   /* Compared decompressed: a copy from the image is raw */
   if (!file)
      return rzipstream_matches_buf(copy, data, len);
   if (!rzipstream_read_file(file, &plain, &n))
      return false;
   same = rzipstream_matches_buf(copy, plain, (size_t)n);
   free(plain);
   return same;
#else
   return false;
#endif
}

/* Writes @data as a copy of @path into @dir, its path in @s; with
 * @move, renames @path there instead, or names the copy owed when that
 * fails, its name's claim then in *@owed (else let go). With
 * @skip_same, nothing is written when the newest copy is this core's,
 * made on this device, and holds it; @of_file: @data is @path's bytes.
 * @seq as in save_backups_copy_image(). *@unpruned: a copy due to go
 * stays. */
static enum save_backup_result save_backups_write_copy(char *s, size_t len,
      const char *dir, const char *path, const char *core,
      enum save_backup_reason reason, const void *data, size_t data_len,
      bool move, bool skip_same, bool of_file, bool sync, unsigned *seq,
      bool *no_room, struct string_list **due, bool *unpruned, int *owed)
{
   struct save_backups_copies c;
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   unsigned keep                  = seq ? *seq : 0;
   unsigned made                  = 0;
   int claim                      = -1;

   s[0] = '\0';
   if (owed)
      *owed = -1;
   if (!save_backups_list_copies(&c, dir, path, core))
      goto end;

   if (     skip_same
         && c.newest != (size_t)-1
         && (!seq || keep || c.names[c.newest].seq)
         && save_backups_core_is(&c, c.newest)
         && string_is_equal(c.names[c.newest].device, c.device)
         && save_backups_holds(c.list->entries[c.newest].name, data, data_len,
               of_file ? path : NULL))
   {
      strlcpy(s, c.list->entries[c.newest].name, len);
      made   = save_backups_record(c.names[c.newest].seq,
            c.names[c.newest].time);
      result = SAVE_BACKUP_MADE;
      goto end;
   }

   if (!save_backups_free_name(s, len, dir, &c, reason, &made, no_room,
            &claim))
      goto end;
   made = save_backups_record(made, c.stamp);

   if (move)
   {
      if (filestream_rename(path, s) != 0)
      {
         if (owed)
         {
            *owed = claim;
            claim = -1;
         }
         result = SAVE_BACKUP_COPY_OWED;
         goto end;
      }
   }
   else if (!save_backups_write_file(s, data, (int64_t)data_len, sync))
   {
      /* Written in place: the free name holds only our partial copy */
      if (filestream_atomic_in_place(s))
         filestream_delete(s);
      s[0] = '\0';
      goto end;
   }
   result = SAVE_BACKUP_MADE;
   save_backups_changed();

   if (     save_backups_retained(&c, reason)
         && !save_backups_kept_replaced(reason, c.field,
               c.field ? strlen(c.field) : 0)
         && !save_backups_retain(&c, reason, keep, c.stamp, NULL, due)
         && unpruned)
      *unpruned = true;

end:
   save_backups_unclaim(claim);
   if (result != SAVE_BACKUP_MADE && result != SAVE_BACKUP_COPY_OWED)
      s[0] = '\0';
   else if (seq)
      *seq = made;
   save_backups_free_copies(&c);
   return result;
}

enum save_backup_result save_backups_name_copy(char *s, size_t len,
      const char *dir, const char *path, const char *core,
      enum save_backup_reason reason, int *claim)
{
   unsigned seq;
   struct save_backups_copies c;
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   *claim = -1;
   if (     save_backups_list_copies(&c, dir, path, core)
         && save_backups_free_name(s, len, dir, &c, reason, &seq, NULL,
            claim))
      result = SAVE_BACKUP_MADE;
   else
      s[0] = '\0';
   save_backups_free_copies(&c);
   return result;
}

/* Whether a copy for @reason may be made from an image no file holds:
 * its temp may then be all that is left of it. */
static bool save_backups_only_copy(enum save_backup_reason reason)
{
   return reason == SAVE_BACKUP_BEFORE_STATE_LOAD
      || reason == SAVE_BACKUP_UNREADABLE
      || reason == SAVE_BACKUP_CORE_CHANGED
      || reason == SAVE_BACKUP_OTHER_CONTENT
      || reason == SAVE_BACKUP_UNSAVED;
}

void save_backups_sweep_temps(const char *path, int64_t before)
{
   size_t i;
   struct save_backups_copies c;
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   if (!dir)
      return;
   if (save_backups_dir(dir, PATH_MAX_LENGTH, path))
   {
      /* A cut name may be another file's too */
      if (     save_backups_list_copies(&c, dir, path, NULL)
            && c.game_len == c.base_len)
      {
         for (i = 0; c.list && i < c.list->size; i++)
         {
            struct save_backup_name parsed;
            char        name[256];
            int64_t     mtime = 0;
            const char *base  = path_basename_nocompression(
                  c.list->entries[i].name);
            size_t      _len  = strlen(base);
            if (     _len <= SAVE_BACKUPS_TEMP_LEN
                  || _len - SAVE_BACKUPS_TEMP_LEN >= sizeof(name)
                  || !string_is_equal(base + _len - SAVE_BACKUPS_TEMP_LEN,
                     ".tmp"))
               continue;
            _len -= SAVE_BACKUPS_TEMP_LEN;
            memcpy(name, base, _len);
            name[_len] = '\0';
            if (     save_backups_of(name, &parsed, c.base, c.game_len,
                        c.mark, c.ext)
                  && !save_backups_only_copy(parsed.reason)
                  && path_get_mtime(c.list->entries[i].name, &mtime)
                  && mtime < before)
               filestream_delete(c.list->entries[i].name);
         }
      }
      save_backups_free_copies(&c);
   }
   free(dir);
}

struct string_list *save_backups_delete_temps(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason)
{
   size_t i;
   struct save_backups_copies c;
   struct string_list *copies = NULL;
   if (     save_backups_list_copies(&c, dir, path, core)
         && (copies = string_list_new()))
   {
      union string_list_elem_attr attr;
      attr.i = 0;
      for (i = 0; c.list && i < c.list->size; i++)
      {
         struct save_backup_name parsed;
         char        name[256];
         const char *base = path_basename_nocompression(
               c.list->entries[i].name);
         size_t      _len = strlen(base);
         if (     _len <= SAVE_BACKUPS_TEMP_LEN
               || _len - SAVE_BACKUPS_TEMP_LEN >= sizeof(name)
               || !string_is_equal(base + _len - SAVE_BACKUPS_TEMP_LEN,
                  ".tmp"))
            continue;
         _len -= SAVE_BACKUPS_TEMP_LEN;
         memcpy(name, base, _len);
         name[_len] = '\0';
         if (     save_backups_of(name, &parsed, c.base, c.game_len, c.mark,
                  c.ext)
               && parsed.reason == reason)
            filestream_delete(c.list->entries[i].name);
      }
      /* Newest first */
      for (;;)
      {
         size_t newest = (size_t)-1;
         for (i = 0; c.names && i < c.list->size; i++)
            if (     c.mine[i] && c.names[i].reason == reason
                  && (newest == (size_t)-1
                     || save_backups_cmp(&c.names[i], &c.names[newest]) > 0))
               newest = i;
         if (newest == (size_t)-1)
            break;
         if (!string_list_append(copies, c.list->entries[newest].name, attr))
         {
            string_list_free(copies);
            copies = NULL;
            break;
         }
         c.mine[newest] = false;
      }
   }
   save_backups_free_copies(&c);
   return copies;
}

bool save_backups_retain_made(const char *dir, const char *path,
      const char *core, enum save_backup_reason reason, const char *made,
      struct string_list **due)
{
   size_t i;
   struct save_backups_copies c;
   bool ok = save_backups_list_copies(&c, dir, path, core);
   save_backups_changed();
   if (     ok && save_backups_retained(&c, reason)
         && !save_backups_kept_replaced(reason, c.field,
               c.field ? strlen(c.field) : 0))
   {
      struct save_backup_name made_name;
      const char *name = path_basename_nocompression(made);
      for (i = 0; i < c.list->size; i++)
         if (string_is_equal(
                  path_basename_nocompression(c.list->entries[i].name), name))
            c.mine[i] = false;
      ok = save_backups_retain(&c, reason, 0,
            save_backups_parse(name, &made_name) ? made_name.time : c.stamp,
            NULL, due);
   }
   save_backups_free_copies(&c);
   return ok;
}

static enum save_backup_result save_backups_copy_seq(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      const void *data, size_t len, bool sync, unsigned *seq, bool *no_room)
{
   enum save_backup_result result;
   void *buf = NULL;
   char *made;
   if (!(made = (char*)malloc(PATH_MAX_LENGTH)))
      return SAVE_BACKUP_FAILED;
   if (!data)
   {
      int64_t n = 0;
      if (!path_is_valid(path))
      {
         free(made);
         return SAVE_BACKUP_NO_FILE;
      }
      if (!filestream_read_file(path, &buf, &n))
      {
         free(made);
         return SAVE_BACKUP_FAILED;
      }
      data = buf;
      len  = (size_t)n;
   }
   result = save_backups_write_copy(made, PATH_MAX_LENGTH, dir, path,
         core, reason, data, len, false, true, buf != NULL, sync, seq,
         no_room, NULL, NULL, NULL);
   free(buf);
   free(made);
   return result;
}

enum save_backup_result save_backups_copy_to(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      const void *data, size_t len, bool sync)
{
   return save_backups_copy_seq(dir, path, core, reason, data, len, sync,
         NULL, NULL);
}

enum save_backup_result save_backups_move_begin(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      char *s, size_t len, struct string_list **due, bool *unpruned,
      int *claim)
{
   if (claim)
      *claim = -1;
   if (!path_is_valid(path))
      return SAVE_BACKUP_NO_FILE;
   return save_backups_write_copy(s, len, dir, path, core, reason,
         NULL, 0, true, false, false, false, NULL, NULL, due, unpruned,
         claim);
}

enum save_backup_result save_backups_move_to(const char *dir,
      const char *path, const char *core, enum save_backup_reason reason,
      bool *unpruned)
{
   enum save_backup_result result;
   char *made;
   int claim;
   if (!path_is_valid(path))
      return SAVE_BACKUP_NO_FILE;
   if (!(made = (char*)malloc(PATH_MAX_LENGTH)))
      return SAVE_BACKUP_FAILED;
   result = save_backups_write_copy(made, PATH_MAX_LENGTH, dir, path,
         core, reason, NULL, 0, true, false, false, false, NULL, NULL,
         NULL, unpruned, &claim);
   if (result == SAVE_BACKUP_COPY_OWED)
   {
      result = (  save_backups_copy_synced(path, made)
               && save_backups_move_finish(path, made))
         ? SAVE_BACKUP_MADE : SAVE_BACKUP_FAILED;
      save_backups_unclaim(claim);
      if (     result == SAVE_BACKUP_MADE
            && !save_backups_retain_made(dir, path, core, reason, made,
               NULL)
            && unpruned)
         *unpruned = true;
   }
   free(made);
   return result;
}

/* @path's own folder in root @i's recovery folder, named by its
 * CRC-32, into @s: saves of one name never share copies there. */
static bool save_backups_recovery_at(char *s, size_t len, unsigned i,
      const char *path)
{
   char id[9];
   if (!save_backups_roots[i])
      return false;
   snprintf(id, sizeof(id), "%08lx", (unsigned long)encoding_crc32(0,
         (const uint8_t*)path, strlen(path)));
   fill_pathname_join(s, save_backups_roots[i], SAVE_BACKUPS_RECOVERY_DIR,
         len);
   fill_pathname_join(s, s, id, len);
   return true;
}

/* A copy no name fits for beside the save goes to its own folder where
 * recovery files do. */
static enum save_backup_result save_backups_copy_any(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq, enum save_backups_place *place)
{
   unsigned i;
   bool no_room                   = false;
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   if (place)
      *place = SAVE_BACKUPS_PLACE_COPIES;
   if (!dir)
      return SAVE_BACKUP_FAILED;
   if (save_backups_dir(dir, PATH_MAX_LENGTH, path))
      result = save_backups_copy_seq(dir, path, NULL, reason, data, len,
            sync, seq, &no_room);
   /* Nor the folder's own name */
   else
      no_room = !string_is_empty(path);
   for (i = SAVE_BACKUPS_ROOT_CONFIG; no_room
         && result == SAVE_BACKUP_FAILED && i <= SAVE_BACKUPS_ROOT_APP_DATA;
         i++)
   {
      /* Not left behind empty */
      if (     save_backups_recovery_at(dir, PATH_MAX_LENGTH, i, path)
            && (result = save_backups_copy_seq(dir, path, NULL, reason,
                  data, len, sync, seq, NULL)) == SAVE_BACKUP_FAILED)
         path_rmdir(dir);
      else if (result != SAVE_BACKUP_FAILED && place)
         *place = i == SAVE_BACKUPS_ROOT_CONFIG
               ? SAVE_BACKUPS_PLACE_CONFIG : SAVE_BACKUPS_PLACE_APP_DATA;
   }
   free(dir);
   return result;
}

/* Whether no name of a copy of @path for @reason fits in @dir */
static bool save_backups_no_room(const char *dir, const char *path,
      const char *core, enum save_backup_reason reason)
{
   unsigned seq;
   struct save_backups_copies c;
   int claim    = -1;
   bool no_room = false;
   char *s      = (char*)malloc(PATH_MAX_LENGTH);
   if (!s)
      return false;
   if (save_backups_list_copies(&c, dir, path, core))
      save_backups_free_name(s, PATH_MAX_LENGTH, dir, &c, reason, &seq,
            &no_room, &claim);
   save_backups_unclaim(claim);
   save_backups_free_copies(&c);
   free(s);
   return no_room;
}

bool save_backups_recovery_folder(char *s, size_t len, const char *path,
      bool app_data)
{
   if (save_backups_recovery_at(s, len, app_data
            ? SAVE_BACKUPS_ROOT_APP_DATA : SAVE_BACKUPS_ROOT_CONFIG, path))
      return true;
   if (len)
      s[0] = '\0';
   return false;
}

bool save_backups_recovery_pick(char *dir, size_t len,
      const char *config_rec, const char *app_rec, const char *path,
      const char *core, enum save_backup_reason reason)
{
   unsigned i;
   const char *rec[2];
   rec[0] = config_rec;
   rec[1] = app_rec;
   if (!save_backups_no_room(dir, path, core, reason))
      return false;
   for (i = 0; i < 2; i++)
   {
      if (string_is_empty(rec[i]) || !path_mkdir(rec[i]))
         continue;
      if (!save_backups_no_room(rec[i], path, core, reason))
      {
         strlcpy(dir, rec[i], len);
         return true;
      }
      /* Made for nothing */
      path_rmdir(rec[i]);
   }
   return false;
}

bool save_backups_recovery_dir(char *s, size_t len, const char *path,
      const char *core, enum save_backup_reason reason)
{
   bool picked = false;
   char *rec   = (char*)malloc(2 * PATH_MAX_LENGTH);
   if (!rec)
      return false;
   save_backups_recovery_folder(rec, PATH_MAX_LENGTH, path, false);
   save_backups_recovery_folder(rec + PATH_MAX_LENGTH, PATH_MAX_LENGTH,
         path, true);
   if (save_backups_dir(s, len, path))
      picked = save_backups_recovery_pick(s, len, rec,
            rec + PATH_MAX_LENGTH, path, core, reason);
   free(rec);
   return picked;
}

enum save_backup_result save_backups_copy_image(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq)
{
   return save_backups_copy_any(path, reason, data ? data : "",
         data ? len : 0, sync, seq, NULL);
}

enum save_backup_result save_backups_copy_image_at(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq, enum save_backups_place *place)
{
   return save_backups_copy_any(path, reason, data ? data : "",
         data ? len : 0, sync, seq, place);
}

enum save_backup_result save_backups_copy_file_at(const char *path,
      enum save_backup_reason reason, bool sync, unsigned *seq,
      enum save_backups_place *place)
{
   return save_backups_copy_any(path, reason, NULL, 0, sync, seq, place);
}

enum save_backups_place save_backups_place_of(const char *file)
{
   unsigned i;
   enum save_backups_place place = SAVE_BACKUPS_PLACE_COPIES;
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   for (i = SAVE_BACKUPS_ROOT_CONFIG; dir
         && i <= SAVE_BACKUPS_ROOT_APP_DATA; i++)
   {
      if (!save_backups_roots[i])
         continue;
      fill_pathname_join(dir, save_backups_roots[i],
            SAVE_BACKUPS_RECOVERY_DIR, PATH_MAX_LENGTH);
      if (save_backups_below(dir, file))
      {
         place = i == SAVE_BACKUPS_ROOT_CONFIG
               ? SAVE_BACKUPS_PLACE_CONFIG : SAVE_BACKUPS_PLACE_APP_DATA;
         break;
      }
   }
   free(dir);
   return place;
}

size_t save_backups_place_dir(char *s, size_t len, const char *path,
      enum save_backups_place place, bool own)
{
   unsigned i = place == SAVE_BACKUPS_PLACE_APP_DATA
         ? SAVE_BACKUPS_ROOT_APP_DATA : SAVE_BACKUPS_ROOT_CONFIG;
   if (place == SAVE_BACKUPS_PLACE_COPIES)
      return save_backups_dir(s, len, path);
   s[0] = '\0';
   if (own)
      return save_backups_recovery_at(s, len, i, path) ? strlen(s) : 0;
   if (!save_backups_roots[i])
      return 0;
   return fill_pathname_join(s, save_backups_roots[i],
         SAVE_BACKUPS_RECOVERY_DIR, len);
}

bool save_backups_recovery_settle(const char *s, bool sync, bool beside)
{
   bool ok;
   char *dir;
   RFILE *file;
   size_t len = strlen(s) + 1;
   /* Newer than the save again, so it is announced. Away from a missing
    * folder there is no save to be newer than. */
   if (beside)
      path_set_mtime(s, (int64_t)time(NULL));
   if (!sync)
      return true;
   file = filestream_open_for_sync(s);
   ok   = file && filestream_sync(file) == 0;
   if (file && filestream_close(file) != 0)
      ok = false;
   /* Its name too, as a synced write's rename */
   if (ok && (dir = (char*)malloc(len)))
   {
      strlcpy(dir, s, len);
      path_basedir(dir);
      retro_vfs_dir_sync_impl(dir);
      free(dir);
   }
   return ok;
}

bool save_backups_recovered(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data)
{
   if (     !save_backups_find_mine(s, len, path, INT64_MIN, mine,
               mine_data)
         || !filestream_matches_buf(s, data, data_len))
      return false;
   return save_backups_recovery_settle(s, sync, beside);
}

/* Prunes the timeline of recovery file @made in @dir of the files
 * @prune takes, asked once a file after the listing: never the
 * newest @mine takes (a write may take it again) nor the guard, the
 * newest there @prune takes newer than the save, as
 * save_file_check_recovery_at() tells of one. @told hears of each
 * file pruned. */
static void save_backups_retain_recovery(const char *dir, const char *path,
      const char *made, save_backups_mine_t mine, void *mine_data,
      save_backups_mine_t prune, save_backups_told_t told, void *prune_data)
{
   size_t i, guard;
   struct save_backups_copies c;
   struct string_list *due = NULL;
   struct save_backup_name made_name;
   int64_t newest   = INT64_MIN;
   const char *name = path_basename_nocompression(made);
   char *found      = prune ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
   if (!found)
      return;
   if (save_backups_list_copies(&c, dir, path, NULL) && c.names)
   {
      /* An empty save is as old as a missing one */
      if (!path_get_mtime(path, &newest) || !path_get_size(path))
         newest = INT64_MIN;
      guard = c.list->size;
      /* One reading decides both what may go and the guard */
      for (i = 0; i < c.list->size; i++)
      {
         int64_t t;
         const char *file = c.list->entries[i].name;
         bool is_made     = c.mine[i]
            && string_is_equal(name, path_basename_nocompression(file));
         if (!c.mine[i] || (!is_made && !prune(file, prune_data)))
         {
            c.mine[i] = false;
            continue;
         }
         /* Times may be whole seconds: on a tie, the later name */
         if (     c.names[i].reason == SAVE_BACKUP_UNSAVED
               && path_get_mtime(file, &t)
               && (   t > newest
                   || (  t == newest && guard < c.list->size
                      && save_backups_cmp(&c.names[i], &c.names[guard])
                         > 0)))
         {
            newest = t;
            guard  = i;
         }
         if (is_made)
            c.mine[i] = false;
      }
      if (save_backups_find_mine(found, PATH_MAX_LENGTH, path, INT64_MIN,
               mine, mine_data))
         for (i = 0; i < c.list->size; i++)
            if (string_is_equal(path_basename_nocompression(found),
                     path_basename_nocompression(c.list->entries[i].name)))
               c.mine[i] = false;
      save_backups_retain(&c, SAVE_BACKUP_UNSAVED, 0,
            save_backups_parse(name, &made_name) ? made_name.time : c.stamp,
            guard < c.list->size ? c.list->entries[guard].name : NULL, &due);
   }
   for (i = 0; due && i < due->size; i++)
      if (filestream_delete(due->elems[i].data) == 0)
      {
         save_backups_changed();
         if (told)
            told(due->elems[i].data, false, prune_data);
      }
   if (due)
      string_list_free(due);
   save_backups_free_copies(&c);
   free(found);
}

static size_t save_backups_recover_in(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside, bool fresh,
      bool *existing, save_backups_mine_t mine, void *mine_data,
      save_backups_mine_t prune, save_backups_told_t told, void *prune_data)
{
   unsigned i;
   char *dir;
   bool made = false;
   if (     !fresh
         && save_backups_recovered(s, len, path, data, data_len, sync, beside,
            mine, mine_data))
   {
      if (existing)
         *existing = true;
      return strlen(s);
   }
   s[0] = '\0';
   if (!(dir = (char*)malloc(PATH_MAX_LENGTH)))
      return 0;
   if (beside && save_backups_dir(dir, PATH_MAX_LENGTH, path))
      made = save_backups_write_copy(s, len, dir, path, NULL,
            SAVE_BACKUP_UNSAVED, data, data_len, false, false, false, sync,
            NULL, NULL, NULL, NULL, NULL)
         == SAVE_BACKUP_MADE;
   for (i = SAVE_BACKUPS_ROOT_CONFIG;
         !made && i <= SAVE_BACKUPS_ROOT_APP_DATA; i++)
   {
      if (!save_backups_roots[i])
         continue;
      fill_pathname_join(dir, save_backups_roots[i],
            SAVE_BACKUPS_RECOVERY_DIR, PATH_MAX_LENGTH);
      if ((made = save_backups_write_copy(s, len, dir, path, NULL,
            SAVE_BACKUP_UNSAVED, data, data_len, false, false, false, sync,
            NULL, NULL, NULL, NULL, NULL)
         == SAVE_BACKUP_MADE))
      {
         if (told)
            told(s, true, prune_data);
         save_backups_retain_recovery(dir, path, s, mine, mine_data, prune,
               told, prune_data);
      }
   }
   free(dir);
   return made ? strlen(s) : 0;
}

size_t save_backups_recover(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   return save_backups_recover_in(s, len, path, data, data_len, sync, true,
         false, NULL, NULL, NULL, NULL, NULL, NULL);
}

size_t save_backups_recover_away(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   return save_backups_recover_in(s, len, path, data, data_len, sync, false,
         false, NULL, NULL, NULL, NULL, NULL, NULL);
}

size_t save_backups_recover_found(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool *existing,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data)
{
   *existing = false;
   return save_backups_recover_in(s, len, path, data, data_len, sync, false,
         false, existing, mine, mine_data, prune, told, prune_data);
}

size_t save_backups_recover_new(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   return save_backups_recover_in(s, len, path, data, data_len, sync, false,
         true, NULL, NULL, NULL, NULL, NULL, NULL);
}

size_t save_backups_recover_mine(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data)
{
   return save_backups_recover_in(s, len, path, data, data_len, sync, beside,
         false, NULL, mine, mine_data, prune, told, prune_data);
}

/* The newest recovery file of @base in @dir changed after *@newest.
 * Times may be whole seconds: on a tie, the later name. */
static void save_backups_newest_unsaved(char *s, size_t len,
      const char *dir, const char *base, const char *field, const char *ext,
      int64_t *newest, save_backups_mine_t mine, void *mine_data)
{
   size_t i;
   bool mark;
   size_t game_len          = save_backups_game_fit(
         save_backups_dir_units(dir), base, (size_t)(ext - base), field, ext,
         &mark);
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
   {
      struct save_backup_name name, best;
      int64_t t        = 0;
      const char *file = list->entries[i].name;
      if (     save_backups_of(path_basename_nocompression(file), &name,
                  base, game_len, mark, ext)
            && name.reason == SAVE_BACKUP_UNSAVED
            && (!mine || mine(file, mine_data))
            && path_get_mtime(file, &t)
            && (t > *newest
               || (  t == *newest && *s
                  && save_backups_parse(path_basename_nocompression(s), &best)
                  && save_backups_cmp(&name, &best) > 0)))
      {
         *newest = t;
         strlcpy(s, file, len);
      }
   }
   if (list)
      dir_listing_free(list);
}

size_t save_backups_find_mine(char *s, size_t len,
      const char *path, int64_t mtime, save_backups_mine_t mine,
      void *mine_data)
{
   unsigned i;
   char *dir        = (char*)malloc(PATH_MAX_LENGTH);
   const char *base = path_basename_nocompression(path);
   const char *ext  = save_backups_ext(base);
   char *field      = save_backups_core_field(
         save_backups_roots[SAVE_BACKUPS_ROOT_CORE]);
   s[0]             = '\0';
   if (dir && field)
   {
      if (save_backups_dir(dir, PATH_MAX_LENGTH, path))
         save_backups_newest_unsaved(s, len, dir, base, field, ext,
               &mtime, mine, mine_data);
      for (i = SAVE_BACKUPS_ROOT_CONFIG; i <= SAVE_BACKUPS_ROOT_APP_DATA; i++)
      {
         if (!save_backups_roots[i])
            continue;
         fill_pathname_join(dir, save_backups_roots[i],
               SAVE_BACKUPS_RECOVERY_DIR, PATH_MAX_LENGTH);
         save_backups_newest_unsaved(s, len, dir, base, field, ext,
               &mtime, mine, mine_data);
      }
   }
   free(dir);
   free(field);
   return strlen(s);
}

void save_backups_changed(void)
{
   retro_atomic_fetch_add_int(&save_backups_change_count, 1);
}

int save_backups_changes(void)
{
   return retro_atomic_load_acquire_int(&save_backups_change_count);
}

static bool save_backups_entry_add(struct save_backups_entries *e,
      const char *file, const struct save_backup_name *name)
{
   struct save_backups_entry *it;
   if (e->num == e->cap)
   {
      size_t cap = e->cap ? e->cap * 2 : 8;
      struct save_backups_entry *list = (struct save_backups_entry*)
         realloc(e->list, cap * sizeof(*list));
      if (!list)
         return false;
      e->list = list;
      e->cap  = cap;
   }
   it = &e->list[e->num];
   if (!(it->path = strdup(file)))
      return false;
   it->size  = -1;
   it->mtime = 0;
   it->name  = *name;
   e->num++;
   return true;
}

void save_backups_entry_stat(struct save_backups_entry *e)
{
   e->size = path_get_size(e->path);
   if (!path_get_mtime(e->path, &e->mtime))
      e->mtime = 0;
}

/* Newest first */
static int save_backups_entry_cmp(const void *a, const void *b)
{
   return save_backups_cmp(&((const struct save_backups_entry*)b)->name,
         &((const struct save_backups_entry*)a)->name);
}

/* @path's files in @dir: its unsaved ones to @unsaved, with @all its
 * other copies to @copies */
static bool save_backups_list_in(const char *dir, const char *path,
      const char *core, bool all, struct save_backups_entries *copies,
      struct save_backups_entries *unsaved)
{
   size_t i;
   struct save_backups_copies c;
   bool ok = true;
   if (save_backups_list_copies(&c, dir, path, core) && c.names)
      for (i = 0; ok && i < c.list->size; i++)
      {
         bool is_unsaved = c.names[i].reason == SAVE_BACKUP_UNSAVED;
         if (c.mine[i] && (is_unsaved || all))
            ok = save_backups_entry_add(is_unsaved ? unsaved : copies,
                  c.list->entries[i].name, &c.names[i]);
      }
   save_backups_free_copies(&c);
   return ok;
}

bool save_backups_places_of(const char *path, struct save_backups_places *p)
{
   unsigned i;
   const char *core = save_backups_roots[SAVE_BACKUPS_ROOT_CORE];
   char *s          = (char*)malloc(PATH_MAX_LENGTH);
   bool ok          = s != NULL;
   memset(p, 0, sizeof(*p));
   /* The copy folder, the no-room folders, the recovery folders */
   if (ok && save_backups_dir(s, PATH_MAX_LENGTH, path))
      ok = (p->dirs[0] = strdup(s)) != NULL;
   for (i = SAVE_BACKUPS_ROOT_CONFIG;
         ok && i <= SAVE_BACKUPS_ROOT_APP_DATA; i++)
   {
      unsigned k = i - SAVE_BACKUPS_ROOT_CONFIG;
      if (!save_backups_roots[i])
         continue;
      save_backups_recovery_at(s, PATH_MAX_LENGTH, i, path);
      if ((p->dirs[1 + k] = strdup(s)))
      {
         fill_pathname_join(s, save_backups_roots[i],
               SAVE_BACKUPS_RECOVERY_DIR, PATH_MAX_LENGTH);
         p->dirs[3 + k] = strdup(s);
      }
      ok = p->dirs[3 + k] != NULL;
   }
   /* App data the config folder: its folders once */
   if (     ok && p->dirs[4]
         && string_is_equal(p->dirs[3], p->dirs[4]))
   {
      free(p->dirs[2]);
      free(p->dirs[4]);
      p->dirs[2] = NULL;
      p->dirs[4] = NULL;
   }
   free(s);
   return ok && (p->core = strdup(core ? core : "")) != NULL;
}

void save_backups_places_free(struct save_backups_places *p)
{
   unsigned i;
   for (i = 0; i < SAVE_BACKUPS_PLACES; i++)
      free(p->dirs[i]);
   free(p->core);
   memset(p, 0, sizeof(*p));
}

enum save_backup_result save_backups_copy_image_places(const char *path,
      const struct save_backups_places *p, enum save_backup_reason reason,
      const void *data, size_t len, bool sync)
{
   unsigned i;
   bool no_room                   = false;
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   if (!data)
   {
      data = "";
      len  = 0;
   }
   if (!string_is_empty(p->dirs[0]))
      result = save_backups_copy_seq(p->dirs[0], path, p->core, reason,
            data, len, sync, NULL, &no_room);
   else
      no_room = !string_is_empty(path);
   /* The no-room folders, as save_backups_copy_any() */
   for (i = 1; no_room && result == SAVE_BACKUP_FAILED && i <= 2; i++)
      if (     !string_is_empty(p->dirs[i])
            && (result = save_backups_copy_seq(p->dirs[i], path, p->core,
                  reason, data, len, sync, NULL, NULL)) == SAVE_BACKUP_FAILED)
         path_rmdir(p->dirs[i]);
   return result;
}

size_t save_backups_recover_places(char *s, size_t len, const char *path,
      const struct save_backups_places *p, const void *data,
      size_t data_len, bool sync)
{
   unsigned i;
   const char *dirs[3];
   dirs[0] = p->dirs[0];
   dirs[1] = p->dirs[3];
   dirs[2] = p->dirs[4];
   for (i = 0; i < 3; i++)
      if (     !string_is_empty(dirs[i])
            && save_backups_write_copy(s, len, dirs[i], path, p->core,
               SAVE_BACKUP_UNSAVED, data, data_len, false, false, false, sync,
               NULL, NULL, NULL, NULL, NULL) == SAVE_BACKUP_MADE)
         return strlen(s);
   if (len)
      s[0] = '\0';
   return 0;
}

bool save_backups_list_place(const char *path,
      const struct save_backups_places *p, unsigned i,
      struct save_backups_entries *copies,
      struct save_backups_entries *unsaved)
{
   if (!p->core || i >= SAVE_BACKUPS_PLACES)
      return false;
   return !p->dirs[i] || save_backups_list_in(p->dirs[i], path, p->core,
         i < 3, copies, unsaved);
}

bool save_backups_list_at(const char *path,
      const struct save_backups_places *p,
      struct save_backups_entries *copies,
      struct save_backups_entries *unsaved)
{
   unsigned i;
   size_t k;
   size_t num_copies  = copies->num;
   size_t num_unsaved = unsaved->num;
   bool ok            = true;
   for (i = 0; ok && i < SAVE_BACKUPS_PLACES; i++)
      ok = save_backups_list_place(path, p, i, copies, unsaved);
   for (k = num_copies; k < copies->num; k++)
      save_backups_entry_stat(&copies->list[k]);
   for (k = num_unsaved; k < unsaved->num; k++)
      save_backups_entry_stat(&unsaved->list[k]);
   if (copies->num > num_copies)
      qsort(copies->list + num_copies, copies->num - num_copies,
            sizeof(*copies->list), save_backups_entry_cmp);
   if (unsaved->num > num_unsaved)
      qsort(unsaved->list + num_unsaved, unsaved->num - num_unsaved,
            sizeof(*unsaved->list), save_backups_entry_cmp);
   return ok;
}

void save_backups_entries_free(struct save_backups_entries *e)
{
   size_t i;
   for (i = 0; i < e->num; i++)
      free(e->list[i].path);
   free(e->list);
   memset(e, 0, sizeof(*e));
}

/* Recovery files of games @a and @b in @dir begin alike */
static bool save_backups_alike_in(const char *dir, const char *a,
      const char *b, const char *field)
{
   size_t i, na, nb;
   bool ma, mb;
   long units     = save_backups_dir_units(dir);
   const char *ea = save_backups_ext(a);
   const char *eb = save_backups_ext(b);
   na             = save_backups_game_fit(units, a, (size_t)(ea - a), field,
         ea, &ma);
   nb             = save_backups_game_fit(units, b, (size_t)(eb - b), field,
         eb, &mb);
   if (na + ma != nb + mb)
      return false;
   for (i = 0; i < na + ma; i++)
      if (     (i < na ? a[i] : SAVE_BACKUPS_CUT_MARK)
            != (i < nb ? b[i] : SAVE_BACKUPS_CUT_MARK))
         return false;
   return true;
}

bool save_backups_recovery_alike(const char *a, const char *b)
{
   unsigned i;
   bool alike     = false;
   char *dir      = NULL;
   char *field    = NULL;
   const char *ba = path_basename_nocompression(a);
   const char *bb = path_basename_nocompression(b);
   if (     !string_is_equal(save_backups_ext(ba), save_backups_ext(bb))
         || !(dir = (char*)malloc(2 * PATH_MAX_LENGTH))
         || !(field = save_backups_core_field(
               save_backups_roots[SAVE_BACKUPS_ROOT_CORE])))
   {
      free(dir);
      return false;
   }
   if (     save_backups_dir(dir, PATH_MAX_LENGTH, a)
         && save_backups_dir(dir + PATH_MAX_LENGTH, PATH_MAX_LENGTH, b)
         && string_is_equal(dir, dir + PATH_MAX_LENGTH))
      alike = save_backups_alike_in(dir, ba, bb, field);
   for (i = SAVE_BACKUPS_ROOT_CONFIG;
         !alike && i <= SAVE_BACKUPS_ROOT_APP_DATA; i++)
   {
      if (!save_backups_roots[i])
         continue;
      fill_pathname_join(dir, save_backups_roots[i],
            SAVE_BACKUPS_RECOVERY_DIR, PATH_MAX_LENGTH);
      alike = save_backups_alike_in(dir, ba, bb, field);
   }
   free(dir);
   free(field);
   return alike;
}

/* A whole number of up to 18 digits, else -1 */
static int64_t save_record_number(const char *s)
{
   unsigned n;
   int64_t v = 0;
   for (n = 0; s[n] >= '0' && s[n] <= '9'; n++)
      if (n < 18)
         v = v * 10 + (s[n] - '0');
   return (n && n <= 18 && !s[n]) ? v : -1;
}

/* Eight hex digits */
static bool save_record_crc(const char *s, uint32_t *crc)
{
   unsigned i;
   uint32_t v = 0;
   for (i = 0; i < 8; i++)
   {
      char c = s[i];
      if (c >= '0' && c <= '9')
         v = v << 4 | (uint32_t)(c - '0');
      else if (c >= 'a' && c <= 'f')
         v = v << 4 | (uint32_t)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
         v = v << 4 | (uint32_t)(c - 'A' + 10);
      else
         return false;
   }
   if (s[8])
      return false;
   *crc = v;
   return true;
}

/* A declined candidate added, its numbers absent */
static bool save_record_decline(struct save_record *r)
{
   struct save_record_declined *d = (struct save_record_declined*)
      realloc(r->declined, (r->num_declined + 1) * sizeof(*d));
   if (!d)
      return false;
   r->declined = d;
   d          += r->num_declined++;
   d->path     = NULL;
   d->size     = -1;
   d->mtime    = -1;
   return true;
}

/* Value @str, of type @t, of @key in member @in of @r (KEY_LAST: the
 * record itself). False on OOM. */
static bool save_record_take(struct save_record *r, int in, int key,
      enum rjson_type t, const char *str)
{
   char **to       = NULL;
   int64_t *num    = NULL;
   int64_t storage = -1;
   switch (in)
   {
      case SAVE_RECORD_KEY_LAST:
         if (key == SAVE_RECORD_SAVE)
            to = &r->save;
         else if (key == SAVE_RECORD_DEVICE && t == RJSON_STRING)
         {
            char device[SAVE_BACKUPS_TAG_LEN + 1];
            save_backups_device_get(device);
            r->other_device = !string_is_equal(str, device);
         }
         else if ((key == SAVE_RECORD_FIRST_WRITTEN
                  || key == SAVE_RECORD_LAST_WRITTEN)
               && t == RJSON_STRING && strlen(str) < sizeof(r->last_written))
            strlcpy(key == SAVE_RECORD_FIRST_WRITTEN
                  ? r->first_written : r->last_written,
                  str, sizeof(r->last_written));
         break;
      case SAVE_RECORD_CONTENT:
         if (key == SAVE_RECORD_CRC32 && t == RJSON_STRING)
            r->has_crc = save_record_crc(str, &r->crc);
         else if (key == SAVE_RECORD_PATH)
            to  = &r->content_path;
         else if (key == SAVE_RECORD_SIZE)
            num = &r->content_size;
         break;
      case SAVE_RECORD_CORE:
         if (key == SAVE_RECORD_NAME)
            to = &r->core_name;
         else if (key == SAVE_RECORD_VERSION)
            to = &r->core_version;
         else if (key == SAVE_RECORD_SYSTEM)
            to = &r->system;
         break;
      case SAVE_RECORD_TYPE:
         if (key == SAVE_RECORD_ID)
            to  = &r->type_id;
         else if (key == SAVE_RECORD_FORMAT)
            to  = &r->type_format;
         else if (key == SAVE_RECORD_CUT_FORMAT)
            to  = &r->type_cut_format;
         else if (key == SAVE_RECORD_SIZE)
            num = &r->type_size;
         else if (key == SAVE_RECORD_CUT_SIZE)
            num = &r->type_cut_size;
         else if (key == SAVE_RECORD_STORAGE)
            num = &storage;
         break;
      case SAVE_RECORD_DECLINED:
         if (!r->num_declined)
            break;
         if (key == SAVE_RECORD_PATH)
            to  = &r->declined[r->num_declined - 1].path;
         else if (key == SAVE_RECORD_SIZE)
            num = &r->declined[r->num_declined - 1].size;
         else if (key == SAVE_RECORD_MTIME)
            num = &r->declined[r->num_declined - 1].mtime;
         break;
   }
   if (to && t == RJSON_STRING && !*to)
   {
#if TARGET_OS_IPHONE
      char path[PATH_MAX_LENGTH];
      if (key == SAVE_RECORD_PATH)
      {
         fill_pathname_expand_special(path, str, sizeof(path));
         str = path;
      }
#endif
      return (*to = strdup(str)) != NULL;
   }
   if (num && t == RJSON_NUMBER)
      *num = save_record_number(str);
   if (storage >= 0)
      r->type_storage = (unsigned)storage;
   return true;
}

bool save_backups_record_read(const char *file, struct save_record *r)
{
   void *buf     = NULL;
   int64_t len   = 0;
   rjson_t *json = NULL;
   int top       = -1;
   int key       = -1;
   bool whole    = false;

   memset(r, 0, sizeof(*r));
   r->content_size  = -1;
   r->type_size     = -1;
   r->type_cut_size = -1;
   if (!filestream_read_file(file, &buf, &len))
   {
      memset(r, 0, sizeof(*r));
      return false;
   }
   if ((json = rjson_open_buffer(buf, (size_t)len)))
   {
      whole = rjson_next(json) == RJSON_OBJECT;
      while (whole)
      {
         int in;
         const char *str;
         unsigned depth;
         enum rjson_type t = rjson_next(json);
         if (t == RJSON_DONE)
            break;
         if (t == RJSON_ERROR)
         {
            whole = false;
            break;
         }
         depth = rjson_get_context_depth(json);
         if (t == RJSON_OBJECT)
         {
            if (     top == SAVE_RECORD_DECLINED
                  && rjson_check_context(json, 3,
                     RJSON_OBJECT, RJSON_ARRAY, RJSON_OBJECT))
               whole = save_record_decline(r);
            continue;
         }
         if (     (t != RJSON_STRING && t != RJSON_NUMBER)
               || rjson_get_context_type(json) != RJSON_OBJECT)
            continue;
         str = rjson_get_string(json, NULL);
         if (t == RJSON_STRING && (rjson_get_context_count(json) & 1))
         {
            for (key = 0; key < SAVE_RECORD_KEY_LAST; key++)
               if (string_is_equal(str, save_record_keys[key]))
                  break;
            if (depth == 1)
               top = key;
            continue;
         }
         if (depth == 1)
            in = SAVE_RECORD_KEY_LAST;
         else if (depth == 2 && (top == SAVE_RECORD_CONTENT
                  || top == SAVE_RECORD_CORE || top == SAVE_RECORD_TYPE)
               && rjson_check_context(json, 2, RJSON_OBJECT, RJSON_OBJECT))
            in = top;
         else if (depth == 3 && top == SAVE_RECORD_DECLINED
               && rjson_check_context(json, 3,
                  RJSON_OBJECT, RJSON_ARRAY, RJSON_OBJECT))
            in = top;
         else
            continue;
         whole = save_record_take(r, in, key, t, str);
      }
      rjson_free(json);
   }
   free(buf);
   if (!whole)
      save_backups_record_free(r);
   return whole;
}

/* "@key": after @sep, unless *@first */
static void save_record_put_key(rjsonwriter_t *w, const char *sep,
      bool *first, int key)
{
   if (!*first)
      rjsonwriter_raw(w, sep, (int)strlen(sep));
   *first = false;
   rjsonwriter_add_string(w, save_record_keys[key]);
   rjsonwriter_raw(w, ": ", 2);
}

static void save_record_put_str(rjsonwriter_t *w, const char *sep,
      bool *first, int key, const char *value)
{
   if (!value)
      return;
   save_record_put_key(w, sep, first, key);
   rjsonwriter_add_string(w, value);
}

/* @path, abbreviated as a playlist's on iOS, where an app's folders
 * can move with its update; the read expands it */
static void save_record_put_path(rjsonwriter_t *w, bool *first,
      const char *path)
{
#if TARGET_OS_IPHONE
   char s[PATH_MAX_LENGTH];
   if (path)
   {
      fill_pathname_abbreviate_special(s, path, sizeof(s));
      path = s;
   }
#endif
   save_record_put_str(w, ", ", first, SAVE_RECORD_PATH, path);
}

/* Below 0 is absent */
static void save_record_put_num(rjsonwriter_t *w, const char *sep,
      bool *first, int key, int64_t value)
{
   if (value < 0)
      return;
   save_record_put_key(w, sep, first, key);
   rjsonwriter_rawf(w, STRING_REP_INT64, value);
}

bool save_backups_record_write(const char *file,
      const struct save_record *r, const char *now, bool sync)
{
   size_t i;
   int len;
   char stamp[24];
   char crc[9];
   char device[SAVE_BACKUPS_TAG_LEN + 1];
   bool sub;
   bool first       = true;
   bool ok          = false;
   char *buf        = NULL;
   size_t size      = strlen(file) + 1;
   char *dir        = (char*)malloc(size);
   rjsonwriter_t *w = NULL;
   const char *sep  = ",\n  ";

   if (!dir)
      return false;
   fill_pathname_basedir(dir, file, size);
   path_mkdir(dir);
   free(dir);
   if (!now)
   {
      time_t t;
      struct tm tm_;
      memset(&tm_, 0, sizeof(tm_));
      time(&t);
      rtime_localtime(&t, &tm_);
      if (!strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm_))
         stamp[0] = '\0';
      now = stamp;
   }
   if (!(w = rjsonwriter_open_memory()))
      return false;

   rjsonwriter_raw(w, "{\n  ", 4);
   save_record_put_num(w, sep, &first, SAVE_RECORD_VERSION,
         SAVE_BACKUPS_RECORD_VERSION);
   save_backups_device_get(device);
   save_record_put_str(w, sep, &first, SAVE_RECORD_DEVICE, device);
   save_record_put_str(w, sep, &first, SAVE_RECORD_SAVE, r->save);

   save_record_put_key(w, sep, &first, SAVE_RECORD_CONTENT);
   rjsonwriter_raw(w, "{", 1);
   sub = true;
   if (r->has_crc)
   {
      snprintf(crc, sizeof(crc), "%08lx", (unsigned long)r->crc);
      save_record_put_str(w, ", ", &sub, SAVE_RECORD_CRC32, crc);
   }
   save_record_put_path(w, &sub, r->content_path);
   save_record_put_num(w, ", ", &sub, SAVE_RECORD_SIZE, r->content_size);
   rjsonwriter_raw(w, "}", 1);

   save_record_put_key(w, sep, &first, SAVE_RECORD_CORE);
   rjsonwriter_raw(w, "{", 1);
   sub = true;
   save_record_put_str(w, ", ", &sub, SAVE_RECORD_NAME, r->core_name);
   save_record_put_str(w, ", ", &sub, SAVE_RECORD_VERSION, r->core_version);
   save_record_put_str(w, ", ", &sub, SAVE_RECORD_SYSTEM, r->system);
   rjsonwriter_raw(w, "}", 1);

   save_record_put_str(w, sep, &first, SAVE_RECORD_FIRST_WRITTEN,
         r->first_written[0] ? r->first_written : *now ? now : NULL);
   save_record_put_str(w, sep, &first, SAVE_RECORD_LAST_WRITTEN,
         *now ? now : NULL);

   if (r->num_declined)
   {
      save_record_put_key(w, sep, &first, SAVE_RECORD_DECLINED);
      rjsonwriter_raw(w, "[", 1);
      for (i = 0; i < r->num_declined; i++)
      {
         sub = true;
         rjsonwriter_raw(w, i ? ",\n    {" : "\n    {", i ? 7 : 6);
         save_record_put_path(w, &sub, r->declined[i].path);
         save_record_put_num(w, ", ", &sub, SAVE_RECORD_SIZE,
               r->declined[i].size);
         save_record_put_num(w, ", ", &sub, SAVE_RECORD_MTIME,
               r->declined[i].mtime);
         rjsonwriter_raw(w, "}", 1);
      }
      rjsonwriter_raw(w, "\n  ]", 4);
   }

   if (r->type_id || r->type_format)
   {
      save_record_put_key(w, sep, &first, SAVE_RECORD_TYPE);
      rjsonwriter_raw(w, "{", 1);
      sub = true;
      save_record_put_str(w, ", ", &sub, SAVE_RECORD_ID, r->type_id);
      save_record_put_str(w, ", ", &sub, SAVE_RECORD_FORMAT, r->type_format);
      save_record_put_num(w, ", ", &sub, SAVE_RECORD_SIZE, r->type_size);
      save_record_put_str(w, ", ", &sub, SAVE_RECORD_CUT_FORMAT,
            r->type_cut_format);
      save_record_put_num(w, ", ", &sub, SAVE_RECORD_CUT_SIZE,
            r->type_cut_size);
      save_record_put_num(w, ", ", &sub, SAVE_RECORD_STORAGE,
            (int64_t)r->type_storage);
      rjsonwriter_raw(w, "}", 1);
   }
   rjsonwriter_raw(w, "\n}\n", 3);

   if ((buf = rjsonwriter_get_memory_buffer(w, &len)))
      ok = save_backups_write_file(file, buf, len, sync);
   rjsonwriter_free(w);
   return ok;
}

/* A copy of @from, or NULL, into *@to. False on OOM. */
static bool save_record_dup(char **to, const char *from)
{
   *to = from ? strdup(from) : NULL;
   return !from || *to;
}

bool save_backups_record_copy(struct save_record *to,
      const struct save_record *from)
{
   size_t i;
   bool ok          = true;
   *to              = *from;
   to->declined     = NULL;
   to->num_declined = 0;
   ok = save_record_dup(&to->save, from->save) && ok;
   ok = save_record_dup(&to->content_path, from->content_path) && ok;
   ok = save_record_dup(&to->core_name, from->core_name) && ok;
   ok = save_record_dup(&to->core_version, from->core_version) && ok;
   ok = save_record_dup(&to->system, from->system) && ok;
   ok = save_record_dup(&to->type_id, from->type_id) && ok;
   ok = save_record_dup(&to->type_format, from->type_format) && ok;
   ok = save_record_dup(&to->type_cut_format, from->type_cut_format) && ok;
   if (from->num_declined)
   {
      if ((to->declined = (struct save_record_declined*)calloc(
            from->num_declined, sizeof(*to->declined))))
      {
         to->num_declined = from->num_declined;
         for (i = 0; i < from->num_declined; i++)
         {
            to->declined[i] = from->declined[i];
            ok = save_record_dup(&to->declined[i].path,
                  from->declined[i].path) && ok;
         }
      }
      else
         ok = false;
   }
   if (!ok)
      save_backups_record_free(to);
   return ok;
}

void save_backups_record_free(struct save_record *r)
{
   size_t i;
   for (i = 0; i < r->num_declined; i++)
      free(r->declined[i].path);
   free(r->declined);
   free(r->save);
   free(r->content_path);
   free(r->core_name);
   free(r->core_version);
   free(r->system);
   free(r->type_id);
   free(r->type_format);
   free(r->type_cut_format);
   memset(r, 0, sizeof(*r));
}

static struct save_folders_entry *save_folders_add(
      struct save_folders_list *l)
{
   if (l->n == l->cap)
   {
      size_t cap = l->cap ? l->cap * 2 : 8;
      struct save_folders_entry *e = (struct save_folders_entry*)
         realloc(l->e, cap * sizeof(*e));
      if (!e)
         return NULL;
      l->e   = e;
      l->cap = cap;
   }
   memset(&l->e[l->n], 0, sizeof(l->e[l->n]));
   return &l->e[l->n++];
}

/* False when @path is there but not read whole */
static bool save_folders_read(struct save_folders_list *l,
      const char *path)
{
   void *buf     = NULL;
   int64_t len   = 0;
   rjson_t *json = NULL;
   int key       = -1;
   bool whole    = true;
   if (!filestream_read_file(path, &buf, &len))
      return !path_is_valid(path);
   if (!(json = rjson_open_buffer(buf, (size_t)len)))
   {
      free(buf);
      return false;
   }
   for (;;)
   {
      size_t slen;
      const char *str;
      enum rjson_type t = rjson_next(json);
      if (t == RJSON_DONE)
         break;
      if (t == RJSON_ERROR)
      {
         whole = false;
         break;
      }
      if (rjson_get_context_depth(json) != 2)
         continue;
      if (t == RJSON_OBJECT)
      {
         if (!save_folders_add(l))
         {
            whole = false;
            break;
         }
         continue;
      }
      if (t != RJSON_STRING || !l->n)
         continue;
      str = rjson_get_string(json, &slen);
      if (rjson_get_context_count(json) & 1)
      {
         for (key = 0; key < SAVE_FOLDERS_KEY_LAST; key++)
            if (string_is_equal(str, save_folders_keys[key]))
               break;
      }
      else if (key >= 0 && key < SAVE_FOLDERS_KEY_LAST
            && !l->e[l->n - 1].v[key]
            && !(l->e[l->n - 1].v[key] = strdup(str)))
         whole = false;
   }
   rjson_free(json);
   free(buf);
   return whole;
}

/* Moves @path to its first free aside name, put in @s */
static bool save_folders_set_aside(char *s, size_t len, const char *path)
{
   unsigned n;
   for (n = 1; fill_pathname_aside(s, path, n, len); n++)
      if (!path_is_valid(s))
         return filestream_rename(path, s) == 0;
   return false;
}

static bool save_folders_write(const struct save_folders_list *l,
      const char *path, bool sync)
{
   size_t i, k;
   int len;
   bool ok        = false;
   char *buf      = NULL;
   rjsonwriter_t *w = rjsonwriter_open_memory();
   if (!w)
      return false;
   rjsonwriter_raw(w, "[", 1);
   for (i = 0; i < l->n; i++)
   {
      bool first = true;
      rjsonwriter_raw(w, i ? ",\n  {" : "\n  {", i ? 5 : 4);
      for (k = 0; k < SAVE_FOLDERS_KEY_LAST; k++)
      {
         if (!l->e[i].v[k])
            continue;
         if (!first)
            rjsonwriter_raw(w, ", ", 2);
         rjsonwriter_add_string(w, save_folders_keys[k]);
         rjsonwriter_raw(w, ": ", 2);
         rjsonwriter_add_string(w, l->e[i].v[k]);
         first = false;
      }
      rjsonwriter_raw(w, "}", 1);
   }
   rjsonwriter_raw(w, "\n]\n", 3);
   if ((buf = rjsonwriter_get_memory_buffer(w, &len)))
      ok = save_backups_write_file(path, buf, len, sync);
   rjsonwriter_free(w);
   return ok;
}

static bool save_folders_same(const char *a, const char *b)
{
   return string_is_equal(a ? a : "", b ? b : "");
}

/* The device tag in @l, or NULL */
static const char *save_folders_device(const struct save_folders_list *l)
{
   size_t i;
   for (i = 0; i < l->n; i++)
   {
      const char *t = l->e[i].v[SAVE_FOLDERS_DEVICE];
      if (t && strlen(t) == SAVE_BACKUPS_TAG_LEN && save_backups_is_tag(t))
         return t;
   }
   return NULL;
}

static void save_folders_free(struct save_folders_list *l)
{
   size_t i, k;
   for (i = 0; i < l->n; i++)
      for (k = 0; k < SAVE_FOLDERS_KEY_LAST; k++)
         free(l->e[i].v[k]);
   free(l->e);
}

static bool save_folders_is_states(const struct save_folders_entry *e)
{
   return string_is_equal(e->v[SAVE_FOLDERS_ROOT], "states");
}

/* Drops the notes save_backups_drop_notes() named; true when any */
static bool save_folders_drop(struct save_folders_list *l)
{
   size_t i, j, k;
   bool dropped = false;
   if (!save_folders_gone)
      return false;
   for (i = j = 0; i < l->n; i++)
   {
      bool gone = false;
      if (l->e[i].v[SAVE_FOLDERS_CONFIGURED])
         for (k = 0; !gone && k < save_folders_gone->size; k++)
            gone = string_is_equal(save_folders_gone->elems[k].data,
                  l->e[i].v[SAVE_FOLDERS_USED]);
      if (gone)
      {
         for (k = 0; k < SAVE_FOLDERS_KEY_LAST; k++)
            free(l->e[i].v[k]);
         dropped = true;
      }
      else
         l->e[j++] = l->e[i];
   }
   l->n = j;
   string_list_free(save_folders_gone);
   save_folders_gone = NULL;
   return dropped;
}

static void save_folders_list_notes(const struct save_folders_list *l)
{
   size_t i, j;
   for (i = 0; i < l->n; i++)
   {
      struct save_folders_note *note;
      const struct save_folders_entry *e = &l->e[i];
      bool states                        = save_folders_is_states(e);
      if (!e->v[SAVE_FOLDERS_CONFIGURED] || !e->v[SAVE_FOLDERS_USED])
         continue;
      for (j = 0; j < save_folders_num_notes; j++)
         if (     save_folders_notes[j].states == states
               && string_is_equal(save_folders_notes[j].configured,
                  e->v[SAVE_FOLDERS_CONFIGURED])
               && string_is_equal(save_folders_notes[j].used,
                  e->v[SAVE_FOLDERS_USED]))
            break;
      if (j < save_folders_num_notes)
         continue;
      if (!save_folders_notes && !(save_folders_notes =
               (struct save_folders_note*)calloc(l->n, sizeof(*note))))
         return;
      note             = &save_folders_notes[save_folders_num_notes++];
      note->configured = e->v[SAVE_FOLDERS_CONFIGURED];
      note->used       = e->v[SAVE_FOLDERS_USED];
      note->states     = states;
   }
}

/* <config>/save_folders.json into @s; false with no config folder */
static bool save_folders_path(char *s, size_t len)
{
   if (!save_backups_roots[SAVE_BACKUPS_ROOT_CONFIG])
      return false;
   fill_pathname_join_special(s, save_backups_roots[SAVE_BACKUPS_ROOT_CONFIG],
         SAVE_BACKUPS_FOLDERS_FILE, len);
   return true;
}

static void save_backups_device_read(const char *config_dir)
{
   struct save_folders_list l;
   const char *t;
   char *path = (char*)malloc(PATH_MAX_LENGTH);
   memset(&l, 0, sizeof(l));
   if (path)
   {
      fill_pathname_join_special(path, config_dir,
            SAVE_BACKUPS_FOLDERS_FILE, PATH_MAX_LENGTH);
      save_folders_read(&l, path);
      if ((t = save_folders_device(&l)))
      {
         retro_atomic_store_release_int(&save_backups_device,
               save_backups_tag_pack(t));
         save_backups_device_kept = true;
      }
   }
   save_folders_free(&l);
   free(path);
}

void save_backups_device_load(const char *config_dir)
{
   if (!save_backups_device_kept && !string_is_empty(config_dir))
      save_backups_device_read(config_dir);
}

bool save_backups_note_folders(const char *configured, const char *used,
      bool states, bool sync)
{
   size_t i;
   time_t now;
   struct tm tm_;
   char stamp[24];
   struct save_folders_list l;
   struct save_folders_entry *last = NULL;
   struct save_folders_entry *e    = NULL;
   const char *device              = NULL;
   bool tagged                     = false;
   bool changed                    = false;
   bool ok                         = true;
   bool whole;
   const char *saves  = save_backups_roots[SAVE_BACKUPS_ROOT_SAVEFILE];
   const char *sroot  = save_backups_roots[SAVE_BACKUPS_ROOT_SAVESTATE];
   char *path         = NULL;

   save_folders_free(&save_folders_kept);
   memset(&save_folders_kept, 0, sizeof(save_folders_kept));
   free(save_folders_notes);
   save_folders_notes     = NULL;
   save_folders_num_notes = 0;
   if (     !(path = (char*)malloc(PATH_MAX_LENGTH))
         || !save_folders_path(path, PATH_MAX_LENGTH))
   {
      free(path);
      return false;
   }

   memset(&tm_, 0, sizeof(tm_));
   time(&now);
   rtime_localtime(&now, &tm_);
   strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm_);

   memset(&l, 0, sizeof(l));
   whole = save_folders_read(&l, path);
   changed = save_folders_drop(&l);
   /* This device's tag: the one kept, else the one copies use added */
   if ((device = save_folders_device(&l)))
      retro_atomic_store_release_int(&save_backups_device,
            save_backups_tag_pack(device));
   else if ((e = save_folders_add(&l)))
   {
      char t[SAVE_BACKUPS_TAG_LEN + 1];
      save_backups_device_get(t);
      e->v[SAVE_FOLDERS_DEVICE]     = strdup(t);
      e->v[SAVE_FOLDERS_FIRST_SEEN] = strdup(stamp);
      changed = tagged = true;
   }
   for (i = l.n; i-- > 0; )
      if (l.e[i].v[SAVE_FOLDERS_SAVES] || l.e[i].v[SAVE_FOLDERS_STATES])
      {
         last = &l.e[i];
         break;
      }

   if (     !last
         || !save_folders_same(last->v[SAVE_FOLDERS_SAVES], saves)
         || !save_folders_same(last->v[SAVE_FOLDERS_STATES], sroot))
   {
      /* Roots seen before move to the end rather than repeat */
      for (i = l.n; i-- > 0; )
         if (     (   l.e[i].v[SAVE_FOLDERS_SAVES]
                   || l.e[i].v[SAVE_FOLDERS_STATES])
               && save_folders_same(l.e[i].v[SAVE_FOLDERS_SAVES], saves)
               && save_folders_same(l.e[i].v[SAVE_FOLDERS_STATES], sroot))
            break;
      if (i != (size_t)-1)
      {
         struct save_folders_entry seen = l.e[i];
         memmove(&l.e[i], &l.e[i + 1], (l.n - i - 1) * sizeof(*l.e));
         e  = &l.e[l.n - 1];
         *e = seen;
         free(e->v[SAVE_FOLDERS_LAST_SEEN]);
         e->v[SAVE_FOLDERS_LAST_SEEN] = strdup(stamp);
         changed = true;
      }
      else if ((e = save_folders_add(&l)))
      {
         e->v[SAVE_FOLDERS_SAVES]      = strdup(saves ? saves : "");
         e->v[SAVE_FOLDERS_STATES]     = strdup(sroot ? sroot : "");
         e->v[SAVE_FOLDERS_FIRST_SEEN] = strdup(stamp);
         e->v[SAVE_FOLDERS_LAST_SEEN]  = strdup(stamp);
         changed = true;
      }
   }
   /* A day is "YYYY-MM-DD", the first 10 bytes */
   else if (!last->v[SAVE_FOLDERS_LAST_SEEN]
         || strncmp(last->v[SAVE_FOLDERS_LAST_SEEN], stamp, 10))
   {
      free(last->v[SAVE_FOLDERS_LAST_SEEN]);
      last->v[SAVE_FOLDERS_LAST_SEEN] = strdup(stamp);
      changed = true;
   }

   if (configured)
   {
      /* The same note is kept once a day */
      for (i = l.n; i-- > 0; )
         if (l.e[i].v[SAVE_FOLDERS_CONFIGURED])
            break;
      if (     i == (size_t)-1
            || !save_folders_same(l.e[i].v[SAVE_FOLDERS_CONFIGURED],
               configured)
            || !save_folders_same(l.e[i].v[SAVE_FOLDERS_USED], used)
            || save_folders_is_states(&l.e[i]) != states
            || !l.e[i].v[SAVE_FOLDERS_TIME]
            || strncmp(l.e[i].v[SAVE_FOLDERS_TIME], stamp, 10))
      {
         if ((e = save_folders_add(&l)))
         {
            e->v[SAVE_FOLDERS_CONFIGURED] = strdup(configured);
            e->v[SAVE_FOLDERS_USED]       = strdup(used ? used : "");
            e->v[SAVE_FOLDERS_TIME]       = strdup(stamp);
            e->v[SAVE_FOLDERS_ROOT]       = strdup(states ? "states"
                  : "saves");
            changed = true;
         }
      }
   }

   /* What was not read stays, aside; back in place when not written */
   if (changed)
   {
      size_t size = strlen(path) + PATH_ASIDE_SUFFIX_SIZE;
      char *aside = whole ? NULL : (char*)malloc(size);
      ok = whole || (aside && save_folders_set_aside(aside, size, path));
      if (ok && !(ok = save_folders_write(&l, path, sync)) && aside)
         filestream_rename(aside, path);
      free(aside);
   }
   if (device || (tagged && ok))
      save_backups_device_kept = true;
   save_folders_kept = l;
   save_folders_list_notes(&save_folders_kept);
   free(path);
   return ok;
}

const struct save_folders_note *save_backups_fallback_notes(size_t *num)
{
   *num = save_folders_num_notes;
   return save_folders_notes;
}

void save_backups_drop_notes(const char *gone)
{
   union string_list_elem_attr attr;
   attr.i = 0;
   if (     !string_is_empty(gone)
         && (save_folders_gone || (save_folders_gone = string_list_new())))
      string_list_append(save_folders_gone, gone, attr);
}

struct string_list *save_backups_old_roots(bool states)
{
   size_t i, j;
   union string_list_elem_attr attr;
   const struct save_folders_list *l = &save_folders_kept;
   struct string_list *out           = NULL;
   const char *current               = NULL;
   int key = states ? SAVE_FOLDERS_STATES : SAVE_FOLDERS_SAVES;
   attr.i  = 0;
   for (i = l->n; i-- > 0; )
      if (l->e[i].v[SAVE_FOLDERS_SAVES] || l->e[i].v[SAVE_FOLDERS_STATES])
      {
         current = l->e[i].v[key];
         break;
      }
   for (i = 0; i < l->n; i++)
   {
      const char *v = l->e[i].v[key];
      if (string_is_empty(v) || save_folders_same(v, current))
         continue;
      for (j = 0; out && j < out->size; j++)
         if (string_is_equal(out->elems[j].data, v))
            break;
      if (out && j < out->size)
         continue;
      if (!out && !(out = string_list_new()))
         return NULL;
      string_list_append(out, v, attr);
   }
   return out;
}
