/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Jean-André Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2019-2020 - James Leaver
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

#include <ctype.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <lists/dir_list.h>
#include <retro_dirent.h>
#include <compat/strl.h>
#include <time/rtime.h>
#include <retro_miscellaneous.h>

#include "frontend/frontend_driver.h"
#include "file_path_special.h"
#include "verbosity.h"

#include "core_backup.h"
#ifdef HAVE_CORE_SIGNATURES
#include "core_install_check.h"
#endif

/* Holds all entries in a core backup list */
struct core_backup_list
{
   core_backup_list_entry_t *entries;
   char *paths;
   size_t size;
};

/*********************/
/* Utility Functions */
/*********************/

/* Generates backup directory path for specified core.
 * Returns false if 'core_path' and/or 'dir_core_assets'
 * are invalid, or a filesystem error occurs */
static bool core_backup_get_backup_dir(
      const char *dir_libretro, const char *dir_core_assets,
      const char *core_filename,
      char *s, size_t len)
{
   char tmp[PATH_MAX_LENGTH];
   char core_file_id[NAME_MAX_LENGTH];
   char *last_underscore = NULL;

   /* Extract core file 'ID' (name without extension + suffix)
    * from core path */
   if (   (!dir_libretro || !*dir_libretro)
       || (!core_filename || !*core_filename)
       || (len < 1))
      return false;

   fill_pathname(core_file_id, core_filename, "",
         sizeof(core_file_id));
   if (!*core_file_id)
      return false;

   /* > Remove platform-specific file name suffix,
    *   if required */
   last_underscore = strrchr(core_file_id, '_');

   if (last_underscore && *last_underscore)
      if (!string_is_equal(last_underscore, "_libretro"))
         *last_underscore = '\0';

   if (!*core_file_id)
      return false;

   /* Get core backup directory
    * > If no assets directory is defined, use
    *   core directory as a base */
   fill_pathname_join_special(tmp,
         (!dir_core_assets || !*dir_core_assets)
         ? dir_libretro
         : dir_core_assets,
               "core_backups", sizeof(tmp));

   fill_pathname_join_special(s, tmp,
         core_file_id, len);

   if (!s || !*s)
      return false;

   /* > Create directory, if required */
   if (!path_is_directory(s))
   {
      if (     path_dir_is_away((!dir_core_assets || !*dir_core_assets)
                  ? dir_libretro : dir_core_assets)
            || !path_mkdir(s))
      {
         RARCH_ERR("[Core backup] Failed to create backup directory: %s.\n", s);
         return false;
      }
   }

   return true;
}

/* Generates a timestamped core backup file path from
 * the specified core path. Returns true if successful */
bool core_backup_get_backup_path(
      const char *core_path, uint32_t crc,
      enum core_backup_mode backup_mode,
      const char *dir_core_assets,
      char *s, size_t len)
{
   time_t current_time;
   struct tm time_info;
   const char *core_filename = NULL;
   char core_dir[DIR_MAX_LENGTH];
   char backup_dir[DIR_MAX_LENGTH];
   char backup_filename[PATH_MAX_LENGTH];

   backup_dir[0]      = '\0';
   backup_filename[0] = '\0';
   /* Get core filename and parent directory */
   if (!core_path || !*core_path)
      return false;
   core_filename = path_basename(core_path);
   if (!core_filename || !*core_filename)
      return false;
   fill_pathname_parent_dir(core_dir, core_path, sizeof(core_dir));
   if (!*core_dir)
      return false;
   /* Get backup directory */
   if (!core_backup_get_backup_dir(core_dir, dir_core_assets, core_filename,
         backup_dir, sizeof(backup_dir)))
      return false;
   /* Get current time */
   time(&current_time);
   rtime_localtime(&current_time, &time_info);
   /* Generate backup filename */
   snprintf(backup_filename, sizeof(backup_filename),
         "%s.%04u%02u%02uT%02u%02u%02u.%08lx.%u%s",
         core_filename,
         (unsigned)time_info.tm_year + 1900,
         (unsigned)time_info.tm_mon + 1,
         (unsigned)time_info.tm_mday,
         (unsigned)time_info.tm_hour,
         (unsigned)time_info.tm_min,
         (unsigned)time_info.tm_sec,
         (unsigned long)crc,
         (unsigned)backup_mode,
         FILE_PATH_CORE_BACKUP_EXTENSION);

   /* Build final path */
   fill_pathname_join_special(s, backup_dir,
         backup_filename, len);

   return true;
}

/* Match the six nonempty fields used by string_split(), skipping
 * repeated dots. The CRC field ends at a dot in the original path. */
