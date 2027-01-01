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

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <libretro.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include <compat/posix_string.h>
#include <string/stdstring.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <file/archive_file.h>
#include <retro_dirent.h>
#include "menu/menu_rows.h"
#include <formats/rjson.h>
#include <formats/rjson_stream.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <features/features_cpu.h>
#endif

#include "playlist.h"
#include "verbosity.h"
#include "share_cancel.h"
#include "file_path_special.h"
#include "core_info.h"

#if defined(ANDROID)
#include "os/android/play_feature_delivery.h"
#include <compat/strl.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#ifndef PLAYLIST_ENTRIES
#define PLAYLIST_ENTRIES 6
#endif

#define WINDOWS_PATH_DELIMITER '\\'
#define POSIX_PATH_DELIMITER '/'

/* Keep cache construction's path buffer out of lookup callers' frames. */
#if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define PLAYLIST_PATH_ID_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER) && _MSC_VER >= 1300
#define PLAYLIST_PATH_ID_NOINLINE __declspec(noinline)
#else
#define PLAYLIST_PATH_ID_NOINLINE
#endif

/* Immutable IDs own their strings and retain their allocation block. */
typedef union playlist_path_id_block playlist_path_id_block_t;

typedef struct
{
   playlist_path_id_t id;
   playlist_path_id_block_t *block;
   retro_atomic_int_t refs;
} playlist_path_id_storage_t;

union playlist_path_id_block
{
   struct
   {
      size_t used;
      retro_atomic_int_t refs;
   } data;
   playlist_path_id_storage_t alignment;
};

typedef struct
{
   char padding;
   playlist_path_id_storage_t value;
} playlist_path_id_alignment_t;

#define PLAYLIST_PATH_ID_BLOCK_SIZE 4096

/* Full hashes remain in the ID and are verified by the matcher. */
#define PLAYLIST_DEDUP_SLOT_OWNER ((uint32_t)0x80000000)
#define PLAYLIST_DEDUP_SLOT_HASH  ((uint32_t)0x7fffffff)

/* Holds all configuration parameters required
 * to repeat a manual content scan for a
 * previously manual-scan-generated playlist */
typedef struct
{
   char *content_dir;
   char *file_exts;
   char *dat_file_path;
   char *database_name;
   bool search_recursively;
   bool search_archives;
   bool filter_dat_content;
   bool overwrite_playlist;
   bool omit_db_ref;
   int db_usage;
} playlist_manual_scan_record_t;

enum content_playlist_flags
{
   CNT_PLAYLIST_FLG_MOD        = (1 << 0),
   CNT_PLAYLIST_FLG_OLD_FMT    = (1 << 1),
   CNT_PLAYLIST_FLG_COMPRESSED = (1 << 2),
   CNT_PLAYLIST_FLG_CACHED_EXT = (1 << 3),
   /* read by playlist_parse_begin_header(): no entries, never written */
   CNT_PLAYLIST_FLG_HEADER_ONLY = (1 << 4),
   /* Entry strings may include individual allocations from updates
    * or ordinary pushes. Ownership checks are then required. */
   CNT_PLAYLIST_FLG_STRINGS_SET = (1 << 5),
   /* there, and not known to be read whole: never written */
   CNT_PLAYLIST_FLG_UNREAD = (1 << 6),
   /* unread, and the list that waited for it is still to be built */
   CNT_PLAYLIST_FLG_UNREAD_LIST = (1 << 7),
   /* read up to where it is damaged: set aside when it is written */
   CNT_PLAYLIST_FLG_DAMAGED = (1 << 8),
   /* a file here has what was added to it */
   CNT_PLAYLIST_FLG_KEPT = (1 << 9)
};

struct content_playlist
{
   char *default_core_path;
   char *default_core_name;
   char *base_content_directory;

   /* The entries, first to last; NULL until the first is added. They
    * lie in entries_mem, which holds entries_cap of them, with room
    * before the first so a push to the front takes no move. */
   struct playlist_entry *entries;
   struct playlist_entry *entries_mem;
   size_t entries_len;
   size_t entries_cap;

   /* Entries loaded from files, pushed in batches or appended to a
    * mixed-source view use playlist-owned blocks. Strings set later
    * (an update, a rename) are strdup()ed as before, so a long session
    * does not grow it; one replaced is left in its block. Released
    * with the playlist, or by the last playlist_lend() still holding
    * it. Created by loading entry strings or adding a batch. */
   struct menu_string_store *strings;

   playlist_manual_scan_record_t scan_record; /* ptr alignment */
   playlist_config_t config;                  /* size_t alignment */

   enum playlist_label_display_mode label_display_mode;
   enum playlist_thumbnail_mode right_thumbnail_mode;
   enum playlist_thumbnail_mode left_thumbnail_mode;
   enum playlist_thumbnail_match_mode thumbnail_match_mode;
   enum playlist_sort_mode sort_mode;
   enum playlist_view_sort_mode view_sort_mode;
   enum playlist_view_group_mode view_group_mode;

   /* Size of the file this playlist was read from, at the moment it was
    * read.  Used only to decide whether a cached playlist may be reused
    * rather than parsed again - see playlist_init_cached.  The VFS layer
    * exposes no modification time portably, so this is a backstop for
    * edits made outside the process; changes made inside it invalidate
    * the cache explicitly. */
   int64_t file_size;

   uint16_t flags;
};

enum json_ctx_flags
{
   JSON_CTX_FLG_IN_ITEMS             = (1 << 0),
   JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT = (1 << 1),
   JSON_CTX_FLG_CAPACITY_EXCEEDED    = (1 << 2),
   JSON_CTX_FLG_OOM                  = (1 << 3),
   JSON_CTX_FLG_HEADER_ONLY          = (1 << 4),  /* stop at "items" */
   JSON_CTX_FLG_HEADER_DONE          = (1 << 5)
};

/* The runtime and last-played values live packed inside the entry and
 * have no address of their own, so the parser names the one it is
 * filling rather than pointing at it. */
enum playlist_json_packed_val
{
   PLAYLIST_JSON_PACKED_NONE = 0,
   PLAYLIST_JSON_PACKED_ENTRY_SLOT,
   PLAYLIST_JSON_PACKED_RUNTIME_HOURS,
   PLAYLIST_JSON_PACKED_RUNTIME_MINUTES,
   PLAYLIST_JSON_PACKED_RUNTIME_SECONDS,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_YEAR,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_MONTH,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_DAY,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_HOUR,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_MINUTE,
   PLAYLIST_JSON_PACKED_LAST_PLAYED_SECOND
};

typedef struct
{
   struct playlist_entry *current_entry;
   char **current_string_val;
   unsigned *current_entry_uint_val;
   enum playlist_json_packed_val current_entry_packed_val;
   enum playlist_label_display_mode *current_meta_label_display_mode_val;
   enum playlist_thumbnail_mode *current_meta_thumbnail_mode_val;
   enum playlist_thumbnail_match_mode *current_meta_thumbnail_match_mode_val;
   enum playlist_sort_mode *current_meta_sort_mode_val;
   unsigned *current_meta_db_usage_val;
   bool *current_meta_bool_val;
   playlist_t *playlist;

   unsigned current_meta_view;
   unsigned array_depth;
   unsigned object_depth;

   uint8_t flags;
} JSONContext;

/* TODO/FIXME - global state - perhaps move outside this file */
static playlist_t *playlist_cached = NULL;
/* Set when the cached playlist's file has been rewritten by something
 * else, so the next request re-reads it.  See
 * playlist_cached_note_write for why this is a flag and not a free. */
static bool playlist_cached_stale  = false;

/* A write reaches the cache through a note, from whatever thread made
 * it: the main thread applies the notes when it next decides whether
 * the cache may stand in, so no writer reads or writes playlist_cached.
 * Where the pointer atomics or threads are missing the write applies
 * at once, as every write then comes from the one thread. */
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_HAS_PTR)
#define PLAYLIST_WRITE_NOTES 1
typedef struct playlist_write_note
{
   mpsc_stack_node_t node;
   const playlist_t *written;  /* compared, never dereferenced */
   int64_t           size;     /* the file's size after the write */
   char              path[1];  /* allocated to fit */
} playlist_write_note_t;

static mpsc_stack_t playlist_write_notes;
#endif

typedef int (playlist_sort_fun_t)(
      const struct playlist_entry *a,
      const struct playlist_entry *b);

/* TODO/FIXME - hack for allowing the explore view to switch
 * over to a playlist item */
void playlist_set_cached_external(playlist_t* pl)
{
   playlist_free_cached();
   if (!pl)
      return;

   playlist_cached         = pl;
   playlist_cached->flags |= CNT_PLAYLIST_FLG_CACHED_EXT;
}

/* Convenience function: copies specified playlist
 * path to specified playlist configuration object */
size_t playlist_config_set_path(playlist_config_t *config, const char *path)
{
   if (config)
   {
      if (path && *path)
         return strlcpy(config->path, path, sizeof(config->path));
      config->path[0] = '\0';
   }
   return 0;
}

/* Convenience function: copies base content directory
 * path to specified playlist configuration object.
 * Also sets autofix_paths boolean, depending on base
 * content directory value */
size_t playlist_config_set_base_content_directory(
      playlist_config_t* config, const char* path)
{
   if (config)
   {
      config->autofix_paths = path && *path;
      if (config->autofix_paths)
#if TARGET_OS_IPHONE
         return fill_pathname_abbreviate_special(
               config->base_content_directory, path,
               sizeof(config->base_content_directory));
#else
         return strlcpy(config->base_content_directory, path,
               sizeof(config->base_content_directory));
#endif
      config->base_content_directory[0] = '\0';
   }
   return 0;
}


/* Creates a copy of the specified playlist configuration.
 * Returns false in the event of an error */
bool playlist_config_copy(const playlist_config_t *src,
      playlist_config_t *dst)
{
   if (!src || !dst)
      return false;

   strlcpy(dst->path, src->path, sizeof(dst->path));
   strlcpy(dst->base_content_directory, src->base_content_directory,
         sizeof(dst->base_content_directory));

   dst->capacity            = src->capacity;
   dst->old_format          = src->old_format;
   dst->compress            = src->compress;
   dst->fuzzy_archive_match = src->fuzzy_archive_match;
   dst->autofix_paths       = src->autofix_paths;

   return true;
}

/* Returns internal playlist configuration object
 * of specified playlist.
 * Returns NULL it the event of an error. */
playlist_config_t *playlist_get_config(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return &playlist->config;
}

static void path_replace_base_path_and_convert_to_local_file_system(
      char *s,
      const char *in_path,
      const char *in_oldrefpath, size_t in_oldrefpath_length,
      const char *in_refpath,    size_t in_refpath_length,
      size_t len)
{
   if (in_oldrefpath_length && strchr("/\\", in_oldrefpath[in_oldrefpath_length - 1]))
      in_oldrefpath_length--;

   if (  strncmp(in_path, in_oldrefpath, in_oldrefpath_length) == 0
      && strchr("/\\", in_path[in_oldrefpath_length]))
   {
      const char *suffix        = in_path + in_oldrefpath_length;
      size_t      suffix_length = strlen(suffix);
      size_t      required      = in_refpath_length + suffix_length + 1;

      if (required > len)
      {
         size_t in_path_length = in_oldrefpath_length + suffix_length;
         size_t copy_len       = in_path_length < (len - 1)
                               ? in_path_length : (len - 1);
         memcpy(s, in_path, copy_len);
         s[copy_len] = '\0';
         return;
      }

      if (*suffix && in_refpath_length && PATH_CHAR_IS_SLASH(in_refpath[in_refpath_length - 1]))
         in_refpath_length--;

      /* Copy new base path prefix (already in local format) */
      memcpy(s, in_refpath, in_refpath_length);

      /* Single fused pass: copy suffix while fixing
       * path delimiters */
      {
         char  *dst = s + in_refpath_length;
         size_t i;
#ifdef _WIN32
         for (i = 0; i < suffix_length; i++)
            dst[i] = (suffix[i] == POSIX_PATH_DELIMITER)
                   ? WINDOWS_PATH_DELIMITER : suffix[i];
#else
         for (i = 0; i < suffix_length; i++)
            dst[i] = (suffix[i] == WINDOWS_PATH_DELIMITER)
                   ? POSIX_PATH_DELIMITER : suffix[i];
#endif
         dst[suffix_length] = '\0';
      }
   }
   else
      strlcpy(s, in_path, len);
}

/* Generates a case insensitive hash for the
 * specified path string */
static uint32_t playlist_path_hash(const char *path)
{
   unsigned char c;
   uint32_t hash = (uint32_t)0x811c9dc5;
   while ((c = (unsigned char)*(path++)) != '\0')
      hash = ((hash ^ (uint32_t)((c >= 'A' && c <= 'Z') ? (c | 0x20) : c)) * (uint32_t)0x01000193);
   return (hash ? hash : 1);
}

static void playlist_path_id_block_free(playlist_path_id_block_t *block)
{
   if (block && retro_atomic_fetch_sub_int(&block->data.refs, 1) == 1)
      free(block);
}

/* The current block holds one reference, each live ID holds another. */
static playlist_path_id_storage_t *playlist_path_id_alloc(size_t bytes,
      playlist_path_id_block_t **pool)
{
   playlist_path_id_storage_t *storage;
   playlist_path_id_block_t *block = pool ? *pool : NULL;
   size_t alignment = offsetof(playlist_path_id_alignment_t, value);
   size_t padding = block
      ? (alignment - block->data.used % alignment) % alignment : 0;

   if (!pool || bytes > PLAYLIST_PATH_ID_BLOCK_SIZE)
   {
      if (!(storage = (playlist_path_id_storage_t*)malloc(bytes)))
         return NULL;
      storage->block = NULL;
      return storage;
   }

   if (!block || padding > PLAYLIST_PATH_ID_BLOCK_SIZE - block->data.used
         || bytes > PLAYLIST_PATH_ID_BLOCK_SIZE - block->data.used - padding)
   {
      playlist_path_id_block_t *next = (playlist_path_id_block_t*)malloc(
            sizeof(*next) + PLAYLIST_PATH_ID_BLOCK_SIZE);
      if (!next)
         return NULL;
      next->data.used = 0;
      retro_atomic_int_init(&next->data.refs, 1);
      *pool = next;
      playlist_path_id_block_free(block);
      block = next;
      padding = 0;
   }

   storage = (playlist_path_id_storage_t*)((char*)(block + 1)
         + block->data.used + padding);
   block->data.used += padding + bytes;
   retro_atomic_fetch_add_int(&block->data.refs, 1);
   storage->block = block;
   return storage;
}

static void playlist_path_id_free(playlist_path_id_t *path_id)
{
   playlist_path_id_storage_t *storage = (playlist_path_id_storage_t*)path_id;
   if (storage && retro_atomic_fetch_sub_int(&storage->refs, 1) == 1)
   {
      if (storage->block)
         playlist_path_id_block_free(storage->block);
      else
         free(storage);
   }
}

static playlist_path_id_t *playlist_path_id_retain(const playlist_path_id_t *path_id)
{
   playlist_path_id_storage_t *storage = (playlist_path_id_storage_t*)path_id;
   retro_atomic_fetch_add_int(&storage->refs, 1);
   return &storage->id;
}

/* A temporary member ID borrows the archive prefix of its real path. */
static size_t playlist_path_archive_length(const char *path)
{
   const char *delim = path_get_archive_delim(path);
   return delim ? (size_t)(delim - path) : strlen(path);
}

/* A copy of @src, its strings duplicated rather than resolved again. */
static playlist_path_id_t *playlist_path_id_dup(const playlist_path_id_t *src,
      playlist_path_id_block_t **pool)
{
   size_t real_bytes = src->real_path ? strlen(src->real_path) + 1 : 0;
   bool shared_archive = src->archive_path == src->real_path
      && !src->is_in_archive;
   size_t archive_bytes = src->archive_path && !shared_archive
      ? playlist_path_archive_length(src->archive_path) + 1 : 0;
   playlist_path_id_storage_t *owned;
   playlist_path_id_t *id;
   char *storage;

   if (real_bytes > (size_t)-1 - sizeof(*owned)
         || archive_bytes > (size_t)-1 - sizeof(*owned) - real_bytes)
      return NULL;
   if (!(owned = playlist_path_id_alloc(
         sizeof(*owned) + real_bytes + archive_bytes, pool)))
      return NULL;
   retro_atomic_int_init(&owned->refs, 1);
   id = &owned->id;
   *id = *src;
   storage = (char*)(owned + 1);
   id->real_path = NULL;
   id->archive_path = NULL;
   if (real_bytes)
   {
      id->real_path = storage;
      memcpy(storage, src->real_path, real_bytes);
      storage += real_bytes;
   }
   if (shared_archive)
      id->archive_path = id->real_path;
   else if (archive_bytes)
   {
      id->archive_path = storage;
      memcpy(storage, src->archive_path, archive_bytes - 1);
      storage[archive_bytes - 1] = '\0';
   }
   return id;
}

/* The view borrows the caller's buffer until the lookup completes. */
static void playlist_path_id_view(const char *path,
      playlist_path_id_t *path_id, char *real_path)
{
   memset(path_id, 0, sizeof(*path_id));

   if (path && *path)
   {
      const char *archive_delim = NULL;
      /* Get real path */
      strlcpy(real_path, path, PATH_MAX_LENGTH);
      playlist_resolve_path(PLAYLIST_SAVE, false, real_path,
            PATH_MAX_LENGTH);

      path_id->real_path      = real_path;
      path_id->real_path_hash = playlist_path_hash(real_path);

      /* Check archive status */
      path_id->is_archive     = path_is_compressed_file(real_path);
      archive_delim          = path_get_archive_delim(real_path);

      if (archive_delim)
      {
         size_t archive_len = (size_t)(archive_delim - real_path);
         char saved = real_path[archive_len];
         real_path[archive_len] = '\0';
         path_id->archive_path_hash = playlist_path_hash(real_path);
         real_path[archive_len] = saved;
         path_id->archive_path = real_path;
         path_id->is_in_archive = true;
      }
      else if (path_id->is_archive)
      {
         path_id->archive_path      = path_id->real_path;
         path_id->archive_path_hash = path_id->real_path_hash;
      }
   }
}

PLAYLIST_PATH_ID_NOINLINE static playlist_path_id_t *playlist_path_id_init(const char *path,
      playlist_path_id_block_t **pool)
{
   playlist_path_id_t path_id;
   char real_path[PATH_MAX_LENGTH];
   playlist_path_id_view(path, &path_id, real_path);
   return playlist_path_id_dup(&path_id, pool);
}
/**
 * playlist_path_equal:
 * @real_path           : 'Real' search path, generated by path_resolve_realpath()
 * @entry_path          : Existing playlist entry 'path' value
 *
 * Returns 'true' if real_path matches entry_path
 * (Taking into account relative paths, case insensitive
 * filesystems, 'incomplete' archive paths)
 **/
static bool playlist_path_equal(const char *real_path,
      const char *entry_path, const playlist_config_t *config)
{
   bool real_path_is_compressed;
   bool entry_real_path_is_compressed;
   char entry_real_path[PATH_MAX_LENGTH];

   /* Sanity check */
   if (   (!real_path || !*real_path)
       || (!entry_path || !*entry_path)
       || !config)
      return false;

   /* Get entry 'real' path */
   strlcpy(entry_real_path, entry_path, sizeof(entry_real_path));
   playlist_resolve_path(PLAYLIST_LOAD, false,
         entry_real_path, sizeof(entry_real_path));
   path_resolve_realpath(entry_real_path, sizeof(entry_real_path), true);

   if (!*entry_real_path)
      return false;

   /* First pass comparison */
#ifdef _WIN32
   /* Handle case-insensitive operating systems*/
   if (string_is_equal_noncase(real_path, entry_real_path))
      return true;
#else
   if (string_is_equal(real_path, entry_real_path))
      return true;
#endif

#ifdef RARCH_INTERNAL
   /* If fuzzy matching is disabled, we can give up now */
   if (!config->fuzzy_archive_match)
      return false;
#endif

   /* If we reach this point, we have to work
    * harder...
    * Need to handle a rather awkward archive file
    * case where:
    * - playlist path contains a properly formatted
    *   [archive_path][delimiter][rom_file]
    * - search path is just [archive_path]
    * ...or vice versa.
    * This pretty much always happens when a playlist
    * is generated via scan content (which handles the
    * archive paths correctly), but the user subsequently
    * loads an archive file via the command line or some
    * external launcher (where the [delimiter][rom_file]
    * part is almost always omitted) */
   real_path_is_compressed           = path_is_compressed_file(real_path);
   entry_real_path_is_compressed     = path_is_compressed_file(entry_real_path);

   if (   (real_path_is_compressed  && !entry_real_path_is_compressed)
       || (!real_path_is_compressed &&  entry_real_path_is_compressed))
   {
      const char *compressed_path_a  = real_path_is_compressed ? real_path       : entry_real_path;
      const char *full_path          = real_path_is_compressed ? entry_real_path : real_path;
      const char *delim              = path_get_archive_delim(full_path);

      if (delim)
      {
         char compressed_path_b[PATH_MAX_LENGTH];
         size_t _len = (1 + delim - full_path);
         strlcpy(compressed_path_b, full_path,
               (  _len < PATH_MAX_LENGTH 
                ? _len : PATH_MAX_LENGTH) * sizeof(char));
#ifdef _WIN32
         /* Handle case-insensitive operating systems*/
         if (string_is_equal_noncase(compressed_path_a, compressed_path_b))
            return true;
#else
         if (string_is_equal(compressed_path_a, compressed_path_b))
            return true;
#endif
      }
   }

   return false;
}

/**
 * playlist_path_matches_entry:
 * @path_id           : Path identity, containing 'real' path,
 *                      hash and archive status information
 * @entry             : Playlist entry to compare with path_id
 *
 * Returns 'true' if 'path_id' matches path information
 * contained in specified 'entry'. Will update path_id
 * cache inside specified 'entry', if not already present.
 **/
/* Compares two content path IDs under the playlist's matching rules:
 * exact real-path equality first (case-insensitive on
 * case-insensitive operating systems), then - when fuzzy archive
 * matching is enabled - the bare-archive vs inside-archive
 * equivalence on the parent archive path.  Symmetric in its
 * arguments. */
static bool playlist_path_ids_match(const playlist_path_id_t *a,
      const playlist_path_id_t *b, const playlist_config_t *config)
{
   /* Ensure we have valid real_path strings */
   if (   (!a->real_path || !*a->real_path)
       || (!b->real_path || !*b->real_path))
      return false;

   /* First pass comparison */
   if (a->real_path_hash == b->real_path_hash)
   {
#ifdef _WIN32
      /* Handle case-insensitive operating systems*/
      if (string_is_equal_noncase(a->real_path, b->real_path))
         return true;
#else
      if (string_is_equal(a->real_path, b->real_path))
         return true;
#endif
   }

#ifdef RARCH_INTERNAL
   /* If fuzzy matching is disabled, we can give up now */
   if (!config->fuzzy_archive_match)
      return false;
#endif

   /* If we reach this point, we have to work
    * harder...
    * Need to handle a rather awkward archive file
    * case where:
    * - playlist path contains a properly formatted
    *   [archive_path][delimiter][rom_file]
    * - search path is just [archive_path]
    * ...or vice versa.
    * This pretty much always happens when a playlist
    * is generated via scan content (which handles the
    * archive paths correctly), but the user subsequently
    * loads an archive file via the command line or some
    * external launcher (where the [delimiter][rom_file]
    * part is almost always omitted) */
   if (   ((a->is_archive && !a->is_in_archive) && b->is_in_archive)
       || ((b->is_archive && !b->is_in_archive) && a->is_in_archive))
   {
      /* Ensure we have valid parent archive path
       * strings */
      if (   (!a->archive_path || !*a->archive_path)
          || (!b->archive_path || !*b->archive_path))
         return false;

      if (a->archive_path_hash == b->archive_path_hash)
      {
         size_t a_len = playlist_path_archive_length(a->archive_path);
         size_t b_len = playlist_path_archive_length(b->archive_path);
         if (a_len != b_len)
            return false;
#ifdef _WIN32
         if (strncasecmp(a->archive_path, b->archive_path, a_len) == 0)
            return true;
#else
         if (strncmp(a->archive_path, b->archive_path, a_len) == 0)
            return true;
#endif
      }
   }

   return false;
}

static bool playlist_path_matches_entry(playlist_path_id_t *path_id,
      struct playlist_entry *entry, const playlist_config_t *config)
{
   /* Sanity check */
   if (!path_id || !entry || !config)
      return false;

   /* Check whether entry contains a path ID cache */
   if (!entry->path_id)
   {
      if (!(entry->path_id = playlist_path_id_init(entry->path, NULL)))
         return false;
   }

   return playlist_path_ids_match(path_id, entry->path_id, config);
}

/**
 * playlist_core_path_equal:
 * @real_core_path  : 'Real' search path, generated by path_resolve_realpath()
 * @entry_core_path : Existing playlist entry 'core path' value
 * @config          : Playlist config parameters
 *
 * Returns 'true' if real_core_path matches entry_core_path
 * (Taking into account relative paths, case insensitive
 * filesystems)
 **/
static bool playlist_core_path_equal(const char *real_core_path,
      const char *entry_core_path, const playlist_config_t *config)
{
   char entry_real_core_path[PATH_MAX_LENGTH];

   /* Sanity check */
   if (     (!real_core_path || !*real_core_path)
         || (!entry_core_path || !*entry_core_path))
      return false;

   /* Get entry 'real' core path */
   strlcpy(entry_real_core_path, entry_core_path, sizeof(entry_real_core_path));
   if (   !string_is_equal(entry_real_core_path, FILE_PATH_DETECT)
       && !string_is_equal(entry_real_core_path, FILE_PATH_BUILTIN))
      playlist_resolve_path(PLAYLIST_SAVE, true, entry_real_core_path,
            sizeof(entry_real_core_path));

   if (*entry_real_core_path)
   {
#ifdef _WIN32
      /* Handle case-insensitive operating systems*/
      if (string_is_equal_noncase(real_core_path, entry_real_core_path))
         return true;
#else
      if (string_is_equal(real_core_path, entry_real_core_path))
         return true;
#endif
      if (     *config->base_content_directory
            && core_info_core_file_id_is_equal(real_core_path, entry_core_path))
         return true;
   }

   return false;
}

/* Room for @n entries from the first, at the back of what is
 * allocated; the entries stay where they are relative to it. false
 * when out of memory, the entries untouched. */
