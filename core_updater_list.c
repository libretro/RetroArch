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

#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <lists/string_list.h>
#include <net/net_http.h>
#include <array/rbuf.h>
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
   /* In core_list->installed_names; an offset into it while the
    * walk is still growing that buffer */
   const char *name;
   int64_t size;
   int64_t mtime;
   bool metadata;
} core_updater_installed_t;

struct core_updater_list
{
   core_updater_list_entry_t *entries;
   /* Incremental buildbot parse: a NUL-terminated copy of the
    * listing and the offset of the next line to parse */
   char *parse_buf;
   /* The libretro directory, walked once per installed-only
    * parse and sorted by name */
   core_updater_installed_t *installed;
   /* Every walked file's name, NUL-terminated, end to end: one
    * buffer rather than an allocation per file */
   char *installed_names;
   size_t parse_len;
   size_t parse_pos;
   size_t num_installed;
   unsigned parse_flags;
   enum core_updater_list_type type;
};

/* Internal parse_flags bit, above the public
 * core_updater_list_parse_flags: a listing line parsed */
#define CORE_UPDATER_LIST_PARSE_WELL_FORMED (1u << 31)
/* Internal parse_flags bit: the libretro directory has been walked
 * (core_list->installed is the result; NULL with this bit set means
 * the walk failed and lines fall back to a stat each) */
#define CORE_UPDATER_LIST_PARSE_WALKED      (1u << 30)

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

   if (entry->remote_filename)
   {
      free(entry->remote_filename);
      entry->remote_filename = NULL;
   }

   if (entry->remote_core_path)
   {
      free(entry->remote_core_path);
      entry->remote_core_path = NULL;
   }

   if (entry->local_core_path)
   {
      free(entry->local_core_path);
      entry->local_core_path = NULL;
   }

   if (entry->local_info_path)
   {
      free(entry->local_info_path);
      entry->local_info_path = NULL;
   }

   if (entry->display_name)
   {
      free(entry->display_name);
      entry->display_name = NULL;
   }

   if (entry->description)
   {
      free(entry->description);
      entry->description = NULL;
   }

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
   }
}

/* Creates a new, empty core updater list.
 * Returns a handle to a new core_updater_list_t object
 * on success, otherwise returns NULL. */
core_updater_list_t *core_updater_list_init(void)
{
   /* Create core updater list */
   core_updater_list_t *core_list = (core_updater_list_t*)
         malloc(sizeof(*core_list));

   if (!core_list)
      return NULL;

   /* Initialise members */
   core_list->entries   = NULL;
   core_list->parse_buf     = NULL;
   core_list->installed     = NULL;
   core_list->installed_names = NULL;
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
   const char *name_a = ((const core_updater_installed_t*)a)->name;
   return core_updater_list_name_cmp(name_a, strlen(name_a),
         ((const core_updater_installed_t*)b)->name);
}

static void core_updater_list_free_installed(core_updater_list_t *core_list)
{
   if (!core_list->installed)
      return;
   free(core_list->installed_names);
   free(core_list->installed);
   core_list->installed_names = NULL;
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
   size_t cap       = 1;
   size_t names_len = 0;
   size_t names_cap = 0;
   char *names      = NULL;

   core_list->parse_flags |= CORE_UPDATER_LIST_PARSE_WALKED;

   if (!path_dir_libretro || !*path_dir_libretro)
      return;
   if (!(rdir = retro_opendir(path_dir_libretro)))
      return;

   /* An empty but readable directory still counts as walked */
   if (!(core_list->installed = (core_updater_installed_t*)
            malloc(cap * sizeof(*core_list->installed))))
   {
      retro_closedir(rdir);
      return;
   }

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

      if (core_list->num_installed == cap)
      {
         core_updater_installed_t *tmp = (core_updater_installed_t*)
               realloc(core_list->installed, cap * 2 * sizeof(*tmp));
         if (!tmp)
            break;
         core_list->installed = tmp;
         cap                 *= 2;
      }

      name_size = strlen(name) + 1;
      if (names_len + name_size > names_cap)
      {
         size_t new_cap = names_cap ? names_cap * 2 : 4096;
         char *tmp;
         while (new_cap < names_len + name_size)
            new_cap *= 2;
         if (!(tmp = (char*)realloc(names, new_cap)))
            break;
         names     = tmp;
         names_cap = new_cap;
      }
      memcpy(names + names_len, name, name_size);

      slot = &core_list->installed[core_list->num_installed];
      /* An offset until the buffer stops moving */
      slot->name     = (const char*)(uintptr_t)names_len;
      names_len     += name_size;
      st             = retro_dirent_stat(rdir, &size, &mtime);
      slot->size     = size;
      slot->mtime    = mtime;
      /* Backends that report no mtime (SMB, SAF) leave it at 0: no
       * usable cache key, so those cores are always hashed */
      slot->metadata = (st & RETRO_VFS_STAT_IS_VALID) && mtime > 0;
      core_list->num_installed++;
   }

   retro_closedir(rdir);

   core_list->installed_names = names;
   for (i = 0; i < core_list->num_installed; i++)
      core_list->installed[i].name =
            names + (size_t)(uintptr_t)core_list->installed[i].name;

   if (core_list->num_installed > 1)
      qsort(core_list->installed, core_list->num_installed,
            sizeof(*core_list->installed),
            core_updater_list_installed_qsort_cmp);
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
            core_list->installed[mid].name);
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

      for (i = 0; i < RBUF_LEN(core_list->entries); i++)
         core_updater_list_free_entry(&core_list->entries[i]);

      RBUF_FREE(core_list->entries);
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

   return RBUF_LEN(core_list->entries);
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

   if (idx >= RBUF_LEN(core_list->entries))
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
      size_t num_entries = RBUF_LEN(core_list->entries);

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
   if ((num_entries = RBUF_LEN(core_list->entries)) < 1)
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

