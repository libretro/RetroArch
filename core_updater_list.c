/* Copyright  (C) 2010-2019 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (core_updater_list.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <array/array_storage.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <net/net_http.h>
#include <retro_miscellaneous.h>

#include <compat/strl.h>

#include "file_path_special.h"
#include "core_info.h"

#include "core_updater_list.h"

/* Holds all entries in a core updater list */
/* One file in the libretro directory, from the walk an
 * installed-only parse makes instead of a stat per listing line */
typedef struct
{
   union
   {
      size_t offset; /* Distance from the end while storage can move. */
      const char *name;
   } file;
   int64_t size;
   int64_t mtime; /* Zero when the CRC cache cannot be used. */
} core_updater_installed_t;

struct core_updater_list
{
   core_updater_list_entry_t *entries;
   struct retro_array_size entries_size;
   /* The consumed prefix holds one filename hash byte per entry
    * until the incremental buildbot parse finishes. */
   char *parse_buf;
   /* The libretro directory, walked once per installed-only
    * parse and sorted by name */
   core_updater_installed_t *installed;
   size_t parse_len;
   size_t parse_pos;
   size_t num_installed;
   unsigned parse_flags;
   enum core_updater_list_type type;
};

/* Internal parse_flags bit, above the public
 * core_updater_list_parse_flags: a listing line parsed */
#define CORE_UPDATER_LIST_PARSE_WELL_FORMED (1u << 31)
/* A walk is attempted once. Only a complete index, including an
 * empty one, can replace the per-file stat checks. */
#define CORE_UPDATER_LIST_PARSE_WALKED      (1u << 30)
#define CORE_UPDATER_LIST_PARSE_INDEXED     (1u << 29)

/* Cached ('global') core updater list */
static core_updater_list_t *core_list_cached = NULL;

/**************************************/
/* Initialisation / De-Initialisation */
/**************************************/

/* Frees contents of specified core updater
 * list entry */
static void core_updater_list_free_entry(core_updater_list_entry_t *entry)
{
   if (!entry)
      return;

   /* A missing display name borrows the filename in the path block. */
   if (entry->display_name != entry->remote_filename)
      free(entry->display_name);
   entry->display_name = NULL;

   /* The four paths share one allocation, remote_filename's
    * (core_updater_list_set_paths) */
   if (entry->remote_filename)
   {
      free(entry->remote_filename);
      entry->remote_filename  = NULL;
      entry->remote_core_path = NULL;
      entry->local_core_path  = NULL;
      entry->local_info_path  = NULL;
   }

   if (entry->description)
   {
      free(entry->description);
      entry->description = NULL;
   }

   free(entry->categories);
   entry->categories = NULL;
   free(entry->databases);
   entry->databases = NULL;
   if (entry->system_name)
   {
      free(entry->system_name);
      entry->system_name = NULL;
   }

   if (entry->licenses)
   {
      free(entry->licenses);
      entry->licenses = NULL;
   }

   if (entry->supported_extensions)
   {
      free(entry->supported_extensions);
      entry->supported_extensions = NULL;
      entry->supported_extensions_len = 0;
   }
}

/* Creates a new, empty core updater list.
 * Returns a handle to a new core_updater_list_t object
 * on success, otherwise returns NULL. */
core_updater_list_t *core_updater_list_init(void)
{
   /* Create core updater list */
   core_updater_list_t *core_list = (core_updater_list_t*)
         calloc(1, sizeof(*core_list));

   if (!core_list)
      return NULL;

   /* Initialise members */
   core_list->entries   = NULL;
   core_list->parse_buf     = NULL;
   core_list->installed     = NULL;
   core_list->parse_len     = 0;
   core_list->parse_pos     = 0;
   core_list->num_installed = 0;
   core_list->parse_flags   = 0;
   core_list->type          = CORE_UPDATER_LIST_TYPE_UNKNOWN;

   return core_list;
}

/* Filenames compare without regard to ASCII case, as the
 * case-insensitive filesystems most cores live on do; the walk is
 * only a filter, and the scan still checks the exact path.  @a is
 * its first @a_len bytes, so a listing's file name is looked up in
 * place with its archive extension left off, rather than copied. */
