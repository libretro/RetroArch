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

#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <encodings/crc32.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <formats/rm3u.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>
#if defined(HAVE_COMPRESSION)
#include <streams/rzip_stream.h>
#endif
#include <string/stdstring.h>

#include "content.h"
#include "core_info.h"
#include "file_path_special.h"
#include "msg_hash.h"
#include "playlist.h"
#include "runloop.h"
#include "save_backups.h"
#include "save_find.h"
#include "verbosity.h"
#include "tasks/tasks_internal.h"

#ifdef __MACH__
#include <TargetConditionals.h>
#endif

/* A later console's tag on its save names (local multiplayer) */
#define SAVE_FIND_PLAYER_TAG " (P%u)"

/* Where case counts, a second stat with the extension upper-cased */
#if defined(_WIN32) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
#define SAVE_FIND_CASES 1
#else
#define SAVE_FIND_CASES 2
#endif

/* save_find_state::own, of a row 5, 6 or 9 folder, in this order: its
 * root is there; also, in row 6, whether it is one of this install's;
 * the last two are not looked in */
#define SAVE_FIND_ROOT    1
#define SAVE_FIND_NOT_OWN 2
#define SAVE_FIND_OWN     3
#define SAVE_FIND_GONE    4

/* The last load's rows, moved here by its callback */
static struct save_found_list save_find_list;
/* save_find_clear()s so far: a task pushed before one is for content
 * that is gone */
static retro_atomic_int_t save_find_clears
   = RETRO_ATOMIC_INT_INITIALIZER(0);

/* A harness's platform; NULL: the running one */
static const struct save_find_platform *save_find_platform_set;

enum save_find_phase
{
   SAVE_FIND_FILES = 0,
   SAVE_FIND_FALLBACK,
   SAVE_FIND_SEARCH,
   SAVE_FIND_MATCH
};

/* A file's size (-1: none) and mtime */
struct save_find_stat
{
   int64_t size;
   int64_t mtime;
};

/* What the match needs of a row */
struct save_find_cand
{
   size_t file;
   uint32_t crc;   /* its record's, when has_crc */
   bool has_crc;
};

struct save_find_state
{
   struct save_find_input *in;
   int clears; /* save_find_clears at the push */
   struct save_found_list list;
   struct save_find_cand *cands; /* by row */
   size_t room;
   /* By file: nothing usable at its expected path */
   bool *missing;
   /* By file: what is there all the same (empty or a fresh card) */
   struct save_find_stat *there;
   /* By dir: 0 not known yet; else SAVE_FIND_ROOT and on */
   unsigned char *own;
   /* By file: its record when missing, for what it declines */
   struct save_record *records;
   char *path;
   char *rec;
   /* Expected files and the match: file; then 1 + its legacy name's
    * index */
   size_t file;
   size_t legacy;
   /* Candidates: file x dir x name, flattened */
   size_t next;
   unsigned phase;
   /* The file this name's plain spelling found */
   struct save_find_stat plain;
   /* A row 6 hit waiting for its folder's check; size 0: none */
   struct save_find_stat held;
   /* This install's save folders resolved so far */
   size_t skip_next;
   /* Uninstalled cores' info files read */
   size_t info;
   /* Subsystem memories, then each states folder's two names */
   size_t exact;
   /* The stand-in folders, then row 9's files, file x dir */
   size_t fallback;
   /* The folder listed, its next entry; the next listing */
   struct dir_listing *listed;
   size_t entry;
   size_t listing;
   bool all;
   bool done;
};

struct save_find_adoption
{
   const struct save_find_state *state;
   const struct save_find_file *file;
};

static void save_find_rows_free(struct save_found_list *l)
{
   size_t i;
   for (i = 0; i < l->num; i++)
   {
      free(l->found[i].path);
      free(l->found[i].expected);
      free(l->found[i].core);
   }
   free(l->found);
   memset(l, 0, sizeof(*l));
}

void save_find_set_platform(const struct save_find_platform *p)
{
   save_find_platform_set = p;
}

const struct save_find_platform *save_find_get_platform(void)
{
   return save_find_platform_set;
}

/* @root/@leaf onto @out, unless it is in @skip or @out; @s is scratch */
static void save_find_common_add(struct string_list *out,
      const struct string_list *skip, const char *root, const char *leaf,
      char *s)
{
   size_t i;
   union string_list_elem_attr attr;
   fill_pathname_join(s, root, leaf, PATH_MAX_LENGTH);
   for (i = 0; skip && i < skip->size; i++)
      if (save_files_path_equal(skip->elems[i].data, s))
         return;
   for (i = 0; i < out->size; i++)
      if (save_files_path_equal(out->elems[i].data, s))
         return;
   attr.i = 0;
   string_list_append(out, s, attr);
}

void save_find_common_roots(const struct save_find_platform *p, bool states,
      const struct string_list *skip, struct string_list *out)
{
   static const char *const linux_roots[] = {
      ".config/retroarch",
      ".var/app/org.libretro.RetroArch/config/retroarch",
      "snap/retroarch/current/.config/retroarch",
      ".local/share/Steam/steamapps/common/RetroArch" };
   static const char *const windows_roots[] = {
      "C:\\RetroArch-Win64",
      "C:\\RetroArch",
      "C:\\Program Files (x86)\\Steam\\steamapps\\common\\RetroArch" };
   static const char *const macos_roots[] = {
      "Documents/RetroArch",
      "Library/Application Support/RetroArch" };
   size_t i;
   char *s;
   char *root;
   const char *const *home_roots = NULL;
   size_t num_home_roots         = 0;
   const char *leaf              = states ? "states" : "saves";
   if (!p || !out || !(s = (char*)malloc(2 * PATH_MAX_LENGTH)))
      return;
   root = s + PATH_MAX_LENGTH;
   switch (p->os)
   {
      case SAVE_FIND_OS_LINUX:
         home_roots     = linux_roots;
         num_home_roots = ARRAY_SIZE(linux_roots);
         break;
      case SAVE_FIND_OS_MACOS:
         home_roots     = macos_roots;
         num_home_roots = ARRAY_SIZE(macos_roots);
         break;
      case SAVE_FIND_OS_WINDOWS:
         if (!string_is_empty(p->appdata))
         {
            fill_pathname_join(root, p->appdata, "RetroArch",
                  PATH_MAX_LENGTH);
            save_find_common_add(out, skip, root, leaf, s);
         }
         for (i = 0; i < ARRAY_SIZE(windows_roots); i++)
            save_find_common_add(out, skip, windows_roots[i], leaf, s);
         break;
      case SAVE_FIND_OS_ANDROID:
         if (!string_is_empty(p->android_storage))
         {
            fill_pathname_join(root, p->android_storage, "RetroArch",
                  PATH_MAX_LENGTH);
            save_find_common_add(out, skip, root, leaf, s);
         }
         for (i = 0; i < ARRAY_SIZE(p->packages); i++)
         {
            if (string_is_empty(p->packages[i]))
               continue;
            if (!string_is_empty(p->android_storage))
            {
               fill_pathname_join(root, p->android_storage, "Android/data",
                     PATH_MAX_LENGTH);
               fill_pathname_join(root, root, p->packages[i],
                     PATH_MAX_LENGTH);
               fill_pathname_join(root, root, "files", PATH_MAX_LENGTH);
               save_find_common_add(out, skip, root, leaf, s);
            }
            if (!string_is_empty(p->android_data))
            {
               fill_pathname_join(root, p->android_data, p->packages[i],
                     PATH_MAX_LENGTH);
               save_find_common_add(out, skip, root, leaf, s);
            }
         }
         break;
      default:
         break;
   }
   for (i = 0; !string_is_empty(p->home) && i < num_home_roots; i++)
   {
      fill_pathname_join(root, p->home, home_roots[i], PATH_MAX_LENGTH);
      save_find_common_add(out, skip, root, leaf, s);
   }
   free(s);
}