static bool core_backup_archive_fields(const char *name, const char *core_ext,
      const char **crc_field)
{
   unsigned field = 0;
   while (*name)
   {
      const char *start;
      while (*name == '.')
         name++;
      if (!*name)
         break;
      start = name;
      while (*name && *name != '.')
         name++;
      if (++field == 2)
      {
         if ((size_t)(name - start) != strlen(core_ext)
               || !string_starts_with_case_insensitive(start, core_ext))
            return false;
      }
      else if (field == 4 && crc_field)
         *crc_field = start;
      else if (field > 6)
         return false;
   }
   return field == 6;
}

static enum core_backup_type core_backup_identify(const char *backup_path,
      const char **crc_field)
{
   char core_ext[16];
   const char *backup_ext            = NULL;
   if ((!backup_path || !*backup_path) || !path_is_valid(backup_path))
      return CORE_BACKUP_TYPE_INVALID;
   /* Get backup file extension */
   backup_ext = path_get_extension(backup_path);
   if (backup_ext && *backup_ext)
   {
      /* Get platform-specific dynamic library extension */
      if (frontend_driver_get_core_extension(core_ext, sizeof(core_ext)))
      {
         /* Check if this is an archived backup */
         if (string_is_equal_noncase(backup_ext,
                  FILE_PATH_CORE_BACKUP_EXTENSION_NO_DOT))
         {
            return core_backup_archive_fields(path_basename(backup_path),
                  core_ext, crc_field)
                  ? CORE_BACKUP_TYPE_ARCHIVE : CORE_BACKUP_TYPE_INVALID;
         }
         /* Check if this is a plain dynamic library file */
         if (string_is_equal_noncase(backup_ext, core_ext))
            return CORE_BACKUP_TYPE_LIB;
      }
   }
   return CORE_BACKUP_TYPE_INVALID;
}

enum core_backup_type core_backup_get_backup_type(const char *backup_path)
{
   return core_backup_identify(backup_path, NULL);
}

/* Fetches crc value of specified core backup file.
 * Returns true if successful */
bool core_backup_get_backup_crc(char *s, uint32_t *crc)
{
   enum core_backup_type backup_type;
   const char *field = NULL;
   if ((!s || !*s) || !crc)
      return false;
   /* Get backup type */
   backup_type = core_backup_identify(s, &field);
   switch (backup_type)
   {
      case CORE_BACKUP_TYPE_ARCHIVE:
         {
            char *end;
            /* Keep the optional 0x prefix, but reject signs, whitespace
             * and partial conversions just like string_hex_to_unsigned. */
            *crc = 0;
            if (!isxdigit((unsigned char)*field))
               return false;
            *crc = (uint32_t)strtoul(field, &end, 16);
            if (*end != '.')
               *crc = 0;
            return *crc != 0;
         }
      case CORE_BACKUP_TYPE_LIB:
         {
            intfstream_t *backup_file = NULL;

            /* This is a plain dynamic library file,
             * have to read file data to determine crc */

            /* Open backup file */
            backup_file = intfstream_open_file(
                  s, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);

            if (backup_file)
            {
               bool success;

               /* Get crc value */
               success = intfstream_get_crc(backup_file, crc);

               /* Close backup file */
               intfstream_close(backup_file);
               free(backup_file);
               backup_file = NULL;

               return success;
            }
         }
         break;
      default:
         /* Backup is invalid */
         break;
   }

   return false;
}

/* Fetches core path associated with specified core
 * backup file. Returns detected type of backup
 * file - CORE_BACKUP_TYPE_INVALID indicates that
 * backup file cannot be restored/installed, or
 * arguments are otherwise invalid */
enum core_backup_type core_backup_get_core_path(
      const char *backup_path, const char *dir_libretro,
      char *s, size_t len)
{
   const char *backup_filename       = NULL;
   if ((!backup_path || !*backup_path) || (!dir_libretro || !*dir_libretro))
      return CORE_BACKUP_TYPE_INVALID;
   backup_filename = path_basename(backup_path);
   if (backup_filename && *backup_filename)
   {
      /* Check backup type */
      switch (core_backup_get_backup_type(backup_path))
      {
         case CORE_BACKUP_TYPE_ARCHIVE:
            {
               /* This is an archived backup with timestamp/crc
                * metadata in the filename */
               size_t dir_len;
               size_t core_len;
               const char *period = strchr(backup_filename, '.');
               if (!period || *(++period) == '\0')
                  break;
               period = strchr(period, '.');
               if (!period)
                  break;
               /* Length of the core filename up to (but not
                * including) the second period */
               core_len = (size_t)(period - backup_filename);
               if (core_len == 0)
                  break;
               /* Build core path: dir_libretro / core_filename */
               dir_len = strlen(dir_libretro);
               if (dir_len + core_len + 1 >= len)
                  break;
               memcpy(s, dir_libretro, dir_len);
               s[dir_len]   = PATH_DEFAULT_SLASH_C();
               memcpy(s + dir_len + 1, backup_filename, core_len);
               s[dir_len + 1 + core_len] = '\0';
            }
            return CORE_BACKUP_TYPE_ARCHIVE;
         case CORE_BACKUP_TYPE_LIB:
            /* This is a plain dynamic library file */
            fill_pathname_join_special(s, dir_libretro,
                  backup_filename, len);
            return CORE_BACKUP_TYPE_LIB;
         default:
            /* Backup is invalid */
            break;
      }
   }
   return CORE_BACKUP_TYPE_INVALID;
}