static int core_updater_list_name_cmp(const char *a, size_t a_len,
      const char *b)
{
   for (;; a++, b++, a_len--)
   {
      int ca = a_len ? (unsigned char)*a : 0;
      int cb = (unsigned char)*b;
      if (ca >= 'A' && ca <= 'Z')
         ca += 'a' - 'A';
      if (cb >= 'A' && cb <= 'Z')
         cb += 'a' - 'A';
      if (ca != cb || !ca)
         return ca - cb;
   }
}

static int core_updater_list_installed_qsort_cmp(const void *a, const void *b)
{
   const char *name_a = ((const core_updater_installed_t*)a)->file.name;
   return core_updater_list_name_cmp(name_a, (size_t)-1,
         ((const core_updater_installed_t*)b)->file.name);
}

static void core_updater_list_free_installed(core_updater_list_t *core_list)
{
   if (!core_list->installed)
      return;
   free(core_list->installed);
   core_list->installed       = NULL;
   core_list->num_installed   = 0;
}

/* One walk of @path_dir_libretro, recording each file's name, size
 * and mtime: one directory read where the parse would otherwise stat
 * every listing line, and the metadata the core updater's CRC cache
 * is keyed on.  A directory that cannot be walked leaves
 * core_list->installed NULL, and lines fall back to a stat each. */
static void core_updater_list_walk_installed(core_updater_list_t *core_list,
      const char *path_dir_libretro)
{
   struct RDIR *rdir;
   size_t i;
   size_t cap       = 0;
   size_t names_len = 0;
   size_t used      = 0;

   core_list->parse_flags |= CORE_UPDATER_LIST_PARSE_WALKED;

   if (!path_dir_libretro || !*path_dir_libretro)
      return;
   if (!(rdir = retro_opendir(path_dir_libretro)))
      return;

   while (retro_readdir(rdir))
   {
      core_updater_installed_t *slot;
      const char *name = retro_dirent_get_name(rdir);
      size_t name_size;
      int64_t size     = 0;
      int64_t mtime    = 0;
      int st;

      if (!name || !*name || retro_dirent_is_dir(rdir, NULL))
         continue;

      /* Records grow from the front, names from the back. Keep the
       * distance to the end stable when growing the shared allocation. */
      name_size = strlen(name) + 1;
      if (name_size > (size_t)-1 - sizeof(*slot)
            || used > (size_t)-1 - sizeof(*slot) - name_size)
         goto error;
      used += sizeof(*slot) + name_size;
      if (used > cap)
      {
         /* Double small blocks, then limit spare space on large scans. */
         size_t next = cap < 4096 ? cap * 2 : cap + cap / 2;
         char *storage;
         if (!cap)
            next = 512;
         if (next < used)
            next = used;
         if (!(storage = (char*)realloc(core_list->installed, next)))
            goto error;
         if (names_len)
            memmove(storage + next - names_len,
                  storage + cap - names_len, names_len);
         core_list->installed = (core_updater_installed_t*)storage;
         cap = next;
      }
      names_len += name_size;
      memcpy((char*)core_list->installed + cap - names_len, name, name_size);
      slot = &core_list->installed[core_list->num_installed];
      slot->file.offset = names_len;
      st = retro_dirent_stat(rdir, &size, &mtime);
      slot->size = size;
      slot->mtime = (st & RETRO_VFS_STAT_IS_VALID) && mtime > 0 ? mtime : 0;
      core_list->num_installed++;
   }

   retro_closedir(rdir);

   core_list->parse_flags |= CORE_UPDATER_LIST_PARSE_INDEXED;
   for (i = 0; i < core_list->num_installed; i++)
      core_list->installed[i].file.name = (char*)core_list->installed
            + cap - core_list->installed[i].file.offset;

   if (core_list->num_installed > 1)
      qsort(core_list->installed, core_list->num_installed,
            sizeof(*core_list->installed),
            core_updater_list_installed_qsort_cmp);
   return;

error:
   retro_closedir(rdir);
   core_updater_list_free_installed(core_list);
}

