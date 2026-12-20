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
#include <lists/string_list.h>
#include <file/file_path.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <lists/dir_list.h>
#include <time/rtime.h>
#include <retro_miscellaneous.h>

#include "frontend/frontend_driver.h"
#include "file_path_special.h"
#include "verbosity.h"

#include "core_backup.h"

/* Holds all entries in a core backup list */
struct core_backup_list
{
   core_backup_list_entry_t *entries;
   size_t size;
   size_t capacity;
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
      if (!path_mkdir(s))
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
 * modifying the directory entry. Take its path only on success. */
static bool core_backup_add_entry(core_backup_list_t *list,
      const char *core, size_t core_len, char **path)
{
   const char *name, *p, *ext;
   core_backup_list_entry_t *entry;
   char *end;
   unsigned long crc, mode;

   if (!*path || list->size >= list->capacity)
      return false;
   name = path_basename(*path);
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

   entry = &list->entries[list->size];
   if (!core_backup_date_field(p,      4, &entry->date.year)
       || !core_backup_date_field(p+4,  2, &entry->date.month)
       || !core_backup_date_field(p+6,  2, &entry->date.day)
       || !core_backup_date_field(p+9,  2, &entry->date.hour)
       || !core_backup_date_field(p+11, 2, &entry->date.minute)
       || !core_backup_date_field(p+13, 2, &entry->date.second))
      return false;

   entry->crc         = (uint32_t)crc;
   entry->backup_mode = (enum core_backup_mode)(unsigned)mode;
   entry->backup_path = *path;
   *path              = NULL;
   list->size++;
   return true;
}

/* Creates a new core backup list containing entries
 * for all existing backup files.
 * Returns a handle to a new core_backup_list_t object
 * on success, otherwise returns NULL. */
core_backup_list_t *core_backup_list_init(
      const char *core_path, const char *dir_core_assets)
{
   size_t i, core_len;
   const char *core_filename         = NULL;
   struct string_list *dir_list      = NULL;
   core_backup_list_t *backup_list   = NULL;
   core_backup_list_entry_t *entries = NULL;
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

   /* Get backup file list */
   dir_list = dir_list_new(
         backup_dir,
         FILE_PATH_CORE_BACKUP_EXTENSION,
         false, /* include_dirs */
         false, /* include_hidden */
         false, /* include_compressed */
         false  /* recursive */
   );

   /* Sanity check */
   if (!dir_list)
      return NULL;

   if (dir_list->size < 1)
   {
      string_list_free(dir_list);
      return NULL;
   }

   /* Ensure list is sorted in alphabetical order
    * > This corresponds to 'timestamp' order */
   dir_list_sort(dir_list, true);

   /* Create entries array
    * (Note: Set this to the full size of the directory
    * list - this may be larger than we need, but saves
    * many inefficiencies later)   */
   if (!(entries = (core_backup_list_entry_t*)
      calloc(dir_list->size, sizeof(*entries))))
   {
      string_list_free(dir_list);
      return NULL;
   }

   /* Create core backup list */
   if (!(backup_list = (core_backup_list_t*)malloc(sizeof(*backup_list))))
   {
      /* entries was allocated by the previous if-block and
       * would leak if we only freed dir_list here. */
      free(entries);
      string_list_free(dir_list);
      return NULL;
   }

   backup_list->size     = 0;
   backup_list->entries  = entries;
   backup_list->capacity = dir_list->size;

   /* dir_list_new allocates each path separately. Leave rejected
    * entries in the directory list for string_list_free(). */
   core_len = strlen(core_filename);
   for (i = 0; i < dir_list->size; i++)
      core_backup_add_entry(backup_list, core_filename, core_len,
            &dir_list->elems[i].data);

   string_list_free(dir_list);

   if (backup_list->size != 0)
      return backup_list;

   core_backup_list_free(backup_list);
   return NULL;
}

/* Frees specified core backup list */
void core_backup_list_free(core_backup_list_t *backup_list)
{
   size_t i;

   if (!backup_list)
      return;

   if (backup_list->entries)
   {
      for (i = 0; i < backup_list->size; i++)
      {
         core_backup_list_entry_t *entry = &backup_list->entries[i];

         if (!entry)
            continue;

         if (entry->backup_path)
         {
            free(entry->backup_path);
            entry->backup_path = NULL;
         }
      }

      free(backup_list->entries);
      backup_list->entries = NULL;
   }

   free(backup_list);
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