/*************************/
/* Backup List Functions */
/* Heap: this runs on the task thread's small stack as well */
static char *core_backup_note_path(const char *staged_path)
{
   size_t len = strlen(staged_path);
   char  *s   = (char*)malloc(len + sizeof(".moved"));
   if (s)
   {
      memcpy(s, staged_path, len);
      memcpy(s + len, ".moved", sizeof(".moved"));
   }
   return s;
}

void core_backup_note_move(const char *staged_path, const char *backup_path)
{
   char *note = core_backup_note_path(staged_path);
   /* Without one there is only no putting back */
   if (note && !filestream_write_file(note, backup_path, strlen(backup_path)))
      filestream_delete(note);
   free(note);
}

void core_backup_note_done(const char *staged_path)
{
   char *note = core_backup_note_path(staged_path);
   if (note && path_is_valid(note))
      filestream_delete(note);
   free(note);
}

/* @folder is .<core filename>.staging in @dir */
static void core_backup_recover_one(const char *dir, const char *folder,
      size_t name_len)
{
   char name[NAME_MAX_LENGTH];
   char core_path[PATH_MAX_LENGTH];
   void *backup  = NULL;
   int64_t len   = 0;
   char *note;

   if (name_len >= sizeof(name))
      return;
   memcpy(name, folder + 1, name_len);
   name[name_len] = '\0';
   fill_pathname_join_special(core_path, dir, folder, sizeof(core_path));
   fill_pathname_slash(core_path, sizeof(core_path));
   strlcat(core_path, name, sizeof(core_path));
   if (!(note = core_backup_note_path(core_path)))
      return;
   fill_pathname_join_special(core_path, dir, name, sizeof(core_path));
   /* Only a backup, and only one of this core: an archive may have put
    * anything in there */
   if (     path_is_valid(note)
         && filestream_read_file(note, &backup, &len)
         && len > 0
         && strlen((const char*)backup) == (size_t)len
         && core_backup_get_core_path((const char*)backup, dir,
               core_path, sizeof(core_path)) == CORE_BACKUP_TYPE_ARCHIVE
         && string_is_equal(path_basename(core_path), name)
         && !path_is_valid(core_path))
   {
      if (filestream_rename((const char*)backup, core_path) == 0)
      {
         RARCH_WARN("[Core Backup] The update of \"%s\" was cut off, the core it was to replace is put back.\n",
               core_path);
#ifdef HAVE_CORE_SIGNATURES
         core_install_end_aside_sig(core_path, false);
         core_install_drop_sig((const char*)backup);
#endif
      }
      else
         RARCH_ERR("[Core Backup] Cannot put back \"%s\" from \"%s\".\n",
               core_path, (const char*)backup);
   }
   /* Kept while the backup is on a drive that is not there */
   if (backup && (path_is_valid(core_path) || !*(const char*)backup
            || !path_dir_is_away((const char*)backup)))
      filestream_delete(note);
   free(backup);
   free(note);
}

void core_backup_recover_moved(const char *dir_libretro)
{
   static const char ext[] = ".staging";
   struct RDIR *rdir;
   if (     !dir_libretro || !*dir_libretro || path_is_share(dir_libretro)
         || !(rdir = retro_opendir_include_hidden(dir_libretro, true)))
      return;
   while (retro_readdir(rdir))
   {
      const char *name = retro_dirent_get_name(rdir);
      size_t len       = name ? strlen(name) : 0;
      if (     len > sizeof(ext) && *name == '.'
            && !memcmp(name + len - (sizeof(ext) - 1), ext, sizeof(ext)))
         core_backup_recover_one(dir_libretro, name, len - sizeof(ext));
   }
   retro_closedir(rdir);
}

/*************************/