/* Parses core filename string and adds all
 * associated paths to the specified core
 * updater list entry */
static bool core_updater_list_set_paths(
      core_updater_list_entry_t *entry,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      const char *filename_str,
      enum core_updater_list_type list_type)
{
   size_t _len;
   bool is_archive;
   bool resolve_symlinks;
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

   is_archive       = path_is_compressed_file(filename_str);
   resolve_symlinks = (list_type != CORE_UPDATER_LIST_TYPE_PFD);

   /* remote_filename - reuse buffer if large enough */
   _len = strlen(filename_str) + 1;
   if (entry->remote_filename)
   {
      char *tmp = (char*)realloc(entry->remote_filename, _len);
      if (!tmp)
         return false;
      entry->remote_filename = tmp;
   }
   else
   {
      entry->remote_filename = (char*)malloc(_len);
      if (!entry->remote_filename)
         return false;
   }
   memcpy(entry->remote_filename, filename_str, _len);

   /* remote_core_path */
   remote_core_path[0] = '\0';
   if (list_type == CORE_UPDATER_LIST_TYPE_BUILDBOT)
   {
      fill_pathname_join_special(
            remote_core_path,
            network_buildbot_url,
            filename_str,
            sizeof(remote_core_path));
      /* URL-encode in place using local_core_path as temp buffer */
      strlcpy(local_core_path, remote_core_path, sizeof(local_core_path));
      remote_core_path[0] = '\0';
      net_http_urlencode_full(
            remote_core_path, local_core_path, sizeof(remote_core_path));
   }

   _len = strlen(remote_core_path) + 1;
   if (entry->remote_core_path)
   {
      char *tmp = (char*)realloc(entry->remote_core_path, _len);
      if (!tmp)
         return false;
      entry->remote_core_path = tmp;
   }
   else
   {
      entry->remote_core_path = (char*)malloc(_len);
      if (!entry->remote_core_path)
         return false;
   }
   memcpy(entry->remote_core_path, remote_core_path, _len);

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

   _len = strlen(local_core_path) + 1;
   if (entry->local_core_path)
   {
      char *tmp = (char*)realloc(entry->local_core_path, _len);
      if (!tmp)
         return false;
      entry->local_core_path = tmp;
   }
   else
   {
      entry->local_core_path = (char*)malloc(_len);
      if (!entry->local_core_path)
         return false;
   }
   memcpy(entry->local_core_path, local_core_path, _len);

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
   if (last_underscore && *last_underscore)
      if (memcmp(last_underscore, "_libretro", 9) != 0)
         *last_underscore = '\0';

   _len = strlen(local_info_path);
   strlcpy(
         local_info_path         + _len,
         FILE_PATH_CORE_INFO_EXTENSION,
         sizeof(local_info_path) - _len);