static bool playlist_entries_fit(playlist_t *playlist, size_t n)
{
   size_t head = playlist->entries
      ? (size_t)(playlist->entries - playlist->entries_mem) : 0;
   size_t cap;
   struct playlist_entry *mem;
   if (head + n <= playlist->entries_cap)
      return true;
   cap = playlist->entries_cap * 2;
   if (cap < head + n)
      cap = head + n;
   if (cap < 16)
      cap = 16;
   if (cap > (size_t)-1 / sizeof(*mem))
      return false;
   if (!(mem = (struct playlist_entry*)realloc(playlist->entries_mem,
               cap * sizeof(*mem))))
      return false;
   playlist->entries_mem = mem;
   playlist->entries     = mem + head;
   playlist->entries_cap = cap;
   return true;
}

/* An entry string the playlist read from its file lies in its store
 * and goes with it; any other is the entry's own allocation */
static void playlist_str_free(const playlist_t *playlist, char *s)
{
   if (s && !(playlist && menu_string_store_has(playlist->strings, s)))
      free(s);
}

/* Copy into the playlist store, with an entry-owned fallback on failure.
 * Reads size a lazy store from the file. Batch pushes prepare a bounded
 * store before copying their fields. */
/* @s[@len] is its terminator */
static char *playlist_str_read_len(playlist_t *playlist, const char *s,
      size_t len)
{
   char *out;
   if (!playlist->strings)
      playlist->strings = menu_string_store_new((size_t)(
            playlist->file_size > 0 && playlist->file_size < (1 << 20)
            ? playlist->file_size : (1 << 20)));
   if ((out = menu_string_store_dup_len(playlist->strings, s, len)))
      return out;
   playlist->flags |= CNT_PLAYLIST_FLG_STRINGS_SET;
   return strdup(s);
}

static char *playlist_str_read(playlist_t *playlist, const char *s)
{
   return playlist_str_read_len(playlist, s, strlen(s));
}

static void playlist_free_entry(const playlist_t *playlist,
      struct playlist_entry *entry);

/* Room for a new first entry: what is before the first where there is
 * some, else the entries moved into an allocation with as much room
 * again before them, so a run of pushes to the front moves each entry a
 * bounded number of times. false when out of memory, the entries
 * untouched. */
static bool playlist_entries_room_front(playlist_t *playlist)
{
   size_t len = playlist->entries_len;
   size_t back, front, cap;
   struct playlist_entry *mem;
   if (playlist->entries && playlist->entries > playlist->entries_mem)
      return true;
   back  = playlist->entries
      ? playlist->entries_cap - len : 0; /* no room before: first is mem */
   front = len < 8 ? 8 : len;
   if (     len   > ((size_t)-1 / sizeof(*mem)) / 4
         || back  > ((size_t)-1 / sizeof(*mem)) / 4)
      return false;
   cap   = front + len + back;
   if (!(mem = (struct playlist_entry*)malloc(cap * sizeof(*mem))))
      return false;
   if (len)
      memcpy(mem + front, playlist->entries, len * sizeof(*mem));
   free(playlist->entries_mem);
   playlist->entries_mem = mem;
   playlist->entries     = mem + front;
   playlist->entries_cap = cap;
   return true;
}

/* A new first entry, its slot as the allocation had it; at capacity the
 * last entry makes way. Full, it cannot fail: with no room to be had the
 * entries move up one over the last. false when out of memory, the
 * entries untouched. */
static bool playlist_entries_push_front(playlist_t *playlist)
{
   size_t len  = playlist->entries_len;
   bool   full = len && len >= playlist->config.capacity;
   if (!playlist_entries_room_front(playlist))
   {
      if (!full)
         return false;
      playlist_free_entry(playlist, &playlist->entries[len - 1]);
      memmove(playlist->entries + 1, playlist->entries,
            (len - 1) * sizeof(*playlist->entries));
      return true;
   }
   if (full)
   {
      playlist_free_entry(playlist, &playlist->entries[len - 1]);
      playlist->entries_len--;
   }
   playlist->entries--;
   playlist->entries_len++;
   return true;
}

uint32_t playlist_get_size(playlist_t *playlist)
{
   if (!playlist)
      return 0;
   return (uint32_t)playlist->entries_len;
}

char *playlist_get_conf_path(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return playlist->config.path;
}

/**
 * playlist_get_index:
 * @playlist            : Playlist handle.
 * @idx                 : Index of playlist entry.
 * @path                : Path of playlist entry.
 * @core_path           : Core path of playlist entry.
 * @core_name           : Core name of playlist entry.
 *
 * Gets values of playlist index:
 **/
void playlist_get_index(playlist_t *playlist,
      size_t idx,
      const struct playlist_entry **entry)
{
   if (!playlist || !entry || (idx >= playlist->entries_len))
      return;

   *entry = &playlist->entries[idx];
}

static void playlist_entry_free_extras(struct playlist_entry *entry)
{
   if (entry->subsystem_roms)
      free(entry->subsystem_roms);
   if (entry->path_id)
      playlist_path_id_free(entry->path_id);
}

enum { PLAYLIST_ENTRY_STRINGS = 10 };

/* Keep one block per field through a bulk release. A path and a shared
 * core name can be in different blocks for thousands of rows. */
static void playlist_entry_release(const playlist_t *playlist,
      struct playlist_entry *entry, const struct menu_string_store_block **hint)
{
   char *strings[PLAYLIST_ENTRY_STRINGS];
   unsigned i;

   strings[0] = entry->path;
   strings[1] = entry->label;
   strings[2] = entry->core_path;
   strings[3] = entry->core_name;
   strings[4] = entry->db_name;
   strings[5] = entry->crc32;
   strings[6] = entry->subsystem_ident;
   strings[7] = entry->subsystem_name;
   strings[8] = entry->runtime_str;
   strings[9] = entry->last_played_str;

   for (i = 0; i < ARRAY_SIZE(strings); i++)
   {
      char *str = strings[i];
      if (!str)
         continue;
      if (!hint)
         playlist_str_free(playlist, str);
      else if (!menu_string_store_has_cached(playlist->strings, str, &hint[i]))
         free(str);
   }
   playlist_entry_free_extras(entry);
}

