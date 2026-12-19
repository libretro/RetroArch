/* Copyright  (C) 2010-2019 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (core_updater_list.h).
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

#ifndef __CORE_UPDATER_LIST_H
#define __CORE_UPDATER_LIST_H

#include <retro_common_api.h>
#include <libretro.h>

#include <lists/string_list.h>

#include <boolean.h>

RETRO_BEGIN_DECLS

/* Defines all possible 'types' of core
 * updater list - corresponds to core
 * delivery method:
 * > Buildbot
 * > Play feature delivery (PFD) */
enum core_updater_list_type
{
   CORE_UPDATER_LIST_TYPE_UNKNOWN = 0,
   CORE_UPDATER_LIST_TYPE_BUILDBOT,
   CORE_UPDATER_LIST_TYPE_PFD
};

/* Holds all date info for a core file
 * on the buildbot */
typedef struct
{
   unsigned year;
   unsigned month;
   unsigned day;
} core_updater_list_date_t;

/* Holds all info related to a core
 * file on the buildbot */
typedef struct
{
   char *remote_filename;
   char *remote_core_path;
   char *local_core_path;
   char *local_info_path;
   char *display_name;
   char *description;
   /* '|'-delimited, as the core's info file has them;
    * NULL when the info file has none */
   char *licenses;
   char *supported_extensions;
   /* "<manufacturer> <systemname>", or the system name alone, as
    * core_updater_info_t's; not core_info_t's systemname, which never
    * has the manufacturer.  NULL when the info file names no system */
   char *system_name;
   /* Installed core's size and modification time, as the libretro
    * directory walk of an installed-only parse saw them; valid only
    * when local_metadata is set */
   int64_t local_size;
   int64_t local_mtime;
   core_updater_list_date_t date;   /* unsigned alignment */
   uint32_t crc;
   bool is_experimental;
   bool local_metadata;
   uint16_t supported_extensions_len; /* Zero if unknown */
} core_updater_list_entry_t;

/* Prevent direct access to core_updater_list_t
 * members */
typedef struct core_updater_list core_updater_list_t;

/**************************************/
/* Initialisation / De-Initialisation */
/**************************************/

/* Creates a new, empty core updater list.
 * Returns a handle to a new core_updater_list_t object
 * on success, otherwise returns NULL. */
core_updater_list_t *core_updater_list_init(void);

/* Resets (removes all entries of) specified core
 * updater list */
void core_updater_list_reset(core_updater_list_t *core_list);

/* Frees specified core updater list */
void core_updater_list_free(core_updater_list_t *core_list);

/* Exchanges the contents of two core updater lists */
void core_updater_list_swap(core_updater_list_t *a, core_updater_list_t *b);

/***************/
/* Cached List */
/***************/

/* Creates a new, empty cached core updater list
 * (i.e. 'global' list).
 * Returns false in the event of an error. */
bool core_updater_list_init_cached(void);

/* Fetches cached core updater list */
core_updater_list_t *core_updater_list_get_cached(void);

/* Frees cached core updater list */
void core_updater_list_free_cached(void);

/***********/
/* Getters */
/***********/

/* Returns number of entries in core updater list */
size_t core_updater_list_size(core_updater_list_t *core_list);

/* Returns 'type' (core delivery method) of
 * specified core updater list */
enum core_updater_list_type core_updater_list_get_type(
      core_updater_list_t *core_list);

/* Fetches core updater list entry corresponding
 * to the specified entry index.
 * Returns false if index is invalid. */
bool core_updater_list_get_index(
      core_updater_list_t *core_list,
      size_t idx,
      const core_updater_list_entry_t **entry);

/* Fetches core updater list entry corresponding
 * to the specified remote core filename.
 * Returns false if core is not found. */
bool core_updater_list_get_filename(
      core_updater_list_t *core_list,
      const char *remote_filename,
      const core_updater_list_entry_t **entry);

/* Fetches core updater list entry corresponding
 * to the specified core.
 * Returns false if core is not found. */
bool core_updater_list_get_core(
      core_updater_list_t *core_list,
      const char *local_core_path,
      const core_updater_list_entry_t **entry);

/***********/
/* Setters */
/***********/

/* core_updater_list_parse_network_take() flags */
enum core_updater_list_parse_flags
{
   /* Keep only cores installed in the libretro directory,
    * and read core info for those alone.  The directory is
    * walked once, and each entry's local_size/local_mtime
    * are filled from the walk. */
   CORE_UPDATER_LIST_PARSE_INSTALLED_ONLY = (1 << 0)
};

/* Starts an incremental parse of a buildbot core
 * listing into @core_list, which is emptied first.
 * Takes ownership of @data, a heap buffer of @len
 * bytes (not necessarily NUL-terminated), and frees
 * it even on failure.  @flags is a mask of
 * core_updater_list_parse_flags.  Returns false on a
 * missing listing or OOM. */
bool core_updater_list_parse_network_take(
      core_updater_list_t *core_list,
      char *data, size_t len, unsigned flags);

/* Parses listing lines, one per work item, while
 * @within_budget(@budget, 0, 0) allows (NULL: to the
 * end).  Returns true once the listing is exhausted,
 * with the list sorted and typed. */
bool core_updater_list_parse_network_step(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      bool (*within_budget)(void *budget, size_t avail, size_t len),
      void *budget);

/* Reads the contents of a buildbot core list
 * network request into the specified
 * core_updater_list_t object in one go.
 * Returns false in the event of an error. */
bool core_updater_list_parse_network_data(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const char *network_buildbot_url,
      const char *data, size_t len);

/* Reads the list of cores currently available
 * via play feature delivery (PFD) into the
 * specified core_updater_list_t object.
 * Returns false in the event of an error. */
bool core_updater_list_parse_pfd_data(
      core_updater_list_t *core_list,
      const char *path_dir_libretro,
      const char *path_libretro_info,
      const struct string_list *pfd_cores);

RETRO_END_DECLS

#endif
