/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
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

#ifndef CORE_INFO_H_
#define CORE_INFO_H_

#include <stddef.h>
#include <string.h>

#include <boolean.h>
#include <stdint.h>
#include <retro_common_api.h>
#include <retro_inline.h>

RETRO_BEGIN_DECLS

/* Defines the levels of savestate support
 * that may be offered by a core:
 *   - serialized:    rewind
 *   - deterministic: netplay/runahead
 * Thus:
 *   (level < CORE_INFO_SAVESTATE_BASIC)
 *      -> no savestate support
 *   (level < CORE_INFO_SAVESTATE_SERIALIZED)
 *      -> no rewind/netplay/runahead
 *   (level < CORE_INFO_SAVESTATE_DETERMINISTIC)
 *      -> no netplay/runahead
 */
#define CORE_INFO_SAVESTATE_DISABLED      0
#define CORE_INFO_SAVESTATE_BASIC         1
#define CORE_INFO_SAVESTATE_SERIALIZED    2
#define CORE_INFO_SAVESTATE_DETERMINISTIC 3

/* Bit flags for core_info_t.flags (MEM-2: pack bools) */
#define CORE_INFO_FLAG_HAS_INFO                    (1 << 0)
#define CORE_INFO_FLAG_SUPPORTS_NO_GAME            (1 << 1)
#define CORE_INFO_FLAG_SINGLE_PURPOSE              (1 << 2)
#define CORE_INFO_FLAG_DATABASE_MATCH_ARCHIVE_MEMBER (1 << 3)
#define CORE_INFO_FLAG_IS_EXPERIMENTAL             (1 << 4)
#define CORE_INFO_FLAG_IS_LOCKED                   (1 << 5)
#define CORE_INFO_FLAG_IS_STANDALONE_EXEMPT        (1 << 6)
#define CORE_INFO_FLAG_IS_INSTALLED                (1 << 7)

enum core_info_list_qsort_type
{
   CORE_INFO_LIST_SORT_PATH = 0,
   CORE_INFO_LIST_SORT_DISPLAY_NAME,
   CORE_INFO_LIST_SORT_CORE_NAME,
   CORE_INFO_LIST_SORT_SYSTEM_NAME
};

typedef struct
{
   char *path;
   char *desc;
   char *url;
   /* Set missing once to avoid opening
    * the same file several times. */
   bool missing;
   bool optional;
} core_info_firmware_t;

/* Simple container/convenience struct for
 * holding the 'id' of a core file
 * > 'str' is the filename without extension or
 *   platform-specific suffix
 * > 'hash' is a hash key used for efficient core
 *   list searches */
typedef struct
{
   char *str;
   uint32_t hash;
} core_file_id_t;

typedef struct
{
   char *path;
   char *display_name;
   char *display_version;
   char *core_name;
   char *system_manufacturer;
   char *systemname;
   char *system_id;
   char *supported_extensions;
   char *authors;
   char *permissions;
   char *licenses;
   char *categories;
   char *databases;
   char *notes;
   char *description;
   size_t notes_size; /* notes with the pipe separators replaced by NUL */
   core_info_firmware_t *firmware;
   core_file_id_t core_file_id; /* ptr alignment */
   size_t firmware_count;
   uint32_t savestate_support_level;
   uint8_t flags;              /* packed bools, see CORE_INFO_FLAG_* */
} core_info_t;

/* A subset of core_info parameters required for
 * core updater tasks */
typedef struct
{
   char *display_name;
   char *description;
   char *licenses;
   char *supported_extensions;
   /* "<manufacturer> <systemname>", or the system name alone;
    * NULL when the info file names no system */
   char *system_name;
   char *databases;
   char *categories;
   bool is_experimental;
   uint16_t supported_extensions_len; /* Zero if unknown */
} core_updater_info_t;

typedef struct
{
   core_info_t *list;
   char *all_ext;
   size_t count;
   size_t info_count;
   size_t all_ext_len; /* Unique pipe-separated extensions, excluding NUL. */
} core_info_list_t;