/**************************************/
/* Initialisation / De-Initialisation */
/**************************************/

/* Most timestamps contain only digits. Preserve strtoul's handling
 * of older noncanonical fields without copying the normal ones. */
static bool core_backup_date_field(const char *p, unsigned width, unsigned *out)
{
   unsigned i, value = 0;
   for (i = 0; i < width; i++)
   {
      unsigned digit = (unsigned)(p[i] - '0');
      if (digit > 9)
      {
         char buf[5];
         char *end;
         memcpy(buf, p, width);
         buf[width] = '\0';
         *out = (unsigned)strtoul(buf, &end, 10);
         return *end == '\0';
      }
      value = value * 10 + digit;
   }
   *out = value;
   return true;
}

/* Parse <core>.<YYYYMMDDTHHMMSS>.<crc>.<mode>.<extension> without
 * modifying the directory entry. */
static bool core_backup_parse_entry(core_backup_list_entry_t *entry,
      const char *core, size_t core_len, const char *path)
{
   const char *name, *p, *ext;
   char *end;
   unsigned long crc, mode;

   name = path_basename(path);
   if (strncmp(name, core, core_len) || name[core_len] != '.')
      return false;
   p = name + core_len + 1;
   ext = strrchr(p, '.');
   if (!ext || ext - p < 26 || p[8] != 'T' || p[15] != '.' || p[24] != '.')
      return false;

   crc = strtoul(p + 16, &end, 16);
   if (end != p + 24)
      return false;
   mode = strtoul(p + 25, &end, 10);
   if (end != ext)
      return false;

   if (!core_backup_date_field(p,      4, &entry->date.year)
       || !core_backup_date_field(p+4,  2, &entry->date.month)
       || !core_backup_date_field(p+6,  2, &entry->date.day)
       || !core_backup_date_field(p+9,  2, &entry->date.hour)
       || !core_backup_date_field(p+11, 2, &entry->date.minute)
       || !core_backup_date_field(p+13, 2, &entry->date.second))
      return false;

   entry->crc         = (uint32_t)crc;
   entry->backup_mode = (enum core_backup_mode)(unsigned)mode;
   return true;
}

struct core_backup_walk
{
   core_backup_list_t *list;
   const char *core;
   const char *dir;
   size_t core_len, dir_len;
   size_t used, path_capacity, entry_capacity;
   bool slash;
};

static bool core_backup_collect(void *ctx, const char *name, int type)
{
   struct core_backup_walk *walk = (struct core_backup_walk*)ctx;
   core_backup_list_t *list = walk->list;
   core_backup_list_entry_t entry;
   size_t prefix = walk->dir_len + walk->slash;
   size_t len = strlen(name);
   size_t need;
   char *path;
   (void)type;

   if (len >= PATH_MAX_LENGTH - prefix)
      return true;
   len += prefix + 1;
   if (len > SIZE_MAX - walk->used)
      return false;
   need = walk->used + len;
   if (need > walk->path_capacity)
   {
      size_t cap = walk->path_capacity;
      if (cap <= SIZE_MAX / 2)
         cap *= 2;
      if (cap < need)
         cap = need;
      if (!(path = (char*)realloc(list->paths, cap)))
         return false;
      list->paths = path;
      walk->path_capacity = cap;
   }
   /* Write into the next free span. Only a valid backup consumes it. */
   path = list->paths + walk->used;
   memcpy(path, walk->dir, walk->dir_len);
   if (walk->slash)
      path[walk->dir_len] = '/';
   memcpy(path + prefix, name, len - prefix);
   if (!core_backup_parse_entry(&entry, walk->core, walk->core_len, path))
      return true;

   if (list->size == walk->entry_capacity)
   {
      size_t cap = walk->entry_capacity ? walk->entry_capacity * 2 : 4;
      core_backup_list_entry_t *entries;
      if (cap <= walk->entry_capacity || cap > SIZE_MAX / sizeof(*entries) ||
            !(entries = (core_backup_list_entry_t*)realloc(list->entries, cap * sizeof(*entries))))
         return false;
      list->entries = entries;
      walk->entry_capacity = cap;
   }
   entry.backup_path = NULL;
   list->entries[list->size++] = entry;
   walk->used = need;
   return true;
}

static int core_backup_compare_entries(const void *a, const void *b)
{
   const core_backup_list_entry_t *x = (const core_backup_list_entry_t*)a;
   const core_backup_list_entry_t *y = (const core_backup_list_entry_t*)b;
   return dir_list_compare_paths(x->backup_path, y->backup_path, false);
}

/* Creates a new core backup list containing entries
 * for all existing backup files.
 * Returns a handle to a new core_backup_list_t object
 * on success, otherwise returns NULL. */