const struct save_found_list *save_find_found(void)
{
   return save_find_list.num ? &save_find_list : NULL;
}

void save_find_clear(void)
{
   retro_atomic_fetch_add_int(&save_find_clears, 1);
   save_find_rows_free(&save_find_list);
}

void save_find_input_free(struct save_find_input *in)
{
   size_t i, k;
   if (!in)
      return;
   for (i = 0; i < in->num_files; i++)
   {
      free(in->files[i].path);
      free(in->files[i].record);
      free(in->files[i].suffix);
      for (k = 0; k < in->files[i].num_legacy; k++)
         free(in->files[i].legacy[k]);
      free(in->files[i].legacy);
   }
   for (i = 0; i < in->num_dirs; i++)
   {
      free(in->dirs[i].dir);
      free(in->dirs[i].root);
   }
   for (i = 0; i < in->num_names; i++)
      free(in->names[i].stem);
   free(in->files);
   free(in->dirs);
   free(in->names);
   for (i = 0; i < in->num_info; i++)
      free(in->info[i]);
   free(in->info);
   free(in->save_root);
   free(in->state_root);
   free(in->subsystem_dir);
   for (i = 0; i < in->num_listings; i++)
      free(in->listings[i]);
   free(in->listings);
   free(in->listing_rows);
   free(in->history);
   free(in->content);
   free(in->core);
   free(in->info_dir);
   free(in->player_tag);
   free(in->m3u);
   free(in->system);
   for (i = 0; i < in->num_fallbacks; i++)
      free(in->fallbacks[i]);
   free(in->fallbacks);
   free(in->fallback_name);
   for (i = 0; i < in->num_gone; i++)
      free(in->gone[i]);
   free(in->gone);
   string_list_free(in->skip);
   content_lend_return(in->lend);
   free(in);
}

bool save_find_name_add(struct save_find_input *in, const char *stem,
      bool base, bool offer_only)
{
   size_t i;
   struct save_find_name *names;
   for (i = 0; i < in->num_names; i++)
      if (string_is_equal(in->names[i].stem, stem))
         return true;
   if (     !*stem
         || !(names = (struct save_find_name*)realloc(in->names,
               (in->num_names + 1) * sizeof(*names))))
      return false;
   in->names = names;
   if (!(names[in->num_names].stem = strdup(stem)))
      return false;
   names[in->num_names].base       = base;
   names[in->num_names].offer_only = offer_only;
   in->num_names++;
   return true;
}

/* The .m3u's first disc's name, offered only */
static void save_find_m3u(struct save_find_input *in)
{
   char stem[NAME_MAX_LENGTH];
   void *buf           = NULL;
   int64_t len         = 0;
   rm3u_t *m3u         = NULL;
   rm3u_entry_t *entry = NULL;
   if (     filestream_read_file(in->m3u, &buf, &len)
         && (m3u = rm3u_init(in->m3u))
         && rm3u_parse(m3u, (const char*)buf)
         && rm3u_get_entry(m3u, 0, &entry)
         && entry->path)
   {
      strlcpy(stem, path_basename(entry->path), sizeof(stem));
      path_remove_extension(stem);
      save_find_name_add(in, stem, false, true);
   }
   rm3u_free(m3u);
   free(buf);
   free(in->m3u);
   in->m3u = NULL;
}

/* @dir is @parent or a folder under it, as the platform compares names;
 * a trailing slash on @parent is ignored */
static bool save_find_dir_under(const char *dir, const char *parent)
{
   char *s;
   bool under;
   size_t _len = strlen(parent);
   while (_len > 1 && PATH_CHAR_IS_SLASH(parent[_len - 1]))
      _len--;
   if (     !_len || strlen(dir) < _len
         || (dir[_len] && !PATH_CHAR_IS_SLASH(dir[_len]))
         || !(s = (char*)malloc(2 * (_len + 1))))
      return false;
   strlcpy(s, dir, _len + 1);
   strlcpy(s + _len + 1, parent, _len + 1);
   under = save_files_path_equal(s, s + _len + 1);
   free(s);
   return under;
}

/* @dir is under a fallback, outside the configured folder when that
 * sits in the fallback */
static bool save_find_stand_in(const struct save_find_input *in,
      const char *dir)
{
   size_t i;
   for (i = 0; i < in->num_fallbacks; i++)
      if (     save_find_dir_under(dir, in->fallbacks[i])
            && !(   in->fallback_name
                 && save_find_dir_under(in->fallback_name, in->fallbacks[i])
                 && save_find_dir_under(dir, in->fallback_name)))
         return true;
   return false;
}

bool save_find_dir_init(const struct save_find_input *in,
      struct save_find_dir *d, const char *dir, const char *root,
      unsigned row, bool states)
{
   size_t i;
   for (i = 0; i < in->num_dirs; i++)
      if (     in->dirs[i].states == states
            && string_is_equal(in->dirs[i].dir, dir))
         return false;
   memset(d, 0, sizeof(*d));
   if (!(d->dir = strdup(dir)) || !(d->root = strdup(root)))
   {
      free(d->dir);
      d->dir = NULL;
      return false;
   }
   d->row       = row;
   d->states    = states;
   d->all_names = row <= 3 && !states;
   d->stand_in  = row != 9 && !states && save_find_stand_in(in, dir);
   return true;
}

bool save_find_history_entry(const struct playlist_entry *e,
      const char *content, const char *core)
{
   return    e
          && !string_is_empty(e->path)
          && !string_is_empty(e->core_path)
          && !string_is_equal(e->core_path, FILE_PATH_DETECT)
          && save_files_path_equal(e->path, content)
          && !core_info_core_file_id_is_equal(e->core_path, core);
}