static void playlist_free_entry(const playlist_t *playlist,
      struct playlist_entry *entry)
{
   if (!entry)
      return;
   playlist_entry_release(playlist, entry, NULL);
   entry->path               = NULL;
   entry->label              = NULL;
   entry->core_path          = NULL;
   entry->core_name          = NULL;
   entry->db_name            = NULL;
   entry->crc32              = NULL;
   entry->subsystem_ident    = NULL;
   entry->subsystem_name     = NULL;
   entry->runtime_str        = NULL;
   entry->last_played_str    = NULL;
   entry->subsystem_roms     = NULL;
   entry->path_id            = NULL;
   PLAYLIST_SET_ENTRY_SLOT(entry, 0);
   PLAYLIST_SET_RUNTIME_STATUS(entry, PLAYLIST_RUNTIME_UNKNOWN);
   PLAYLIST_SET_RUNTIME_HOURS(entry, 0);
   PLAYLIST_SET_RUNTIME_MINUTES(entry, 0);
   PLAYLIST_SET_RUNTIME_SECONDS(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_YEAR(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_MONTH(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_DAY(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_HOUR(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_MINUTE(entry, 0);
   PLAYLIST_SET_LAST_PLAYED_SECOND(entry, 0);
}

/**
 * playlist_delete_index:
 * @playlist            : Playlist handle.
 * @idx                 : Index of playlist entry.
 *
 * Delete the entry at the index:
 **/
void playlist_delete_index(playlist_t *playlist,
      size_t idx)
{
   size_t _len;
   struct playlist_entry *entry_to_delete;

   if (!playlist)
      return;

   _len = playlist->entries_len;
   if (idx >= _len)
      return;

   /* Free unwanted entry */
   entry_to_delete = (struct playlist_entry *)(playlist->entries + idx);
   if (entry_to_delete)
      playlist_free_entry(playlist, entry_to_delete);

   /* Shift remaining entries to fill the gap */
   memmove(playlist->entries + idx, playlist->entries + idx + 1,
         (_len - 1 - idx) * sizeof(struct playlist_entry));

   playlist->entries_len = _len - 1;

   playlist->flags |= CNT_PLAYLIST_FLG_MOD;
}

void playlist_delete_marked(playlist_t *playlist, const uint8_t *marks)
{
   const struct menu_string_store_block *hint[PLAYLIST_ENTRY_STRINGS] = {NULL};
   size_t i, write_idx;
   size_t _len;
   bool pooled;

   if (!playlist || !marks)
      return;

   pooled = playlist->strings && !(playlist->flags & CNT_PLAYLIST_FLG_STRINGS_SET);
   _len = playlist->entries_len;
   for (i = 0, write_idx = 0; i < _len; i++)
   {
      if (marks[i])
      {
         if (pooled)
            playlist_entry_free_extras(&playlist->entries[i]);
         else
            playlist_entry_release(playlist, &playlist->entries[i], hint);
         continue;
      }
      if (write_idx != i)
         playlist->entries[write_idx] = playlist->entries[i];
      write_idx++;
   }

   if (write_idx != _len)
   {
      playlist->entries_len = write_idx;
      playlist->flags      |= CNT_PLAYLIST_FLG_MOD;
   }
}

/**
 * playlist_delete_by_path:
 * @playlist            : Playlist handle.
 * @search_path         : Content path.
 *
 * Deletes all entries with content path
 * matching 'search_path'
 **/
void playlist_delete_by_path(playlist_t *playlist,
      const char *search_path)
{
   playlist_path_id_t path_id;
   char real_path[PATH_MAX_LENGTH];
   size_t i, write_idx;
   size_t _len;
   bool deleted_any            = false;

   if (!playlist || (!search_path || !*search_path))
      return;

   playlist_path_id_view(search_path, &path_id, real_path);

   _len = playlist->entries_len;

   /* Two-pointer compaction: iterate once, free matching
    * entries and shift non-matching ones down in place */
   for (i = 0, write_idx = 0; i < _len; i++)
   {
      if (playlist_path_matches_entry(&path_id,
            &playlist->entries[i], &playlist->config))
      {
         /* Free the matching entry */
         playlist_free_entry(playlist, &playlist->entries[i]);
         deleted_any = true;
         continue;
      }

      /* Keep this entry — shift down if needed */
      if (write_idx != i)
         playlist->entries[write_idx] = playlist->entries[i];
      write_idx++;
   }

   if (deleted_any)
   {
      playlist->entries_len = write_idx;
      playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_get_index_by_path(playlist_t *playlist,
      const char *search_path,
      const struct playlist_entry **entry)
{
   playlist_path_id_t path_id;
   char real_path[PATH_MAX_LENGTH];
   size_t i, _len;

   if (!playlist || !entry || (!search_path || !*search_path))
      return;

   playlist_path_id_view(search_path, &path_id, real_path);

   for (i = 0, _len = playlist->entries_len; i < _len; i++)
   {
      if (!playlist_path_matches_entry(&path_id,
            &playlist->entries[i], &playlist->config))
         continue;

      *entry = &playlist->entries[i];
      break;
   }
}

bool playlist_entry_exists(playlist_t *playlist,
      const char *path)
{
   const struct playlist_entry *entry = NULL;
   playlist_get_index_by_path(playlist, path, &entry);
   return entry != NULL;
}

/* ============================================================
 * Content path dedup index
 *
 * Open-addressing hash table over content path IDs, answering
 * playlist_entry_exists() queries in O(1) expected time.  Any two
 * path IDs that playlist_path_ids_match() accepts share at least
 * one hash value between their {real, archive} pairs: an exact
 * match implies equal real-path hashes, and the fuzzy bare-archive
 * vs inside-archive match implies equal parent-archive hashes,
 * where a bare archive's archive hash equals its real hash.
 * Indexing every ID under both of its hashes and probing under
 * both of the query's hashes therefore yields a candidate superset,
 * and each candidate is verified with playlist_path_ids_match()
 * itself - the index can never change an answer, only the cost.
 *
 * The index retains every path ID it stores, independently of
 * playlist entries. Scan-created IDs use bounded blocks, released
 * when their last ID and the allocating index have let go.
 * Any allocation failure degrades the index permanently: queries fall back to the linear
 * playlist_entry_exists() scan and stay correct.
 * ============================================================ */

typedef struct
{
   uint32_t hash; /* cached low 31 bits, plus the owning-slot marker */
   playlist_path_id_t *pid;   /* NULL = empty slot */
} playlist_dedup_slot_t;

struct playlist_dedup
{
   playlist_dedup_slot_t *table;   /* power-of-two slot count */
   playlist_path_id_block_t *id_block;
   size_t table_cap;
   size_t table_used;
   size_t seed_pos;                /* next entry index to seed */
   /* The ID the last playlist_dedup_check_add() stored, and the path
    * it was made from, for playlist_push_unchecked_dedup() */
   const playlist_path_id_t *last_added;
   const char *last_path;
   bool seeded;
   bool degraded;
};

static void playlist_dedup_degrade(playlist_dedup_t *dedup)
{
   size_t i;
   /* Borrowing archive slots may outlive their ID during this loop. */
   for (i = 0; i < dedup->table_cap; i++)
      if (dedup->table[i].hash & PLAYLIST_DEDUP_SLOT_OWNER)
         playlist_path_id_free(dedup->table[i].pid);
   free(dedup->table);
   playlist_path_id_block_free(dedup->id_block);
   dedup->id_block   = NULL;
   dedup->table      = NULL;
   dedup->table_cap  = 0;
   dedup->table_used = 0;
   dedup->last_added = NULL;
   dedup->last_path  = NULL;
   dedup->degraded   = true;
}

/* Places @pid into the table under @hash; assumes capacity headroom
 * was already ensured. */
static void playlist_dedup_place(playlist_dedup_slot_t *table,
      size_t cap, uint32_t hash, playlist_path_id_t *pid, bool owner)
{
   size_t idx = (size_t)hash & (cap - 1);
   while (table[idx].pid)
      idx = (idx + 1) & (cap - 1);
   table[idx].hash = (hash & PLAYLIST_DEDUP_SLOT_HASH)
      | (owner ? PLAYLIST_DEDUP_SLOT_OWNER : 0);
   table[idx].pid  = pid;
}

/* True when @pid indexes under two distinct hash values (a path
 * inside an archive: parent hash differs from the full hash). */
static bool playlist_dedup_two_hashes(const playlist_path_id_t *pid)
{
   return pid->is_in_archive
       && (pid->archive_path_hash != pid->real_path_hash);
}

/* Reserve slots at a load of at most 3/4, transferring ID ownership. */
static bool playlist_dedup_reserve(playlist_dedup_t *dedup, size_t required_slots)
{
   size_t new_cap, i;
   playlist_dedup_slot_t *grown;

   if (dedup->degraded)
      return false;
   if (required_slots <= dedup->table_cap - dedup->table_cap / 4)
      return true;

   new_cap = dedup->table_cap ? dedup->table_cap : 64;
   while (required_slots > new_cap - new_cap / 4)
   {
      if (new_cap > (size_t)-1 / 2)
         goto error;
      new_cap *= 2;
   }
   if (new_cap > (size_t)-1 / sizeof(*grown))
      goto error;
   if (!(grown = (playlist_dedup_slot_t*)calloc(new_cap, sizeof(*grown))))
      goto error;

   for (i = 0; i < dedup->table_cap; i++)
   {
      playlist_path_id_t *pid;
      if (!(dedup->table[i].hash & PLAYLIST_DEDUP_SLOT_OWNER))
         continue;
      pid = dedup->table[i].pid;
      playlist_dedup_place(grown, new_cap, pid->real_path_hash, pid, true);
      if (playlist_dedup_two_hashes(pid))
         playlist_dedup_place(grown, new_cap, pid->archive_path_hash, pid, false);
   }

   free(dedup->table);
   dedup->table     = grown;
   dedup->table_cap = new_cap;
   return true;

error:
   playlist_dedup_degrade(dedup);
   return false;
}

/* Takes ownership of @pid and indexes it under its hash(es).
 * On failure the index is degraded and @pid is freed. */
static bool playlist_dedup_insert(playlist_dedup_t *dedup,
      playlist_path_id_t *pid)
{
   /* IDs with no real path can never satisfy the matcher;
    * do not store them */
   if (!pid->real_path || !*pid->real_path)
   {
      playlist_path_id_free(pid);
      return false;
   }

   if (dedup->table_used > (size_t)-1 - 2)
   {
      playlist_dedup_degrade(dedup);
      playlist_path_id_free(pid);
      return false;
   }
   if (!playlist_dedup_reserve(dedup, dedup->table_used + 2))
   {
      playlist_path_id_free(pid);
      return false;
   }

   playlist_dedup_place(dedup->table, dedup->table_cap,
         pid->real_path_hash, pid, true);
   dedup->table_used++;
   if (playlist_dedup_two_hashes(pid))
   {
      playlist_dedup_place(dedup->table, dedup->table_cap,
            pid->archive_path_hash, pid, false);
      dedup->table_used++;
   }
   return true;
}

/* Probes the chain of @hash for a stored ID matching @probe. */
static bool playlist_dedup_probe_hash(playlist_dedup_t *dedup,
      const playlist_path_id_t *probe, uint32_t hash,
      const playlist_config_t *config)
{
   size_t idx = (size_t)hash & (dedup->table_cap - 1);
   while (dedup->table[idx].pid)
   {
      if (   (dedup->table[idx].hash & PLAYLIST_DEDUP_SLOT_HASH)
            == (hash & PLAYLIST_DEDUP_SLOT_HASH)
          && playlist_path_ids_match(probe, dedup->table[idx].pid, config))
         return true;
      idx = (idx + 1) & (dedup->table_cap - 1);
   }
   return false;
}

static bool playlist_dedup_lookup(playlist_dedup_t *dedup,
      const playlist_path_id_t *probe, const playlist_config_t *config)
{
   if (!dedup->table_cap)
      return false;
   if (playlist_dedup_probe_hash(dedup, probe,
         probe->real_path_hash, config))
      return true;
   if (playlist_dedup_two_hashes(probe))
      return playlist_dedup_probe_hash(dedup, probe,
            probe->archive_path_hash, config);
   return false;
}

playlist_dedup_t *playlist_dedup_init(void)
{
   return (playlist_dedup_t*)calloc(1, sizeof(playlist_dedup_t));
}

bool playlist_dedup_seed_step(playlist_dedup_t *dedup,
      playlist_t *playlist,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   size_t _len;
   bool progressed = false;

   if (!dedup || dedup->seeded || dedup->degraded)
      return true;
   if (!playlist)
   {
      dedup->seeded = true;
      return true;
   }

   _len = playlist->entries_len;
   if (!dedup->seed_pos && !dedup->table_cap && _len)
   {
      if (_len == (size_t)-1)
      {
         playlist_dedup_degrade(dedup);
         return true;
      }
      if (!playlist_dedup_reserve(dedup, _len + 1))
         return true;
   }
   while (dedup->seed_pos < _len)
   {
      playlist_path_id_t *pid;
      struct playlist_entry *entry;

      /* Guarantee forward progress: seed at least one entry per
       * call before consulting the budget */
      if (progressed && budget_cb && !budget_cb(userdata))
         return false;

      entry = &playlist->entries[dedup->seed_pos];
      if (entry->path_id)
         pid = playlist_path_id_retain(entry->path_id);
      else
         pid = playlist_path_id_init(entry->path, &dedup->id_block);
      if (!pid)
      {
         playlist_dedup_degrade(dedup);
         return true;
      }
      playlist_dedup_insert(dedup, pid);
      if (dedup->degraded)
         return true;

      dedup->seed_pos++;
      progressed = true;
   }

   dedup->seeded = true;
   return true;
}

bool playlist_dedup_check_add(playlist_dedup_t *dedup,
      playlist_t *playlist, const char *path, bool will_add)
{
   playlist_path_id_t view;
   char real_path[PATH_MAX_LENGTH];
   bool found                  = false;

   if (!playlist || (!path || !*path))
      return false;

   if (!dedup || dedup->degraded)
      return playlist_entry_exists(playlist, path);

   dedup->last_added = NULL;
   dedup->last_path  = NULL;

   playlist_path_id_view(path, &view, real_path);
   found = playlist_dedup_lookup(dedup, &view, &playlist->config);

   if (!found && will_add)
   {
      playlist_path_id_t *path_id = playlist_path_id_dup(&view, &dedup->id_block);
      if (!path_id)
      {
         playlist_dedup_degrade(dedup);
         return false;
      }
      /* consumes path_id */
      if (playlist_dedup_insert(dedup, path_id) && !dedup->degraded)
      {
         dedup->last_added = path_id;
         dedup->last_path  = path;
      }
   }

   return found;
}

void playlist_dedup_free(playlist_dedup_t *dedup)
{
   if (!dedup)
      return;
   playlist_dedup_degrade(dedup);
   free(dedup);
}

/**
 * playlist_entry_replace_str:
 * @dst              : field holding the string the entry currently owns
 * @src              : replacement, copied
 *
 * Replaces an entry's string with a copy of @src, keeping what was
 * there if the copy cannot be made. Freeing first and assigning the
 * result of strdup() gets the order backwards: under memory pressure
 * the field is left NULL and the entry is marked modified, so a
 * complete entry becomes an incomplete one and the next write puts that
 * on disk.
 *
 * Returns: true when the field now holds a copy of @src.
 **/
static bool playlist_entry_replace_str(playlist_t *playlist,
      char **dst, const char *src)
{
   char *replacement = strdup(src);

   if (!replacement)
      return false;

   playlist->flags |= CNT_PLAYLIST_FLG_STRINGS_SET;
   /* One read from the file stays in the store until it goes */
   playlist_str_free(playlist, *dst);
   *dst = replacement;

   return true;
}

void playlist_update(playlist_t *playlist, size_t idx,
      const struct playlist_entry *update_entry)
{
   struct playlist_entry *entry = NULL;

   if (!playlist || idx >= playlist->entries_len)
      return;

   entry            = &playlist->entries[idx];

   if (update_entry->path && (update_entry->path != entry->path))
   {
      if (playlist_entry_replace_str(playlist, &entry->path, update_entry->path))
      {
         /* The id describes the path that was just replaced. It is
          * dropped only where the replacement landed; a path left as it
          * was keeps the id that matches it. */
         if (entry->path_id)
         {
            playlist_path_id_free(entry->path_id);
            entry->path_id  = NULL;
         }

         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
      }
   }

   if (update_entry->label && (update_entry->label != entry->label))
   {
      if (playlist_entry_replace_str(playlist, &entry->label, update_entry->label))
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->core_path && (update_entry->core_path != entry->core_path))
   {
      if (playlist_entry_replace_str(playlist, &entry->core_path, update_entry->core_path))
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->core_name && (update_entry->core_name != entry->core_name))
   {
      if (playlist_entry_replace_str(playlist, &entry->core_name, update_entry->core_name))
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->db_name && (update_entry->db_name != entry->db_name))
   {
      if (playlist_entry_replace_str(playlist, &entry->db_name, update_entry->db_name))
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->crc32 && (update_entry->crc32 != entry->crc32))
   {
      if (playlist_entry_replace_str(playlist, &entry->crc32, update_entry->crc32))
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_update_runtime(playlist_t *playlist, size_t idx,
      const struct playlist_entry *update_entry,
      bool register_update)
{
   struct playlist_entry *entry = NULL;

   if (!playlist || idx >= playlist->entries_len)
      return;

   entry            = &playlist->entries[idx];

   if (update_entry->path && (update_entry->path != entry->path))
   {
      if (playlist_entry_replace_str(playlist, &entry->path, update_entry->path))
      {
         if (entry->path_id)
         {
            playlist_path_id_free(entry->path_id);
            entry->path_id  = NULL;
         }

         if (register_update)
            playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
      }
   }

   if (update_entry->core_path && (update_entry->core_path != entry->core_path))
   {
      if (playlist_entry_replace_str(playlist, &entry->core_path, update_entry->core_path)
            && register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_RUNTIME_STATUS(update_entry) != PLAYLIST_RUNTIME_STATUS(entry))
   {
      PLAYLIST_SET_RUNTIME_STATUS(entry, PLAYLIST_RUNTIME_STATUS(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_RUNTIME_HOURS(update_entry) != PLAYLIST_RUNTIME_HOURS(entry))
   {
      PLAYLIST_SET_RUNTIME_HOURS(entry, PLAYLIST_RUNTIME_HOURS(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_RUNTIME_MINUTES(update_entry) != PLAYLIST_RUNTIME_MINUTES(entry))
   {
      PLAYLIST_SET_RUNTIME_MINUTES(entry, PLAYLIST_RUNTIME_MINUTES(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_RUNTIME_SECONDS(update_entry) != PLAYLIST_RUNTIME_SECONDS(entry))
   {
      PLAYLIST_SET_RUNTIME_SECONDS(entry, PLAYLIST_RUNTIME_SECONDS(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_YEAR(update_entry) != PLAYLIST_LAST_PLAYED_YEAR(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_YEAR(entry, PLAYLIST_LAST_PLAYED_YEAR(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_MONTH(update_entry) != PLAYLIST_LAST_PLAYED_MONTH(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_MONTH(entry, PLAYLIST_LAST_PLAYED_MONTH(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_DAY(update_entry) != PLAYLIST_LAST_PLAYED_DAY(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_DAY(entry, PLAYLIST_LAST_PLAYED_DAY(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_HOUR(update_entry) != PLAYLIST_LAST_PLAYED_HOUR(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_HOUR(entry, PLAYLIST_LAST_PLAYED_HOUR(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_MINUTE(update_entry) != PLAYLIST_LAST_PLAYED_MINUTE(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_MINUTE(entry, PLAYLIST_LAST_PLAYED_MINUTE(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (PLAYLIST_LAST_PLAYED_SECOND(update_entry) != PLAYLIST_LAST_PLAYED_SECOND(entry))
   {
      PLAYLIST_SET_LAST_PLAYED_SECOND(entry, PLAYLIST_LAST_PLAYED_SECOND(update_entry));
      if (register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->runtime_str && (update_entry->runtime_str != entry->runtime_str))
   {
      if (playlist_entry_replace_str(playlist, &entry->runtime_str, update_entry->runtime_str)
            && register_update)
         playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   }

   if (update_entry->last_played_str && (update_entry->last_played_str != entry->last_played_str))
   {
      if (playlist_entry_replace_str(playlist, &entry->last_played_str,
               update_entry->last_played_str)
            && register_update)
         playlist->flags    |= CNT_PLAYLIST_FLG_MOD;
   }
}

bool playlist_push_runtime(playlist_t *playlist,
      const struct playlist_entry *entry)
{
   playlist_path_id_t *path_id = NULL;
   char *new_path              = NULL;
   char *new_core_path         = NULL;
   char *new_runtime_str       = NULL;
   char *new_last_played_str   = NULL;
   size_t i, _len;
   char real_core_path[PATH_MAX_LENGTH];

   if (!playlist || !entry)
      goto error;

   if (!entry->core_path || !*entry->core_path)
   {
      RARCH_ERR("[Playlist] Cannot push NULL or empty core path into the playlist.\n");
      goto error;
   }

   /* Get path ID */
   if (!(path_id = playlist_path_id_init(entry->path, NULL)))
      goto error;

   /* Get 'real' core path */
   strlcpy(real_core_path, entry->core_path, sizeof(real_core_path));
   if (   !string_is_equal(real_core_path, FILE_PATH_DETECT)
       && !string_is_equal(real_core_path, FILE_PATH_BUILTIN))
      playlist_resolve_path(PLAYLIST_SAVE, true, real_core_path,
             sizeof(real_core_path));

   if (!*real_core_path)
   {
      RARCH_ERR("[Playlist] Cannot push NULL or empty core path into the playlist.\n");
      goto error;
   }

   _len = playlist->entries_len;
   for (i = 0; i < _len; i++)
   {
      struct playlist_entry tmp;
      bool equal_path  = ((!path_id->real_path || !*path_id->real_path)
            && (!playlist->entries[i].path || *playlist->entries[i].path));

      equal_path       = equal_path || playlist_path_matches_entry(
            path_id, &playlist->entries[i], &playlist->config);

      if (!equal_path)
         continue;

      /* Core name can have changed while still being the same core.
       * Differentiate based on the core path only. */
      if (!playlist_core_path_equal(real_core_path, playlist->entries[i].core_path, &playlist->config))
         continue;

      /* If top entry, we don't want to push a new entry since
       * the top and the entry to be pushed are the same. */
      if (i == 0)
         goto error;

      /* Seen it before, bump to top. */
      tmp = playlist->entries[i];
      memmove(playlist->entries + 1, playlist->entries,
            i * sizeof(struct playlist_entry));
      playlist->entries[0] = tmp;

      goto success;
   }

   if (playlist->config.capacity == 0)
      goto error;

   /* Everything the new entry owns is made before anything is moved:
    * an allocation that fails then leaves the playlist as it was,
    * rather than a shifted list with a half-built entry on top. */
   if (path_id->real_path && *path_id->real_path)
   {
      if (!(new_path = strdup(path_id->real_path)))
         goto error;
   }
   if (!(new_core_path = strdup(real_core_path)))
      goto error;
   if (entry->runtime_str && *entry->runtime_str)
   {
      if (!(new_runtime_str = strdup(entry->runtime_str)))
         goto error;
   }
   if (entry->last_played_str && *entry->last_played_str)
   {
      if (!(new_last_played_str = strdup(entry->last_played_str)))
         goto error;
   }

   /* full, the last entry makes way */
   if (!playlist_entries_push_front(playlist))
      goto error; /* out of memory */

   memset(&playlist->entries[0], 0, sizeof(struct playlist_entry));

   playlist->flags                     |= CNT_PLAYLIST_FLG_STRINGS_SET;
   playlist->entries[0].path            = new_path;
   playlist->entries[0].path_id         = path_id;
   playlist->entries[0].core_path       = new_core_path;
   playlist->entries[0].runtime_str     = new_runtime_str;
   playlist->entries[0].last_played_str = new_last_played_str;
   path_id                              = NULL;

   PLAYLIST_SET_RUNTIME_STATUS(&playlist->entries[0],
         PLAYLIST_RUNTIME_STATUS(entry));
   PLAYLIST_SET_RUNTIME_HOURS(&playlist->entries[0], PLAYLIST_RUNTIME_HOURS(entry));
   PLAYLIST_SET_RUNTIME_MINUTES(&playlist->entries[0], PLAYLIST_RUNTIME_MINUTES(entry));
   PLAYLIST_SET_RUNTIME_SECONDS(&playlist->entries[0], PLAYLIST_RUNTIME_SECONDS(entry));
   PLAYLIST_SET_LAST_PLAYED_YEAR(&playlist->entries[0], PLAYLIST_LAST_PLAYED_YEAR(entry));
   PLAYLIST_SET_LAST_PLAYED_MONTH(&playlist->entries[0], PLAYLIST_LAST_PLAYED_MONTH(entry));
   PLAYLIST_SET_LAST_PLAYED_DAY(&playlist->entries[0], PLAYLIST_LAST_PLAYED_DAY(entry));
   PLAYLIST_SET_LAST_PLAYED_HOUR(&playlist->entries[0], PLAYLIST_LAST_PLAYED_HOUR(entry));
   PLAYLIST_SET_LAST_PLAYED_MINUTE(&playlist->entries[0], PLAYLIST_LAST_PLAYED_MINUTE(entry));
   PLAYLIST_SET_LAST_PLAYED_SECOND(&playlist->entries[0], PLAYLIST_LAST_PLAYED_SECOND(entry));

success:
   if (path_id)
      playlist_path_id_free(path_id);
   playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   return true;

error:
   free(new_path);
   free(new_core_path);
   free(new_runtime_str);
   free(new_last_played_str);
   if (path_id)
      playlist_path_id_free(path_id);
   return false;
}

void playlist_update_thumbnail_name_flag(playlist_t *playlist, size_t idx,
      enum playlist_thumbnail_name_flags thumbnail_flags)
{
   struct playlist_entry *entry = NULL;

   if (!playlist || idx >= playlist->entries_len)
      return;

   entry                   = &playlist->entries[idx];
   PLAYLIST_OR_THUMBNAIL_FLAGS(entry, thumbnail_flags);
}

enum playlist_thumbnail_name_flags playlist_get_curr_thumbnail_name_flag(playlist_t *playlist, size_t idx)
{
   struct playlist_entry *entry = NULL;
   if (!playlist || idx >= playlist->entries_len)
      return    PLAYLIST_THUMBNAIL_FLAG_NONE;
   entry = &playlist->entries[idx];
   return (enum playlist_thumbnail_name_flags)PLAYLIST_THUMBNAIL_FLAGS(entry);
}


enum playlist_thumbnail_name_flags playlist_get_next_thumbnail_name_flag(playlist_t *playlist, size_t idx)
{
   struct playlist_entry *entry = NULL;

   if (!playlist || idx >= playlist->entries_len)
      return    PLAYLIST_THUMBNAIL_FLAG_NONE;
   entry = (struct playlist_entry*)&playlist->entries[idx];

   if (PLAYLIST_THUMBNAIL_FLAGS(entry) & PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME)
            return PLAYLIST_THUMBNAIL_FLAG_NONE;
   if (PLAYLIST_THUMBNAIL_FLAGS(entry) & PLAYLIST_THUMBNAIL_FLAG_STD_NAME)
            return PLAYLIST_THUMBNAIL_FLAG_SHORT_NAME;
   if (PLAYLIST_THUMBNAIL_FLAGS(entry) & PLAYLIST_THUMBNAIL_FLAG_FULL_NAME)
            return PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
   /* Special case: only one entry in playlist, only one query is possible
    * as flag swapping relies on going back and forth among entries
    * so just use the most likely version here */
   if (idx == 0 && playlist->entries_len == 1)
            return PLAYLIST_THUMBNAIL_FLAG_STD_NAME;
   return PLAYLIST_THUMBNAIL_FLAG_FULL_NAME;
}


/**
 * playlist_resolve_path:
 * @mode      : PLAYLIST_LOAD or PLAYLIST_SAVE
 * @is_core   : Set true if path to be resolved is a core file
 * @path      : The path to be modified
 *
 * Resolves the path of an item, such as the content path or path to the core, to a format
 * appropriate for saving or loading depending on the @mode parameter
 *
 * Can be platform specific. File paths for saving can be abbreviated to avoid saving absolute
 * paths, as the base directory (home or application dir) may change after each subsequent
 * install (iOS)
**/
void playlist_resolve_path(enum playlist_file_mode mode,
      bool is_core, char *s, size_t len)
{
   bool resolve_symlinks = true;

#if TARGET_OS_IPHONE
   char tmp[PATH_MAX_LENGTH];

   fill_pathname_expand_special(tmp, s, sizeof(tmp));
   /* This is probably safe for all platforms, it should end up being just a
    * lot of string copies without changing it */
   if (mode == PLAYLIST_LOAD)
      strlcpy(s, tmp, len);
   else
   {
      /* Try to expand the path to ensure that it gets saved correctly. The path
       * can be abbreviated if saving to a playlist from another playlist (ex:
       * content history to favorites). This is probably safe for all
       * platforms */
      path_resolve_realpath(tmp, sizeof(tmp), resolve_symlinks);
      /* iOS requries this because the full path can change after app update;
       * it's probably safe for all platforms... */
      fill_pathname_abbreviate_special(s, tmp, len);
   }
#else
   if (mode == PLAYLIST_LOAD)
      return;

#if defined(ANDROID)
   /* Can't resolve symlinks when dealing with cores
    * installed via play feature delivery, because the
    * source files have non-standard file names (which
    * will not be recognised by regular core handling
    * routines) */
   if (is_core)
      resolve_symlinks = !play_feature_delivery_enabled();
#endif

   path_resolve_realpath(s, len, resolve_symlinks);
#endif
}

/**
 * playlist_content_path_is_valid:
 * @path      : Content path
 *
 * Checks whether specified playlist content path
 * refers to an existent file. Handles all playlist
 * content path 'types' (i.e. can validate paths
 * referencing files inside archives).
 *
 * Returns true if file referenced by content
 * path exists on the host filesystem.
 **/
bool playlist_content_path_is_valid(const char *path)
{
#if TARGET_OS_IPHONE
   char expanded_path[PATH_MAX_LENGTH];
#endif
   /* Sanity check */
   if (!path || !*path)
      return false;
#if TARGET_OS_IPHONE
   fill_pathname_expand_special(expanded_path, path, sizeof(expanded_path));
   path = expanded_path;
#endif

   /* If content is inside an archive, special
    * handling is required... */
   if (path_contains_compressed_file(path))
   {
      char archive_path[PATH_MAX_LENGTH];
      const char *delim                  = path_get_archive_delim(path);
      size_t _len                        = 0;

      if (!delim)
         return false;

      /* Get path of 'parent' archive file */
      _len = (size_t)(1 + delim - path);
      if (_len < PATH_MAX_LENGTH)
         strlcpy(archive_path, path, _len * sizeof(char));
      else
         strlcpy(archive_path, path,
               PATH_MAX_LENGTH * sizeof(char));

      /* Check if archive itself exists */
      if (!path_is_valid(archive_path))
         return false;

      return file_archive_has_member(archive_path, delim + 1);
   }
   /* This is a 'normal' path - just check if
    * it's valid */
   return path_is_valid(path);
}

int playlist_content_path_presence(const char *path)
{
   int there;
   char archive_path[PATH_MAX_LENGTH];
   const char *delim;

   /* Most are there, and this is the one that can use what is known of
    * their folder */
   if (playlist_content_path_is_valid(path))
      return 1;
   if (!path || !path_is_share(path))
      return 0;
   if (     !path_contains_compressed_file(path)
         || !(delim = path_get_archive_delim(path)))
      return path_presence_soon(path);

   strlcpy(archive_path, path,
         (size_t)(delim - path) < sizeof(archive_path)
         ? (size_t)(1 + delim - path) : sizeof(archive_path));
   if ((there = path_presence_soon(archive_path)) <= 0)
      return there;
   /* It is there: does it not have the file, or was it cut short? */
   if (playlist_content_path_is_valid(path))
      return 1;
   return path_presence_soon(archive_path) > 0 ? 0 : -1;
}

/* Whether @dir, which ends in a slash, is one that drives and shares come
 * and go in: that one of them is missing there does not mean that it was
 * deleted. */
static bool playlist_dir_has_mounts(const char *dir)
{
   static const char *const names[] = {
      "media", "mnt", "run", "net", "Volumes", "storage", "media_rw"
   };
   unsigned level;
   const char *end    = dir + strlen(dir) - 1;
   const char *scheme = strstr(dir, "://");

   /* The root. Of a server, only what is in one of its shares. */
   if (end == dir)
      return true;
   if (scheme)
      return end <= scheme + 3 + strcspn(scheme + 3, "/\\");

   /* The folder itself, and one for each user in it */
   for (level = 0; level < 2 && end > dir; level++)
   {
      unsigned i;
      const char *name = end;
      while (name > dir && !PATH_CHAR_IS_SLASH(name[-1]))
         name--;
      for (i = 0; i < ARRAY_SIZE(names); i++)
         if (     strlen(names[i]) == (size_t)(end - name)
               && !strncmp(names[i], name, end - name))
            return true;
      end = name > dir ? name - 1 : dir;
   }
   return false;
}

/* What is in the folder of @s, which ends as its name begins: -1 when it
 * does not open, 0 when it is empty, 2 when @name is listed there, and 1
 * when it has something else. Without a @name the first one will do. */
static int playlist_look_in(const char *s, const char *name)
{
   int ret           = 0;
   struct RDIR *rdir = retro_opendir_include_hidden(s, true);

   if (!rdir)
      return -1;
   if (!retro_dirent_error(rdir))
   {
      while (ret < 2 && retro_readdir(rdir))
      {
         const char *found = retro_dirent_get_name(rdir);
         if (     !found || !*found
               || string_is_equal(found, ".")
               || string_is_equal(found, ".."))
            continue;
         ret = 1;
         if (!name)
            break;
         if (string_is_equal_noncase(found, name))
            ret = 2;
      }
   }
   retro_closedir(rdir);
   return ret;
}

bool playlist_content_is_gone(playlist_look_t *look, const char *path,
      const char *root)
{
   char *s, *last, *slash, *delim;
   int found;
   bool gone = false;

   if (!path || !*path)
      return true;
   if (!look->buf && !(look->buf = (char*)calloc(2, PATH_MAX_LENGTH)))
      return false;
   /* The path, and the folder looked in last, in a half each */
   s    = look->buf;
   last = s + PATH_MAX_LENGTH;
   strlcpy(s, path, PATH_MAX_LENGTH);
   if ((delim = (char*)path_get_archive_delim(s)))
   {
      *delim = '\0';
      /* The archive is there, without this file in it */
      if (path_is_valid(s))
         return true;
   }
   /* With backslashes alone it is a path of Windows, seen elsewhere */
   if (!(slash = find_last_slash(s)))
      return !strchr(s, '\\');
   slash[1] = '\0';

   /* Entries of a folder mostly follow each other */
   if (string_is_equal(s, last))
      return look->gone;
   strlcpy(last, s, PATH_MAX_LENGTH);

   if ((found = playlist_look_in(s, NULL)) >= 0)
      gone = found > 0;
   else
   {
      for (;;)
      {
         char name[NAME_MAX_LENGTH];
         /* The folder that does not open, and the one it is in */
         *slash   = '\0';
         if (!(slash = find_last_slash(s)))
            break;
         strlcpy(name, slash + 1, sizeof(name));
         slash[1] = '\0';
         if (!*name)
            break;
         /* Listed, it is a link to what is not there, or closed to us */
         if ((found = playlist_look_in(s, name)) >= 0)
         {
            gone = found == 1
               && (   (root && string_starts_with(s, root))
                   || !playlist_dir_has_mounts(s));
            break;
         }
      }
   }
   return (look->gone = gone);
}

/**
 * playlist_push:
 * @playlist           : Playlist handle.
 *
 * Push entry to top of playlist.
 **/
/* Shared validation preamble of playlist_push() and
 * playlist_push_unchecked(): checks the core path, builds the path
 * ID (returned to the caller, who owns it) when @path_id is not NULL,
 * resolves the real core
 * path into @real_core_path and derives the core name into
 * @core_name (which may point at @core_name_buf or at the entry's
 * own string).  Returns false, having freed nothing but its own
 * partial work, when the entry cannot legally be pushed. */
static bool playlist_push_prepare(playlist_t *playlist,
      const struct playlist_entry *entry,
      playlist_path_id_t **path_id,
      char *real_core_path, size_t real_core_path_size,
      char *core_name_buf, size_t core_name_buf_size,
      const char **core_name)
{
   if (path_id)
      *path_id = NULL;
   *core_name = entry ? entry->core_name : NULL;

   if (!playlist || !entry)
      return false;

   if (!entry->core_path || !*entry->core_path)
   {
      RARCH_ERR("[Playlist] Cannot push NULL or empty core path into the playlist.\n");
      return false;
   }

   /* Get path ID, unless the caller has it */
   if (path_id && !(*path_id = playlist_path_id_init(entry->path, NULL)))
      return false;

   /* Get 'real' core path */
   strlcpy(real_core_path, entry->core_path, real_core_path_size);
   if (   !string_is_equal(real_core_path, FILE_PATH_DETECT)
       && !string_is_equal(real_core_path, FILE_PATH_BUILTIN))
      playlist_resolve_path(PLAYLIST_SAVE, true, real_core_path,
             real_core_path_size);

   if (!*real_core_path)
   {
      RARCH_ERR("[Playlist] Cannot push NULL or empty core path into the playlist.\n");
      goto error;
   }

   if (!*core_name || !**core_name)
   {
      core_name_buf[0] = '\0';
      fill_pathname(core_name_buf, path_basename(real_core_path), "",
            core_name_buf_size);

      *core_name = core_name_buf;

      if (!*core_name || !**core_name)
      {
         RARCH_ERR("[Playlist] Cannot push NULL or empty core name into the playlist.\n");
         goto error;
      }
   }

   return true;

error:
   if (path_id)
   {
      playlist_path_id_free(*path_id);
      *path_id = NULL;
   }
   return false;
}

/* Appends @entry at the front of @playlist without searching for an
 * existing match.  @path_id ownership transfers to the new entry on
 * success and stays with the caller on failure.  Applies the
 * capacity policy (evicting the oldest entry when full) and marks
 * the playlist modified. */
static bool playlist_push_new_entry(playlist_t *playlist,
      const struct playlist_entry *entry,
      playlist_path_id_t *path_id,
      const char *real_core_path, const char *core_name, bool store_strings)
{
   struct playlist_entry staged;
   const char *sources[8];
   char **destinations[8];
   size_t i;
   bool use_store = false;

   if (playlist->config.capacity == 0)
      return false;
   memset(&staged, 0, sizeof(staged));
   if (entry->subsystem_roms &&
         !(staged.subsystem_roms = subsystem_paths_copy(entry->subsystem_roms)))
      return false;

   if (store_strings && playlist->entries_len < playlist->config.capacity)
   {
      if (!playlist->strings)
         playlist->strings = menu_string_store_new_limited(4096, 16384);
      use_store = menu_string_store_limit_growth(playlist->strings, 16384);
   }

   sources[0] = path_id->real_path;     destinations[0] = &staged.path;
   sources[1] = entry->label;          destinations[1] = &staged.label;
   sources[2] = real_core_path;        destinations[2] = &staged.core_path;
   sources[3] = core_name;             destinations[3] = &staged.core_name;
   sources[4] = entry->db_name;        destinations[4] = &staged.db_name;
   sources[5] = entry->crc32;          destinations[5] = &staged.crc32;
   sources[6] = entry->subsystem_ident; destinations[6] = &staged.subsystem_ident;
   sources[7] = entry->subsystem_name;  destinations[7] = &staged.subsystem_name;
   for (i = 0; i < ARRAY_SIZE(sources); i++)
   {
      if (!sources[i] || !*sources[i])
         continue;
      *destinations[i] = use_store ? playlist_str_read(playlist, sources[i])
         : strdup(sources[i]);
      if (!*destinations[i])
         goto error;
   }

   PLAYLIST_SET_ENTRY_SLOT(&staged, PLAYLIST_ENTRY_SLOT(entry));
   PLAYLIST_SET_RUNTIME_STATUS(&staged, PLAYLIST_RUNTIME_UNKNOWN);
   /* Stage all input before row movement or capacity eviction. */
   if (!playlist_entries_push_front(playlist))
      goto error;
   staged.path_id = path_id;
   playlist->entries[0] = staged;
   if (!use_store)
      playlist->flags |= CNT_PLAYLIST_FLG_STRINGS_SET;
   playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   return true;

error:
   /* path_id still belongs to the caller until the entry is committed. */
   playlist_free_entry(playlist, &staged);
   return false;
}
bool playlist_push_unchecked(playlist_t *playlist,
      const struct playlist_entry *entry)
{
   char real_core_path[PATH_MAX_LENGTH];
   char base_path[NAME_MAX_LENGTH];
   playlist_path_id_t *path_id = NULL;
   const char *core_name       = NULL;

   if (!playlist_push_prepare(playlist, entry, &path_id,
         real_core_path, sizeof(real_core_path),
         base_path, sizeof(base_path), &core_name))
      return false;

   if (!playlist_push_new_entry(playlist, entry, path_id,
         real_core_path, core_name, false))
   {
      playlist_path_id_free(path_id);
      return false;
   }

   return true;
}

bool playlist_push_unchecked_dedup(playlist_t *playlist,
      const struct playlist_entry *entry, playlist_dedup_t *dedup)
{
   char real_core_path[PATH_MAX_LENGTH];
   char base_path[NAME_MAX_LENGTH];
   playlist_path_id_t *path_id = NULL;
   const char *core_name       = NULL;
   const playlist_path_id_t *made;

   if (     !dedup || !entry || !(made = dedup->last_added)
         || dedup->degraded || entry->path != dedup->last_path)
      return playlist_push_unchecked(playlist, entry);
   dedup->last_added = NULL;
   dedup->last_path  = NULL;

   /* The dedup check already resolved this immutable ID. Retain it
    * for the entry so either owner can release its reference first. */
   if (!playlist_push_prepare(playlist, entry, NULL,
         real_core_path, sizeof(real_core_path),
         base_path, sizeof(base_path), &core_name))
      goto error;
   path_id = playlist_path_id_retain(made);
   if (!playlist_push_new_entry(playlist, entry, path_id,
         real_core_path, core_name, true))
      goto error;
   return true;

error:
   playlist_path_id_free(path_id);
   /* The index recorded a path that was not committed to the playlist. */
   playlist_dedup_degrade(dedup);
   return false;
}

bool playlist_push(playlist_t *playlist,
      const struct playlist_entry *entry)
{
   size_t i, _len;
   char real_core_path[PATH_MAX_LENGTH];
   char base_path[NAME_MAX_LENGTH];
   playlist_path_id_t *path_id = NULL;
   const char *core_name       = NULL;
   bool entry_updated          = false;

   if (!playlist_push_prepare(playlist, entry, &path_id,
         real_core_path, sizeof(real_core_path),
         base_path, sizeof(base_path), &core_name))
      goto error;

   _len = playlist->entries_len;
   for (i = 0; i < _len; i++)
   {
      struct playlist_entry tmp;
      bool equal_path  = ((!path_id->real_path || !*path_id->real_path)
                       && (!playlist->entries[i].path || !*playlist->entries[i].path));

      equal_path       = equal_path || playlist_path_matches_entry(
            path_id, &playlist->entries[i], &playlist->config);

      if (!equal_path)
         continue;

      /* Core name can have changed while still being the same core.
       * Differentiate based on the core path only. */
      if (!playlist_core_path_equal(real_core_path, playlist->entries[i].core_path, &playlist->config))
         continue;

      if (     (entry->subsystem_ident && *entry->subsystem_ident)
            && (playlist->entries[i].subsystem_ident && *playlist->entries[i].subsystem_ident)
            && !string_is_equal(playlist->entries[i].subsystem_ident, entry->subsystem_ident))
         continue;

      if (      (!entry->subsystem_ident || !*entry->subsystem_ident)
            && (playlist->entries[i].subsystem_ident && *playlist->entries[i].subsystem_ident))
         continue;

      if (    (entry->subsystem_ident && *entry->subsystem_ident)
            && (!playlist->entries[i].subsystem_ident || !*playlist->entries[i].subsystem_ident))
         continue;

      if (     (entry->subsystem_name && *entry->subsystem_name)
            && (playlist->entries[i].subsystem_name && *playlist->entries[i].subsystem_name)
            && !string_is_equal(playlist->entries[i].subsystem_name, entry->subsystem_name))
         continue;

      if (      (!entry->subsystem_name || !*entry->subsystem_name)
            && (playlist->entries[i].subsystem_name && *playlist->entries[i].subsystem_name))
         continue;

      if (      (entry->subsystem_name && *entry->subsystem_name)
            &&  (!playlist->entries[i].subsystem_name || !*playlist->entries[i].subsystem_name))
         continue;

      if (entry->subsystem_roms)
      {
         unsigned j;
         const struct subsystem_paths *roms = playlist->entries[i].subsystem_roms;
         bool                   unequal = false;

         if (!roms || entry->subsystem_roms->size != roms->size)
            continue;

         for (j = 0; j < entry->subsystem_roms->size; j++)
         {
            char real_rom_path[PATH_MAX_LENGTH];

            const char *path = subsystem_path_at(entry->subsystem_roms, j);
            if (*path)
            {
               strlcpy(real_rom_path, path, sizeof(real_rom_path));
               path_resolve_realpath(real_rom_path, sizeof(real_rom_path), true);
            }
            else
               real_rom_path[0] = '\0';

            if (!playlist_path_equal(real_rom_path, subsystem_path_at(roms, j),
                     &playlist->config))
            {
               unequal = true;
               break;
            }
         }

         if (unequal)
            continue;
      }

      /* Only write non-redundant entry slot numbers */
      if (     PLAYLIST_ENTRY_SLOT(&playlist->entries[i]) != PLAYLIST_ENTRY_SLOT(entry)
            && PLAYLIST_ENTRY_SLOT(entry) > 0)
      {
         PLAYLIST_SET_ENTRY_SLOT(&playlist->entries[i],
               PLAYLIST_ENTRY_SLOT(entry));
         entry_updated                    = true;
      }

      /* If content was previously loaded via file browser
       * or command line, certain entry values will be missing.
       * If we are now loading the same content from a playlist,
       * fill in any blanks */
      if (     !playlist->entries[i].label
            && (entry->label && *entry->label))
      {
         playlist->flags                 |= CNT_PLAYLIST_FLG_STRINGS_SET;
         playlist->entries[i].label       = strdup(entry->label);
         entry_updated                    = true;
      }
      if (     !playlist->entries[i].crc32
            && (entry->crc32 && *entry->crc32))
      {
         playlist->flags                 |= CNT_PLAYLIST_FLG_STRINGS_SET;
         playlist->entries[i].crc32       = strdup(entry->crc32);
         entry_updated                    = true;
      }
      if (     !playlist->entries[i].db_name
            && (entry->db_name && *entry->db_name))
      {
         playlist->flags                 |= CNT_PLAYLIST_FLG_STRINGS_SET;
         playlist->entries[i].db_name     = strdup(entry->db_name);
         entry_updated                    = true;
      }

      /* If top entry, we don't want to push a new entry since
       * the top and the entry to be pushed are the same. */
      if (i == 0)
      {
         if (entry_updated)
            goto success;

         goto error;
      }

      /* Seen it before, bump to top. */
      tmp = playlist->entries[i];
      memmove(playlist->entries + 1, playlist->entries,
            i * sizeof(struct playlist_entry));
      playlist->entries[0] = tmp;

      goto success;
   }

   if (!playlist_push_new_entry(playlist, entry, path_id,
         real_core_path, core_name, false))
      goto error;
   path_id = NULL;   /* ownership transferred to the new entry */

success:
   if (path_id)
      playlist_path_id_free(path_id);
   playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
   playlist->entries[0].attr |= PLAYLIST_ENTRY_ADDED;
   return true;

error:
   if (path_id)
      playlist_path_id_free(path_id);
   return false;
}


/* Set once, by the main thread */
static playlist_kept_path_t playlist_kept_path;

void playlist_late_set_kept_path(playlist_kept_path_t kept_path)
{
   playlist_kept_path = kept_path;
}

/* The share has what was kept, or there is no more of it */
static void playlist_late_drop_kept(playlist_t *playlist)
{
   char path[PATH_MAX_LENGTH];
   playlist->flags &= ~CNT_PLAYLIST_FLG_KEPT;
   if (     playlist_kept_path
         && playlist_kept_path(path, sizeof(path), playlist->config.path))
      filestream_delete(path);
}

/* Closes the temporary @file, whose last bytes may only be written now,
 * and moves it into the place of the playlist if all of it was. A damaged
 * playlist is moved aside first, as "<name>.bad": it may have entries that
 * could not be read. */
static bool playlist_commit(playlist_t *playlist, intfstream_t *file,
      const char *write_path, bool ok)
{
   char bad_path[PATH_MAX_LENGTH];
   const char *path = playlist->config.path;
   bool aside       = false;

   if (intfstream_close(file) != 0)
      ok = false;
   free(file);

   if (ok && (playlist->flags & CNT_PLAYLIST_FLG_DAMAGED))
   {
      size_t _len = strlcpy(bad_path, path, sizeof(bad_path));
      if (_len + STRLEN_CONST(".bad") < sizeof(bad_path))
      {
         strlcpy_lit(bad_path + _len, ".bad", sizeof(bad_path) - _len);
         aside = filestream_rename(path, bad_path) == 0;
      }
      if (aside)
         RARCH_WARN("[Playlist] \"%s\" is damaged, and kept as \"%s\".\n",
               path, bad_path);
   }

   if (ok && filestream_rename(write_path, path) == 0)
   {
      playlist->flags &= ~CNT_PLAYLIST_FLG_DAMAGED;
      return true;
   }
   if (aside)
      filestream_rename(bad_path, path);
   filestream_delete(write_path);
   return false;
}

void playlist_write_runtime_file(playlist_t *playlist)
{
   size_t i, _len;
   intfstream_t *file  = NULL;
   rjsonwriter_t* writer = NULL;
   bool wrote_ok       = false;
   char write_path[PATH_MAX_LENGTH];

   if (     !playlist
         || !(playlist->flags & CNT_PLAYLIST_FLG_MOD)
         || (playlist->flags & (CNT_PLAYLIST_FLG_HEADER_ONLY | CNT_PLAYLIST_FLG_UNREAD)))
      return;

   /* Write to a temporary and move it into place, the same way
    * playlist_write_file does.  The runtime file holds accumulated
    * play time and last-played stamps for every entry, so a crash, a
    * power loss or a full disk part way through the write would
    * otherwise truncate history that cannot be recovered - and this
    * file is rewritten every time content is closed.  The temporary
    * sits in the same directory so the move stays within one
    * filesystem. */
   _len = strlcpy(write_path, playlist->config.path, sizeof(write_path));
   if (_len + STRLEN_CONST(".tmp") >= sizeof(write_path))
   {
      RARCH_ERR("[Playlist] Path too long to write safely: \"%s\".\n",
            playlist->config.path);
      return;
   }
   strlcpy_lit(write_path + _len, ".tmp", sizeof(write_path) - _len);

   if (!(file = intfstream_open_file(write_path,
         RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      RARCH_ERR("[Playlist] Failed to write to file: \"%s\".\n", playlist->config.path);
      return;
   }

   if (!(writer = rjsonwriter_open_intfstream(file)))
   {
      RARCH_ERR("[Playlist] Failed to create JSON writer.\n");
      goto end;
   }

   rjsonwriter_raw(writer, "{\n", 2);
   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "version");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, "1.0");
   rjsonwriter_raw(writer, ",\n", 2);
   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "items");
   rjsonwriter_raw(writer, ": [\n", 4);

   for (i = 0, _len = playlist->entries_len; i < _len; i++)
   {
      rjsonwriter_add_spaces(writer, 4);
      rjsonwriter_raw(writer, "{\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "path");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->entries[i].path);
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "core_path");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->entries[i].core_path);
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "runtime_hours");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_RUNTIME_HOURS(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "runtime_minutes");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_RUNTIME_MINUTES(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "runtime_seconds");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_RUNTIME_SECONDS(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_year");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_YEAR(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_month");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_MONTH(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_day");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_DAY(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_hour");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_HOUR(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_minute");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_MINUTE(&playlist->entries[i]));
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "last_played_second");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%u", PLAYLIST_LAST_PLAYED_SECOND(&playlist->entries[i]));
      rjsonwriter_raw(writer, "\n", 1);

      rjsonwriter_add_spaces(writer, 4);
      rjsonwriter_raw(writer, "}", 1);

      if (i < _len - 1)
         rjsonwriter_raw(writer, ",", 1);

      rjsonwriter_raw(writer, "\n", 1);
   }

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_raw(writer, "]\n}\n", 4);

   /* The writer's own failure is the signal that the temporary is
    * incomplete; without it a short write would be moved over good
    * runtime data, and clearing the modified flag below would tell
    * the caller the data was saved when it was lost. */
   if (!(wrote_ok = rjsonwriter_free(writer)))
      RARCH_ERR("[Playlist] Failed to write to file: \"%s\".\n",
            write_path);
   writer                    = NULL;

end:
   /* Only now does the new content replace the old one.  If anything
    * above failed, the temporary is discarded and what is on disk is
    * exactly what it was. */
   if (playlist_commit(playlist, file, write_path, wrote_ok))
   {
      /* Cleared here rather than above, because the rename is what
       * puts the data on disk: a successful write followed by a
       * failed move used to clear the dirty bit anyway. */
      playlist->flags       &= ~(CNT_PLAYLIST_FLG_MOD
                               | CNT_PLAYLIST_FLG_OLD_FMT
                               | CNT_PLAYLIST_FLG_COMPRESSED);
      RARCH_DBG("[Playlist] Runtime written to file: \"%s\".\n",
            playlist->config.path);
   }
   else
      RARCH_ERR("[Playlist] Failed to write runtime file: \"%s\".\n",
            playlist->config.path);
}

/* What one write means for the cache: a write of the cached playlist
 * itself moves its size stamp; any other write to its file leaves it
 * stale, flagged rather than freed so nothing holding the pointer
 * playlist_get_cached returned loses it (the next playlist_init_cached
 * re-reads, at a point where nothing holds the old one).  Main thread. */
static void playlist_cached_note_write(const playlist_t *written,
      const char *path, int64_t size)
{
   if (!playlist_cached || !string_is_equal(playlist_cached->config.path, path))
      return;
   if (playlist_cached == written)
      playlist_cached->file_size = size;
   else
      playlist_cached_stale = true;
}

/* The notes since the last look, newest first: only the newest write of
 * the cached playlist sets its stamp. Main thread. */
static void playlist_cached_apply_writes(void)
{
#ifdef PLAYLIST_WRITE_NOTES
   bool sized              = false;
   mpsc_stack_node_t *node = mpsc_stack_drain(&playlist_write_notes);
   while (node)
   {
      mpsc_stack_node_t     *next = node->next;
      playlist_write_note_t *n    = (playlist_write_note_t*)node;
      if (playlist_cached && n->written == playlist_cached)
      {
         if (!sized)
            playlist_cached_note_write(n->written, n->path, n->size);
         sized = true;
      }
      else
         playlist_cached_note_write(n->written, n->path, n->size);
      free(n);
      node = next;
   }
#endif
}

/* A playlist file has just been written, possibly by a task on a
 * worker.  A scan or a playlist-manager task writing the file the menu
 * has open is the ordinary way the cache goes stale. */
static void playlist_cached_after_write(playlist_t *written)
{
#ifdef PLAYLIST_WRITE_NOTES
   size_t                 len;
   playlist_write_note_t *n;
   if (!written || !*written->config.path)
      return;
   len = strlen(written->config.path);
   if (!(n = (playlist_write_note_t*)malloc(sizeof(*n) + len)))
   {
      /* no note to leave: a later size check still catches a change */
      return;
   }
   n->written = written;
   n->size    = path_get_size(written->config.path);
   memcpy(n->path, written->config.path, len + 1);
   mpsc_stack_push(&playlist_write_notes, &n->node);
#else
   if (written && *written->config.path)
      playlist_cached_note_write(written, written->config.path,
            path_get_size(written->config.path));
#endif
}

/* An incremental playlist write: the file is opened and the header
 * written at begin, entries go out a batch per step, and the temporary
 * replaces the playlist file at end. */
struct playlist_write
{
   intfstream_t *file;
   rjsonwriter_t *writer;    /* NULL for the old format */
   size_t write_pos;         /* next entry to write */
   bool write_compressed;
   bool write_ok;            /* every step so far went out */
   char write_path[PATH_MAX_LENGTH];
};

static void playlist_write_json_header(rjsonwriter_t *writer,
      const playlist_t *playlist)
{
   rjsonwriter_raw(writer, "{\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "version");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, "1.5");
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "default_core_path");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, playlist->default_core_path);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "default_core_name");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, playlist->default_core_name);
   rjsonwriter_raw(writer, ",\n", 2);

   if (playlist->base_content_directory && *playlist->base_content_directory)
   {
      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "base_content_directory");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->base_content_directory);
      rjsonwriter_raw(writer, ",\n", 2);
   }

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "label_display_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->label_display_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "right_thumbnail_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->right_thumbnail_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "left_thumbnail_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->left_thumbnail_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "thumbnail_match_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->thumbnail_match_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "sort_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->sort_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "view_sort_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->view_sort_mode);
   rjsonwriter_raw(writer, ",\n", 2);
   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "view_group_mode");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_rawf(writer, "%d", (int)playlist->view_group_mode);
   rjsonwriter_raw(writer, ",\n", 2);

   if (playlist->scan_record.content_dir && *playlist->scan_record.content_dir)
   {
      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_content_dir");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->scan_record.content_dir);
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_file_exts");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->scan_record.file_exts);
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_dat_file_path");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, playlist->scan_record.dat_file_path);
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_database_name");
      rjsonwriter_raw(writer, ":", 1);
      rjsonwriter_raw(writer, " ", 1);
      rjsonwriter_add_string(writer, playlist->scan_record.database_name);
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_search_recursively");
      rjsonwriter_raw(writer, ": ", 2);
      {
         bool value = playlist->scan_record.search_recursively;
         rjsonwriter_raw(writer, (value ? "true" : "false"), (value ? 4 : 5));
      }
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_search_archives");
      rjsonwriter_raw(writer, ": ", 2);
      {
         bool value = playlist->scan_record.search_archives;
         rjsonwriter_raw(writer, (value ? "true" : "false"), (value ? 4 : 5));
      }
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_filter_dat_content");
      rjsonwriter_raw(writer, ": ", 2);
      {
         bool value = playlist->scan_record.filter_dat_content;
         rjsonwriter_raw(writer, (value ? "true" : "false"), (value ? 4 : 5));
      }
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_omit_db_ref");
      rjsonwriter_raw(writer, ":", 1);
      rjsonwriter_raw(writer, " ", 1);
      {
         bool value = playlist->scan_record.omit_db_ref;
         rjsonwriter_raw(writer, (value ? "true" : "false"), (value ? 4 : 5));
      }
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_overwrite_playlist");
      rjsonwriter_raw(writer, ": ", 2);
      {
         bool value = playlist->scan_record.overwrite_playlist;
         rjsonwriter_raw(writer, (value ? "true" : "false"), (value ? 4 : 5));
      }
      rjsonwriter_raw(writer, ",\n", 2);

      rjsonwriter_add_spaces(writer, 2);
      rjsonwriter_add_string(writer, "scan_db_usage");
      rjsonwriter_raw(writer, ":", 1);
      rjsonwriter_raw(writer, " ", 1);
      rjsonwriter_rawf(writer, "%d", (int)playlist->scan_record.db_usage);
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);
   }

   rjsonwriter_add_spaces(writer, 2);
   rjsonwriter_add_string(writer, "items");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_raw(writer, "[", 1);
   rjsonwriter_raw(writer, "\n", 1);
}

static void playlist_write_json_entry(rjsonwriter_t *writer,
      const playlist_t *playlist, const struct playlist_entry *entry,
      bool last)
{
   rjsonwriter_add_spaces(writer, 4);
   rjsonwriter_raw(writer, "{", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "path");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->path);
   rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "label");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->label);
   rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "core_path");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->core_path);
   rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "core_name");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->core_name);
   rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "crc32");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->crc32);
   rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
   rjsonwriter_add_spaces(writer, 6);
   rjsonwriter_add_string(writer, "db_name");
   rjsonwriter_raw(writer, ": ", 2);
   rjsonwriter_add_string(writer, entry->db_name);

   /* Conditional rows must add "," first */

   /* 0 and -1 are redundant */
   if (     PLAYLIST_ENTRY_SLOT(entry) > 0
         && !strstr(playlist->config.path, FILE_PATH_BUILTIN))
   {
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);
      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "entry_slot");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_rawf(writer, "%d",
            PLAYLIST_ENTRY_SLOT(entry));
   }

   if (entry->subsystem_ident && *entry->subsystem_ident)
   {
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);
      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "subsystem_ident");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, entry->subsystem_ident);
   }

   if (entry->subsystem_name && *entry->subsystem_name)
   {
      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);
      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "subsystem_name");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_add_string(writer, entry->subsystem_name);
   }

   if (  entry->subsystem_roms &&
         entry->subsystem_roms->size > 0)
   {
      unsigned j;

      rjsonwriter_raw(writer, ",", 1);
      rjsonwriter_raw(writer, "\n", 1);
      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_add_string(writer, "subsystem_roms");
      rjsonwriter_raw(writer, ": ", 2);
      rjsonwriter_raw(writer, "[", 1);
      rjsonwriter_raw(writer, "\n", 1);

      for (j = 0; j < entry->subsystem_roms->size; j++)
      {
         rjsonwriter_add_spaces(writer, 8);
         rjsonwriter_add_string(writer, subsystem_path_at(entry->subsystem_roms, j));

         if (j < entry->subsystem_roms->size - 1)
         {
            rjsonwriter_raw(writer, ",", 1);
            rjsonwriter_raw(writer, "\n", 1);
         }
      }

      rjsonwriter_raw(writer, "\n", 1);
      rjsonwriter_add_spaces(writer, 6);
      rjsonwriter_raw(writer, "]", 1);
   }

   rjsonwriter_raw(writer, "\n", 1);

   rjsonwriter_add_spaces(writer, 4);
   rjsonwriter_raw(writer, "}", 1);

   if (!last)
      rjsonwriter_raw(writer, ",", 1);

   rjsonwriter_raw(writer, "\n", 1);
}

#ifdef RARCH_INTERNAL
static void playlist_write_old_entry(playlist_write_t *w,
      const struct playlist_entry *entry)
{
   if (intfstream_printf(w->file, "%s\n%s\n%s\n%s\n%s\n%s\n",
         entry->path      ? entry->path      : "",
         entry->label     ? entry->label     : "",
         entry->core_path ? entry->core_path : "",
         entry->core_name ? entry->core_name : "",
         entry->crc32     ? entry->crc32     : "",
         entry->db_name   ? entry->db_name   : ""
         ) < PLAYLIST_ENTRIES)
      w->write_ok = false;
}
#endif

playlist_write_t *playlist_write_begin(playlist_t *playlist)
{
   size_t _len;
   playlist_write_t *w;

   /* Playlist will be written if any of the
    * following are true:
    * > 'modified' flag is set
    * > Current playlist format (old/new) does not
    *   match requested
    * > Current playlist compression status does
    *   not match requested */
#if defined(HAVE_COMPRESSION)
   bool pl_compressed;
#endif
   bool pl_old_fmt;

   if (!playlist)
      return NULL;
#if defined(HAVE_COMPRESSION)
   pl_compressed = ((playlist->flags & CNT_PLAYLIST_FLG_COMPRESSED) > 0);
#endif
   pl_old_fmt    = ((playlist->flags & CNT_PLAYLIST_FLG_OLD_FMT)    > 0);

   if (   !*playlist->config.path
       /* a header alone would replace the file's entries with none */
       || (playlist->flags & (CNT_PLAYLIST_FLG_HEADER_ONLY | CNT_PLAYLIST_FLG_UNREAD))
       || !( (playlist->flags & CNT_PLAYLIST_FLG_MOD)
#if defined(HAVE_COMPRESSION)
          || (pl_compressed != playlist->config.compress)
#endif
          || (pl_old_fmt    != playlist->config.old_format)
          ))
      return NULL;

   if (!(w = (playlist_write_t*)calloc(1, sizeof(*w))))
      return NULL;

   /* Write beside the target and move it into place at the end, rather
    * than truncating the real file and filling it in.  A crash, a power
    * loss or a full disk part way through a write would otherwise leave
    * the user with a truncated playlist - and for a large one that
    * window is tens of milliseconds on every scan and every favourite
    * added.  The temporary sits in the same directory so the move stays
    * within one filesystem. */
   _len = strlcpy(w->write_path, playlist->config.path, sizeof(w->write_path));
   if (_len + STRLEN_CONST(".tmp") >= sizeof(w->write_path))
   {
      RARCH_ERR("[Playlist] Path too long to write safely: \"%s\".\n",
            playlist->config.path);
      free(w);
      return NULL;
   }
   strlcpy_lit(w->write_path + _len, ".tmp", sizeof(w->write_path) - _len);

#if defined(HAVE_COMPRESSION)
   if (playlist->config.compress)
      w->file = intfstream_open_rzip_file(w->write_path,
            RETRO_VFS_FILE_ACCESS_WRITE);
   else
#endif
      w->file = intfstream_open_file(w->write_path,
            RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (!w->file)
   {
      RARCH_ERR("[Playlist] Failed to write to file: \"%s\".\n", w->write_path);
      /* A compressed one is there when its header could not be written */
      filestream_delete(w->write_path);
      free(w);
      return NULL;
   }

   /* Get current file compression state */
   w->write_compressed = intfstream_is_compressed(w->file);
   w->write_ok         = true;

#ifdef RARCH_INTERNAL
   if (playlist->config.old_format)
      return w;
#endif
   if (!(w->writer = rjsonwriter_open_intfstream(w->file)))
   {
      RARCH_ERR("[Playlist] Failed to create JSON writer.\n");
      w->write_ok = false;
      return w;
   }
   /*  When compressing playlists, human readability
    *   is not a factor - can skip all indentation
    *   and new line characters */
   if (w->write_compressed)
      rjsonwriter_set_options(w->writer, RJSONWRITER_OPTION_SKIP_WHITESPACE);
   playlist_write_json_header(w->writer, playlist);
   return w;
}

int playlist_write_step(playlist_write_t *w, playlist_t *playlist,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   bool progressed = false;

   if (!w || !playlist || !w->write_ok)
      return 1;

   while (w->write_pos < playlist->entries_len)
   {
      const struct playlist_entry *entry;
      if (progressed && budget_cb && !budget_cb(userdata))
         return 0;
      progressed = true;
      entry      = &playlist->entries[w->write_pos++];
#ifdef RARCH_INTERNAL
      if (!w->writer)
      {
         playlist_write_old_entry(w, entry);
         continue;
      }
#endif
      playlist_write_json_entry(w->writer, playlist, entry,
            w->write_pos == playlist->entries_len);
   }
   return 1;
}

void playlist_write_abort(playlist_write_t *w)
{
   if (!w)
      return;
   if (w->writer)
      rjsonwriter_free(w->writer);
   intfstream_close(w->file);
   free(w->file);
   filestream_delete(w->write_path);
   free(w);
}

bool playlist_write_end(playlist_write_t *w, playlist_t *playlist)
{
   size_t i;
   bool committed = false;

   if (!w)
      return false;
   /* Stopped part way: nothing replaces the file */
   if (!playlist || (w->write_ok && w->write_pos < playlist->entries_len))
   {
      playlist_write_abort(w);
      return false;
   }

#ifdef RARCH_INTERNAL
   /* Add metadata lines
    * > We add these at the end of the file to prevent
    *   breakage if the playlist is loaded with an older
    *   version of RetroArch. */
   if (     !w->writer && w->write_ok
         && intfstream_printf(
            w->file,
            "default_core_path = \"%s\"\n"
            "default_core_name = \"%s\"\n"
            "label_display_mode = \"%d\"\n"
            "thumbnail_mode = \"%d|%d\"\n"
            "sort_mode = \"%d\" view_sort_mode = \"%d\" view_group_mode = \"%d\""
            " thumbnail_match_mode = \"%d\"\n",
            playlist->default_core_path ? playlist->default_core_path : "",
            playlist->default_core_name ? playlist->default_core_name : "",
            playlist->label_display_mode,
            playlist->right_thumbnail_mode, playlist->left_thumbnail_mode,
            playlist->sort_mode,
            playlist->view_sort_mode, playlist->view_group_mode,
            playlist->thumbnail_match_mode) <= 0)
      w->write_ok = false;
#endif
   if (w->writer)
   {
      rjsonwriter_add_spaces(w->writer, 2);
      rjsonwriter_raw(w->writer, "]\n", 2);
      rjsonwriter_raw(w->writer, "}\n", 2);

      /* The writer's own failure is the signal that the temporary is
       * incomplete; without it a short write would be moved over a
       * good playlist. */
      if (!rjsonwriter_free(w->writer))
      {
         RARCH_ERR("[Playlist] Failed to write to file: \"%s\".\n",
               playlist->config.path);
         w->write_ok = false;
      }
      w->writer = NULL;
   }

   /* Only now does the new content replace the old one.  If anything
    * above failed, the temporary is discarded and the playlist on disk
    * is exactly what it was. */
   if (playlist_commit(playlist, w->file, w->write_path, w->write_ok))
   {
      /* These three are the whole reason this function runs at all:
       * the early return above skips the write unless the dirty bit
       * is set or the on-disk format or compression state differs
       * from what was asked for.  They used to be updated before the
       * commit and regardless of whether the write had succeeded, so
       * a failed save cleared every trigger that would have caused a
       * retry - the edits stayed in memory, the file kept its old
       * contents, and nothing tried again. */
#ifdef RARCH_INTERNAL
      if (playlist->config.old_format)
         playlist->flags  |=  (CNT_PLAYLIST_FLG_OLD_FMT);
      else
#endif
         playlist->flags  &= ~(CNT_PLAYLIST_FLG_OLD_FMT);

      playlist->flags     &= ~CNT_PLAYLIST_FLG_MOD;

      if (w->write_compressed)
         playlist->flags  |=  (CNT_PLAYLIST_FLG_COMPRESSED);
      else
         playlist->flags  &= ~(CNT_PLAYLIST_FLG_COMPRESSED);

      RARCH_LOG("[Playlist] Written to file: \"%s\".\n",
            playlist->config.path);
      for (i = 0; i < playlist->entries_len; i++)
         playlist->entries[i].attr &= ~PLAYLIST_ENTRY_ADDED;
      if (playlist->flags & CNT_PLAYLIST_FLG_KEPT)
         playlist_late_drop_kept(playlist);
      playlist_cached_after_write(playlist);
      committed = true;
   }
   else
      RARCH_ERR("[Playlist] Failed to write to file: \"%s\".\n",
            playlist->config.path);
   free(w);
   return committed;
}

bool playlist_is_saved(const playlist_t *playlist)
{
   return !playlist || !(playlist->flags & CNT_PLAYLIST_FLG_MOD);
}

void playlist_write_file(playlist_t *playlist)
{
   playlist_write_t *w = playlist_write_begin(playlist);
   if (!w)
      return;
   playlist_write_step(w, playlist, NULL, NULL);
   playlist_write_end(w, playlist);
}

/* Frees what @playlist holds */
static void playlist_release(playlist_t *playlist)
{
   if (playlist->default_core_path)
      free(playlist->default_core_path);
   playlist->default_core_path = NULL;

   if (playlist->default_core_name)
      free(playlist->default_core_name);
   playlist->default_core_name = NULL;

   if (playlist->base_content_directory)
      free(playlist->base_content_directory);
   playlist->base_content_directory = NULL;

   if (playlist->scan_record.content_dir)
      free(playlist->scan_record.content_dir);
   playlist->scan_record.content_dir = NULL;

   if (playlist->scan_record.file_exts)
      free(playlist->scan_record.file_exts);
   playlist->scan_record.file_exts = NULL;

   if (playlist->scan_record.dat_file_path)
      free(playlist->scan_record.dat_file_path);
   playlist->scan_record.dat_file_path = NULL;

   if (playlist->scan_record.database_name)
      free(playlist->scan_record.database_name);
   playlist->scan_record.database_name = NULL;

   playlist_clear(playlist);
   free(playlist->entries_mem);
}

/**
 * playlist_free:
 * @playlist            : Playlist handle.
 *
 * Frees playlist handle.
 */
void playlist_free(playlist_t *playlist)
{
   if (!playlist)
      return;
   playlist_release(playlist);
   free(playlist);
}

void playlist_lend_strings(playlist_t *playlist, struct menu_rows *list)
{
   if (playlist && playlist->strings)
      menu_rows_borrow_strings(list, playlist->strings);
}

playlist_lend_t *playlist_lend(playlist_t *playlist)
{
   size_t i;
   const struct menu_string_store *store;
   playlist_lend_t *lend;
   const struct menu_string_store_block *hint[5] = {NULL};
   size_t count;

   if (!playlist)
      return NULL;
   count = playlist->entries_len;
   if (count > ((size_t)-1 - sizeof(*lend)) / sizeof(*lend->rows))
      return NULL;
   lend = (playlist_lend_t*)malloc(sizeof(*lend) + count * sizeof(*lend->rows));
   if (!lend)
      return NULL;
   lend->count = count;
   lend->rows  = count ? (playlist_lend_row_t*)(lend + 1) : NULL;
   lend->own   = NULL;
   lend->held  = playlist->strings;
   store       = lend->held;
   menu_string_store_retain(lend->held);

   /* Unedited loads already own every string in the retained store. */
   if (store && !(playlist->flags & CNT_PLAYLIST_FLG_STRINGS_SET))
   {
      for (i = 0; i < count; i++)
      {
         const struct playlist_entry *entry = &playlist->entries[i];
         playlist_lend_row_t *row = &lend->rows[i];
         row->path      = entry->path;
         row->label     = entry->label;
         row->crc32     = entry->crc32;
         row->db_name   = entry->db_name;
         row->core_path = entry->core_path;
      }
      return lend;
   }
   for (i = 0; i < playlist->entries_len; i++)
   {
      const struct playlist_entry *entry = &playlist->entries[i];
      playlist_lend_row_t *row           = &lend->rows[i];
      const char *src[5];
      const char **dst[5];
      unsigned j;

      src[0] = entry->path;      dst[0] = &row->path;
      src[1] = entry->label;     dst[1] = &row->label;
      src[2] = entry->crc32;     dst[2] = &row->crc32;
      src[3] = entry->db_name;   dst[3] = &row->db_name;
      src[4] = entry->core_path; dst[4] = &row->core_path;
      for (j = 0; j < 5; j++)
      {
         const char *s = src[j];
         /* Lent as they are, unless set after load: those may be
          * freed by the next update, so they are copied */
         if (s && !*s)
            s = "";
         else if (s && !menu_string_store_has_cached(store, s, &hint[j]))
         {
            if (     !lend->own
                  && !(lend->own = menu_string_store_new(0)))
               goto error;
            if (!(s = menu_string_store_dup(lend->own, s)))
               goto error;
         }
         *dst[j] = s;
      }
   }
   return lend;

error:
   playlist_lend_free(lend);
   return NULL;
}

void playlist_lend_free(playlist_lend_t *lend)
{
   if (!lend)
      return;
   menu_string_store_release(lend->held);
   menu_string_store_release(lend->own);
   free(lend);
}

/**
 * playlist_clear:
 * @playlist           : Playlist handle.
 *
 * Clears all playlist entries in playlist.
 **/
void playlist_clear(playlist_t *playlist)
{
   size_t i;
   if (!playlist)
      return;

   /* New rows overwrite the whole slot before use. Only release what
    * each row owns, leaving the backing array available for reuse. */
   if (playlist->strings && !(playlist->flags & CNT_PLAYLIST_FLG_STRINGS_SET))
   {
      for (i = 0; i < playlist->entries_len; i++)
         playlist_entry_free_extras(&playlist->entries[i]);
   }
   else
   {
      const struct menu_string_store_block *hint[PLAYLIST_ENTRY_STRINGS] = {NULL};
      for (i = 0; i < playlist->entries_len; i++)
         playlist_entry_release(playlist, &playlist->entries[i], hint);
   }
   playlist->entries_len = 0;
   /* No entry is left to point into the store */
   menu_string_store_release(playlist->strings);
   playlist->strings     = NULL;
   playlist->flags      &= ~CNT_PLAYLIST_FLG_STRINGS_SET;
}

playlist_t *playlist_view_new(void)
{
   playlist_t *view = (playlist_t*)calloc(1, sizeof(*view));
   if (view)
      view->config.capacity = COLLECTION_SIZE;
   return view;
}

/* Adjacent games often share a core and database. Reuse only strings
 * owned by the view's store, never an individually freed field. */
static char *playlist_view_string(playlist_t *view, const char *s,
      char *previous, bool pooled)
{
   if (pooled)
   {
      char *copy;
      if (previous && !strcmp(previous, s))
         return previous;
      if ((copy = menu_string_store_dup(view->strings, s)))
         return copy;
   }
   view->flags |= CNT_PLAYLIST_FLG_STRINGS_SET;
   return strdup(s);
}

bool playlist_view_append(playlist_t *view, const struct playlist_entry *entry,
      const char *fallback_db)
{
   struct playlist_entry *dst, *prev;
   const char *db;
   bool pooled;
   if (!view || !entry || view->config.path[0]
         || view->entries_len >= view->config.capacity
         || !playlist_entries_fit(view, view->entries_len + 1))
      return false;
   dst = &view->entries[view->entries_len];
   prev = view->entries_len && !(view->flags & CNT_PLAYLIST_FLG_STRINGS_SET)
         ? dst - 1 : NULL;
   memset(dst, 0, sizeof(*dst));
   /* Source playlists close as the catalog advances. Copy into the
    * view's store unless a reader already holds its blocks. */
   if (!view->strings)
      view->strings = menu_string_store_new(4096);
   pooled = menu_string_store_limit_growth(view->strings, 1 << 20);
   db = !string_is_empty(entry->db_name) ? entry->db_name : fallback_db;
   if ((entry->core_name && !(dst->core_name = playlist_view_string(view,
               entry->core_name, prev ? prev->core_name : NULL, pooled)))
         || (entry->core_path && !(dst->core_path = playlist_view_string(view,
               entry->core_path, prev ? prev->core_path : NULL, pooled)))
         || (entry->path && !(dst->path = playlist_view_string(view,
               entry->path, NULL, pooled)))
         || (entry->label && !(dst->label = playlist_view_string(view,
               entry->label, NULL, pooled)))
         || (db && !(dst->db_name = playlist_view_string(view,
               db, prev ? prev->db_name : NULL, pooled))))
   {
      playlist_free_entry(view, dst);
      return false;
   }
   view->entries_len++;
   return true;
}

/**
 * playlist_size:
 * @playlist           : Playlist handle.
 *
 * Gets size of playlist.
 * Returns: size of playlist.
 **/
size_t playlist_size(playlist_t *playlist)
{
   if (!playlist)
      return 0;
   return playlist->entries_len;
}

/**
 * playlist_capacity:
 * @playlist           : Playlist handle.
 *
 * Gets maximum capacity of playlist.
 * Returns: maximum capacity of playlist.
 **/
size_t playlist_capacity(playlist_t *playlist)
{
   if (!playlist)
      return 0;
   return playlist->config.capacity;
}

static bool JSONStartArrayHandler(void *context)
{
   JSONContext *pCtx = (JSONContext *)context;

   pCtx->array_depth++;

   return true;
}

static bool JSONEndArrayHandler(void *context)
{
   JSONContext *pCtx = (JSONContext *)context;

   pCtx->array_depth--;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->array_depth  == 0)
         && (pCtx->object_depth <= 1))
      pCtx->flags &= ~(JSON_CTX_FLG_IN_ITEMS);
   else if ((pCtx->flags & JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT)
         && (pCtx->array_depth  <= 1)
         && (pCtx->object_depth <= 2))
      pCtx->flags &= ~(JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT);

   return true;
}

static bool JSONStartObjectHandler(void *context)
{
   JSONContext *pCtx = (JSONContext *)context;

   pCtx->object_depth++;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->object_depth == 2))
   {
      if (
            (pCtx->array_depth == 1)
         && !(pCtx->flags & JSON_CTX_FLG_CAPACITY_EXCEEDED))
      {
         size_t _len = pCtx->playlist->entries_len;
         if (_len < pCtx->playlist->config.capacity)
         {
            /* Allocate memory to fit one more item but don't resize the
             * buffer just yet, wait until JSONEndObjectHandler for that */
            if (!playlist_entries_fit(pCtx->playlist, _len + 1))
            {
               pCtx->flags |= JSON_CTX_FLG_OOM;
               return false;
            }
            pCtx->current_entry = &pCtx->playlist->entries[_len];
            memset(pCtx->current_entry, 0, sizeof(*pCtx->current_entry));
         }
         else
         {
            /* Hit max item limit.
             * Note: We can't just abort here, since there may
             * be more metadata to read at the end of the file... */
            RARCH_WARN("[Playlist] JSON file contains more entries than current playlist capacity. Excess entries will be discarded.\n");
            pCtx->flags             |= JSON_CTX_FLG_CAPACITY_EXCEEDED;
            pCtx->current_entry      = NULL;
            /* In addition, since we are discarding excess entries,
             * the playlist must be flagged as being modified
             * (i.e. the playlist is not the same as when it was
             * last saved to disk...) */
            pCtx->playlist->flags   |= CNT_PLAYLIST_FLG_MOD;
         }
      }
   }

   return true;
}

static bool JSONEndObjectHandler(void *context)
{
   JSONContext *pCtx = (JSONContext *)context;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->object_depth == 2))
   {
      if (     (pCtx->array_depth == 1)
            && !(pCtx->flags & JSON_CTX_FLG_CAPACITY_EXCEEDED))
         pCtx->playlist->entries_len++;
   }

   pCtx->object_depth--;

   return true;
}

static bool JSONStringHandler(void *context, const char *pValue, size_t len)
{
   JSONContext *pCtx = (JSONContext *)context;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->flags & JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT)
         && (pCtx->object_depth == 2)
         && (pCtx->array_depth  == 2))
   {
      if (len && (pValue && *pValue))
      {
         if (!subsystem_paths_append(&pCtx->current_entry->subsystem_roms, pValue))
            return false;
      }
   }
   else if ((pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->object_depth == 2))
   {
      if (pCtx->array_depth == 1)
      {
         if (     pCtx->current_string_val
               && len
               && (pValue && *pValue))
         {
            playlist_str_free(pCtx->playlist, *pCtx->current_string_val);
            *pCtx->current_string_val = playlist_str_read_len(
                  pCtx->playlist, pValue, len);
         }
      }
   }
   else if (pCtx->object_depth == 1)
   {
      if (pCtx->array_depth == 0)
      {
         if (     pCtx->current_string_val
               && len
               && (pValue && *pValue))
         {
            /* handle any top-level playlist metadata here: few, and
             * strdup()ed as the playlist's own fields always are */
            playlist_str_free(pCtx->playlist, *pCtx->current_string_val);
            *pCtx->current_string_val = strdup(pValue);
         }
      }
   }

   pCtx->current_string_val = NULL;

   return true;
}

static bool JSONNumberHandler(void *context, const char *pValue, size_t len)
{
   JSONContext *pCtx = (JSONContext *)context;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->object_depth == 2))
   {
      if (    (pCtx->array_depth == 1)
            && len
            && (pValue && *pValue))
      {
         if (pCtx->current_entry_uint_val)
            *pCtx->current_entry_uint_val = (unsigned)strtoul(pValue, NULL, 10);
         else if (      pCtx->current_entry_packed_val
                  && pCtx->current_entry)
         {
            unsigned v = (unsigned)strtoul(pValue, NULL, 10);
            switch (pCtx->current_entry_packed_val)
            {
               case PLAYLIST_JSON_PACKED_ENTRY_SLOT:
                  PLAYLIST_SET_ENTRY_SLOT(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_RUNTIME_HOURS:
                  PLAYLIST_SET_RUNTIME_HOURS(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_RUNTIME_MINUTES:
                  PLAYLIST_SET_RUNTIME_MINUTES(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_RUNTIME_SECONDS:
                  PLAYLIST_SET_RUNTIME_SECONDS(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_YEAR:
                  PLAYLIST_SET_LAST_PLAYED_YEAR(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_MONTH:
                  PLAYLIST_SET_LAST_PLAYED_MONTH(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_DAY:
                  PLAYLIST_SET_LAST_PLAYED_DAY(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_HOUR:
                  PLAYLIST_SET_LAST_PLAYED_HOUR(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_MINUTE:
                  PLAYLIST_SET_LAST_PLAYED_MINUTE(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_LAST_PLAYED_SECOND:
                  PLAYLIST_SET_LAST_PLAYED_SECOND(pCtx->current_entry, v);
                  break;
               case PLAYLIST_JSON_PACKED_NONE:
                  break;
            }
         }
      }
   }
   else if (pCtx->object_depth == 1)
   {
      if (pCtx->array_depth == 0)
      {
         if (len && (pValue && *pValue))
         {
            /* Handle any top-level playlist metadata here */
            if (pCtx->current_meta_label_display_mode_val)
               *pCtx->current_meta_label_display_mode_val   = (enum playlist_label_display_mode)strtoul(pValue, NULL, 10);
            else if (pCtx->current_meta_thumbnail_mode_val)
               *pCtx->current_meta_thumbnail_mode_val       = (enum playlist_thumbnail_mode)strtoul(pValue, NULL, 10);
            else if (pCtx->current_meta_thumbnail_match_mode_val)
               *pCtx->current_meta_thumbnail_match_mode_val = (enum playlist_thumbnail_match_mode)strtoul(pValue, NULL, 10);
            else if (pCtx->current_meta_sort_mode_val)
               *pCtx->current_meta_sort_mode_val            = (enum playlist_sort_mode)strtoul(pValue, NULL, 10);
            else if (pCtx->current_meta_view)
            {
               unsigned long value = strtoul(pValue, NULL, 10);
               if (pCtx->current_meta_view == 1 && value < PLAYLIST_VIEW_SORT_LAST)
                  pCtx->playlist->view_sort_mode = (enum playlist_view_sort_mode)value;
               else if (pCtx->current_meta_view == 2 && value < PLAYLIST_VIEW_GROUP_LAST)
                  pCtx->playlist->view_group_mode = (enum playlist_view_group_mode)value;
            }
            else if (pCtx->current_meta_db_usage_val)
               *pCtx->current_meta_db_usage_val             = (enum playlist_sort_mode)strtoul(pValue, NULL, 10);
         }
      }
   }

   pCtx->current_entry_uint_val                = NULL;
   pCtx->current_entry_packed_val              = PLAYLIST_JSON_PACKED_NONE;
   pCtx->current_meta_label_display_mode_val   = NULL;
   pCtx->current_meta_thumbnail_mode_val       = NULL;
   pCtx->current_meta_thumbnail_match_mode_val = NULL;
   pCtx->current_meta_sort_mode_val            = NULL;
   pCtx->current_meta_view                     = 0;
   pCtx->current_meta_db_usage_val             = NULL;

   return true;
}

static bool JSONBoolHandler(void *context, bool value)
{
   JSONContext *pCtx = (JSONContext *)context;

   if (   (!(pCtx->flags & JSON_CTX_FLG_IN_ITEMS))
       && (pCtx->object_depth == 1)
       && (pCtx->array_depth  == 0)
       && pCtx->current_meta_bool_val)
      *pCtx->current_meta_bool_val = value;

   pCtx->current_meta_bool_val = NULL;

   return true;
}

/* A member name against a literal, by its length first: no call */
#define PLAYLIST_JSON_KEY_IS(lit) \
   (len == sizeof(lit) - 1 && !memcmp(pValue, lit, sizeof(lit) - 1))

static bool JSONObjectMemberHandler(void *context, const char *pValue, size_t len)
{
   JSONContext *pCtx = (JSONContext *)context;

   if (     (pCtx->flags & JSON_CTX_FLG_IN_ITEMS)
         && (pCtx->object_depth == 2))
   {
      if (pCtx->array_depth == 1)
      {
         /* Something went wrong */
         if (pCtx->current_string_val)
            return false;

         if (len && (!(pCtx->flags & JSON_CTX_FLG_CAPACITY_EXCEEDED)))
         {
            pCtx->current_string_val     = NULL;
            pCtx->current_entry_uint_val   = NULL;
            pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_NONE;
            pCtx->flags                 &= ~(JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT);
            switch (pValue[0])
            {
               case 'c':
                     if (PLAYLIST_JSON_KEY_IS("core_name"))
                        pCtx->current_string_val = &pCtx->current_entry->core_name;
                     else if (PLAYLIST_JSON_KEY_IS("core_path"))
                        pCtx->current_string_val = &pCtx->current_entry->core_path;
                     else if (PLAYLIST_JSON_KEY_IS("crc32"))
                        pCtx->current_string_val = &pCtx->current_entry->crc32;
                     break;
               case 'd':
                     if (PLAYLIST_JSON_KEY_IS("db_name"))
                        pCtx->current_string_val = &pCtx->current_entry->db_name;
                     break;
               case 'e':
                     if (PLAYLIST_JSON_KEY_IS("entry_slot"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_ENTRY_SLOT;
                     break;
               case 'l':
                     if (PLAYLIST_JSON_KEY_IS("label"))
                        pCtx->current_string_val = &pCtx->current_entry->label;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_day"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_DAY;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_hour"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_HOUR;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_minute"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_MINUTE;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_month"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_MONTH;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_second"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_SECOND;
                     else if (PLAYLIST_JSON_KEY_IS("last_played_year"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_LAST_PLAYED_YEAR;
                     break;
               case 'p':
                     if (PLAYLIST_JSON_KEY_IS("path"))
                        pCtx->current_string_val = &pCtx->current_entry->path;
                     break;
               case 'r':
                     if (PLAYLIST_JSON_KEY_IS("runtime_hours"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_RUNTIME_HOURS;
                     else if (PLAYLIST_JSON_KEY_IS("runtime_minutes"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_RUNTIME_MINUTES;
                     else if (PLAYLIST_JSON_KEY_IS("runtime_seconds"))
                        pCtx->current_entry_packed_val = PLAYLIST_JSON_PACKED_RUNTIME_SECONDS;
                     break;
               case 's':
                     if (PLAYLIST_JSON_KEY_IS("subsystem_ident"))
                        pCtx->current_string_val = &pCtx->current_entry->subsystem_ident;
                     else if (PLAYLIST_JSON_KEY_IS("subsystem_name"))
                        pCtx->current_string_val = &pCtx->current_entry->subsystem_name;
                     else if (PLAYLIST_JSON_KEY_IS("subsystem_roms"))
                        pCtx->flags |= (JSON_CTX_FLG_IN_SUBSYSTEM_CONTENT);
                     break;
            }
         }
      }
   }
   else if ((pCtx->object_depth == 1)
         && (pCtx->array_depth  == 0)
         && len)
   {
      pCtx->current_string_val                    = NULL;
      pCtx->current_meta_label_display_mode_val   = NULL;
      pCtx->current_meta_thumbnail_mode_val       = NULL;
      pCtx->current_meta_thumbnail_match_mode_val = NULL;
      pCtx->current_meta_sort_mode_val            = NULL;
      pCtx->current_meta_view                     = 0;
      pCtx->current_meta_db_usage_val             = NULL;
      pCtx->current_meta_bool_val                 = NULL;
      pCtx->flags                                &= ~(JSON_CTX_FLG_IN_ITEMS);

      switch (pValue[0])
      {
         case 'b':
            if (!strcmp(pValue, "base_content_directory"))
               pCtx->current_string_val = &pCtx->playlist->base_content_directory;
            break;
         case 'd':
            if (!strcmp(pValue, "default_core_path"))
               pCtx->current_string_val = &pCtx->playlist->default_core_path;
            else if (!strcmp(pValue, "default_core_name"))
               pCtx->current_string_val = &pCtx->playlist->default_core_name;
            break;
         case 'i':
            if (!strcmp(pValue, "items"))
            {
               /* the writer puts every header field before the items */
               if (pCtx->flags & JSON_CTX_FLG_HEADER_ONLY)
                  pCtx->flags |= JSON_CTX_FLG_HEADER_DONE;
               else
                  pCtx->flags |= JSON_CTX_FLG_IN_ITEMS;
            }
            break;
         case 'l':
            if (!strcmp(pValue, "label_display_mode"))
               pCtx->current_meta_label_display_mode_val = &pCtx->playlist->label_display_mode;
            else if (!strcmp(pValue, "left_thumbnail_mode"))
               pCtx->current_meta_thumbnail_mode_val     = &pCtx->playlist->left_thumbnail_mode;
            break;
         case 'r':
            if (!strcmp(pValue, "right_thumbnail_mode"))
               pCtx->current_meta_thumbnail_mode_val = &pCtx->playlist->right_thumbnail_mode;
            break;
         case 's':
            if (!strcmp(pValue, "scan_content_dir"))
               pCtx->current_string_val         = &pCtx->playlist->scan_record.content_dir;
            else if (!strcmp(pValue, "scan_file_exts"))
               pCtx->current_string_val         = &pCtx->playlist->scan_record.file_exts;
            else if (!strcmp(pValue, "scan_dat_file_path"))
               pCtx->current_string_val         = &pCtx->playlist->scan_record.dat_file_path;
            else if (string_is_equal(pValue, "scan_database_name"))
               pCtx->current_string_val         = &pCtx->playlist->scan_record.database_name;
            else if (!strcmp(pValue, "scan_search_recursively"))
               pCtx->current_meta_bool_val      = &pCtx->playlist->scan_record.search_recursively;
            else if (!strcmp(pValue, "scan_search_archives"))
               pCtx->current_meta_bool_val      = &pCtx->playlist->scan_record.search_archives;
            else if (!strcmp(pValue, "scan_filter_dat_content"))
               pCtx->current_meta_bool_val      = &pCtx->playlist->scan_record.filter_dat_content;
            else if (string_is_equal(pValue, "scan_omit_db_ref"))
               pCtx->current_meta_bool_val      = &pCtx->playlist->scan_record.omit_db_ref;
            else if (string_is_equal(pValue, "scan_db_usage"))
               pCtx->current_meta_db_usage_val  = (unsigned int*)&pCtx->playlist->scan_record.db_usage;
            else if (!strcmp(pValue, "scan_overwrite_playlist"))
               pCtx->current_meta_bool_val      = &pCtx->playlist->scan_record.overwrite_playlist;
            else if (!strcmp(pValue, "sort_mode"))
               pCtx->current_meta_sort_mode_val = &pCtx->playlist->sort_mode;
            break;
         case 'v':
            if (!strcmp(pValue, "view_sort_mode"))
               pCtx->current_meta_view = 1;
            else if (!strcmp(pValue, "view_group_mode"))
               pCtx->current_meta_view = 2;
            break;
         case 't':
            if (!strcmp(pValue, "thumbnail_match_mode"))
               pCtx->current_meta_thumbnail_match_mode_val     = &pCtx->playlist->thumbnail_match_mode;
            break;
      }
   }

   return true;
}

/* The value between the quotes of a line that starts with @key, or of
 * the part of it that does: lent from the line, which is cut at its end.
 * NULL if there is none. */
static char *playlist_old_format_value(char *line, const char *key, size_t len)
{
   char *end, *start;
   if (     strncmp(line, key, len)
         || !(start = strchr(line, '\"'))
         || !(end   = strchr(++start, '\"')))
      return NULL;
   *end = '\0';
   return start;
}

#define PLAYLIST_OLD_VALUE(line, key) \
   playlist_old_format_value(line, key, STRLEN_CONST(key))

/* ------------------------------------------------------------------ */
/* Resumable playlist parse                                            */
/*                                                                     */
/* playlist_init() runs the same machinery to completion, so the      */
/* blocking and budgeted paths cannot drift apart.  The parse state   */
/* is the parser plus the JSONContext (JSON) or the line-group        */
/* buffer (old format); rjson_next() plus the public context queries  */
/* reproduce the rjson_parse() driver exactly (a string at object     */
/* level with an odd context count is a member name; everything else  */
/* dispatches by type), so stopping between events loses nothing.     */
/* ------------------------------------------------------------------ */

/* Budget check cadence: JSON events are cheap, so consult the        */
/* budget once per batch; a power of two so the check is a mask.      */
#define PLAYLIST_PARSE_EVENT_BATCH 256
/* Autofix rewrites paths per entry; cheaper than events, pricier     */
/* than nothing. */
#define PLAYLIST_PARSE_AUTOFIX_BATCH 64

enum playlist_parse_phase
{
   PLAYLIST_PARSE_PHASE_JSON = 0,
   PLAYLIST_PARSE_PHASE_OLD,
   PLAYLIST_PARSE_PHASE_AUTOFIX,
   PLAYLIST_PARSE_PHASE_DONE,
   PLAYLIST_PARSE_PHASE_ERROR
};

struct playlist_parse
{
   playlist_t *playlist;
   intfstream_t *file;
   rjson_t *parser;                       /* JSON phase */
   JSONContext context;                   /* JSON phase */
   char (*line_buf)[PATH_MAX_LENGTH];     /* old-format phase */
   size_t autofix_idx;
   size_t oldref_len;
   size_t newref_len;
   unsigned events;
   enum playlist_parse_phase phase;
   bool res;
   bool autofix_scan_done;
   bool header_only;
   bool ended;                            /* the parser's last read got nothing */
};

static int playlist_parse_read(void *buf, int len, void *user)
{
   playlist_parse_t *p = (playlist_parse_t*)user;
   int got             = (int)intfstream_read(p->file, buf, len);
   p->ended            = got <= 0;
   return got;
}

/* After a read that broke off or a rewind that failed: what was read
 * must not take the place of the rest */
static void playlist_parse_mark_unread(playlist_parse_t *p)
{
   if (p->playlist->flags & CNT_PLAYLIST_FLG_UNREAD)
      return;
   RARCH_WARN("[Playlist] \"%s\" was not read whole, and is left as it is.\n",
         p->playlist->config.path);
   p->playlist->flags |= CNT_PLAYLIST_FLG_UNREAD;
}

static bool playlist_parse_at_end(playlist_parse_t *p)
{
   /* Use the size already read from the handle, or the RZIP logical
    * size. A short read from an unknown-size file leaves its error
    * on the stream without another pathname stat. */
   int64_t size = (p->playlist->flags & CNT_PLAYLIST_FLG_COMPRESSED)
         ? intfstream_get_size(p->file) : p->playlist->file_size;
   if (intfstream_error(p->file))
      return false;
   return size <= 0 || intfstream_tell(p->file) == size;
}

/* After a read that got nothing */
static void playlist_parse_check_end(playlist_parse_t *p)
{
   if (!playlist_parse_at_end(p))
      playlist_parse_mark_unread(p);
}

static void playlist_parse_close_io(playlist_parse_t *p)
{
   if (p->parser)
   {
      /* A live parser means the JSON phase never finished - an
       * abort (or end after an unfinished step) mid-document.  The
       * same staged-entry hazard the finish path handles applies
       * here: an entry reserved one past the committed length with
       * members already strdup'd into it. */
      if (     p->playlist
            && p->context.current_entry
            && p->context.current_entry ==
                  p->playlist->entries + p->playlist->entries_len)
      {
         playlist_free_entry(p->playlist, p->context.current_entry);
         p->context.current_entry = NULL;
      }
      rjson_free(p->parser);
      p->parser = NULL;
   }
   if (p->file)
   {
      intfstream_close(p->file);
      free(p->file);
      p->file   = NULL;
   }
   if (p->line_buf)
   {
      free(p->line_buf);
      p->line_buf = NULL;
   }
}

/* Decide what follows the parse: the autofix pass when it applies,   */
/* completion otherwise.  Mirrors the condition playlist_init         */
/* historically evaluated after playlist_read_file returned.          */
/* The scan record's paths under the base content directory @p's
 * config names, as autofix moves them. */
static void playlist_rebase_scan_record(playlist_t *playlist,
      size_t oldref_len, size_t newref_len)
{
   char tmp[PATH_MAX_LENGTH];

   if (playlist->scan_record.content_dir && *playlist->scan_record.content_dir)
   {
      tmp[0] = '\0';
      path_replace_base_path_and_convert_to_local_file_system(tmp,
            playlist->scan_record.content_dir,
            playlist->base_content_directory, oldref_len,
            playlist->config.base_content_directory, newref_len,
            sizeof(tmp));
      playlist_entry_replace_str(playlist, &playlist->scan_record.content_dir, tmp);
   }
   if (playlist->scan_record.dat_file_path && *playlist->scan_record.dat_file_path)
   {
      tmp[0] = '\0';
      path_replace_base_path_and_convert_to_local_file_system(tmp,
            playlist->scan_record.dat_file_path,
            playlist->base_content_directory, oldref_len,
            playlist->config.base_content_directory, newref_len,
            sizeof(tmp));
      playlist_entry_replace_str(playlist, &playlist->scan_record.dat_file_path, tmp);
   }
}

static void playlist_parse_enter_autofix(playlist_parse_t *p)
{
   playlist_t *playlist = p->playlist;

   playlist_parse_close_io(p);

   if (!p->res)
   {
      p->phase = PLAYLIST_PARSE_PHASE_ERROR;
      return;
   }

   /* The header alone: its scan record moves as autofix would move
    * it, in memory - there are no entries to fix and nothing is
    * saved. */
   if (p->header_only)
   {
      if (    playlist->config.autofix_paths
          && !string_is_equal(playlist->base_content_directory,
               playlist->config.base_content_directory)
          && playlist->base_content_directory
          && *playlist->base_content_directory)
         playlist_rebase_scan_record(playlist,
               strlen(playlist->base_content_directory),
               strlen(playlist->config.base_content_directory));
      p->phase = PLAYLIST_PARSE_PHASE_DONE;
      return;
   }

   if (    *playlist->config.base_content_directory
       && !string_is_equal(playlist->base_content_directory,
            playlist->config.base_content_directory)
       && playlist->base_content_directory
       && *playlist->base_content_directory)
   {
      p->oldref_len = strlen(playlist->base_content_directory);
      p->newref_len = strlen(playlist->config.base_content_directory);
      p->phase      = PLAYLIST_PARSE_PHASE_AUTOFIX;
      return;
   }

   /* No fixing applies; but when autofix is on the base content
    * directory record must still be refreshed and the file saved -
    * the tail playlist_init always ran. */
   if (    *playlist->config.base_content_directory
       && !string_is_equal(playlist->base_content_directory,
            playlist->config.base_content_directory))
   {
      p->phase      = PLAYLIST_PARSE_PHASE_AUTOFIX;
      p->autofix_idx = playlist->entries_len;   /* skip entries */
      return;
   }

   p->phase = PLAYLIST_PARSE_PHASE_DONE;
}

/* One budgeted slice of the JSON event stream.  This is the          */
/* rjson_parse() driver, transcribed: same handlers, same member      */
/* discrimination, same stop conditions - with a budget consult       */
/* between event batches.                                             */
static int playlist_parse_step_json(playlist_parse_t *p,
      bool (*budget_cb)(void *), void *budget_ud)
{
   playlist_t *playlist   = p->playlist;
   rjson_t *parser        = p->parser;
   JSONContext context;   /* alias for the moved error block below */
   enum rjson_type stop;

   for (;;)
   {
      enum rjson_type t;
      bool ok = true;

      if (     budget_cb
            && ((++p->events & (PLAYLIST_PARSE_EVENT_BATCH - 1)) == 0)
            && !budget_cb(budget_ud))
         return 0;

      t = rjson_next(parser);

      switch (t)
      {
         case RJSON_STRING:
            {
               size_t _len;
               const char *str = rjson_get_string(parser, &_len);
               if (     rjson_get_context_type(parser) == RJSON_OBJECT
                     && (rjson_get_context_count(parser) & 1))
                  ok = JSONObjectMemberHandler(&p->context, str, _len);
               else
                  ok = JSONStringHandler(&p->context, str, _len);
            }
            break;
         case RJSON_NUMBER:
            {
               size_t _len;
               const char *str = rjson_get_string(parser, &_len);
               ok = JSONNumberHandler(&p->context, str, _len);
            }
            break;
         case RJSON_OBJECT:
            ok = JSONStartObjectHandler(&p->context);
            break;
         case RJSON_OBJECT_END:
            ok = JSONEndObjectHandler(&p->context);
            break;
         case RJSON_ARRAY:
            ok = JSONStartArrayHandler(&p->context);
            break;
         case RJSON_ARRAY_END:
            ok = JSONEndArrayHandler(&p->context);
            break;
         case RJSON_TRUE:
            ok = JSONBoolHandler(&p->context, true);
            break;
         case RJSON_FALSE:
            ok = JSONBoolHandler(&p->context, false);
            break;
         case RJSON_NULL:
            /* The driver was given no null handler: a no-op. */
            break;
         case RJSON_ERROR:
         case RJSON_DONE:
         default:
            stop = t;
            goto stopped;
      }

      if (!ok)
      {
         stop = t;
         goto stopped;
      }
      if (p->context.flags & JSON_CTX_FLG_HEADER_DONE)
      {
         stop = RJSON_DONE;
         goto stopped;
      }
   }

stopped:
   context = p->context;   /* the moved block below reads context.flags */
   /* Between two tokens a failed read passes for the end */
   if (p->ended)
      playlist_parse_check_end(p);
   if (stop != RJSON_DONE)
      {
         if (context.flags & JSON_CTX_FLG_OOM)
         {
            RARCH_WARN("[Playlist] Ran out of memory while parsing JSON playlist.\n");
            p->res = false;
         }
         else
         {
            playlist->flags |= CNT_PLAYLIST_FLG_DAMAGED;
            RARCH_WARN("[Playlist] Error parsing chunk:\n---snip---\n%.*s\n---snip---\n",
                  rjson_get_source_context_len(parser),
                  rjson_get_source_context_buf(parser));
            RARCH_WARN("[Playlist] Error: Invalid JSON at line %d, column %d - %s.\n",
                  (int)rjson_get_source_line(parser),
                  (int)rjson_get_source_column(parser),
                  (*rjson_get_error(parser) ? rjson_get_error(parser) : "format error"));
         }
      }

   /* A parse that stopped inside an items object - malformed
    * input or OOM - leaves an entry staged in the slot one past
    * the committed length: JSONStartObjectHandler only reserves
    * the slot (playlist_entries_fit) and the commit happens
    * in JSONEndObjectHandler, which never ran.  playlist_free
    * walks the committed length only, so any members already
    * strdup'd into the staged slot would leak.  Between complete
    * entries current_entry legitimately points at the LAST
    * committed slot, so only the one-past position identifies a
    * staged entry. */
   if (     p->context.current_entry
         && p->context.current_entry ==
               playlist->entries + playlist->entries_len)
      playlist_free_entry(playlist, p->context.current_entry);

   playlist_parse_enter_autofix(p);
   return (p->phase == PLAYLIST_PARSE_PHASE_ERROR) ? -1 : 1;
}

/* One budgeted slice of the old six-line format: a group per         */
/* iteration, budget between groups.                                  */
static int playlist_parse_step_old(playlist_parse_t *p,
      bool (*budget_cb)(void *), void *budget_ud)
{
   playlist_t *playlist              = p->playlist;
   intfstream_t *file                = p->file;
   char (*line_buf)[PATH_MAX_LENGTH] = p->line_buf;

   for (;;)
   {
      size_t i;
      size_t lines_read = 0;
      size_t _len       = playlist->entries_len;

      if (budget_cb && !budget_cb(budget_ud))
         return 0;

      /* Attempt to read the next 'PLAYLIST_ENTRIES'
       * lines from the file */
      for (i = 0; i < PLAYLIST_ENTRIES; i++)
      {
         *line_buf[i] = '\0';

         if (!intfstream_gets(file, line_buf[i], sizeof(line_buf[i])))
            break;
         /* A short last field may be a read failure that would go
          * unnoticed if accepting the entry reaches capacity. */
         if (i == PLAYLIST_ENTRIES - 1)
         {
            size_t len = strlen(line_buf[i]);
            if (len < sizeof(line_buf[i]) - 1
                  && (!len || line_buf[i][len - 1] != '\n')
                  && !playlist_parse_at_end(p))
               break;
         }
         /* Ensure line is NULL terminated, regardless of
          * Windows or Unix line endings */
         string_replace_all_chars(line_buf[i], '\r', '\0');
         string_replace_all_chars(line_buf[i], '\n', '\0');

         lines_read++;
      }

      /* If a 'full set' of lines were read, then this
       * is a valid playlist entry */
      if (lines_read < PLAYLIST_ENTRIES)
         playlist_parse_check_end(p);
      /* One too many: what comes after the entries is still to be read.
       * The file has more than is kept, as with JSON. */
      else if (_len >= playlist->config.capacity)
      {
         playlist->flags |= CNT_PLAYLIST_FLG_MOD;
         continue;
      }
      else
      {
         struct playlist_entry* entry;

         if (!playlist_entries_fit(playlist, _len + 1))
         {
            p->res = false; /* out of memory */
            break;
         }
         playlist->entries_len = _len + 1;
         entry = &playlist->entries[_len];

         memset(entry, 0, sizeof(*entry));

         /* Path */
         if (*line_buf[0])
            entry->path      = playlist_str_read(playlist, line_buf[0]);
         /* Label */
         if (*line_buf[1])
            entry->label     = playlist_str_read(playlist, line_buf[1]);
         /* Core_path */
         if (*line_buf[2])
            entry->core_path = playlist_str_read(playlist, line_buf[2]);
         /* Core_name */
         if (*line_buf[3])
            entry->core_name = playlist_str_read(playlist, line_buf[3]);
         /* CRC32 */
         if (*line_buf[4])
            entry->crc32     = playlist_str_read(playlist, line_buf[4]);
         /* db_name */
         if (*line_buf[5])
            entry->db_name   = playlist_str_read(playlist, line_buf[5]);
         continue;
      }
      /* If fewer than 'PLAYLIST_ENTRIES' lines were
       * read, then this is metadata */
      {
         char *value, *name;

         /* Default core. If one is empty, the other should be ignored. */
         if (     lines_read > 1
               && (value = PLAYLIST_OLD_VALUE(line_buf[0], "default_core_path"))
               && (name  = PLAYLIST_OLD_VALUE(line_buf[1], "default_core_name"))
               && *value && *name)
         {
            playlist->default_core_path = strdup(value);
            playlist->default_core_name = strdup(name);
         }

         if (     lines_read > 2
               && (value = PLAYLIST_OLD_VALUE(line_buf[2], "label_display_mode")))
         {
            unsigned mode = string_to_unsigned(value);
            if (mode <= LABEL_DISPLAY_MODE_KEEP_REGION_AND_DISC_INDEX)
               playlist->label_display_mode = (enum playlist_label_display_mode)mode;
         }

         /* Right|left */
         if (     lines_read > 3
               && (value = PLAYLIST_OLD_VALUE(line_buf[3], "thumbnail_mode"))
               && (name  = strchr(value, '|')))
         {
            unsigned mode;
            *name++ = '\0';
            mode    = string_to_unsigned(value);
            if (mode <= PLAYLIST_THUMBNAIL_MODE_LOGOS)
               playlist->right_thumbnail_mode = (enum playlist_thumbnail_mode)mode;
            mode    = string_to_unsigned(name);
            if (mode <= PLAYLIST_THUMBNAIL_MODE_LOGOS)
               playlist->left_thumbnail_mode  = (enum playlist_thumbnail_mode)mode;
         }

         /* Five metadata lines are kept: older readers read only the
          * first value of the last one. That one is cut off from the
          * others when read, so they are found first. */
         if (     lines_read > 4
               && !strncmp(line_buf[4], "sort_mode", STRLEN_CONST("sort_mode")))
         {
            unsigned mode;
            char *view_sort  = strstr(line_buf[4], "view_sort_mode");
            char *view_group = strstr(line_buf[4], "view_group_mode");
            char *match      = strstr(line_buf[4], "thumbnail_match_mode");

            if (     view_sort
                  && (value = PLAYLIST_OLD_VALUE(view_sort, "view_sort_mode"))
                  && (mode  = string_to_unsigned(value)) < PLAYLIST_VIEW_SORT_LAST)
               playlist->view_sort_mode = (enum playlist_view_sort_mode)mode;
            if (     view_group
                  && (value = PLAYLIST_OLD_VALUE(view_group, "view_group_mode"))
                  && (mode  = string_to_unsigned(value)) < PLAYLIST_VIEW_GROUP_LAST)
               playlist->view_group_mode = (enum playlist_view_group_mode)mode;
            if (     match
                  && (value = PLAYLIST_OLD_VALUE(match, "thumbnail_match_mode"))
                  && (mode  = string_to_unsigned(value))
                        <= PLAYLIST_THUMBNAIL_MATCH_MODE_WITH_FILENAME)
               playlist->thumbnail_match_mode = (enum playlist_thumbnail_match_mode)mode;
            if (     (value = PLAYLIST_OLD_VALUE(line_buf[4], "sort_mode"))
                  && (mode  = string_to_unsigned(value)) <= PLAYLIST_SORT_MODE_OFF)
               playlist->sort_mode = (enum playlist_sort_mode)mode;
         }
      }
      break;
   }

   playlist_parse_enter_autofix(p);
   return (p->phase == PLAYLIST_PARSE_PHASE_ERROR) ? -1 : 1;
}

/* The autofix pass playlist_init historically ran after reading:     */
/* per-entry path rewriting when the recorded base content directory  */
/* differs from the configured one, then the scan-record fixups and   */
/* the refreshed record + save.                                       */
static int playlist_parse_step_autofix(playlist_parse_t *p,
      bool (*budget_cb)(void *), void *budget_ud)
{
   playlist_t *playlist = p->playlist;
   size_t count         = playlist->entries_len;
   bool save            = !playlist->config.old_format;
   char tmp_entry_path[PATH_MAX_LENGTH];

   if (     playlist->base_content_directory
         && *playlist->base_content_directory)
   {
      for (; p->autofix_idx < count; p->autofix_idx++)
      {
         size_t j;
         struct playlist_entry* entry = &playlist->entries[p->autofix_idx];

         if (     budget_cb
               && ((p->autofix_idx & (PLAYLIST_PARSE_AUTOFIX_BATCH - 1)) == 0)
               && !budget_cb(budget_ud))
            return 0;

         if (!entry || (!entry->path || !*entry->path))
            continue;

         /* Fix entry path */
         tmp_entry_path[0] = '\0';
         path_replace_base_path_and_convert_to_local_file_system(
               tmp_entry_path, entry->path,
               playlist->base_content_directory, p->oldref_len,
               playlist->config.base_content_directory, p->newref_len,
               sizeof(tmp_entry_path));

         /* A path that cannot be replaced keeps the one it had. The
          * entry stays usable under its old base directory, which is
          * better than losing the path it was found by. */
         if (!playlist_entry_replace_str(playlist, &entry->path, tmp_entry_path))
            continue;

         /* Fix subsystem roms paths*/
         if (     (entry->subsystem_roms)
               && (entry->subsystem_roms->size > 0))
         {
            struct subsystem_paths *subsystem_roms_new_paths = NULL;

            for (j = 0; j < entry->subsystem_roms->size; j++)
            {
               const char* subsystem_rom_path = subsystem_path_at(entry->subsystem_roms, j);

               if (!subsystem_rom_path || !*subsystem_rom_path)
                  continue;

               tmp_entry_path[0] = '\0';
               path_replace_base_path_and_convert_to_local_file_system(
                     tmp_entry_path,
                     subsystem_rom_path,
                     playlist->base_content_directory, p->oldref_len,
                     playlist->config.base_content_directory, p->newref_len,
                     sizeof(tmp_entry_path));
               if (!subsystem_paths_append(&subsystem_roms_new_paths, tmp_entry_path))
               {
                  free(subsystem_roms_new_paths);
                  p->res   = false;
                  p->phase = PLAYLIST_PARSE_PHASE_ERROR;
                  return -1;
               }
            }

            free(entry->subsystem_roms);
            entry->subsystem_roms = subsystem_roms_new_paths;
         }
      }

      if (!p->autofix_scan_done)
      {
         p->autofix_scan_done = true;

         /* Fix the scan record's content directory and DAT file */
         playlist_rebase_scan_record(playlist, p->oldref_len, p->newref_len);
      }
      save = true;
   }

   /* Update playlist base content directory*/
   if (playlist->base_content_directory)
      free(playlist->base_content_directory);
   playlist->base_content_directory = strdup(playlist->config.base_content_directory);

   p->phase = PLAYLIST_PARSE_PHASE_DONE;
   /* The old format has no place for the directory: with no path
    * changed, each load would write the file as it is */
   if (!save || p->oldref_len || !playlist->config.autofix_paths)
      return 1;

   /* Save playlist */
   playlist->flags   |=  CNT_PLAYLIST_FLG_MOD;
   playlist_write_file(playlist);

   /* The write changed the file this stamp describes - same hazard
    * as the format conversion in playlist_init_cached_install, and
    * playlist_cached_after_write() cannot refresh a playlist not
    * yet installed.  Left stale, the reuse check never matches. */
   playlist->file_size = path_get_size(playlist->config.path);
   return 1;
}

/* A list with nothing in it, for @config */
static playlist_t *playlist_new(const playlist_config_t *config)
{
   playlist_t *playlist = (playlist_t*)malloc(sizeof(*playlist));

   if (!playlist)
      return NULL;

   /* Set initial values */
   playlist->flags                          = 0;
   playlist->default_core_name              = NULL;
   playlist->default_core_path              = NULL;
   playlist->base_content_directory         = NULL;
   playlist->entries                        = NULL;
   playlist->entries_mem                    = NULL;
   playlist->entries_len                    = 0;
   playlist->entries_cap                    = 0;
   playlist->strings                        = NULL;
   playlist->label_display_mode             = LABEL_DISPLAY_MODE_DEFAULT;
   playlist->right_thumbnail_mode           = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   playlist->left_thumbnail_mode            = PLAYLIST_THUMBNAIL_MODE_DEFAULT;
   playlist->thumbnail_match_mode           = PLAYLIST_THUMBNAIL_MATCH_MODE_DEFAULT;
   playlist->sort_mode                      = PLAYLIST_SORT_MODE_DEFAULT;
   playlist->view_sort_mode                 = PLAYLIST_VIEW_SORT_DEFAULT;
   playlist->view_group_mode                = PLAYLIST_VIEW_GROUP_NONE;

   playlist->scan_record.search_recursively = false;
   playlist->scan_record.search_archives    = false;
   playlist->scan_record.filter_dat_content = false;
   playlist->scan_record.overwrite_playlist = false;
   playlist->scan_record.omit_db_ref        = false;
   playlist->scan_record.content_dir        = NULL;
   playlist->scan_record.file_exts          = NULL;
   playlist->scan_record.dat_file_path      = NULL;
   playlist->scan_record.database_name      = NULL;
   playlist->scan_record.db_usage           = 4; /*MANUAL_CONTENT_SCAN_USE_DB_NONE*/

   /* Cache configuration parameters */
   if (playlist_config_copy(config, &playlist->config))
      return playlist;
   playlist_free(playlist);
   return NULL;
}

/* Whether the folder of a local list is gone, as with its drive. That of
 * a share does not say when it is asked. */
static bool playlist_folder_is_away(const char *path)
{
   char dir[PATH_MAX_LENGTH];
   if (path_is_share(path))
      return false;
   fill_pathname_basedir(dir, path, sizeof(dir));
   return *dir && !path_is_directory(dir);
}

static playlist_parse_t *playlist_parse_begin_ex(
      const playlist_config_t *config, bool header_only)
{
   playlist_parse_t *p  = NULL;
   playlist_t *playlist = playlist_new(config);
   int test_char;

   if (!playlist)
      return NULL;
   if (!(p = (playlist_parse_t*)calloc(1, sizeof(*p))))
      goto error;

   p->playlist = playlist;
   p->res      = true;
   p->phase    = PLAYLIST_PARSE_PHASE_DONE;   /* until proven otherwise */
   if ((p->header_only = header_only))
   {
      playlist->flags  |= CNT_PLAYLIST_FLG_HEADER_ONLY;
      p->context.flags |= JSON_CTX_FLG_HEADER_ONLY;
   }

#if defined(HAVE_COMPRESSION)
      /* Always use RZIP interface when reading playlists
       * > this will automatically handle uncompressed
       *   data */
   p->file = intfstream_open_rzip_file(
         playlist->config.path,
         RETRO_VFS_FILE_ACCESS_READ);
#else
   p->file = intfstream_open_file(
         playlist->config.path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
#endif

   /* If playlist file does not exist,
    * create an empty playlist instead */
   if (!p->file)
   {
      /* Records -1, exactly as the stat did for a missing file, so
       * a later reuse check compares like with like. */
      playlist->file_size = path_get_size(playlist->config.path);
      /* An empty file does not open either, and has nothing to keep. One
       * whose folder is gone with its drive may be there when it is back */
      if (     playlist->file_size != 0
            && (  path_presence_soon(playlist->config.path) != 0
               || playlist_folder_is_away(playlist->config.path)))
      {
         RARCH_WARN("[Playlist] \"%s\" could not be read, and is left as it is.\n",
               playlist->config.path);
         playlist->flags |= CNT_PLAYLIST_FLG_UNREAD;
      }
      playlist_parse_enter_autofix(p);
      return p;
   }

   if (intfstream_is_compressed(p->file))
   {
      playlist->flags    |=  CNT_PLAYLIST_FLG_COMPRESSED;
      /* The size stamp must be the ON-DISK size: it is compared
       * against path_get_size() to decide whether a cached playlist
       * is still current.  A compressed stream reports the
       * UNCOMPRESSED size from its rzip header - a different number
       * entirely - so this case still pays the stat. */
      playlist->file_size = path_get_size(playlist->config.path);
   }
   else
   {
      playlist->flags    &= ~CNT_PLAYLIST_FLG_COMPRESSED;
      /* Uncompressed: the stream is the file, and its size is the
       * on-disk size the reuse check wants.  Taking it from the
       * handle already open saves a stat per playlist read - one
       * filesystem round trip on the network VFS backends, on a
       * path the menu takes for every playlist it has not cached. */
      playlist->file_size = intfstream_get_size(p->file);
   }

   /* Detect format of playlist
    * > Read file until we find the first printable
    *   non-whitespace ASCII character */
   do
   {
      /* Read error or EOF (end of file) */
      if ((test_char = intfstream_getc(p->file)) == EOF)
      {
         /* Empty file: an empty playlist, successfully. */
         playlist_parse_check_end(p);
         playlist_parse_enter_autofix(p);
         return p;
      }
   }while(!isgraph(test_char) || test_char > 0x7F);

   if (test_char != '{')
      playlist->flags |=  (CNT_PLAYLIST_FLG_OLD_FMT);
   else
      playlist->flags &= ~(CNT_PLAYLIST_FLG_OLD_FMT);

   /* Reset file to start */
   intfstream_rewind(p->file);
   if (intfstream_error(p->file))
      playlist_parse_mark_unread(p);

   if (!(playlist->flags & CNT_PLAYLIST_FLG_OLD_FMT))
   {
      p->context.playlist = playlist;

      if (!(p->parser = rjson_open_user(playlist_parse_read, p,
                  rjson_stream_io_size(intfstream_get_size(p->file)))))
      {
         RARCH_ERR("[Playlist] Failed to create JSON parser.\n");
         playlist_parse_enter_autofix(p);
         return p;
      }

      rjson_set_options(p->parser,
              RJSON_OPTION_ALLOW_UTF8BOM
            | RJSON_OPTION_ALLOW_COMMENTS
            | RJSON_OPTION_ALLOW_UNESCAPED_CONTROL_CHARACTERS
            | RJSON_OPTION_REPLACE_INVALID_ENCODING);

      p->phase = PLAYLIST_PARSE_PHASE_JSON;
      return p;
   }

   /* The old format has no scan settings: a header read is done. */
   if (p->header_only)
   {
      playlist_parse_enter_autofix(p);
      return p;
   }

   /* Heap-held: at six entries this is 3 KiB even at the console
    * path length, on the playlist load path that runs from task
    * threads.  On allocation failure the legacy-format file simply
    * reads as empty, matching every other read failure here. */
   if (!(p->line_buf = (char (*)[PATH_MAX_LENGTH])
         calloc(PLAYLIST_ENTRIES, PATH_MAX_LENGTH)))
   {
      playlist_parse_enter_autofix(p);
      return p;
   }

   p->phase = PLAYLIST_PARSE_PHASE_OLD;
   return p;

error:
   playlist_free(playlist);
   return NULL;
}

playlist_parse_t *playlist_parse_begin(const playlist_config_t *config)
{
   return playlist_parse_begin_ex(config, false);
}

playlist_parse_t *playlist_parse_begin_header(const playlist_config_t *config)
{
   return playlist_parse_begin_ex(config, true);
}

int playlist_parse_step(playlist_parse_t *p,
      bool (*budget_cb)(void *), void *budget_ud)
{
   if (!p)
      return -1;

   for (;;)
   {
      int r;
      switch (p->phase)
      {
         case PLAYLIST_PARSE_PHASE_JSON:
            r = playlist_parse_step_json(p, budget_cb, budget_ud);
            break;
         case PLAYLIST_PARSE_PHASE_OLD:
            r = playlist_parse_step_old(p, budget_cb, budget_ud);
            break;
         case PLAYLIST_PARSE_PHASE_AUTOFIX:
            r = playlist_parse_step_autofix(p, budget_cb, budget_ud);
            break;
         case PLAYLIST_PARSE_PHASE_DONE:
            return 1;
         case PLAYLIST_PARSE_PHASE_ERROR:
         default:
            return -1;
      }
      if (r <= 0)
         return r;
      /* Phase completed; the next phase may still fit the budget -
       * loop and let its own budget consults decide. */
      if (p->phase == PLAYLIST_PARSE_PHASE_DONE)
         return 1;
      if (p->phase == PLAYLIST_PARSE_PHASE_ERROR)
         return -1;
   }
}

playlist_t *playlist_parse_end(playlist_parse_t *p)
{
   playlist_t *playlist = NULL;

   if (!p)
      return NULL;

   playlist_parse_close_io(p);

   if (p->phase == PLAYLIST_PARSE_PHASE_DONE)
   {
      playlist = p->playlist;
      p->playlist = NULL;
   }
   else if (p->playlist)
      playlist_free(p->playlist);

   free(p);
   return playlist;
}

void playlist_parse_abort(playlist_parse_t *p)
{
   if (!p)
      return;
   playlist_parse_close_io(p);
   if (p->playlist)
      playlist_free(p->playlist);
   free(p);
}


void playlist_free_cached(void)
{
   /* what was written since no longer has a cache to tell */
   playlist_cached_apply_writes();
   if (playlist_cached && !(playlist_cached->flags & CNT_PLAYLIST_FLG_CACHED_EXT))
      playlist_free(playlist_cached);
   playlist_cached       = NULL;
   playlist_cached_stale = false;
}

playlist_t *playlist_get_cached(void)
{
   if (playlist_cached)
      return playlist_cached;
   return NULL;
}

/* May the cached playlist stand in for the one being asked for?
 *
 * Reading a playlist is not cheap - a large one is tens of milliseconds
 * of JSON parsing and six allocations per entry - and the menu asks for
 * the same file every time it rebuilds a display list, so answering
 * from the cache is the difference between paying that once and paying
 * it on every navigation.
 *
 * The bar for reuse is deliberately high, because the previous
 * behaviour of always re-reading was never wrong. Everything the parse
 * depends on has to match: the file, and every config field that
 * changes how it is read or what is kept from it.  Anything modified
 * inside this process invalidates the cache where it happens, so this
 * only has to catch changes made behind our back - for which the file
 * size is the one signal the VFS layer offers portably. */
static bool playlist_cached_is_reusable(const playlist_config_t *config)
{
   playlist_cached_apply_writes();
   if (!playlist_cached || playlist_cached_stale)
      return false;
   if (!string_is_equal(playlist_cached->config.path, config->path))
      return false;
   if (     playlist_cached->config.capacity            != config->capacity
         || playlist_cached->config.old_format          != config->old_format
         || playlist_cached->config.compress            != config->compress
         || playlist_cached->config.fuzzy_archive_match != config->fuzzy_archive_match
         || playlist_cached->config.autofix_paths       != config->autofix_paths)
      return false;
   /* Only compare the recorded base when autofix could act on it
    * (playlist_parse_enter_autofix's own gate).  With autofix off a
    * fresh parse leaves the record alone, so the cache is exactly
    * what a re-read would produce - comparing unconditionally
    * rejected such a playlist forever (issue #19427: every rebuild
    * freed the playlist just installed and restarted the read). */
   if (     config->autofix_paths
         && !string_is_equal(playlist_cached->base_content_directory
            ? playlist_cached->base_content_directory : "",
            config->base_content_directory))
      return false;
   /* The list that waited for the read, or it would read on without end */
   if (playlist_cached->flags & CNT_PLAYLIST_FLG_UNREAD_LIST)
   {
      playlist_cached->flags &= ~CNT_PLAYLIST_FLG_UNREAD_LIST;
      return true;
   }
   /* Changed underneath us since it was read. */
   if (playlist_cached->file_size != path_get_size(config->path))
      return false;
   return true;
}

/* Shared tail of the cached-init paths: sync the on-disk
 * format/compression with the requested settings and install the
 * playlist as the cache.  Main-thread only, like every other
 * mutation of playlist_cached. */
static void playlist_init_cached_install(playlist_t *playlist)
{
#if defined(HAVE_COMPRESSION)
   bool pl_compressed = ((playlist->flags & CNT_PLAYLIST_FLG_COMPRESSED) > 0);
#endif
   bool pl_old_fmt    = ((playlist->flags & CNT_PLAYLIST_FLG_OLD_FMT)    > 0);
   /* If playlist format/compression state
    * does not match requested settings, update
    * file on disk immediately */
   if (
#if defined(HAVE_COMPRESSION)
       (pl_compressed != playlist->config.compress) ||
#endif
       (pl_old_fmt != playlist->config.old_format))
   {
      playlist_write_file(playlist);
      /* The rewrite changed the file this playlist records the size
       * of - a format or compression conversion changes it a lot -
       * so the stamp taken at read time now describes a file that no
       * longer exists.  Left stale, playlist_cached_is_reusable()
       * compares it against the new on-disk size, never matches, and
       * every subsequent request re-reads and re-parses the same
       * playlist for as long as the on-disk format disagrees with
       * the settings.  playlist_write_file() cannot refresh it
       * itself here: it defers to playlist_cached_after_write(),
       * which only knows how to update the playlist that is already
       * installed as the cache, and this one is installed below. */
      playlist->file_size = path_get_size(playlist->config.path);
   }

   /* Read again once it can be */
   if (playlist->flags & CNT_PLAYLIST_FLG_UNREAD)
      playlist->file_size = -1;

   playlist_free_cached();
   playlist_cached       = playlist;
   playlist_cached_stale = false;
}

bool playlist_init_cached(const playlist_config_t *config)
{
   playlist_t *playlist;

   if (playlist_cached_is_reusable(config))
      return true;

   playlist_free_cached();

   if (!(playlist = playlist_init(config)))
      return false;

   playlist_init_cached_install(playlist);
   return true;
}

/* ------------------------------------------------------------------ */
/* Deferred cached init: the same contract as playlist_init_cached,   */
/* spread over budgeted steps.  One pending parse at a time (the      */
/* menu asks for one playlist at a time); a request for a different   */
/* playlist abandons the previous pending parse.                      */
/*                                                                    */
/* Threading discipline mirrors menu_dirwalk: _deferred and _finish   */
/* run on the main thread (they touch the global cache);              */
/* _continue only advances the private parse handle, so a worker      */
/* task may drive it, with the install handed back to the main        */
/* thread through _finish.                                            */
/* ------------------------------------------------------------------ */

static playlist_parse_t   *playlist_cached_pending        = NULL;
static playlist_config_t   playlist_cached_pending_config;

static bool playlist_config_matches(const playlist_config_t *a,
      const playlist_config_t *b)
{
   return  string_is_equal(a->path, b->path)
        && string_is_equal(a->base_content_directory, b->base_content_directory)
        && (a->capacity            == b->capacity)
        && (a->old_format          == b->old_format)
        && (a->compress            == b->compress)
        && (a->fuzzy_archive_match == b->fuzzy_archive_match)
        && (a->autofix_paths       == b->autofix_paths);
}

bool playlist_is_modified(const playlist_t *playlist)
{
   return playlist && (playlist->flags & CNT_PLAYLIST_FLG_MOD);
}

bool playlist_cached_adopt(playlist_t *playlist)
{
   /* Unsaved changes (a failed write) would make the cache
    * disagree with its file */
   if (     !playlist || !playlist_cached
         || (playlist->flags & (CNT_PLAYLIST_FLG_MOD | CNT_PLAYLIST_FLG_UNREAD))
         || !playlist_config_matches(&playlist_cached->config,
               &playlist->config))
      return false;
   /* Its own write may already have marked the old cache stale */
   playlist_cached_apply_writes();
   /* Written on another thread, as the playlist it is: its stamp is
    * the file it just wrote, with no read back to take it */
   playlist->file_size   = path_get_size(playlist->config.path);
   playlist_free_cached();
   playlist_cached       = playlist;
   playlist_cached_stale = false;
   return true;
}

/* True while a deferred cached init is part way through a read. */
bool playlist_init_cached_pending(void)
{
   return playlist_cached_pending != NULL;
}

void playlist_init_cached_defer_abort(void)
{
   if (playlist_cached_pending)
   {
      playlist_parse_abort(playlist_cached_pending);
      playlist_cached_pending = NULL;
   }
}

int playlist_init_cached_continue(bool (*budget_cb)(void *), void *budget_ud)
{
   int r;
   if (!playlist_cached_pending)
      return -1;
   if ((r = playlist_parse_step(playlist_cached_pending,
         budget_cb, budget_ud)) == 0)
      return 0;
   if (r < 0)
   {
      playlist_init_cached_defer_abort();
      return -1;
   }
   /* Parse complete; the playlist is not yet installed - that step
    * belongs to playlist_init_cached_finish() on the main thread. */
   return 1;
}

int playlist_init_cached_finish(void)
{
   playlist_t *playlist;
   if (!playlist_cached_pending)
      return -1;
   playlist                = playlist_parse_end(playlist_cached_pending);
   playlist_cached_pending = NULL;
   if (!playlist)
      return -1;
   if (playlist->flags & CNT_PLAYLIST_FLG_UNREAD)
      playlist->flags |= CNT_PLAYLIST_FLG_UNREAD_LIST;
   playlist_init_cached_install(playlist);
   return 1;
}

int playlist_init_cached_deferred(const playlist_config_t *config,
      bool (*budget_cb)(void *), void *budget_ud)
{
   int r;

   if (playlist_cached_is_reusable(config))
   {
      /* A pending parse for anything is now moot. */
      playlist_init_cached_defer_abort();
      return 1;
   }

   /* A pending parse for a different playlist is superseded. */
   if (     playlist_cached_pending
         && !playlist_config_matches(&playlist_cached_pending_config, config))
      playlist_init_cached_defer_abort();

   if (!playlist_cached_pending)
   {
      if (!(playlist_cached_pending = playlist_parse_begin(config)))
         return -1;
      playlist_config_copy(config, &playlist_cached_pending_config);

      /* Drop the cached playlist the moment a DIFFERENT one is
       * requested, rather than when the new one is ready.
       *
       * The blocking playlist_init_cached() replaces the cache in a
       * single call, so there is no window in which a caller can see
       * the wrong playlist.  This one can yield, and a caller that
       * reads playlist_get_cached() during that window - the menu
       * does, to build its entry list - would be handed the playlist
       * it was looking at BEFORE, and would render those entries
       * under the new playlist's heading.  That is not a cosmetic
       * mismatch: selecting an entry would launch content from the
       * wrong system.
       *
       * Freeing here costs nothing that is not already being paid:
       * we only reach this point because the cache could not be
       * reused, so it was going to be replaced regardless.  Callers
       * see NULL until the parse completes, which they already
       * handle - it is the same thing they see before any playlist
       * has been loaded. */
      playlist_free_cached();
   }

   if ((r = playlist_init_cached_continue(budget_cb, budget_ud)) == 0)
      return 0;
   if (r < 0)
      return -1;
   if ((r = playlist_init_cached_finish()) > 0)
      playlist_cached->flags &= ~CNT_PLAYLIST_FLG_UNREAD_LIST;
   return r;
}

/**
 * playlist_init:
 * @config            : Playlist configuration object.
 *
 * Creates and initializes a playlist.  Runs the resumable parse
 * machinery to completion, so this and the budgeted path share one
 * implementation.
 *
 * Returns: handle to new playlist if successful, otherwise NULL
 **/
playlist_t *playlist_init(const playlist_config_t *config)
{
   playlist_parse_t *p = playlist_parse_begin(config);
   if (!p)
      return NULL;
   playlist_parse_step(p, NULL, NULL);
   return playlist_parse_end(p);
}

/* Adds what @from has to @list, the last first */
static void playlist_late_merge(playlist_t *list, const playlist_t *from,
      bool favorites)
{
   size_t i;
   for (i = from->entries_len; i-- > 0; )
   {
      /* The history lets go of its oldest, the favorites of none */
      if (favorites && list->entries_len >= list->config.capacity)
      {
         RARCH_WARN("[Playlist] \"%s\" is full.\n", list->config.path);
         break;
      }
      playlist_push(list, &from->entries[i]);
   }
}

/* A list with the file its entries are kept in, or NULL without one */
static playlist_config_t *playlist_late_kept_config(const playlist_t *playlist)
{
   playlist_config_t *config = NULL;
   if (     playlist_kept_path
         && (config = (playlist_config_t*)calloc(1, sizeof(*config))))
   {
      if (playlist_kept_path(config->path, sizeof(config->path),
               playlist->config.path))
      {
         config->capacity            = playlist->config.capacity;
         config->fuzzy_archive_match = playlist->config.fuzzy_archive_match;
         return config;
      }
      free(config);
   }
   return NULL;
}

bool playlist_late_keep(playlist_t *playlist)
{
   size_t i;
   bool ret                  = false;
   playlist_t *kept          = NULL;
   playlist_config_t *config = playlist
         ? playlist_late_kept_config(playlist) : NULL;

   if (!config)
      return false;
   if (     (  path_is_share(playlist->config.path)
            || (playlist->flags & CNT_PLAYLIST_FLG_UNREAD)
            || playlist_folder_is_away(playlist->config.path))
         && (kept = playlist_new(config)))
   {
      for (i = playlist->entries_len; i-- > 0; )
      {
         if (playlist->entries[i].attr & PLAYLIST_ENTRY_ADDED)
            playlist_push(kept, &playlist->entries[i]);
      }
      if (kept->entries_len)
      {
         char dir[PATH_MAX_LENGTH];
         fill_pathname_parent_dir(dir, config->path, sizeof(dir));
         if (!path_is_directory(dir))
            path_mkdir(dir);
         playlist_write_file(kept);
         if ((ret = playlist_is_saved(kept)))
         {
            playlist->flags |= CNT_PLAYLIST_FLG_KEPT;
            RARCH_WARN("[Playlist] What was added to \"%s\" is kept in \"%s\".\n",
                  playlist->config.path, config->path);
         }
      }
      else if (playlist->flags & CNT_PLAYLIST_FLG_KEPT)
         playlist_late_drop_kept(playlist);
      playlist_free(kept);
   }
   free(config);
   return ret;
}

/* Adds to @playlist what was kept for it, and writes it if it was read */
static void playlist_late_load_kept(playlist_t *playlist, bool favorites)
{
   playlist_t *kept          = NULL;
   playlist_config_t *config = playlist_late_kept_config(playlist);

   if (     config && path_is_valid(config->path)
         && (kept = playlist_init(config)))
   {
      bool unread = (playlist->flags & CNT_PLAYLIST_FLG_UNREAD) != 0;
      if (kept->entries_len)
      {
         playlist_late_merge(playlist, kept, favorites);
         playlist->flags |= CNT_PLAYLIST_FLG_KEPT;
         if (!unread && playlist_is_modified(playlist))
            playlist_write_file(playlist);
         /* The share had it all */
         else if (!unread)
            playlist_late_drop_kept(playlist);
      }
      playlist_free(kept);
   }
   free(config);
}

/* A list on a share: the folder it is in is made for the favorites, which
 * are the first there. @again when its share has not answered before. NULL
 * for one whose drive is gone: it is not one with nothing in it. */
static playlist_t *playlist_late_read(const playlist_config_t *config,
      bool favorites, bool again)
{
   if (     (again && path_presence(config->path) < 0)
         || playlist_folder_is_away(config->path))
      return NULL;
   if (favorites && path_is_share(config->path))
   {
      char dir[PATH_MAX_LENGTH];
      fill_pathname_parent_dir(dir, config->path, sizeof(dir));
      if (path_presence_soon(dir) == 0 && !path_mkdir(dir))
         RARCH_ERR("[Playlist] Failed to create \"%s\".\n", dir);
   }
   return playlist_init(config);
}

/* The same, with what was kept for it, here and now */
static playlist_t *playlist_late_read_kept(const playlist_config_t *config,
      bool favorites)
{
   playlist_t *list = playlist_late_read(config, favorites, false);
   /* Never written, then */
   if (!list && (list = playlist_new(config)))
      list->flags |= CNT_PLAYLIST_FLG_UNREAD;
   if (list)
      playlist_late_load_kept(list, favorites);
   return list;
}

#ifdef HAVE_THREADS
/* How long the first of several lists may hold up the main thread, in
 * microseconds, with those that follow it */
#define PLAYLIST_LATE_GRACE 250000

enum playlist_late_state
{
   PLAYLIST_LATE_DUE = 0,
   PLAYLIST_LATE_READING,
   PLAYLIST_LATE_READ
};

/* A list that is in use with nothing in it, its share not having given
 * it yet. Under the reader's lock, but for what @list has: that is the
 * main thread's. */
struct playlist_late
{
   struct playlist_late *next;
   playlist_t *list;
   playlist_t *read;          /* what the share gave */
   retro_time_t due;
   unsigned secs;
   unsigned tries;
   enum playlist_late_state state;
   bool favorites;
   bool unused;               /* let go of; kept for what was added */
   bool again;                /* what is being read is of no use */
   playlist_config_t config;
};

struct playlist_reader
{
   sthread_t *thread;
   slock_t *lock;
   scond_t *work;
   scond_t *done;
   struct playlist_late *lists;
   retro_atomic_int_t ready;  /* one may have been read */
   retro_atomic_int_t cancel; /* what is being read is to be given up */
   bool quit;
   bool retry;
   playlist_config_t config;  /* the thread's own */
};

/* The main thread's */
static struct playlist_reader *playlist_reader_st;
static bool playlist_reader_retry = true;

static bool playlist_reader_cancelled(void *data)
{
   return retro_atomic_load_acquire_int(
         &((struct playlist_reader*)data)->cancel) != 0;
}

static void playlist_reader_thread(void *data)
{
   struct playlist_reader *st = (struct playlist_reader*)data;
   vfs_cancel_t scope;

   share_cancel_begin(&scope, playlist_reader_cancelled, st);

   slock_lock(st->lock);
   while (!st->quit)
   {
      playlist_t *read;
      bool favorites, again;
      retro_time_t now        = cpu_features_get_time_usec();
      retro_time_t wait       = 0;
      struct playlist_late *l = st->lists;

      for (; l; l = l->next)
      {
         if (     l->state != PLAYLIST_LATE_DUE || l->unused
               || (l->tries && !st->retry))
            continue;
         if (l->due <= now)
            break;
         if (!wait || l->due - now < wait)
            wait = l->due - now;
      }
      if (!l)
      {
         if (wait)
            scond_wait_timeout(st->work, st->lock, wait);
         else
            scond_wait(st->work, st->lock);
         continue;
      }

      l->state  = PLAYLIST_LATE_READING;
      favorites = l->favorites;
      again     = l->tries++ > 0;
      playlist_config_copy(&l->config, &st->config);
      retro_atomic_store_release_int(&st->cancel, 0);
      slock_unlock(st->lock);

      read      = playlist_late_read(&st->config, favorites, again);
      if (read && (read->flags & CNT_PLAYLIST_FLG_UNREAD))
      {
         playlist_free(read);
         read   = NULL;
      }

      slock_lock(st->lock);
      if (l->again)
      {
         playlist_free(read);
         l->again = false;
         l->state = PLAYLIST_LATE_DUE;
      }
      else if (read)
      {
         struct playlist_late *o;
         l->read  = read;
         l->state = PLAYLIST_LATE_READ;
         /* The share answers: the others need not wait any longer */
         for (o = st->lists; o; o = o->next)
         {
            if (o->secs)
               o->due = 0;
         }
         retro_atomic_store_release_int(&st->ready, 1);
      }
      else
      {
         /* From 5 seconds to 80: a share that is off for the night is
          * not asked all the time */
         l->secs  = !l->secs ? 5 : l->secs < 80 ? l->secs * 2 : l->secs;
         l->due   = cpu_features_get_time_usec()
                  + (retro_time_t)l->secs * 1000000;
         l->state = PLAYLIST_LATE_DUE;
      }
      scond_signal(st->done);
   }
   slock_unlock(st->lock);

   share_cancel_end();
}

static void playlist_reader_free(struct playlist_reader *st)
{
   if (st->done)
      scond_free(st->done);
   if (st->work)
      scond_free(st->work);
   if (st->lock)
      slock_free(st->lock);
   free(st);
}

static struct playlist_reader *playlist_reader_get(void)
{
   struct playlist_reader *st = playlist_reader_st;
   if (st || !(st = (struct playlist_reader*)calloc(1, sizeof(*st))))
      return st;
   retro_atomic_int_init(&st->ready, 0);
   retro_atomic_int_init(&st->cancel, 0);
   st->retry = playlist_reader_retry;
   if (     (st->lock   = slock_new())
         && (st->work   = scond_new())
         && (st->done   = scond_new())
         && (st->thread = sthread_create(playlist_reader_thread, st)))
      return (playlist_reader_st = st);
   playlist_reader_free(st);
   return NULL;
}

/* Gives the list of @l what was read for it, with what was added to it
 * meanwhile, and is done with @l. */
static playlist_t *playlist_late_take(struct playlist_reader *st,
      struct playlist_late *l)
{
   struct playlist_late **at;
   playlist_t *list = l->list;
   playlist_t *read = l->read;

   slock_lock(st->lock);
   for (at = &st->lists; *at != l; at = &(*at)->next);
   *at = l->next;
   slock_unlock(st->lock);

   playlist_late_merge(read, list, l->favorites);
   if (list->flags & CNT_PLAYLIST_FLG_KEPT)
   {
      read->flags |= CNT_PLAYLIST_FLG_KEPT;
      if (!playlist_is_modified(read))
         playlist_late_drop_kept(read);
   }

   playlist_release(list);
   *list = *read;
   free(read);
   free(l);
   return list;
}

playlist_t *playlist_init_late(const playlist_config_t *config,
      bool favorites)
{
   static retro_time_t grace_last;
   static retro_time_t grace_left;
   struct playlist_late *l, **at;
   retro_time_t start;
   bool is_read, again;
   playlist_t *list;
   struct playlist_reader *st = (  path_is_share(config->path)
                                || playlist_folder_is_away(config->path))
         ? playlist_reader_get() : NULL;

   if (!st)
      return playlist_late_read_kept(config, favorites);

   start = cpu_features_get_time_usec();
   if (start - grace_last > 1000000)
      grace_left = PLAYLIST_LATE_GRACE;

   slock_lock(st->lock);
   for (at = &st->lists; (l = *at); at = &l->next)
      if (l->unused && string_is_equal(l->config.path, config->path))
         break;
   if ((again = l != NULL))
   {
      /* It may have been written since it was read */
      playlist_free(l->read);
      l->read = NULL;
      if (l->state == PLAYLIST_LATE_READING)
         l->again = true;
      else
         l->state = PLAYLIST_LATE_DUE;
      playlist_config_copy(config, &l->list->config);
   }
   else if (  (l       = (struct playlist_late*)calloc(1, sizeof(*l)))
           && (l->list = playlist_new(config)))
   {
      l->list->flags |= CNT_PLAYLIST_FLG_UNREAD;
      *at             = l;
   }
   else
   {
      slock_unlock(st->lock);
      free(l);
      return NULL;
   }
   playlist_config_copy(config, &l->config);
   l->favorites = favorites;
   l->unused    = false;
   l->due       = 0;
   l->secs      = 0;
   l->tries     = 0;
   scond_signal(st->work);

   /* One that answers gives it here and now */
   while (     l->state != PLAYLIST_LATE_READ
            && (l->state != PLAYLIST_LATE_DUE || !l->tries)
            && grace_left > 0)
   {
      retro_time_t now;
      scond_wait_timeout(st->done, st->lock, grace_left);
      now         = cpu_features_get_time_usec();
      grace_left -= now - start;
      start       = now;
   }
   grace_last = start;
   is_read    = l->state == PLAYLIST_LATE_READ;
   slock_unlock(st->lock);

   if (is_read)
      list = playlist_late_take(st, l);
   else
   {
      RARCH_WARN("[Playlist] \"%s\" is not here yet, and is read in the background.\n",
            config->path);
      list = l->list;
   }
   /* One taken back has it */
   if (!again)
      playlist_late_load_kept(list, favorites);
   return list;
}

playlist_t *playlist_late_next(void)
{
   struct playlist_late *l;
   struct playlist_reader *st = playlist_reader_st;

   if (!st || !retro_atomic_load_acquire_int(&st->ready))
      return NULL;
   slock_lock(st->lock);
   for (l = st->lists; l; l = l->next)
      if (l->state == PLAYLIST_LATE_READ && !l->unused)
         break;
   if (!l)
      retro_atomic_store_release_int(&st->ready, 0);
   slock_unlock(st->lock);
   return l ? playlist_late_take(st, l) : NULL;
}

void playlist_late_retry(bool retry)
{
   struct playlist_reader *st = playlist_reader_st;
   playlist_reader_retry      = retry;
   if (!st)
      return;
   slock_lock(st->lock);
   st->retry = retry;
   if (!retry)
      retro_atomic_store_release_int(&st->cancel, 1);
   scond_signal(st->work);
   slock_unlock(st->lock);
}

static void playlist_late_free(playlist_t *playlist)
{
   struct playlist_late *l    = NULL;
   struct playlist_reader *st = playlist ? playlist_reader_st : NULL;

   if (st)
   {
      slock_lock(st->lock);
      for (l = st->lists; l && l->list != playlist; l = l->next);
      if (l)
         l->unused = true;
      slock_unlock(st->lock);
   }
   if (!l)
      playlist_free(playlist);
}

void playlist_late_stop(void)
{
   struct playlist_late *l;
   struct playlist_reader *st = playlist_reader_st;

   if (!st)
      return;
   playlist_reader_st = NULL;
   slock_lock(st->lock);
   st->quit           = true;
   retro_atomic_store_release_int(&st->cancel, 1);
   scond_signal(st->work);
   slock_unlock(st->lock);
   sthread_join(st->thread);

   while ((l = st->lists))
   {
      st->lists = l->next;
      if (l->unused)
         playlist_free(l->list);
      playlist_free(l->read);
      free(l);
   }
   playlist_reader_free(st);
}
#else
playlist_t *playlist_init_late(const playlist_config_t *config,
      bool favorites)
{
   return playlist_late_read_kept(config, favorites);
}
playlist_t *playlist_late_next(void) { return NULL; }
void playlist_late_retry(bool retry) { }
void playlist_late_stop(void)        { }
#define playlist_late_free(playlist) playlist_free(playlist)
#endif

void playlist_late_close(playlist_t *playlist)
{
   if (!playlist)
      return;
   if (!path_is_unanswered(playlist->config.path))
      playlist_write_file(playlist);
   if (     !playlist_is_saved(playlist)
         && !playlist_late_keep(playlist)
         && !(playlist->flags & CNT_PLAYLIST_FLG_UNREAD))
      RARCH_ERR("[Playlist] Not saved: \"%s\".\n", playlist->config.path);
   playlist_late_free(playlist);
}

static int playlist_qsort_func(const void *a_ptr,
      const void *b_ptr)
{
   const struct playlist_entry *a = (const struct playlist_entry *)a_ptr;
   const struct playlist_entry *b = (const struct playlist_entry *)b_ptr;
   char *a_str                    = NULL;
   char *b_str                    = NULL;
   char a_fallback_label[NAME_MAX_LENGTH];
   char b_fallback_label[NAME_MAX_LENGTH];

   if (!a || !b)
      return 0;

   a_str                  = a->label;
   b_str                  = b->label;

   /* It is quite possible for playlist labels
    * to be blank. If that is the case, have to use
    * filename as a fallback (this is slow, but we
    * have no other option...) */
   if (!a_str || !*a_str)
   {
      a_fallback_label[0] = '\0';

      if (a->path && *a->path)
         fill_pathname(a_fallback_label,
               path_basename_nocompression(a->path),
               "",
               sizeof(a_fallback_label));
      /* If filename is also empty, use core name
       * instead -> this matches the behaviour of
       * menu_displaylist_parse_playlist() */
      else if (a->core_name && *a->core_name)
         strlcpy(a_fallback_label, a->core_name, sizeof(a_fallback_label));

      /* If both filename and core name are empty,
       * then have to compare an empty string
       * -> again, this is to match the behaviour of
       * menu_displaylist_parse_playlist() */

      a_str = a_fallback_label;
   }

   if (!b_str || !*b_str)
   {
      b_fallback_label[0] = '\0';

      if (b->path && *b->path)
         fill_pathname(b_fallback_label,
               path_basename_nocompression(b->path),
               "",
               sizeof(b_fallback_label));
      else if (b->core_name && *b->core_name)
         strlcpy(b_fallback_label, b->core_name, sizeof(b_fallback_label));

      b_str = b_fallback_label;
   }

   return strcasecmp(a_str, b_str);
}

void playlist_qsort(playlist_t *playlist)
{
   size_t i;

   /* Avoid inadvertent sorting if 'sort mode'
    * has been set explicitly to PLAYLIST_SORT_MODE_OFF */
   if (   !playlist
       || !playlist->entries
       || (playlist->sort_mode == PLAYLIST_SORT_MODE_OFF))
      return;

   /* The menu sorts the playlist each time it opens it, and after the
    * first time it is in order: one pass says so, and nothing moves.
    * Entries that compare equal stay as they are, an order qsort()
    * never promised either way. */
   for (i = 1; i < playlist->entries_len; i++)
      if (playlist_qsort_func(&playlist->entries[i - 1],
               &playlist->entries[i]) > 0)
         break;
   if (i >= playlist->entries_len)
      return;

   qsort(playlist->entries, playlist->entries_len,
         sizeof(struct playlist_entry),
         playlist_qsort_func);
}

void command_playlist_push_write(
      playlist_t *playlist,
      const struct playlist_entry *entry)
{
   if (playlist && playlist_push(playlist, entry))
   {
      playlist_write_file(playlist);
      if (!playlist_is_saved(playlist))
         playlist_late_keep(playlist);
   }
}

void command_playlist_update_write(
      playlist_t *plist,
      size_t idx,
      const struct playlist_entry *entry)
{
   playlist_t *playlist = plist ? plist : playlist_get_cached();

   if (!playlist)
      return;

   playlist_update(
         playlist,
         idx,
         entry);

   playlist_write_file(playlist);
}

bool playlist_index_is_valid(playlist_t *playlist, size_t idx,
      const char *path, const char *core_path)
{
   if (!playlist || idx >= playlist->entries_len)
      return false;
   return    playlist_path_equal(path, playlist->entries[idx].path, &playlist->config)
          && (string_is_equal(path_basename_nocompression(playlist->entries[idx].core_path),
                path_basename_nocompression(core_path))
             || (*playlist->config.base_content_directory
                && core_info_core_file_id_is_equal(core_path,
                      playlist->entries[idx].core_path)));
}

/* Returns true if entries at specified indices
 * of specified playlist have identical content
 * and core paths */
bool playlist_index_entries_are_equal(
      playlist_t *playlist, size_t idx_a, size_t idx_b)
{
   size_t _len;
   struct playlist_entry *entry_a = NULL;
   struct playlist_entry *entry_b = NULL;

   if (!playlist)
      return false;

   _len = playlist->entries_len;

   if ((idx_a >= _len) || (idx_b >= _len))
      return false;

   /* Fetch entries */
   entry_a = &playlist->entries[idx_a];
   entry_b = &playlist->entries[idx_b];

   if (!entry_a || !entry_b)
      return false;

   /* Initialise path ID for entry A, if required
    * (entry B will be handled inside
    * playlist_path_matches_entry()) */
   if (!entry_a->path_id)
      entry_a->path_id = playlist_path_id_init(entry_a->path, NULL);

   /* Check content paths match */
   if (!playlist_path_matches_entry(
         entry_a->path_id, entry_b, &playlist->config))
      return false;

   /* Check core paths match */
   {
      char real_core_path_a[PATH_MAX_LENGTH];

      if (entry_a->core_path && *entry_a->core_path)
      {
         strlcpy(real_core_path_a, entry_a->core_path,
               sizeof(real_core_path_a));
         if (   !string_is_equal(real_core_path_a, FILE_PATH_DETECT)
             && !string_is_equal(real_core_path_a, FILE_PATH_BUILTIN))
            playlist_resolve_path(PLAYLIST_SAVE, true,
                  real_core_path_a, sizeof(real_core_path_a));
      }
      else
         real_core_path_a[0] = '\0';

      return playlist_core_path_equal(
            real_core_path_a, entry_b->core_path, &playlist->config);
   }
}

/* An entry under one of its content path's hashes: hash and index
 * packed in one word, index + 1 so that 0 is an empty slot */
#define PLAYLIST_DUP_SLOT(hash, idx) \
   (((uint64_t)(hash) << 32) | (uint64_t)((uint32_t)(idx) + 1))
#define PLAYLIST_DUP_SLOT_HASH(slot) ((uint32_t)((slot) >> 32))
#define PLAYLIST_DUP_SLOT_IDX(slot)  ((size_t)(uint32_t)(slot) - 1)

struct playlist_dup_scan
{
   uint64_t *dup_scan_table;  /* NULL: compare every pair */
   size_t dup_scan_mask;      /* slot count - 1 */
   size_t dup_scan_left;      /* entries [0, left) still to scan */
};

/* Match playlist_path_ids_match(): outside RetroArch the archive
 * comparison is always enabled. */
static bool playlist_dup_scan_fuzzy(const playlist_t *playlist)
{
#ifdef RARCH_INTERNAL
   return playlist && playlist->config.fuzzy_archive_match;
#else
   (void)playlist;
   return true;
#endif
}

playlist_dup_scan_t *playlist_dup_scan_new(playlist_t *playlist)
{
   /* Keep the trailing slots aligned even on 32-bit targets. */
   typedef union
   {
      playlist_dup_scan_t scan;
      uint64_t align;
   } dup_storage_t;
   dup_storage_t *storage;
   size_t n = playlist ? playlist->entries_len : 0;
   size_t factor = playlist_dup_scan_fuzzy(playlist) ? 4 : 2;
   size_t limit = ((size_t)-1 - sizeof(*storage)) / sizeof(uint64_t);
   size_t cap = 8;

   /* At most half full: one real path per entry, plus a possible
    * parent archive in fuzzy mode. The byte limit also bounds the
    * power-of-two rounding and the index must fit the packed slot. */
   if (n && n < UINT32_MAX && n <= limit / factor)
   {
      while (cap < n * factor)
         cap <<= 1;
      if (cap <= limit)
      {
         storage = (dup_storage_t*)calloc(1,
               sizeof(*storage) + cap * sizeof(uint64_t));
         if (storage)
         {
            storage->scan.dup_scan_left  = n;
            storage->scan.dup_scan_mask  = cap - 1;
            storage->scan.dup_scan_table = (uint64_t*)(storage + 1);
            return &storage->scan;
         }
      }
   }

   /* A state alone can still drive the budgeted pairwise scan. */
   storage = (dup_storage_t*)calloc(1, sizeof(*storage));
   if (!storage)
      return NULL;
   storage->scan.dup_scan_left = n;
   return &storage->scan;
}

void playlist_dup_scan_free(playlist_dup_scan_t *scan)
{
   free(scan);
}

/* Keep every entry, even a duplicate: fuzzy archive matches need
 * not be transitive. Continue to the empty slot after the first hit
 * without comparing any more paths. */
static bool playlist_dup_scan_insert(playlist_dup_scan_t *scan,
      playlist_t *playlist, size_t idx, uint32_t hash, bool matched)
{
   size_t pos = (size_t)hash & scan->dup_scan_mask;
   uint64_t slot;
   while ((slot = scan->dup_scan_table[pos]))
   {
      if (     !matched && PLAYLIST_DUP_SLOT_HASH(slot) == hash
            && playlist_index_entries_are_equal(playlist, idx,
               PLAYLIST_DUP_SLOT_IDX(slot)))
         matched = true;
      pos = (pos + 1) & scan->dup_scan_mask;
   }
   scan->dup_scan_table[pos] = PLAYLIST_DUP_SLOT(hash, idx);
   return matched;
}

int playlist_dup_scan_step(playlist_dup_scan_t *scan,
      playlist_t *playlist, uint8_t *marks,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   bool progressed = false;
   bool fuzzy = playlist_dup_scan_fuzzy(playlist);

   if (!scan || !playlist || !marks)
      return 1;

   /* From the back: entry i is a duplicate when it equals any entry
    * after it, all of them still there when a front-to-back pass
    * reaches i, deleted later or not */
   while (scan->dup_scan_left > 0)
   {
      size_t i = scan->dup_scan_left - 1;
      struct playlist_entry *entry;
      bool matched;

      if (progressed && budget_cb && !budget_cb(userdata))
         return 0;
      progressed = true;
      scan->dup_scan_left = i;
      if (i >= playlist->entries_len)
         continue;

      if (!scan->dup_scan_table)
      {
         size_t j;
         for (j = i + 1; j < playlist->entries_len; j++)
            if (playlist_index_entries_are_equal(playlist, i, j))
            {
               marks[i] = 1;
               break;
            }
         continue;
      }

      entry = &playlist->entries[i];
      if (!entry->path_id)
         entry->path_id = playlist_path_id_init(entry->path, NULL);
      /* No real path matches nothing (playlist_path_ids_match) */
      if (     !entry->path_id
            || !entry->path_id->real_path
            || !*entry->path_id->real_path)
         continue;

      matched = playlist_dup_scan_insert(scan, playlist, i,
            entry->path_id->real_path_hash, false);
      if (fuzzy && playlist_dedup_two_hashes(entry->path_id))
         matched = playlist_dup_scan_insert(scan, playlist, i,
               entry->path_id->archive_path_hash, matched);
      if (matched)
         marks[i] = 1;
   }
   return 1;
}

void playlist_get_crc32(playlist_t *playlist, size_t idx,
      const char **crc32)
{
   if (!playlist || idx >= playlist->entries_len)
      return;

   if (crc32)
      *crc32 = playlist->entries[idx].crc32;
}

void playlist_get_db_name(playlist_t *playlist, size_t idx,
      const char **db_name)
{
   if (!playlist || !db_name || idx >= playlist->entries_len)
      return;

   if (playlist->entries[idx].db_name && *playlist->entries[idx].db_name)
       *db_name = playlist->entries[idx].db_name;
   else
   {
       const char *conf_path_basename = path_basename_nocompression(playlist->config.path);

       /* Only use file basename if this is a 'collection' playlist
        * (i.e. ignore history/favourites) */
       if (
              (conf_path_basename && *conf_path_basename)
           && !string_is_equal(conf_path_basename, FILE_PATH_CONTENT_HISTORY)
           && !string_is_equal(conf_path_basename, FILE_PATH_CONTENT_FAVORITES)
           )
           *db_name = conf_path_basename;
       else
       {
          core_info_t *core_info = playlist_entry_get_core_info(&playlist->entries[idx]);
          if (core_info && core_info->databases)
             *db_name = core_info->databases;
       }
   }
}

const char *playlist_get_default_core_path(playlist_t *playlist)
{
   return playlist ? playlist->default_core_path : NULL;
}

const char *playlist_get_default_core_name(playlist_t *playlist)
{
   return playlist ? playlist->default_core_name : NULL;
}

enum playlist_label_display_mode playlist_get_label_display_mode(playlist_t *playlist)
{
   return playlist ? playlist->label_display_mode : LABEL_DISPLAY_MODE_DEFAULT;
}

enum playlist_thumbnail_mode playlist_get_thumbnail_mode(
      playlist_t *playlist, enum playlist_thumbnail_id thumbnail_id)
{
   if (playlist)
   {
      if (thumbnail_id == PLAYLIST_THUMBNAIL_RIGHT)
         return playlist->right_thumbnail_mode;
      else if (thumbnail_id == PLAYLIST_THUMBNAIL_LEFT)
         return playlist->left_thumbnail_mode;
   }
   /* Fallback */
   return PLAYLIST_THUMBNAIL_MODE_DEFAULT;
}

bool playlist_thumbnail_match_with_filename(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->thumbnail_match_mode == PLAYLIST_THUMBNAIL_MATCH_MODE_WITH_FILENAME;
}

enum playlist_sort_mode playlist_get_sort_mode(playlist_t *playlist)
{
   if (!playlist)
      return PLAYLIST_SORT_MODE_DEFAULT;
   return playlist->sort_mode;
}

const char *playlist_get_scan_content_dir(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return playlist->scan_record.content_dir;
}

const char *playlist_get_scan_file_exts(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return playlist->scan_record.file_exts;
}

const char *playlist_get_scan_dat_file_path(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return playlist->scan_record.dat_file_path;
}

const char *playlist_get_scan_database_name(playlist_t *playlist)
{
   if (!playlist)
      return NULL;
   return playlist->scan_record.database_name;
}

bool playlist_get_scan_search_recursively(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.search_recursively;
}

bool playlist_get_scan_search_archives(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.search_archives;
}

bool playlist_get_scan_filter_dat_content(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.filter_dat_content;
}

bool playlist_get_scan_omit_db_ref(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.omit_db_ref;
}

bool playlist_get_scan_overwrite_playlist(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.overwrite_playlist;
}

int playlist_get_scan_db_usage(playlist_t *playlist)
{
   if (!playlist)
      return 4;
   return playlist->scan_record.db_usage;
}

bool playlist_scan_refresh_enabled(playlist_t *playlist)
{
   if (!playlist)
      return false;
   return playlist->scan_record.content_dir && *playlist->scan_record.content_dir;
}

void playlist_set_default_core_path(playlist_t *playlist,
      const char *core_path)
{
   char real_core_path[PATH_MAX_LENGTH];
   if (!playlist || (!core_path || !*core_path))
      return;
   /* Get 'real' core path */
   strlcpy(real_core_path, core_path, sizeof(real_core_path));
   if (   !string_is_equal(real_core_path, FILE_PATH_DETECT)
       && !string_is_equal(real_core_path, FILE_PATH_BUILTIN))
       playlist_resolve_path(PLAYLIST_SAVE, true,
             real_core_path, sizeof(real_core_path));
   if (!*real_core_path)
      return;
   if (!string_is_equal(playlist->default_core_path, real_core_path))
   {
      if (playlist->default_core_path)
         free(playlist->default_core_path);
      playlist->default_core_path  = strdup(real_core_path);
      playlist->flags             |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_default_core_name(
      playlist_t *playlist, const char *core_name)
{
   if (!playlist || (!core_name || !*core_name))
      return;

   if (!string_is_equal(playlist->default_core_name, core_name))
   {
      if (playlist->default_core_name)
         free(playlist->default_core_name);
      playlist->default_core_name  = strdup(core_name);
      playlist->flags             |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_label_display_mode(playlist_t *playlist,
      enum playlist_label_display_mode label_display_mode)
{
   if (playlist && playlist->label_display_mode != label_display_mode)
   {
      playlist->label_display_mode = label_display_mode;
      playlist->flags             |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_thumbnail_mode(
      playlist_t *playlist, enum playlist_thumbnail_id thumbnail_id,
      enum playlist_thumbnail_mode thumbnail_mode)
{
   if (!playlist)
      return;

   switch (thumbnail_id)
   {
      case PLAYLIST_THUMBNAIL_RIGHT:
         playlist->right_thumbnail_mode = thumbnail_mode;
         playlist->flags               |=  CNT_PLAYLIST_FLG_MOD;
         break;
      case PLAYLIST_THUMBNAIL_LEFT:
         playlist->left_thumbnail_mode  = thumbnail_mode;
         playlist->flags               |=  CNT_PLAYLIST_FLG_MOD;
         break;
      case PLAYLIST_THUMBNAIL_ICON:
         /* should never be reached.  Do Nothing */
         break;

   }
}

void playlist_set_sort_mode(playlist_t *playlist,
      enum playlist_sort_mode sort_mode)
{
   if (playlist && playlist->sort_mode != sort_mode)
   {
      playlist->sort_mode = sort_mode;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

enum playlist_view_sort_mode playlist_get_view_sort_mode(const playlist_t *playlist)
{
   return playlist ? playlist->view_sort_mode : PLAYLIST_VIEW_SORT_DEFAULT;
}

enum playlist_view_group_mode playlist_get_view_group_mode(const playlist_t *playlist)
{
   return playlist ? playlist->view_group_mode : PLAYLIST_VIEW_GROUP_NONE;
}

void playlist_set_view_sort_mode(playlist_t *playlist, enum playlist_view_sort_mode mode)
{
   if (playlist && (unsigned)mode < PLAYLIST_VIEW_SORT_LAST
         && playlist->view_sort_mode != mode)
   {
      playlist->view_sort_mode = mode;
      playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_view_group_mode(playlist_t *playlist, enum playlist_view_group_mode mode)
{
   if (playlist && (unsigned)mode < PLAYLIST_VIEW_GROUP_LAST
         && playlist->view_group_mode != mode)
   {
      playlist->view_group_mode = mode;
      playlist->flags |= CNT_PLAYLIST_FLG_MOD;
   }
}

const char *playlist_entry_group_key(const playlist_t *playlist,
      const struct playlist_entry *entry, enum playlist_view_group_mode mode,
      size_t *length)
{
   const char *key = "";
   size_t len = 0;
   if (entry)
   {
      if (mode == PLAYLIST_VIEW_GROUP_SYSTEM)
         key = entry->db_name ? entry->db_name : "";
      else if (mode == PLAYLIST_VIEW_GROUP_CORE)
      {
         key = entry->core_name;
         if (string_is_empty(key) || string_is_equal(key, FILE_PATH_DETECT))
            key = playlist ? playlist->default_core_name : NULL;
         if (string_is_empty(key) || string_is_equal(key, FILE_PATH_DETECT))
            key = "";
      }
      else if (mode == PLAYLIST_VIEW_GROUP_FOLDER && entry->path)
      {
         const char *end = strchr(entry->path, '#');
         key = entry->path;
         if (!end)
            end = key + strlen(key);
         while (end > key && end[-1] != '/' && end[-1] != '\\')
            end--;
         len = end - key;
         if (len > 1 && !(len == 3 && key[1] == ':'))
            len--;
         if (length)
            *length = len;
         return key;
      }
      len = strlen(key);
   }
   if (length)
      *length = len;
   return key;
}

void playlist_set_scan_content_dir(playlist_t *playlist, const char *content_dir)
{
   bool current_string_empty;
   bool new_string_empty;
#if TARGET_OS_IPHONE
   char _tmpbuf[PATH_MAX_LENGTH];
   fill_pathname_abbreviate_special(_tmpbuf, content_dir, sizeof(_tmpbuf));
   content_dir = _tmpbuf;
#endif

   if (!playlist)
      return;

   current_string_empty = !playlist->scan_record.content_dir || !*playlist->scan_record.content_dir;
   new_string_empty     = !content_dir || !*content_dir;

   /* Check whether string value has changed
    * (note that a NULL or empty argument will
    * unset the playlist value) */
   if (    (current_string_empty && !new_string_empty)
       || (!current_string_empty &&  new_string_empty)
       || !string_is_equal(playlist->scan_record.content_dir, content_dir))
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   else
      return; /* Strings are identical; do nothing */

   if (playlist->scan_record.content_dir)
   {
      free(playlist->scan_record.content_dir);
      playlist->scan_record.content_dir = NULL;
   }

   if (!new_string_empty)
      playlist->scan_record.content_dir = strdup(content_dir);
}

void playlist_set_scan_file_exts(playlist_t *playlist, const char *file_exts)
{
   bool current_string_empty;
   bool new_string_empty;

   if (!playlist)
      return;

   current_string_empty = !playlist->scan_record.file_exts || !*playlist->scan_record.file_exts;
   new_string_empty     = !file_exts || !*file_exts;

   /* Check whether string value has changed
    * (note that a NULL or empty argument will
    * unset the playlist value) */
   if (   ( current_string_empty && !new_string_empty)
       || (!current_string_empty &&  new_string_empty)
       || !string_is_equal(playlist->scan_record.file_exts, file_exts))
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   else
      return; /* Strings are identical; do nothing */

   if (playlist->scan_record.file_exts)
   {
      free(playlist->scan_record.file_exts);
      playlist->scan_record.file_exts = NULL;
   }

   if (!new_string_empty)
      playlist->scan_record.file_exts = strdup(file_exts);
}

void playlist_set_scan_dat_file_path(playlist_t *playlist, const char *dat_file_path)
{
   bool current_string_empty;
   bool new_string_empty;
#if TARGET_OS_IPHONE
   char _tmpbuf[PATH_MAX_LENGTH];
   fill_pathname_abbreviate_special(_tmpbuf, dat_file_path, sizeof(_tmpbuf));
   dat_file_path = _tmpbuf;
#endif

   if (!playlist)
      return;

   current_string_empty = !playlist->scan_record.dat_file_path || !*playlist->scan_record.dat_file_path;
   new_string_empty     = !dat_file_path || !*dat_file_path;

   /* Check whether string value has changed
    * (note that a NULL or empty argument will
    * unset the playlist value) */
   if (   ( current_string_empty && !new_string_empty)
       || (!current_string_empty &&  new_string_empty)
       || !string_is_equal(playlist->scan_record.dat_file_path, dat_file_path))
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   else
      return; /* Strings are identical; do nothing */

   if (playlist->scan_record.dat_file_path)
   {
      free(playlist->scan_record.dat_file_path);
      playlist->scan_record.dat_file_path = NULL;
   }

   if (!new_string_empty)
      playlist->scan_record.dat_file_path = strdup(dat_file_path);
}

void playlist_set_scan_database_name(playlist_t *playlist, const char *database_name)
{
   bool current_string_empty;
   bool new_string_empty;

   if (!playlist)
      return;

   current_string_empty = !playlist->scan_record.database_name || !*playlist->scan_record.database_name;
   new_string_empty     = !database_name || !*database_name;

   /* Check whether string value has changed
    * (note that a NULL or empty argument will
    * unset the playlist value) */
   if (   ( current_string_empty && !new_string_empty)
       || (!current_string_empty &&  new_string_empty)
       || !string_is_equal(playlist->scan_record.database_name, database_name))
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   else
      return; /* Strings are identical; do nothing */

   if (playlist->scan_record.database_name)
   {
      free(playlist->scan_record.database_name);
      playlist->scan_record.database_name = NULL;
   }

   if (!new_string_empty)
      playlist->scan_record.database_name = strdup(database_name);
}

void playlist_set_scan_search_recursively(playlist_t *playlist, bool search_recursively)
{
   if (playlist && playlist->scan_record.search_recursively != search_recursively)
   {
      playlist->scan_record.search_recursively = search_recursively;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_scan_search_archives(playlist_t *playlist, bool search_archives)
{
   if (playlist && playlist->scan_record.search_archives != search_archives)
   {
      playlist->scan_record.search_archives = search_archives;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_scan_filter_dat_content(playlist_t *playlist, bool filter_dat_content)
{
   if (playlist && playlist->scan_record.filter_dat_content != filter_dat_content)
   {
      playlist->scan_record.filter_dat_content = filter_dat_content;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_scan_omit_db_ref(playlist_t *playlist, bool omit_db_ref)
{
   if (playlist && playlist->scan_record.omit_db_ref != omit_db_ref)
   {
      playlist->scan_record.omit_db_ref = omit_db_ref;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_scan_db_usage(playlist_t *playlist, int db_usage)
{
   if (playlist && playlist->scan_record.db_usage != db_usage)
   {
      playlist->scan_record.db_usage = db_usage;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

void playlist_set_scan_overwrite_playlist(playlist_t *playlist, bool overwrite_playlist)
{
   if (playlist && playlist->scan_record.overwrite_playlist != overwrite_playlist)
   {
      playlist->scan_record.overwrite_playlist = overwrite_playlist;
      playlist->flags    |=  CNT_PLAYLIST_FLG_MOD;
   }
}

/* Returns true if specified entry has a valid
 * core association (i.e. a non-empty string
 * other than DETECT) */
bool playlist_entry_has_core(const struct playlist_entry *entry)
{
   if (  !entry
       || (!entry->core_path || !*entry->core_path)
       || (!entry->core_name || !*entry->core_name)
       || string_is_equal(entry->core_path, FILE_PATH_DETECT)
       || string_is_equal(entry->core_name, FILE_PATH_DETECT))
      return false;
   return true;
}

/* Fetches core info object corresponding to the
 * currently associated core of the specified
 * playlist entry.
 * Returns NULL if entry does not have a valid
 * core association */
core_info_t *playlist_entry_get_core_info(const struct playlist_entry* entry)
{
   if (playlist_entry_has_core(entry))
   {
      core_info_t *core_info = NULL;
      /* Search for associated core */
      if (core_info_find(entry->core_path, &core_info))
         return core_info;
   }
   return NULL;
}

/* Fetches core info object corresponding to the
 * currently associated default core of the
 * specified playlist.
 * Returns NULL if playlist does not have a valid
 * default core association */
core_info_t *playlist_get_default_core_info(playlist_t* playlist)
{
   core_info_t *core_info = NULL;

   if (  !playlist
       || (!playlist->default_core_path || !*playlist->default_core_path)
       || (!playlist->default_core_name || !*playlist->default_core_name)
       || string_is_equal(playlist->default_core_path, FILE_PATH_DETECT)
       || string_is_equal(playlist->default_core_name, FILE_PATH_DETECT))
      return NULL;

   /* Search for associated core */
   if (core_info_find(playlist->default_core_path, &core_info))
      return core_info;

   return NULL;
}