core_backup_list_t *core_backup_list_init(
      const char *core_path, const char *dir_core_assets)
{
   struct core_backup_walk walk = {0};
   core_backup_list_t *list;
   dir_list_iter_t *iter;
   const char *core_filename;
   char *path;
   size_t i;
   int result;
   char core_dir[DIR_MAX_LENGTH];
   char backup_dir[DIR_MAX_LENGTH];
   core_dir[0]   = '\0';
   backup_dir[0] = '\0';
   /* Get core filename and parent directory */
   if (!core_path || !*core_path)
      return NULL;
   core_filename = path_basename(core_path);
   if (!core_filename || !*core_filename)
      return NULL;
   fill_pathname_parent_dir(core_dir, core_path, sizeof(core_dir));
   if (!*core_dir)
      return NULL;
   /* Get backup directory */
   if (!core_backup_get_backup_dir(core_dir, dir_core_assets, core_filename,
         backup_dir, sizeof(backup_dir)))
      return NULL;

   if (!(list = (core_backup_list_t*)calloc(1, sizeof(*list))))
      return NULL;
   walk.list = list;
   walk.core = core_filename;
   walk.core_len = strlen(core_filename);
   walk.dir = backup_dir;
   walk.dir_len = strlen(backup_dir);
   walk.slash = walk.dir_len && backup_dir[walk.dir_len - 1] != '/' &&
         backup_dir[walk.dir_len - 1] != '\\';
   iter = dir_list_iter_new_sink(backup_dir, FILE_PATH_CORE_BACKUP_EXTENSION,
         false, false, false, core_backup_collect, &walk);
   if (iter)
   {
      result = dir_list_iter_step(iter, NULL, NULL);
      dir_list_iter_free(iter);
      if (result > 0 && list->size)
      {
         /* The packed paths are stable now. Bind entries before sorting
          * them into the same filename order as the directory listing. */
         path = list->paths;
         for (i = 0; i < list->size; i++)
         {
            list->entries[i].backup_path = path;
            path += strlen(path) + 1;
         }
         if (list->size > 1)
            qsort(list->entries, list->size, sizeof(*list->entries), core_backup_compare_entries);
         return list;
      }
   }
   core_backup_list_free(list);
   return NULL;
}

void core_backup_list_free(core_backup_list_t *list)
{
   if (!list)
      return;
   free(list->paths);
   free(list->entries);
   free(list);
}

/***********/
/* Getters */
/***********/

/* Returns number of entries in core backup list */
size_t core_backup_list_size(core_backup_list_t *backup_list)
{
   if (!backup_list)
      return 0;

   return backup_list->size;
}

/* Returns number of entries of specified 'backup mode'
 * (manual or automatic) in core backup list */
size_t core_backup_list_get_num_backups(
      core_backup_list_t *backup_list,
      enum core_backup_mode backup_mode)
{
   size_t i;
   size_t num_backups = 0;

   if (!backup_list || !backup_list->entries)
      return 0;

   for (i = 0; i < backup_list->size; i++)
   {
      core_backup_list_entry_t *current_entry = &backup_list->entries[i];
      if (    current_entry
          && (current_entry->backup_mode == backup_mode))
         num_backups++;
   }

   return num_backups;
}

/* Fetches core backup list entry corresponding
 * to the specified entry index.
 * Returns false if index is invalid. */
bool core_backup_list_get_index(
      core_backup_list_t *backup_list,
      size_t idx,
      const core_backup_list_entry_t **entry)
{
   if (!backup_list || !backup_list->entries || !entry)
      return false;

   if (idx >= backup_list->size)
      return false;

   *entry = &backup_list->entries[idx];

   if (*entry)
      return true;

   return false;
}

/* Fetches core backup list entry corresponding
 * to the specified core crc checksum value.
 * Note that 'manual' and 'auto' backups are
 * considered independent - we only compare
 * crc values for the specified backup_mode.
 * Returns false if entry is not found. */
bool core_backup_list_get_crc(
      core_backup_list_t *backup_list,
      uint32_t crc, enum core_backup_mode backup_mode,
      const core_backup_list_entry_t **entry)
{
   size_t i;

   if (!backup_list || !backup_list->entries || !entry)
      return false;

   for (i = 0; i < backup_list->size; i++)
   {
      core_backup_list_entry_t *current_entry = &backup_list->entries[i];

      if (   (current_entry)
          && (current_entry->crc == crc)
          && (current_entry->backup_mode == backup_mode))
      {
         *entry = current_entry;
         return true;
      }
   }

   return false;
}