void save_find_info_add(struct save_find_input *in, const char *info_dir,
      const char *core_path)
{
   size_t i, _len;
   char **info;
   char id[NAME_MAX_LENGTH];
   char *s = NULL;
   if (     string_is_empty(info_dir)
         || !(_len = core_info_get_file_id(
               path_basename_nocompression(core_path), id, sizeof(id)))
         || !(s = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   strlcpy(id + _len, FILE_PATH_CORE_INFO_EXTENSION, sizeof(id) - _len);
   fill_pathname_join_special(s, info_dir, id, PATH_MAX_LENGTH);
   for (i = 0; i < in->num_info; i++)
      if (string_is_equal(in->info[i], s))
         break;
   if (     i < in->num_info
         || !(info = (char**)realloc(in->info,
               (in->num_info + 1) * sizeof(*info))))
   {
      free(s);
      return;
   }
   in->info                 = info;
   in->info[in->num_info++] = s;
}

void save_find_listing_add(struct save_find_input *in, const char *dir,
      unsigned row)
{
   size_t i;
   char **listings;
   unsigned *rows;
   char *s;
   if (string_is_empty(dir))
      return;
   for (i = 0; i < in->num_listings; i++)
      if (string_is_equal(in->listings[i], dir))
         return;
   if (!(listings = (char**)realloc(in->listings,
               (in->num_listings + 1) * sizeof(*listings))))
      return;
   in->listings = listings;
   if (     !(rows = (unsigned*)realloc(in->listing_rows,
               (in->num_listings + 1) * sizeof(*rows)))
         || !(s = strdup(dir)))
   {
      if (rows)
         in->listing_rows = rows;
      return;
   }
   in->listing_rows           = rows;
   listings[in->num_listings] = s;
   rows[in->num_listings++]   = row;
}

/* History's file, none being loaded: this content's cores join the
 * info files, installed or not (the task cannot ask core_info) */
static void save_find_history(struct save_find_state *st)
{
   size_t i;
   playlist_t *history        = NULL;
   struct save_find_input *in = st->in;
   playlist_config_t *cfg     = (playlist_config_t*)calloc(1,
         sizeof(*cfg));
   if (cfg && in->content && in->core && in->info_dir)
   {
      cfg->capacity = in->history_size;
      playlist_config_set_path(cfg, in->history);
      history       = playlist_init(cfg);
   }
   for (i = 0; history && i < playlist_size(history); i++)
   {
      const struct playlist_entry *entry = NULL;
      playlist_get_index(history, i, &entry);
      if (save_find_history_entry(entry, in->content, in->core))
         save_find_info_add(in, in->info_dir, entry->core_path);
   }
   playlist_free(history);
   free(cfg);
   free(in->history);
   in->history = NULL;
}

/* @d into @st's dirs at @at, own moving with them; @d freed when it
 * could not */
static void save_find_dir_insert(struct save_find_state *st,
      struct save_find_dir *d, size_t at)
{
   struct save_find_dir *dirs;
   unsigned char *own;
   struct save_find_input *in = st->in;
   /* own has a slot past the last dir */
   if ((own = (unsigned char*)realloc(st->own, in->num_dirs + 2)))
      st->own = own;
   if (     !own
         || !(dirs = (struct save_find_dir*)realloc(in->dirs,
               (in->num_dirs + 1) * sizeof(*dirs))))
   {
      free(d->dir);
      free(d->root);
      return;
   }
   in->dirs = dirs;
   memmove(&dirs[at + 1], &dirs[at], (in->num_dirs - at) * sizeof(*dirs));
   memmove(&own[at + 1], &own[at], in->num_dirs + 1 - at);
   dirs[at] = *d;
   own[at]  = 0;
   in->num_dirs++;
}

/* An info file's corename's folder joins row 1, ahead of the later
 * rows, and the states' folders; before the search starts */
static void save_find_info(struct save_find_state *st)
{
   size_t at;
   char name[NAME_MAX_LENGTH];
   struct save_find_dir d;
   void *buf                  = NULL;
   int64_t len                = 0;
   config_file_t *conf        = NULL;
   struct save_find_input *in = st->in;
   const char *path           = in->info[st->info++];
   name[0]                    = '\0';
   if (filestream_read_file(path, &buf, &len))
      conf = config_file_new_take_string((char*)buf, (size_t)len, path);
   if (conf)
   {
      /* Cut short, it names another folder */
      if (!config_get_array(conf, "corename", name, sizeof(name)))
         name[0] = '\0';
      config_file_free(conf);
   }
   if (!*name)
      return;
   if (!string_is_empty(in->save_root))
   {
      fill_pathname_join(st->path, in->save_root, name, PATH_MAX_LENGTH);
      if (save_find_dir_init(in, &d, st->path, in->save_root, 1, false))
      {
         at = 0;
         while (     at < in->num_dirs
               && (in->dirs[at].row <= 1 || in->dirs[at].row == 9))
            at++;
         save_find_dir_insert(st, &d, at);
      }
   }
   if (!string_is_empty(in->state_root))
   {
      fill_pathname_join(st->path, in->state_root, name, PATH_MAX_LENGTH);
      if (save_find_dir_init(in, &d, st->path, in->state_root, 1, true))
         save_find_dir_insert(st, &d, in->num_dirs);
   }
}

#if defined(HAVE_COMPRESSION)
static bool save_find_compressed(const char *path)
{
   bool rzip       = false;
   rzipstream_t *s = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   if (s)
   {
      rzip = rzipstream_is_compressed(s);
      rzipstream_close(s);
   }
   return rzip;
}
#endif

/* Some providers report a zero stat size when the length is unknown. */
static bool save_find_file_empty(const char *path)
{
   struct retro_vfs_file_identity id;
   char byte;
   RFILE *file;
   bool empty;
   int flags = path_stat(path);
   if (     !(flags & RETRO_VFS_STAT_IS_VALID)
         || (flags & (RETRO_VFS_STAT_IS_DIRECTORY
                    | RETRO_VFS_STAT_IS_CHARACTER_SPECIAL))
         || (   filestream_stat_identity(path, &id) == 1
             && id.type != RETRO_VFS_IDENTITY_REGULAR)
         || !(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
      return false;
   empty =    filestream_get_size(file) <= 0
           && filestream_read(file, &byte, 1) == 0
           && !filestream_error(file);
   return filestream_close(file) == 0 && empty;
}

/* The loader tries earlier names even if their contents look fresh. */
static bool save_find_legacy_missing(const char *path)
{
   int64_t size = path_get_size(path);
   return size < 0 ? !path_is_valid(path)
      : size == 0 && save_find_file_empty(path);
}

/* The file at @path, of @size, holds @f's fresh card: the core's bytes
 * at the push, or all 0x00 or 0xFF */
static bool save_find_fresh(const struct save_find_file *f,
      const char *path, int64_t size)
{
   void *buf   = NULL;
   int64_t len = 0;
   bool fresh;
   if (f->mem_size <= 0)
      return false;
   /* Raw, a fresh card is the core's size, and read without another
    * stat; compressed, it is any size */
   if (size == f->mem_size)
      filestream_read_file(path, &buf, &len);
#if defined(HAVE_COMPRESSION)
   else if (save_find_compressed(path))
      rzipstream_read_file(path, &buf, &len);
#endif
   if (!buf)
      return false;
   fresh =    len == f->mem_size
           && (   (f->fresh && encoding_crc32(0, (const uint8_t*)buf,
                    (size_t)len) == f->fresh_crc)
               || save_image_blank(buf, (size_t)len));
   free(buf);
   return fresh;
}

/* Nothing usable at @f's path: no file, an empty one, or the core's
 * fresh card. *@there: its size, -1 when there is no file. */
static bool save_find_file_missing(const struct save_find_file *f,
      int64_t *there)
{
   int64_t size = path_get_size(f->path);
   if (there)
      *there = size;
   if (size < 0)
      return true;
   if (!size)
      return save_find_file_empty(f->path);
   return save_find_fresh(f, f->path, size);
}

/* *@at: the file at @path, size -1 when there is none */
static bool save_find_listed(const struct save_find_state *st,
      const char *path, struct save_find_stat *at)
{
   size_t i;
   for (i = 0; i < st->in->num_files; i++)
      if (save_files_path_equal(st->in->files[i].path, path))
      {
         *at = st->there[i];
         return true;
      }
   for (i = 0; i < st->list.num; i++)
      if (save_files_path_equal(st->list.found[i].path, path))
      {
         at->size  = st->list.found[i].size;
         at->mtime = st->list.found[i].mtime;
         return true;
      }
   return false;
}

/* One stat of the root of row 5 or 6 folder @dir, into st->own, for all
 * its layouts: it may be on a share that is gone, where each would
 * wait. False when there is none to make. */
static bool save_find_root(struct save_find_state *st, size_t dir)
{
   size_t i;
   unsigned char own;
   const struct save_find_dir *dirs = st->in->dirs;
   if (st->own[dir] || (dirs[dir].row != 5 && dirs[dir].row != 6))
      return false;
   own = path_is_directory(dirs[dir].root) ? SAVE_FIND_ROOT
      : SAVE_FIND_GONE;
   for (i = 0; i < st->in->num_dirs; i++)
      if (     dirs[i].row == dirs[dir].row
            && string_is_equal(dirs[i].root, dirs[dir].root))
         st->own[i] = own;
   return true;
}

/* Whether row 6 folder @dir is in one of this install's save folders,
 * into st->own: resolves one path a call, those folders then its root;
 * false once the answer is there */
static bool save_find_own(struct save_find_state *st, size_t dir)
{
   size_t i;
   unsigned char own          = SAVE_FIND_NOT_OWN;
   struct save_find_input *in = st->in;
   const char *root           = in->dirs[dir].root;
   if (st->own[dir] > SAVE_FIND_ROOT)
      return false;
   if (in->skip && st->skip_next < in->skip->size)
   {
      char *s;
      i = st->skip_next++;
      content_write_target(st->rec, PATH_MAX_LENGTH,
            in->skip->elems[i].data);
      if ((s = strdup(st->rec)))
      {
         free(in->skip->elems[i].data);
         in->skip->elems[i].data = s;
      }
      return true;
   }
   content_write_target(st->rec, PATH_MAX_LENGTH, root);
   for (i = 0; in->skip && i < in->skip->size; i++)
      if (save_files_path_equal(in->skip->elems[i].data, st->rec))
         own = SAVE_FIND_OWN;
   /* Its other layouts, under the same root */
   for (i = 0; i < in->num_dirs; i++)
      if (in->dirs[i].row == 6 && string_is_equal(in->dirs[i].root, root))
         st->own[i] = own;
   return true;
}

static bool save_find_declined(const struct save_record *r,
      const char *path, int64_t size, int64_t mtime)
{
   size_t i;
   for (i = 0; i < r->num_declined; i++)
      if (     r->declined[i].size  == size
            && r->declined[i].mtime == mtime
            && r->declined[i].path
            && save_files_path_equal(r->declined[i].path, path))
         return true;
   return false;
}

/* st->path, the file @at in @d, a row for @file; dropped when @file's
 * record declines it. Its own record is read when @d has a root. */
static void save_find_add(struct save_find_state *st, size_t file,
      const struct save_find_dir *d, unsigned flags,
      const struct save_find_stat *at)
{
   struct save_record r;
   struct save_found *row;
   struct save_find_cand *cand;
   const struct save_find_input *in = st->in;
   bool same_system                 = true;
   if (st->list.num == st->room)
   {
      size_t room = st->room ? st->room * 2 : 4;
      struct save_found *found = (struct save_found*)realloc(
            st->list.found, room * sizeof(*found));
      struct save_find_cand *cands;
      if (!found)
         return;
      st->list.found = found;
      if (!(cands = (struct save_find_cand*)realloc(st->cands,
                  room * sizeof(*cands))))
         return;
      st->cands      = cands;
      st->room       = room;
   }
   row           = &st->list.found[st->list.num];
   cand          = &st->cands[st->list.num];
   memset(row, 0, sizeof(*row));
   memset(cand, 0, sizeof(*cand));
   if (     save_find_declined(&st->records[file], st->path, at->size,
               at->mtime)
         || (   !(flags & SAVE_FOUND_STATE)
             && save_find_fresh(&in->files[file], st->path, at->size)))
      return;
   row->path     = strdup(st->path);
   row->expected = strdup(in->files[file].path);
   row->size     = at->size;
   row->mtime    = at->mtime;
   row->row      = d->row;
   row->flags    = flags;
   if (!row->path || !row->expected)
   {
      free(row->path);
      free(row->expected);
      return;
   }
   cand->file    = file;
   if (     d->root
         && save_backups_record_path_in(st->rec, PATH_MAX_LENGTH, d->root,
               st->path)
         && save_backups_record_read(st->rec, &r))
   {
      cand->crc     = r.crc;
      cand->has_crc = r.has_crc;
      same_system   = string_is_equal(r.system, in->system);
      if (r.core_name)
         row->core  = strdup(r.core_name);
      save_backups_record_free(&r);
   }
   if (!row->core && (d->row == 1 || d->of_core))
      row->core     = strdup(path_basename(d->dir));
   if (     !(flags & SAVE_FOUND_STATE)
         && at->size == in->files[file].mem_size && same_system)
      row->flags   |= SAVE_FOUND_LIKELY;
   st->list.num++;
}

/* The candidate's path in st->path, @upper with its last extension
 * upper-cased; false when it does not fit or @upper changes nothing */
static bool save_find_candidate(struct save_find_state *st, size_t file,
      size_t dir, size_t name, bool upper)
{
   char *s;
   bool changed                     = false;
   const struct save_find_input *in = st->in;
   fill_pathname_join(st->path, in->dirs[dir].dir, in->names[name].stem,
         PATH_MAX_LENGTH);
   strlcat(st->path, in->player_tag, PATH_MAX_LENGTH);
   if (     strlcat(st->path, in->files[file].suffix, PATH_MAX_LENGTH)
            >= PATH_MAX_LENGTH
         || strlen(st->path) >= PATH_MAX_LENGTH - 1)
      return false;
   if (!upper)
      return true;
   if (!(s = strrchr(st->path, '.')))
      return false;
   for (s++; *s; s++)
      if (*s >= 'a' && *s <= 'z')
      {
         *s     -= 'a' - 'A';
         changed = true;
      }
   return changed;
}

/* An old cloud sync's backup of the file named @base:
 * "<base>-YYMMDD-HHMMSS" */
static bool save_find_cloud_backup(const char *name, const char *base)
{
   size_t i;
   size_t _len = strlen(base);
   if (strncmp(name, base, _len) || name[_len] != '-')
      return false;
   name += _len + 1;
   for (i = 0; i < 13; i++)
      if (i == 6 ? name[i] != '-' : (name[i] < '0' || name[i] > '9'))
         return false;
   return !name[13];
}

/* The file at st->path, a row for @file in @d, unless it is listed */
static void save_find_stat_add(struct save_find_state *st, size_t file,
      const struct save_find_dir *d, unsigned flags)
{
   struct save_find_stat at;
   if (save_find_listed(st, st->path, &at))
      return;
   at.mtime = 0;
   if ((at.size = path_get_size(st->path)) > 0)
   {
      path_get_mtime(st->path, &at.mtime);
      save_find_add(st, file, d, flags, &at);
   }
}

/* Row 8's subsystem memories, then N.state and N.state.auto in each
 * states folder, for the first missing file: one stat a call; false
 * once none is left */
static bool save_find_exact(struct save_find_state *st)
{
   struct save_find_dir d;
   const struct save_find_input *in = st->in;
   size_t first                     = 0;
   while (first < in->num_files && !st->missing[first])
      first++;
   if (first == in->num_files)
      return false;
   for (; st->exact < in->num_files; st->exact++)
   {
      const struct save_find_file *f = &in->files[st->exact];
      if (!f->subsystem || !st->missing[st->exact] || !in->subsystem_dir)
         continue;
      fill_pathname_join(st->path, in->subsystem_dir, path_basename(f->path),
            PATH_MAX_LENGTH);
      memset(&d, 0, sizeof(d));
      d.dir = in->subsystem_dir;
      d.row = 8;
      save_find_stat_add(st, st->exact++, &d, SAVE_FOUND_LISTED);
      return true;
   }
   for (; st->exact < in->num_files + 2 * in->num_dirs; st->exact++)
   {
      size_t k = st->exact - in->num_files;
      if (!in->dirs[k / 2].states)
         continue;
      fill_pathname_join(st->path, in->dirs[k / 2].dir, in->names[0].stem,
            PATH_MAX_LENGTH);
      strlcat(st->path, in->player_tag, PATH_MAX_LENGTH);
      if (strlcat(st->path, (k & 1) ? ".state.auto" : ".state",
               PATH_MAX_LENGTH) < PATH_MAX_LENGTH)
      {
         /* Records are saves' only */
         d      = in->dirs[k / 2];
         d.root = NULL;
         save_find_stat_add(st, first, &d, SAVE_FOUND_STATE);
      }
      st->exact++;
      return true;
   }
   return false;
}

/* The file at @path holds what @expected holds, either compressed */
static bool save_find_same(const char *path, const char *expected)
{
   bool same;
   void *buf   = NULL;
   int64_t len = 0;
#if defined(HAVE_COMPRESSION)
   if (!rzipstream_read_file(expected, &buf, &len))
#else
   if (!filestream_read_file(expected, &buf, &len))
#endif
      return false;
   same = save_file_matches(path, buf, (size_t)len);
   free(buf);
   return same;
}

/* Row 9: one stat of each stand-in folder, and of the folder it is in
 * when it is not there: without that one too (a card that is out, a
 * share that is away) it is not gone, else it goes to in->gone; then
 * each file under each row 9 folder still there, offered unless the
 * file at the expected path holds the same. One a call; false once none
 * is left */
static bool save_find_fallback(struct save_find_state *st)
{
   struct save_find_input *in = st->in;
   size_t num                 = in->num_files * in->num_dirs;
   if (st->fallback < in->num_fallbacks)
   {
      size_t i;
      char **gone;
      const char *dir = in->fallbacks[st->fallback++];
      if (path_is_directory(dir))
         return true;
      for (i = 0; i < in->num_dirs; i++)
         if (     in->dirs[i].row == 9
               && string_is_equal(in->dirs[i].root, dir))
            st->own[i] = SAVE_FIND_GONE;
      fill_pathname_parent_dir(st->path, dir, PATH_MAX_LENGTH);
      if (     path_is_directory(st->path)
            && (gone = (char**)realloc(in->gone,
                  (in->num_gone + 1) * sizeof(*gone))))
      {
         in->gone = gone;
         if ((gone[in->num_gone] = strdup(dir)))
            in->num_gone++;
      }
      return true;
   }
   for (; st->fallback - in->num_fallbacks < num; st->fallback++)
   {
      struct save_find_stat at;
      size_t k                      = st->fallback - in->num_fallbacks;
      size_t file                   = k / in->num_dirs;
      const struct save_find_dir *d = &in->dirs[k % in->num_dirs];
      if (d->row != 9 || st->own[k % in->num_dirs] == SAVE_FIND_GONE)
         continue;
      fill_pathname_join(st->path, d->dir,
            path_basename(in->files[file].path), PATH_MAX_LENGTH);
      st->fallback++;
      at.mtime = 0;
      if (     !save_find_listed(st, st->path, &at)
            && (at.size = path_get_size(st->path)) > 0
            && (   st->there[file].size < 0
                || !save_find_same(st->path, in->files[file].path)))
      {
         path_get_mtime(st->path, &at.mtime);
         save_find_add(st, file, d, SAVE_FOUND_FALLBACK, &at);
      }
      return true;
   }
   return false;
}

/* Row 7: one folder listed, or the stat of one name there that is a
 * copy of a missing file, never a cut one, which two names can share;
 * false once none is left */
static bool save_find_listing(struct save_find_state *st)
{
   size_t i;
   const struct save_find_input *in = st->in;
   for (;;)
   {
      if (!st->listed)
      {
         i = 0;
         while (i < in->num_files && !st->missing[i])
            i++;
         if (i == in->num_files || st->listing >= in->num_listings)
            return false;
         st->entry  = 0;
         st->listed = dir_paths_new(in->listings[st->listing++], NULL,
               false, true, false, false);
         return true;
      }
      while (st->entry < st->listed->size)
      {
         struct save_find_stat at;
         struct save_find_dir d;
         const char *name = path_basename_nocompression(
               st->listed->entries[st->entry++].name);
         for (i = 0; i < in->num_files; i++)
            if (     st->missing[i]
                  && (   save_backups_copy_of(name, in->files[i].path)
                      || save_find_cloud_backup(name,
                         path_basename_nocompression(in->files[i].path))))
               break;
         if (i == in->num_files)
            continue;
         strlcpy(st->path, st->listed->entries[st->entry - 1].name,
               PATH_MAX_LENGTH);
         at.mtime = 0;
         if ((at.size = path_get_size(st->path)) > 0)
         {
            path_get_mtime(st->path, &at.mtime);
            memset(&d, 0, sizeof(d));
            d.dir = in->listings[st->listing - 1];
            d.row = in->listing_rows[st->listing - 1];
            save_find_add(st, i, &d, SAVE_FOUND_LISTED, &at);
         }
         return true;
      }
      dir_listing_free(st->listed);
      st->listed = NULL;
   }
}

/* @st->file is decided; its record is read when it is missing, or a
 * folder that stood in may have another */
static void save_find_file_next(struct save_find_state *st)
{
   const struct save_find_file *f = &st->in->files[st->file];
   if ((st->missing[st->file] || st->in->num_fallbacks) && f->record)
      save_backups_record_read(f->record, &st->records[st->file]);
   st->legacy = 0;
   st->file++;
}

/* Rows 1-6, under this game's own name, not a state */
static bool save_find_sure_row(const struct save_found *row)
{
   return    row->row >= 1 && row->row <= 6
          && !(row->flags & (SAVE_FOUND_LISTED | SAVE_FOUND_STATE
                | SAVE_FOUND_FALLBACK | SAVE_FOUND_STAND_IN));
}

static bool save_find_stem_equal(const char *a, const char *b)
{
   size_t len = strlen(a) - strlen(path_get_extension(a));
   return    len == strlen(b) - strlen(path_get_extension(b))
          && !strncmp(a, b, len);
}

/* Closed, or other content loaded, since the push */
static bool save_find_gone_content(const struct save_find_state *st)
{
   return retro_atomic_load_acquire_int(&save_find_clears) != st->clears;
}

static bool save_find_can_adopt(void *userdata)
{
   size_t i;
   const struct save_find_adoption *adopt =
      (const struct save_find_adoption*)userdata;
   if (!save_find_file_missing(adopt->file, NULL))
      return false;
   for (i = 0; i < adopt->file->num_legacy; i++)
      if (!save_find_legacy_missing(adopt->file->legacy[i]))
         return false;
   return !save_find_gone_content(adopt->state);
}

static bool save_find_adopt(const struct save_find_state *st,
      const struct save_find_file *file, const char *source)
{
   struct save_find_adoption adopt;
   adopt.state = st;
   adopt.file  = file;
   return save_find_can_adopt(&adopt)
      && save_backups_copy_synced_if(source, file->path,
            save_find_can_adopt, &adopt);
}

/* Row @r's file to its expected path, unless something usable is
 * there now. An .srm brings the .rtc beside it when the expected .rtc
 * is missing; an .rtc never comes alone. */
static void save_find_copy(struct save_find_state *st, size_t r)
{
   size_t i, j;
   const struct save_find_input *in = st->in;
   const struct save_find_file *f   = &in->files[st->cands[r].file];
   if (!save_find_adopt(st, f, st->list.found[r].path))
      return;
   st->list.found[r].flags |= SAVE_FOUND_COPIED;
   if (!string_is_equal_noncase(path_get_extension(f->path), "srm"))
      return;
   fill_pathname(st->path, st->list.found[r].path, ".rtc", PATH_MAX_LENGTH);
   for (j = 0; j < in->num_files; j++)
   {
      if (     !in->files[j].rtc || !st->missing[j]
            || !save_find_stem_equal(in->files[j].path, f->path))
         continue;
      for (i = 0; i < st->list.num; i++)
         if (     st->cands[i].file == j
               && save_files_path_equal(st->list.found[i].path, st->path)
               && save_find_adopt(st, &in->files[j], st->path))
            st->list.found[i].flags |= SAVE_FOUND_COPIED;
   }
}

/* The content's CRC, which the load compares records by, a slice per
 * call; then the sure matches, one copy (an .srm with its .rtc) per
 * call; true once none is left */
static bool save_find_match(struct save_find_state *st)
{
   struct save_find_input *in = st->in;
   if (!in->has_crc && !in->hashed && in->lend)
   {
      if (content_lend_crc(in->lend, &in->got_crc,
               st->all ? 0 : CONTENT_LEND_STEP))
      {
         in->hashed = true;
         content_lend_return(in->lend);
         in->lend   = NULL;
      }
      return false;
   }
   if (in->offer_only)
      return true;
   for (; st->file < in->num_files; st->file++)
   {
      size_t i;
      size_t one = 0;
      size_t n   = 0;
      if (     !st->missing[st->file] || in->files[st->file].rtc
            || in->files[st->file].no_memory)
         continue;
      for (i = 0; i < st->list.num; i++)
      {
         if (st->cands[i].file != st->file)
            continue;
         /* A temporary save folder's: offered, so none is copied */
         if (st->list.found[i].flags
               & (SAVE_FOUND_FALLBACK | SAVE_FOUND_STAND_IN))
            break;
         if (save_find_sure_row(&st->list.found[i]))
         {
            one = i;
            n++;
         }
      }
      if (     i < st->list.num || n != 1 || !st->cands[one].has_crc
            || (!in->has_crc && !in->hashed))
         continue;
      if (st->cands[one].crc == (in->has_crc ? in->crc : in->got_crc))
      {
         save_find_copy(st, one);
         st->file++;
         return false;
      }
   }
   return true;
}

/* Rows 7-8 and other discs' names: offered only; a stand-in's folders
 * as well, and they keep their files from being copied */
static unsigned save_find_flags(const struct save_find_input *in,
      size_t dir, size_t name)
{
   unsigned flags = in->dirs[dir].stand_in ? SAVE_FOUND_STAND_IN : 0;
   if (in->dirs[dir].row >= 7 || in->names[name].offer_only)
      flags |= SAVE_FOUND_LISTED;
   return flags;
}

/* One stat (and the read of a save it finds), one path resolved, one
 * folder listed, one expected, history or info file read, one CRC slice
 * or one copy (an .srm with its .rtc); true once there is nothing left
 * to do */
static bool save_find_step(struct save_find_state *st)
{
   const struct save_find_input *in = st->in;
   size_t per_name                  = SAVE_FIND_CASES;
   size_t per_dir                   = in->num_names * per_name;
   size_t per_file                  = in->num_dirs * per_dir;

   if (st->phase == SAVE_FIND_FILES)
   {
      const struct save_find_file *f;
      if (st->file >= in->num_files)
      {
         st->phase = SAVE_FIND_FALLBACK;
         return    !per_file && !in->num_listings && !in->subsystem_dir
                && !in->num_fallbacks;
      }
      f = &in->files[st->file];
      if (!st->legacy)
      {
         struct save_find_stat *at = &st->there[st->file];
         if (     (st->missing[st->file] = save_find_file_missing(f,
                     &at->size))
               && at->size >= 0)
            path_get_mtime(f->path, &at->mtime);
         if (st->missing[st->file] && f->num_legacy)
            st->legacy = 1;
         else
            save_find_file_next(st);
         return false;
      }
      /* An earlier name the load would take: present */
      if (!save_find_legacy_missing(f->legacy[st->legacy - 1]))
         st->missing[st->file] = false;
      if (!st->missing[st->file] || st->legacy++ == f->num_legacy)
         save_find_file_next(st);
      return false;
   }

   if (st->phase == SAVE_FIND_FALLBACK)
   {
      if (save_find_fallback(st))
         return false;
      st->phase = SAVE_FIND_SEARCH;
   }

   if (st->phase == SAVE_FIND_SEARCH)
   {
      size_t i  = 0;
      bool read = in->m3u || in->history || st->info < in->num_info;
      /* An .m3u's first disc, the history file and the info files, read
       * only when a file is missing */
      while (read && i < in->num_files && !st->missing[i])
         i++;
      if (read && i < in->num_files)
      {
         if (in->m3u)
            save_find_m3u(st->in);
         else if (in->history)
            save_find_history(st);
         else
            save_find_info(st);
         return false;
      }
      if (st->held.size > 0)
      {
         size_t dir = (st->next / per_dir) % in->num_dirs;
         if (save_find_own(st, dir))
            return false;
         if (st->own[dir] != SAVE_FIND_OWN)
            save_find_add(st, st->next / per_file, &in->dirs[dir],
                  save_find_flags(in, dir,
                     (st->next / per_name) % in->num_names), &st->held);
         st->held.size = 0;
         st->next++;
         return false;
      }
      for (; st->next < in->num_files * per_file; st->next++)
      {
         struct save_find_stat at;
         size_t file = st->next / per_file;
         size_t dir  = (st->next / per_dir) % in->num_dirs;
         size_t name = (st->next / per_name) % in->num_names;
         bool upper  = (st->next % per_name) != 0;
         if (!st->missing[file] || in->files[file].other_rom)
         {
            st->next = (file + 1) * per_file - 1;
            continue;
         }
         if (!upper)
            st->plain.size = -1;
         /* Past rows 1-3: N and the archive form, as written */
         if (     (   !in->dirs[dir].all_names
                   && (upper || (name && !in->names[name].base)))
               || in->dirs[dir].states
               || in->dirs[dir].row == 9
               /* A subsystem memory's there is row 8's */
               || (   in->files[file].subsystem
                   && string_is_equal(in->dirs[dir].dir, in->subsystem_dir))
               || st->own[dir] >= SAVE_FIND_OWN
               || !save_find_candidate(st, file, dir, name, upper))
            continue;
         if (save_find_listed(st, st->path, &at))
         {
            if (!upper)
               st->plain = at;
            continue;
         }
         if (save_find_root(st, dir))
            return false;
         at.mtime = 0;
         if ((at.size = path_get_size(st->path)) > 0)
         {
            path_get_mtime(st->path, &at.mtime);
            if (!upper)
               st->plain = at;
            /* Where case is ignored, the plain spelling's file again */
            if (     !upper || at.size != st->plain.size
                  || at.mtime != st->plain.mtime)
            {
               if (in->dirs[dir].row == 6 && st->own[dir] == SAVE_FIND_ROOT)
               {
                  st->held = at;
                  return false;
               }
               save_find_add(st, file, &in->dirs[dir],
                     save_find_flags(in, dir, name), &at);
            }
         }
         st->next++;
         return false;
      }
      if (save_find_exact(st) || save_find_listing(st))
         return false;
      st->phase = SAVE_FIND_MATCH;
      st->file  = 0;
   }
   return save_find_match(st);
}

unsigned save_find_player_tag(const char *stem, char *rest, size_t len)
{
   char tag[32];
   int tag_len;
   unsigned n      = 0;
   size_t _len     = strlen(stem);
   const char *d   = stem + _len;
   const char *e;
   /* The last number in @stem, whose tag must end it */
   while (d > stem && (d[-1] < '0' || d[-1] > '9'))
      d--;
   e = d;
   while (d > stem && d[-1] >= '0' && d[-1] <= '9')
      d--;
   if (     e > d && e - d < 10
         && (n = (unsigned)strtoul(d, NULL, 10))
         && (tag_len = snprintf(tag, sizeof(tag), SAVE_FIND_PLAYER_TAG, n))
            > 0
         && (size_t)tag_len < _len
         && string_is_equal(stem + _len - tag_len, tag))
      _len -= (size_t)tag_len;
   else
      n     = 0;
   if (len)
      strlcpy(rest, stem, _len < len ? _len + 1 : len);
   return n;
}

/* Digits at *@p, moved past; false when there are none */
static bool save_find_number(const char **p, unsigned *n)
{
   const char *s = *p;
   for (*n = 0; *s >= '0' && *s <= '9' && s - *p < 9; s++)
      *n = *n * 10 + (unsigned)(*s - '0');
   if (s == *p)
      return false;
   *p = s;
   return true;
}

bool save_find_disc_tag(const char *stem, size_t *at, size_t *end,
      unsigned *disc, unsigned *of)
{
   const char *s;
   for (s = stem; (s = strstr(s, " (Dis")); s++)
   {
      unsigned n;
      unsigned m    = 0;
      const char *p = s + 6;
      if (     (s[5] != 'c' && s[5] != 'k') || *p++ != ' '
            || !save_find_number(&p, &n))
         continue;
      if (!strncmp(p, " of ", 4))
      {
         p += 4;
         if (!save_find_number(&p, &m))
            continue;
      }
      if (*p != ')')
         continue;
      *at   = (size_t)(s - stem);
      *end  = (size_t)(p + 1 - stem);
      *disc = n;
      *of   = m;
      return true;
   }
   return false;
}

/* With threads all at once; without, one step per call */
static void save_find_handler(retro_task_t *task)
{
   struct save_find_state *st = (struct save_find_state*)task->state;
   bool all                   = false;
#ifdef HAVE_THREADS
   all = task_queue_is_threaded();
#endif
   st->all = all;
   do
   {
      if (     (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
            || save_find_gone_content(st))
      {
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      if (save_find_step(st))
      {
         st->done = true;
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
   } while (all);
}

/* @msg naming @name on screen, @path in the log */
static void save_find_notice(enum msg_hash_enums msg, const char *name,
      const char *path)
{
   char s[NAME_MAX_LENGTH + 64];
   int _len;
   char *full;
   const char *fmt = msg_hash_to_str(msg);
   size_t len      = strlen(fmt) + strlen(path) + 1;
   if ((_len = snprintf(s, sizeof(s), fmt, name)) > 0)
   {
      if ((size_t)_len >= sizeof(s))
         _len = (int)sizeof(s) - 1;
      runloop_msg_queue_push(s, (size_t)_len, 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   if ((full = (char*)malloc(len)))
   {
      snprintf(full, len, fmt, path);
      RARCH_LOG("[SRAM] %s\n", full);
      free(full);
   }
}

/* The source's folder */
static void save_find_copied_notice(const char *path)
{
   char dir[NAME_MAX_LENGTH];
   fill_pathname_parent_dir_name(dir, path, sizeof(dir));
   save_find_notice(MSG_SAVE_FOUND_COPIED, dir, path);
}

/* The configured save folder @dir by its own name */
static void save_find_fallback_notice(const char *dir)
{
   char *s     = strdup(dir ? dir : "");
   size_t _len = s ? strlen(s) : 0;
   if (!s)
      return;
   while (_len > 1 && PATH_CHAR_IS_SLASH(s[_len - 1]))
      s[--_len] = '\0';
   save_find_notice(MSG_SAVE_FALLBACK_OFFER, path_basename(s), s);
   free(s);
}

/* Main thread. A load other than the one it was pushed for, or none,
 * gets nothing. */
static void save_find_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   size_t i;
   bool offered                = false;
   bool fallback               = false;
   bool told                   = false;
   struct save_find_state *st  = (struct save_find_state*)task->state;
   struct save_find_input *in  = st->in;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   (void)task_data; (void)user_data; (void)err;
   if (     in->gen != runloop_st->save_load_gen
         || !(runloop_st->save_load_hold & SAVE_LOAD_HOLD_PENDING))
      return;
   save_find_rows_free(&save_find_list);
   for (i = 0; i < in->num_gone; i++)
      save_backups_drop_notes(in->gone[i]);
   /* Before the release: the save load compares records with it */
   if (in->hashed)
      event_save_records_crc(in->got_crc, in->gen);
   else if (in->lend)
   {
      task_push_save_crc(in->lend, in->gen);
      in->lend = NULL;
   }
   if (st->done)
   {
      save_find_list     = st->list;
      save_find_list.gen = st->in->gen;
      memset(&st->list, 0, sizeof(st->list));
   }
   for (i = 0; i < save_find_list.num; i++)
   {
      const struct save_found *row      = &save_find_list.found[i];
      const struct save_find_file *file = &in->files[st->cands[i].file];
      RARCH_LOG("[SRAM] Found \"%s\" for \"%s\".\n", row->path,
            row->expected);
      if (file->no_memory)
         continue;
      if (row->flags & SAVE_FOUND_FALLBACK)
         fallback = true;
      else if (!(row->flags & SAVE_FOUND_COPIED))
      {
         /* States alone are listed, not told, as is an .rtc */
         if (!(row->flags & SAVE_FOUND_STATE) && !file->rtc)
            offered = true;
      }
      /* Its .srm names a copy, not the .rtc that came with it */
      else if (!told && !file->rtc)
      {
         save_find_copied_notice(row->path);
         told = true;
      }
   }
   if (fallback)
      save_find_fallback_notice(in->fallback_name);
   if (offered)
   {
      const char *_msg = msg_hash_to_str(MSG_SAVES_FOUND_ELSEWHERE);
      RARCH_LOG("[SRAM] %s\n", _msg);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
   runloop_save_load_release(SAVE_LOAD_HOLD_DISCOVERY);
}

static void save_find_state_free(struct save_find_state *st)
{
   if (!st)
      return;
   if (st->records)
   {
      size_t i;
      for (i = 0; i < st->in->num_files; i++)
         save_backups_record_free(&st->records[i]);
      free(st->records);
   }
   save_find_input_free(st->in);
   save_find_rows_free(&st->list);
   free(st->cands);
   free(st->missing);
   free(st->there);
   free(st->own);
   dir_listing_free(st->listed);
   free(st->path);
   free(st->rec);
   free(st);
}

static void save_find_cleanup(retro_task_t *task)
{
   save_find_state_free((struct save_find_state*)task->state);
}

bool task_push_save_find(struct save_find_input *in)
{
   retro_task_t *task         = NULL;
   struct save_find_state *st = NULL;
   if (     !in
         || !(st = (struct save_find_state*)calloc(1, sizeof(*st))))
   {
      save_find_input_free(in);
      return false;
   }
   st->in = in;
   if (     !(st->missing = (bool*)calloc(in->num_files + 1, sizeof(bool)))
         || !(st->there = (struct save_find_stat*)calloc(in->num_files + 1,
               sizeof(*st->there)))
         || !(st->own = (unsigned char*)calloc(in->num_dirs + 1, 1))
         || !(st->records = (struct save_record*)calloc(in->num_files + 1,
               sizeof(*st->records)))
         || !(st->path = (char*)malloc(PATH_MAX_LENGTH))
         || !(st->rec = (char*)malloc(PATH_MAX_LENGTH))
         || !(task = task_init()))
   {
      save_find_state_free(st);
      return false;
   }
   task->handler   = save_find_handler;
   task->callback  = save_find_callback;
   task->cleanup   = save_find_cleanup;
   task->state     = st;
   task->flags    |= RETRO_TASK_FLG_MUTE;
   st->clears      = retro_atomic_load_acquire_int(&save_find_clears);
   runloop_save_load_hold(SAVE_LOAD_HOLD_DISCOVERY);
   task_queue_push(task);
   return true;
}