   _len = strlen(local_info_path) + 1;
   if (entry->local_info_path)
   {
      char *tmp = (char*)realloc(entry->local_info_path, _len);
      if (!tmp)
         return false;
      entry->local_info_path = tmp;
   }
   else
   {
      entry->local_info_path = (char*)malloc(_len);
      if (!entry->local_info_path)
         return false;
   }
   memcpy(entry->local_info_path, local_info_path, _len);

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
      core_updater_list_entry_t *entry,
      const char *local_info_path,
      const char *filename_str)
{
   core_updater_info_t core_info;

   if (  !entry
       || (!local_info_path || !*local_info_path)
       || (!filename_str || !*filename_str))
      return false;

   if (core_info_get_core_updater_info(local_info_path, &core_info))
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
         core_info.supported_extensions  = NULL;
      }

      entry->system_name        = core_info.system_name;
      core_info.system_name     = NULL;

      /* What was not taken: empty strings */
      core_info_clear_core_updater_info(&core_info);
   }

   if (!entry->display_name)
      entry->display_name       = strdup(filename_str);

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
   num_entries = RBUF_LEN(core_list->entries);

   /* Attempt to allocate memory for new entry */
   if (!RBUF_TRYFIT(core_list->entries, num_entries + 1))
      return false;

   /* Allocation successful - increment array size */
   RBUF_RESIZE(core_list->entries, num_entries + 1);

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
      const char *filename_str,
      bool installed_only)
{
   const core_updater_list_entry_t *search_entry = NULL;
   core_updater_list_entry_t entry               = {0};
   bool well_formed                              = false;

   /* Check whether core file is already included
    * in the list (this is *not* an error condition,
    * it just means we can skip the current listing) */
   if (core_updater_list_get_filename(core_list,
         filename_str, &search_entry))
   {
      well_formed = true;
      goto error;
   }

   /* Parse individual listing strings */
   if (!core_updater_list_set_date(&entry, date_str))
      goto error;

   if (!core_updater_list_set_crc(&entry, crc_str))
      goto error;

   /* Not an error either: a core that is not installed is left
    * out - before its paths are built (a URL-encode, a realpath and
    * four allocations) and before its info file is read.  The walk
    * of the libretro directory answers that, and gives the metadata
    * the CRC cache is keyed on.  The line has parsed by now, so it
    * counts as well-formed either way. */
   if (installed_only && core_list->installed)
   {
      /* The installed name is the listing's with any archive
       * extension left off: looked up in place, not copied */
      const core_updater_installed_t *installed;
      size_t local_len = strlen(filename_str);

      if (path_is_compressed_file(filename_str))
         local_len = (size_t)(path_get_extension(filename_str) - 1
               - filename_str);
      if (!(installed = core_updater_list_find_installed(
                  core_list, filename_str, local_len)))
      {
         well_formed = true;
         goto error;
      }
      entry.local_size     = installed->size;
      entry.local_mtime    = installed->mtime;
      entry.local_metadata = installed->metadata;
   }

   if (!core_updater_list_set_paths(
            &entry,
            path_dir_libretro,
            path_libretro_info,
            network_buildbot_url,
            filename_str,
            CORE_UPDATER_LIST_TYPE_BUILDBOT))
      goto error;

   well_formed = true;

   /* A libretro directory that could not be walked: a stat each */
   if (     installed_only
         && !core_list->installed
         && !path_is_valid(entry.local_core_path))
      goto error;

   if (!core_updater_list_set_core_info(
         &entry,
         entry.local_info_path,
         filename_str))
      goto error;

   /* Add entry to list */
   if (!core_updater_list_push_entry(core_list, &entry))
      goto error;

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
   if ((num_entries = RBUF_LEN(core_list->entries)) < 2)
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
 * heap buffer of @len bytes that need not be NUL-terminated: it is
 * grown by one byte for the terminator, normally in place, and freed
 * by the list.  Returns false on a missing listing or OOM, having
 * freed @data either way. */
bool core_updater_list_parse_network_take(
      core_updater_list_t *core_list,
      char *data, size_t len, unsigned flags)
{
   char *buf;

   if (!core_list)
   {
      free(data);
      return false;
   }

   core_updater_list_reset(core_list);

   if (!data || (len < 1) || !*data)
   {
      free(data);
      return false;
   }

   if (!(buf = (char*)realloc(data, len + 1)))
   {
      free(data);
      return false;
   }

   buf[len]               = '\0';
   core_list->parse_buf   = buf;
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

      if (within_budget && !within_budget(budget, 0, 0))
         return false;

      /* Find end of current line and terminate it */
      for (line_end = line; line_end < data_end && *line_end != '\n'; line_end++)
         ;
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
            p++;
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
               elem0, elem1, elem2,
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

   if (!data || (len < 1))
      return false;
   if (!(copy = (char*)malloc(len)))
      return false;
   memcpy(copy, data, len);

   if (!core_updater_list_parse_network_take(core_list, copy, len, 0))
      return false;

   core_updater_list_parse_network_step(core_list,
         path_dir_libretro, path_libretro_info, network_buildbot_url,
         NULL, NULL);

   return RBUF_LEN(core_list->entries) > 0;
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
            filename_str,
            CORE_UPDATER_LIST_TYPE_PFD))
      goto error;

   if (!core_updater_list_set_core_info(
         &entry,
         entry.local_info_path,
         filename_str))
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
      const struct string_list *pfd_cores)
{
   size_t i;

   /* Sanity check */
   if (!core_list || !pfd_cores || (pfd_cores->size < 1))
      return false;

   /* We're populating a list 'from scratch' - remove
    * any existing entries */
   core_updater_list_reset(core_list);

   /* Loop over play feature delivery core list */
   for (i = 0; i < pfd_cores->size; i++)
   {
      const char *filename_str = pfd_cores->elems[i].data;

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
   if (RBUF_LEN(core_list->entries) < 1)
      return false;

   /* Sort completed list */
   core_updater_list_qsort(core_list);

   /* Set list type */
   core_list->type = CORE_UPDATER_LIST_TYPE_PFD;

   return true;
}