typedef struct core_info_ctx_firmware
{
   const char *path;
   struct
   {
      const char *system;
   } directory;
} core_info_ctx_firmware_t;

struct core_info_state
{
   core_info_t *current;
   core_info_list_t *curr_list;
};

typedef struct core_info_state core_info_state_t;

/* Non-reentrant, does not allocate. Returns pointer to internal state. */
void core_info_list_get_supported_cores(core_info_list_t *list,
      const char *path, const core_info_t **infos, size_t *num_infos);

size_t core_info_list_get_display_name(core_info_list_t *list,
      const char *core_path, char *s, size_t len);

/* Reads the core_info parameters core updater tasks need from
 * @info_path into the caller's @info (no allocation of the struct).
 * A caller may take its strings, leaving NULL;
 * core_info_clear_core_updater_info() frees the rest.
 * Returns false, with @info zeroed, if the file cannot be read. */
bool core_info_get_core_updater_info(const char *info_path,
      core_updater_info_t *info);
void core_info_clear_core_updater_info(core_updater_info_t *info);

core_info_t *core_info_get(core_info_list_t *list, size_t i);

void core_info_free_current_core(void);

bool core_info_init_current_core(void);

bool core_info_get_current_core(core_info_t **core);

void core_info_deinit_list(void);

bool core_info_init_list(const char *path_info, const char *dir_cores,
      const char *exts, bool show_hidden_files,
      bool enable_cache, bool *cache_supported);

/* Returns true if the current core info list was built with the
 * given parameters, i.e. a rescan with these parameters would be
 * redundant. */
bool core_info_list_is_current(const char *path_info,
      const char *dir_cores, bool dir_show_hidden_files,
      bool enable_cache);

bool core_info_get_list(core_info_list_t **core);

/* Returns number of installed cores */
size_t core_info_count(void);

bool core_info_list_update_missing_firmware(core_info_ctx_firmware_t *info);

bool core_info_find(const char *core_path,
      core_info_t **core_info);

/* The core at exactly @path, not matched by file ID: an explicit core
 * may share an installed core's ID. NULL if none. */
core_info_t *core_info_find_path(const char *path);

/* Writes the file id of 'core_filename' (no extension or
 * platform suffix) to 's'; returns its length */
size_t core_info_get_file_id(const char *core_filename,
      char *s, size_t len);

bool core_info_load(const char *core_path);

/* The extensions of every core that claims the database at
 * 'database_path', in a pipe-delimited string the caller frees, or NULL
 * when no core claims it. 'match_archive_member' is set when any of
 * those cores matches archive members. */
char *core_info_database_claim(
      const char *database_path, bool *match_archive_member);

void core_info_qsort(core_info_list_t *core_info_list, enum core_info_list_qsort_type qsort_type);

bool core_info_list_get_info(core_info_list_t *core_info_list,
      core_info_t *out_info, const char *core_path);

/* Convenience wrapper functions used to interpret
 * the 'savestate_support_level' parameter of
 * the currently loaded core. If no core is
 * loaded, will return 'true' (since full
 * savestate functionality is assumed by default) */
/* Runtime savestate probe seam. The frontend may register a callback that
 * reports whether the current core can serialize its state (a nonzero
 * retro_serialize_size()). When registered, it lets a core override an
 * info file that says it has no savestates, at every level. It is
 * optional: core_info.c stays linkable without the runloop/retroarch
 * backend (e.g. the database-task CI sample) when no probe is set. */
typedef bool (*core_info_savestate_probe_t)(void);

void core_info_set_savestate_probe(core_info_savestate_probe_t probe);

bool core_info_current_supports_savestate(void);
bool core_info_current_supports_rewind(void);
bool core_info_current_supports_netplay(void);
bool core_info_current_supports_runahead(void);

/* Sets 'locked' status of specified core
 * > Returns true if successful
 * > Like all functions that access the cached
 *   core info list this is *not* thread safe */