/* The walked file called the first @name_len bytes of @name, or NULL */
static const core_updater_installed_t *core_updater_list_find_installed(
      const core_updater_list_t *core_list, const char *name,
      size_t name_len)
{
   size_t lo = 0;
   size_t hi = core_list->num_installed;

   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp    = core_updater_list_name_cmp(name, name_len,
            core_list->installed[mid].file.name);
      if (!cmp)
         return &core_list->installed[mid];
      if (cmp < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

/* Resets (removes all entries of) specified core
 * updater list */
void core_updater_list_reset(core_updater_list_t *core_list)
{
   if (!core_list)
      return;

   if (core_list->entries)
   {
      size_t i;

      for (i = 0; i < core_list->entries_size.count; i++)
         core_updater_list_free_entry(&core_list->entries[i]);

      core_list->entries_size.count = 0;
   }

   if (core_list->parse_buf)
   {
      free(core_list->parse_buf);
      core_list->parse_buf = NULL;
   }
   core_updater_list_free_installed(core_list);
   core_list->parse_len   = 0;
   core_list->parse_pos   = 0;
   core_list->parse_flags = 0;

   core_list->type = CORE_UPDATER_LIST_TYPE_UNKNOWN;
}

/* Exchanges the contents of two core updater lists */
void core_updater_list_swap(core_updater_list_t *a, core_updater_list_t *b)
{
   core_updater_list_t tmp;

   if (!a || !b)
      return;

   tmp = *a;
   *a  = *b;
   *b  = tmp;
}

/* Frees specified core updater list */
void core_updater_list_free(core_updater_list_t *core_list)
{
   if (!core_list)
      return;

   core_updater_list_reset(core_list);
   free(core_list->entries);
   free(core_list);
}

/***************/
/* Cached List */
/***************/

/* Creates a new, empty cached core updater list
 * (i.e. 'global' list).
 * Returns false in the event of an error. */
bool core_updater_list_init_cached(void)
{
   /* Free any existing cached core updater list */
   if (core_list_cached)
   {
      core_updater_list_free(core_list_cached);
      core_list_cached = NULL;
   }

   core_list_cached = core_updater_list_init();

   if (!core_list_cached)
      return false;

   return true;
}

/* Fetches cached core updater list */
core_updater_list_t *core_updater_list_get_cached(void)
{
   if (core_list_cached)
      return core_list_cached;

   return NULL;
}

/* Frees cached core updater list */
void core_updater_list_free_cached(void)
{
   core_updater_list_free(core_list_cached);
   core_list_cached = NULL;
}

/***********/
/* Getters */
/***********/

/* Returns number of entries in core updater list */
size_t core_updater_list_size(core_updater_list_t *core_list)
{
   if (!core_list)
      return 0;

   return core_list->entries_size.count;
}

/* Returns 'type' (core delivery method) of
 * specified core updater list */
enum core_updater_list_type core_updater_list_get_type(
      core_updater_list_t *core_list)
{
   if (!core_list)
      return CORE_UPDATER_LIST_TYPE_UNKNOWN;

   return core_list->type;
}

/* Fetches core updater list entry corresponding
 * to the specified entry index.
 * Returns false if index is invalid. */
bool core_updater_list_get_index(
      core_updater_list_t *core_list,
      size_t idx,
      const core_updater_list_entry_t **entry)
{
   if (!core_list || !entry)
      return false;

   if (idx >= core_list->entries_size.count)
      return false;

   *entry = &core_list->entries[idx];

   return true;
}

/* Fetches core updater list entry corresponding
 * to the specified remote core filename.
 * Returns false if core is not found. */
bool core_updater_list_get_filename(
      core_updater_list_t *core_list,
      const char *remote_filename,
      const core_updater_list_entry_t **entry)
{
   if (core_list && entry && remote_filename && *remote_filename)
   {
      size_t num_entries = core_list->entries_size.count;

      if (num_entries >= 1)
      {
         size_t i;
         /* Search for specified filename */
         for (i = 0; i < num_entries; i++)
         {
            core_updater_list_entry_t *current_entry = &core_list->entries[i];

            if (!current_entry->remote_filename || !*current_entry->remote_filename)
               continue;

            if (string_is_equal(remote_filename,
                current_entry->remote_filename))
            {
               *entry = current_entry;
               return true;
            }
         }
      }
   }

   return false;
}

/* Fetches core updater list entry corresponding
 * to the specified core.
 * Returns false if core is not found. */
bool core_updater_list_get_core(
      core_updater_list_t *core_list,
      const char *local_core_path,
      const core_updater_list_entry_t **entry)
{
   bool resolve_symlinks;
   size_t num_entries;
   size_t i;
   char real_core_path[PATH_MAX_LENGTH];

   if (!core_list || !entry || !local_core_path || !*local_core_path)
      return false;
   if ((num_entries = core_list->entries_size.count) < 1)
      return false;

   /* Resolve absolute pathname of local_core_path */
   strlcpy(real_core_path, local_core_path, sizeof(real_core_path));
   /* Can't resolve symlinks when dealing with cores
    * installed via play feature delivery, because the
    * source files have non-standard file names (which
    * will not be recognised by regular core handling
    * routines) */
   resolve_symlinks = (core_list->type != CORE_UPDATER_LIST_TYPE_PFD);
   path_resolve_realpath(real_core_path, sizeof(real_core_path),
         resolve_symlinks);

   if (!*real_core_path)
      return false;

   /* Search for specified core */
   for (i = 0; i < num_entries; i++)
   {
      core_updater_list_entry_t *current_entry = &core_list->entries[i];

      if (!current_entry->local_core_path || !*current_entry->local_core_path)
         continue;

#ifdef _WIN32
      /* Handle case-insensitive operating systems*/
      if (string_is_equal_noncase(real_core_path,
          current_entry->local_core_path))
      {
#else
      if (string_is_equal(real_core_path,
          current_entry->local_core_path))
      {
#endif
         *entry = current_entry;
         return true;
      }
   }

   return false;
}

/***********/
/* Setters */
/***********/

/* Parses date string and adds contents to
 * specified core updater list entry */
static bool core_updater_list_set_date(
      core_updater_list_entry_t *entry, const char *date_str)
{
   unsigned year, month, day;
   const char *p = date_str;
   char *end;

   if (!entry || !date_str || !*date_str)
      return false;

   year = (unsigned)strtoul(p, &end, 10);
   if (*end != '-')
      return false;
   p = end + 1;

   month = (unsigned)strtoul(p, &end, 10);
   if (*end != '-')
      return false;
   p = end + 1;

   day = (unsigned)strtoul(p, &end, 10);
   if (*end != '\0')
      return false;

   if (month < 1 || month > 12 || day < 1 || day > 31)
      return false;

   entry->date.year  = year;
   entry->date.month = month;
   entry->date.day   = day;

   return true;
}

/* Parses crc string and adds value to
 * specified core updater list entry */
static bool core_updater_list_set_crc(
      core_updater_list_entry_t *entry, const char *crc_str)
{
   uint32_t crc;

   if (!entry || !crc_str || !*crc_str)
      return false;

   if ((crc = (uint32_t)string_hex_to_unsigned(crc_str)) == 0)
      return false;

   entry->crc = crc;

   return true;
}

/* Parses core filename string and sets all associated paths of a
 * fresh core updater list entry.  The four strings go in one
 * allocation, remote_filename first, which is the one freed
 * (core_updater_list_free_entry): one malloc per core rather than
 * four. */
static bool core_updater_list_set_paths(
      core_updater_list_entry_t *entry,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      const char *filename_str, size_t filename_len, bool is_archive,
      enum core_updater_list_type list_type)
{
   size_t _len;
   size_t filename_size;
   size_t remote_core_size;
   size_t local_core_size;
   size_t local_info_size;
   bool resolve_symlinks;
   char *block;
   char remote_core_path[PATH_MAX_LENGTH];
   char local_core_path[PATH_MAX_LENGTH];
   char local_info_path[PATH_MAX_LENGTH];
   char *last_underscore = NULL;

   if (  !entry
       || (!filename_str || !*filename_str)
       || (!path_dir_libretro || !*path_dir_libretro)
       || (!path_libretro_info || !*path_libretro_info))
      return false;

   if (  (list_type == CORE_UPDATER_LIST_TYPE_BUILDBOT)
       && (!network_buildbot_url || !*network_buildbot_url))
      return false;

   resolve_symlinks = (list_type != CORE_UPDATER_LIST_TYPE_PFD);

   /* remote_core_path: the URL is joined in local_core_path, free
    * until the local path is built, and encoded from there */
   remote_core_path[0] = '\0';
   if (list_type == CORE_UPDATER_LIST_TYPE_BUILDBOT)
   {
      fill_pathname_join_special(
            local_core_path,
            network_buildbot_url,
            filename_str,
            sizeof(local_core_path));
      net_http_urlencode_full(
            remote_core_path, local_core_path, sizeof(remote_core_path));
   }

   /* local_core_path */
   fill_pathname_join_special(
         local_core_path,
         path_dir_libretro,
         filename_str,
         sizeof(local_core_path));

   if (is_archive)
      path_remove_extension(local_core_path);

   path_resolve_realpath(local_core_path, sizeof(local_core_path),
         resolve_symlinks);

   /* local_info_path */
   fill_pathname_join_special(
         local_info_path,
         path_libretro_info,
         filename_str,
         sizeof(local_info_path));

   path_remove_extension(local_info_path);

   if (is_archive)
      path_remove_extension(local_info_path);

   last_underscore = (char*)strrchr(local_info_path, '_');
   if (last_underscore && strncmp(last_underscore, "_libretro", 9) != 0)
      *last_underscore = '\0';

   _len = strlen(local_info_path);
   _len += strlcpy(
         local_info_path         + _len,
         FILE_PATH_CORE_INFO_EXTENSION,
         sizeof(local_info_path) - _len);

   /* One allocation for all four */
   filename_size    = filename_len + 1;
   remote_core_size = strlen(remote_core_path) + 1;
   local_core_size  = strlen(local_core_path)  + 1;
   local_info_size  = _len < sizeof(local_info_path)
         ? _len + 1 : sizeof(local_info_path);

   if (!(block = (char*)malloc(filename_size + remote_core_size
               + local_core_size + local_info_size)))
      return false;

   entry->remote_filename  = block;
   memcpy(block, filename_str, filename_size);
   block                  += filename_size;
   entry->remote_core_path = block;
   memcpy(block, remote_core_path, remote_core_size);
   block                  += remote_core_size;
   entry->local_core_path  = block;
   memcpy(block, local_core_path, local_core_size);
   block                  += local_core_size;
   entry->local_info_path  = block;
   memcpy(block, local_info_path, local_info_size);

   return true;
}

/* Reads the info file associated with a core into a fresh
 * updater list entry (all info fields NULL).  The info strings are
 * the config file's own, taken rather than copied, read into a
 * struct on the stack; a core with no info file, or an info file
 * with no display name, shows its file name.  A missing description
 * stays NULL rather than an allocated "": every reader of
 * entry->description checks for NULL. */
static bool core_updater_list_set_core_info(
      core_updater_list_entry_t *entry)
{
   core_updater_info_t core_info;

   if (!entry || !entry->local_info_path || !*entry->local_info_path
         || !entry->remote_filename || !*entry->remote_filename)
      return false;

   if (core_info_get_core_updater_info(entry->local_info_path, &core_info))
   {
      entry->is_experimental = core_info.is_experimental;

      if (core_info.display_name && *core_info.display_name)
      {
         entry->display_name    = core_info.display_name;
         core_info.display_name = NULL;
      }

      entry->description        = core_info.description;
      core_info.description     = NULL;

      if (core_info.licenses && *core_info.licenses)
      {
         entry->licenses        = core_info.licenses;
         core_info.licenses     = NULL;
      }

      if (     core_info.supported_extensions
            && *core_info.supported_extensions)
      {
         entry->supported_extensions     = core_info.supported_extensions;
         entry->supported_extensions_len = core_info.supported_extensions_len;
         core_info.supported_extensions  = NULL;
      }

      entry->categories         = core_info.categories;
      core_info.categories      = NULL;
      entry->databases          = core_info.databases;
      core_info.databases        = NULL;
      entry->system_name        = core_info.system_name;
      core_info.system_name     = NULL;

      /* What was not taken: empty strings */
      core_info_clear_core_updater_info(&core_info);
   }

   if (!entry->display_name)
      entry->display_name = entry->remote_filename;

   return true;
}

/* Adds entry to the end of the specified core
 * updater list
 * NOTE: Entry string values are passed by
 * reference - *do not free the entry passed
 * to this function* */
static bool core_updater_list_push_entry(
      core_updater_list_t *core_list, core_updater_list_entry_t *entry)
{
   size_t num_entries;

   if (!core_list || !entry)
      return false;

   /* Get current number of list entries */
   num_entries = core_list->entries_size.count;

   /* Attempt to allocate memory for new entry */
   if (!RETRO_ARRAY_RESERVE(core_updater_list_entry_t, core_list->entries,
            core_list->entries_size, num_entries + 1))
      return false;

   /* Allocation successful - increment array size */
   core_list->entries_size.count++;

   /* The new entry takes the strings it is handed */
   core_list->entries[num_entries] = *entry;

   return true;
}

/* Parses the contents of a single buildbot
 * core listing and adds it to the specified
 * core updater list.  Returns true for a
 * well-formed listing, whether or not it was
 * added: a duplicate, or a core left out as not
 * installed, still shows the listing is real. */
static bool core_updater_list_add_entry(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      const char *date_str,
      const char *crc_str,
      const char *filename_str, size_t filename_len,
      unsigned char hash, bool installed_only)
{
   core_updater_list_entry_t entry = {0};
   bool well_formed                = false;
   const char *ext;
   bool is_archive;
   size_t count = core_list->entries_size.count;
   const char *hashes = core_list->parse_buf;
   const char *p = hashes;

   /* Entries stay in insertion order until the final sort. A hash
    * match only selects a candidate; compare the exact filename. */
   while ((p = (const char*)memchr(p, hash, hashes + count - p)))
   {
      if (string_is_equal(filename_str,
               core_list->entries[p - hashes].remote_filename))
         return true;
      p++;
   }

   /* Parse individual listing strings */
   if (!core_updater_list_set_date(&entry, date_str))
      goto error;

   if (!core_updater_list_set_crc(&entry, crc_str))
      goto error;

   ext        = path_get_extension(filename_str);
   is_archive = path_extension_is_compressed(ext);

   /* Not an error either: a core that is not installed is left
    * out - before its paths are built (a URL-encode, a realpath and
    * a path block) and before its info file is read.  The walk
    * of the libretro directory answers that, and gives the metadata
    * the CRC cache is keyed on.  The line has parsed by now, so it
    * counts as well-formed either way. */
   if (installed_only
         && (core_list->parse_flags & CORE_UPDATER_LIST_PARSE_INDEXED))
   {
      /* The installed name is the listing's with any archive
       * extension left off: looked up in place, not copied */
      const core_updater_installed_t *installed;
      size_t local_len = is_archive
            ? (size_t)(ext - filename_str - 1) : filename_len;
      if (!(installed = core_updater_list_find_installed(
                  core_list, filename_str, local_len)))
      {
         well_formed = true;
         goto error;
      }
      entry.local_size     = installed->size;
      entry.local_mtime    = installed->mtime;
      entry.local_metadata = installed->mtime > 0;
   }

   if (!core_updater_list_set_paths(
            &entry,
            path_dir_libretro,
            path_libretro_info,
            network_buildbot_url,
            filename_str, filename_len, is_archive,
            CORE_UPDATER_LIST_TYPE_BUILDBOT))
      goto error;

   well_formed = true;

   /* A libretro directory that could not be walked: a stat each */
   if (     installed_only
         && !(core_list->parse_flags & CORE_UPDATER_LIST_PARSE_INDEXED)
         && !path_is_valid(entry.local_core_path))
      goto error;

   if (!core_updater_list_set_core_info(&entry))
      goto error;

   /* Add entry to list */
   if (!core_updater_list_push_entry(core_list, &entry))
      goto error;

   /* Each accepted row consumed at least one complete line. Its
    * strings have been copied, so this byte is free even across yields. */
   core_list->parse_buf[count] = (char)hash;
   return true;

error:
   /* This is not a *fatal* error - it just
    * means one of the following:
    * - The current line of entry text received
    *   from the buildbot is broken somehow
    *   (could be the case that the network buffer
    *    wasn't large enough to cache the entire
    *    string, so the last line was truncated)
    * - We had insufficient memory to allocate a new
    *   entry in the core updater list
    * In either case, the current entry is discarded
    * and we move on to the next one
    * (network transfers are fishy business, so we
    * choose to ignore this sort of error - don't
    * want the whole fetch to fail because of a
    * trivial glitch...) */
   core_updater_list_free_entry(&entry);
   return well_formed;
}

/* Core updater list qsort helper function */
static int core_updater_list_qsort_func(
      const core_updater_list_entry_t *a, const core_updater_list_entry_t *b)
{
   if (!a || !b || (!a->display_name || !*a->display_name) || (!b->display_name || !*b->display_name))
      return 0;
   return strcasecmp(a->display_name, b->display_name);
}

/* Sorts core updater list into alphabetical order */
static void core_updater_list_qsort(core_updater_list_t *core_list)
{
   size_t num_entries;

   if (!core_list)
      return;
   if ((num_entries = core_list->entries_size.count) < 2)
      return;
   if (core_list->entries)
      qsort(
         core_list->entries, num_entries,
         sizeof(core_updater_list_entry_t),
         (int (*)(const void *, const void *))
               core_updater_list_qsort_func);
}

/* Starts an incremental parse of a buildbot core listing into
 * @core_list, which is emptied first.  Takes ownership of @data, a
 * heap buffer of @len bytes. Only an unterminated final line needs
 * an extra byte. Returns false on a missing listing or OOM, having
 * freed @data either way. */
bool core_updater_list_parse_network_take(
      core_updater_list_t *core_list,
      char *data, size_t len, unsigned flags)
{
   if (!core_list)
   {
      free(data);
      return false;
   }

   core_updater_list_reset(core_list);

   if (!data || !len || len == (size_t)-1 || !*data)
   {
      free(data);
      return false;
   }

   /* Every line ends in a writable newline. The parser replaces it
    * with NUL in place, including the last line of the download. */
   if (data[len - 1] != '\n')
   {
      if (data[len - 1])
      {
         char *grown = (char*)realloc(data, len + 1);
         if (!grown)
         {
            free(data);
            return false;
         }
         data = grown;
         len++;
      }
      data[len - 1] = '\n';
   }

   core_list->parse_buf   = data;
   core_list->parse_len   = len;
   core_list->parse_pos   = 0;
   core_list->parse_flags = flags;

   return true;
}

/* Parses listing lines into @core_list, one line per work item,
 * while @within_budget(@budget, 0, 0) allows - a NULL
 * @within_budget parses to the end.  Each line costs a stat and a
 * core info file read, so a listing of hundreds of cores is paced
 * by the caller rather than parsed in one go.  Returns true once
 * the listing is exhausted, at which point the list is sorted,
 * typed, and holds whatever lines parsed (possibly none). */
bool core_updater_list_parse_network_step(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      bool (*within_budget)(void *budget, size_t avail, size_t len),
      void *budget)
{
   char *data_end;

   if (!core_list)
      return true;
   if (!core_list->parse_buf)
      return true;

   data_end = core_list->parse_buf + core_list->parse_len;

   /* The directory walk is the first work item of an installed-only
    * parse */
   if (     (core_list->parse_flags & CORE_UPDATER_LIST_PARSE_INSTALLED_ONLY)
         && !(core_list->parse_flags & CORE_UPDATER_LIST_PARSE_WALKED))
   {
      if (within_budget && !within_budget(budget, 0, 0))
         return false;
      core_updater_list_walk_installed(core_list, path_dir_libretro);
   }

   while (core_list->parse_pos < core_list->parse_len)
   {
      char *line     = core_list->parse_buf + core_list->parse_pos;
      char *line_end;
      char *p;
      char *elem0    = NULL; /* date     */
      char *elem1    = NULL; /* crc      */
      char *elem2    = NULL; /* filename */
      uint32_t hash  = 2166136261u;

      if (within_budget && !within_budget(budget, 0, 0))
         return false;

      /* Find end of current line and terminate it */
      line_end = (char*)memchr(line, '\n', data_end - line);
      *line_end = '\0';
      core_list->parse_pos = (size_t)(line_end - core_list->parse_buf) + 1;

      /* Skip empty lines */
      if (!*line)
         continue;

      p = line;

      /* --- elem0: date --- */
      while (*p == ' ')
         p++;
      if (*p != '\0')
      {
         elem0 = p;
         while (*p != ' ' && *p != '\0')
            p++;
         if (*p == ' ')
            *p++ = '\0';
      }

      /* --- elem1: crc --- */
      while (*p == ' ')
         p++;
      if (*p != '\0')
      {
         elem1 = p;
         while (*p != ' ' && *p != '\0')
            p++;
         if (*p == ' ')
            *p++ = '\0';
      }

      /* --- elem2: filename --- */
      while (*p == ' ')
         p++;
      if (*p != '\0')
      {
         elem2 = p;
         while (*p != ' ' && *p != '\0')
         {
            hash ^= (unsigned char)*p++;
            hash *= 16777619u;
         }
         if (*p == ' ')
            *p = '\0';
      }

      /* > Listings must have 3 entries:
       *   [date] [crc] [filename] */
      if (     (elem0 && *elem0)
            && (elem1 && *elem1)
            && (elem2 && *elem2)
            && core_updater_list_add_entry(
               core_list,
               path_dir_libretro,
               path_libretro_info,
               network_buildbot_url,
               elem0, elem1, elem2, (size_t)(p - elem2), (unsigned char)(hash >> 24),
               (core_list->parse_flags
                & CORE_UPDATER_LIST_PARSE_INSTALLED_ONLY) != 0))
         core_list->parse_flags |= CORE_UPDATER_LIST_PARSE_WELL_FORMED;
   }

   /* Listing exhausted.  A listing with any well-formed line is a
    * buildbot list even when every core was left out as not
    * installed, so an empty result still reads as a successful
    * fetch. */
   if (core_list->parse_flags & CORE_UPDATER_LIST_PARSE_WELL_FORMED)
      core_list->type = CORE_UPDATER_LIST_TYPE_BUILDBOT;
   free(core_list->parse_buf);
   core_list->parse_buf   = NULL;
   core_list->parse_len   = 0;
   core_list->parse_pos   = 0;
   core_list->parse_flags = 0;
   core_updater_list_free_installed(core_list);

   core_updater_list_qsort(core_list);

   return true;
}

/* Reads the contents of a buildbot core list
 * network request into the specified
 * core_updater_list_t object in one go.
 * Returns false in the event of an error. */
bool core_updater_list_parse_network_data(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      const char *data, size_t len)
{
   char *copy;

   if (!data || !len || len == (size_t)-1)
      return false;
   if (!(copy = (char*)malloc(len + 1)))
      return false;
   memcpy(copy, data, len);
   if (copy[len - 1] && copy[len - 1] != '\n')
      copy[len++] = '\n';

   if (!core_updater_list_parse_network_take(core_list, copy, len, 0))
      return false;

   core_updater_list_parse_network_step(core_list,
         path_dir_libretro, path_libretro_info, network_buildbot_url,
         NULL, NULL);

   return core_list->entries_size.count > 0;
}

/* Parses a single play feature delivery core
 * listing and adds it to the specified core
 * updater list */
static void core_updater_list_add_pfd_entry(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *filename_str)
{
   const core_updater_list_entry_t *search_entry = NULL;
   core_updater_list_entry_t entry               = {0};

   if (!core_list || !filename_str || !*filename_str)
      goto error;

   /* Check whether core file is already included
    * in the list (this is *not* an error condition,
    * it just means we can skip the current listing) */
   if (core_updater_list_get_filename(core_list,
         filename_str, &search_entry))
      goto error;

   /* Note: Play feature delivery cores have no
    * timestamp or CRC info - leave these fields
    * zero initialised */

   /* Populate entry fields */
   if (!core_updater_list_set_paths(
            &entry,
            path_dir_libretro,
            path_libretro_info,
            NULL,
            filename_str, strlen(filename_str), path_is_compressed_file(filename_str),
            CORE_UPDATER_LIST_TYPE_PFD))
      goto error;

   if (!core_updater_list_set_core_info(&entry))
      goto error;

   /* Add entry to list */
   if (!core_updater_list_push_entry(core_list, &entry))
      goto error;

   return;

error:
   /* This is not a *fatal* error - it just
    * means one of the following:
    * - The core listing entry obtained from the
    *   play feature delivery interface is broken
    *   somehow
    * - We had insufficient memory to allocate a new
    *   entry in the core updater list
    * In either case, the current entry is discarded
    * and we move on to the next one */
   core_updater_list_free_entry(&entry);
}

/* Reads the list of cores currently available
 * via play feature delivery (PFD) into the
 * specified core_updater_list_t object.
 * Returns false in the event of an error. */
bool core_updater_list_parse_pfd_data(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      char *const *pfd_cores)
{
   size_t i;

   /* Sanity check */
   if (!core_list || !pfd_cores || !pfd_cores[0])
      return false;

   /* We're populating a list 'from scratch' - remove
    * any existing entries */
   core_updater_list_reset(core_list);

   /* Loop over play feature delivery core list */
   for (i = 0; pfd_cores[i]; i++)
   {
      const char *filename_str = pfd_cores[i];

      if (!filename_str || !*filename_str)
         continue;

      /* Parse core file name and add to core
       * updater list */
      core_updater_list_add_pfd_entry(
            core_list,
            path_dir_libretro,
            path_libretro_info,
            filename_str);
   }

   /* Sanity check */
   if (core_list->entries_size.count < 1)
      return false;

   /* Sort completed list */
   core_updater_list_qsort(core_list);

   /* Set list type */
   core_list->type = CORE_UPDATER_LIST_TYPE_PFD;

   return true;
}