bool core_info_set_core_lock(const char *core_path, bool lock);
/* Fetches 'locked' status of specified core
 * > If 'validate_path' is 'true', will search
 *   cached core info list for a corresponding
 *   'sanitised' core file path. This is *not*
 *   thread safe
 * > If 'validate_path' is 'false', performs a
 *   direct filesystem check. This *is* thread
 *   safe, but validity of specified core path
 *   must be checked externally */
bool core_info_get_core_lock(const char *core_path, bool validate_path);

/* Sets 'standalone exempt' status of specified core
 * > A 'standalone exempt' core will not be shown
 *   in the contentless cores menu when display type
 *   is set to 'custom'
 * > Returns true if successful
 * > Returns false if core does not support
 *   contentless operation
 * > *Not* thread safe */
bool core_info_set_core_standalone_exempt(const char *core_path, bool exempt);
/* Fetches 'standalone exempt' status of specified core
 * > Returns true if core should be excluded from
 *   the contentless cores menu when display type is
 *   set to 'custom'
 * > *Not* thread safe */
bool core_info_get_core_standalone_exempt(const char *core_path);

bool core_info_core_file_id_is_equal(const char *core_path_a, const char *core_path_b);

/* When called, generates a temporary file
 * that will force an info cache refresh the
 * next time that core info is initialised with
 * caching enabled */
bool core_info_cache_force_refresh(const char *path_info);

static INLINE const char *core_info_next_note(const core_info_t *info,
      const char *previous)
{
   const char *p;
   const char *end;
   if (!info->notes)
      return NULL;
   p = previous ? previous + strlen(previous) + 1 : info->notes;
   end = info->notes + info->notes_size;
   while (p < end && !*p)
      p++;
   return p < end ? p : NULL;
}

/* Each token borrows a span of the pipe-delimited metadata string. */
static INLINE const char *core_info_next_token(const char **cursor, size_t *len)
{
   const char *start = *cursor;
   if (!start)
      return NULL;
   while (*start == '|')
      start++;
   if (!*start)
      return NULL;
   *len = strcspn(start, "|");
   *cursor = start + *len;
   return start;
}

static INLINE const char *core_info_first_database(const core_info_t *info,
      bool require_single, size_t *len)
{
   const char *cursor = info->databases;
   const char *name = core_info_next_token(&cursor, len);
   if (name && require_single && cursor[strspn(cursor, "|")])
      return NULL;
   return name;
}

/* Write a borrowed token directly to its destination. */
static INLINE void core_info_copy_token(char *dst, size_t size,
      const char *token, size_t len)
{
   if (size)
   {
      if (len >= size)
         len = size - 1;
      memcpy(dst, token, len);
      dst[len] = '\0';
   }
}

static INLINE bool core_info_equal_token(const char *token, size_t len,
      const char *value, size_t size)
{
   size_t i;
   if (len != size)
      return false;
   for (i = 0; i < len; i++)
   {
      unsigned a = (unsigned char)token[i];
      unsigned b = (unsigned char)value[i];
      if (a != b && ((a ^ b) != 32 || (a | 32) < 'a' || (a | 32) > 'z'))
         return false;
   }
   return true;
}

static INLINE bool core_info_has_token_n(const char *list,
      const char *value, size_t size)
{
   const char *token;
   size_t len;
   while ((token = core_info_next_token(&list, &len)))
      if (core_info_equal_token(token, len, value, size))
         return true;
   return false;
}

static INLINE bool core_info_has_token(const char *list, const char *value)
{
   return value && core_info_has_token_n(list, value, strlen(value));
}

/* Format nonempty metadata tokens directly into the caller's row. */
static INLINE void core_info_format_list(char *dst, size_t size, const char *src)
{
   size_t used = 0;
   if (!size)
      return;
   while (*src && used < size - 1)
   {
      if (*src == '|')
      {
         do { src++; } while (*src == '|');
         if (!used || !*src)
            continue;
         dst[used++] = ',';
         if (used < size - 1)
            dst[used++] = ' ';
      }
      else
         dst[used++] = *src++;
   }
   dst[used] = '\0';
}

RETRO_END_DECLS

#endif /* CORE_INFO_H_ */
