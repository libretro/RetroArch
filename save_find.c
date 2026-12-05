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
#include <time.h>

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
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>

#include "autosave.h"
#include "command.h"
#include "content.h"
#include "core_info.h"
#include "core_session.h"
#include "file_path_special.h"
#include "msg_hash.h"
#include "paths.h"
#include "playlist.h"
#include "runloop.h"
#include "save_backups.h"
#include "save_find.h"
#include "verbosity.h"
#include "tasks/task_content.h"
#include "tasks/tasks_internal.h"
#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#endif
#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#endif
#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#endif
#ifdef HAVE_BSV_MOVIE
#include "input/input_driver.h"
#endif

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
/* The session files missing at that load */
static struct string_list *save_find_lost;
/* The last listing's, moved here by its callback */
static struct save_listed_list save_find_listed_rows;
/* save_find_count() */
static size_t save_find_num_rows;
/* Listings pushed whose callback has not run */
static unsigned save_find_listings_out;
/* A listing was pushed since the last save_find_clear() */
static bool save_find_listing_armed;
/* save_backups_changes() at the last push or stale check */
static int save_find_listing_changes;
/* save_find_clear()s so far: a task pushed before one is for content
 * that is gone */
static retro_atomic_int_t save_find_clears
   = RETRO_ATOMIC_INT_INITIALIZER(0);

/* A harness's platform; NULL: the running one */
static const struct save_find_platform *save_find_platform_set;

/* Use This Save: the row its confirm is for */
static char *save_find_use_path;
struct save_find_use
{
   /* Where the copies of @expected go, read at the push: a load while
    * the job runs sets the roots again */
   struct save_backups_places places;
   struct save_backups_places state_places; /* and of @state */
   char *chosen;      /* the row's file */
   char *expected;    /* the session file it replaces */
   char *core;
   char *content;
   char *state;       /* its .state.auto ("" for none) */
   char *state_kept;  /* where the job set it aside */
   void *data;        /* the chosen bytes */
   void *old;         /* the bytes @expected holds, until copied */
   char *kept;        /* a recovery file holding the chosen bytes */
   const char *error; /* the step that failed */
   int64_t len;
   int64_t old_len;
   unsigned gen;      /* the content load it is for */
   unsigned step;
   bool ok;
   bool cut;          /* a write in place failed: @expected holds part */
};
/* The command, waiting for its file's writers */
static struct save_find_use *save_find_use_due;
/* A job pushed whose callback has not run */
static bool save_find_use_out;
/* The relaunch's content: its load takes no entry state */
static char *save_find_relaunch;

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

/* The listing: each session file's copies and recovery files; as
 * discovery's listing, one folder listed a call, then one file found
 * there stat'ed a call */
struct save_find_list_state
{
   struct save_list_input *in;
   struct save_backups_places *places; /* by file, read at the push */
   struct save_listed_list list;
   /* The folder listed: its copies and unsaved files; the next of
    * them */
   struct save_backups_entries copies;
   struct save_backups_entries unsaved;
   size_t entry;
   size_t room;
   /* The next file x place */
   size_t next;
   int clears;      /* save_find_clears at the push */
   bool done;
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

size_t save_find_missing(void)
{
   return save_find_lost ? save_find_lost->size : 0;
}

static void save_find_listed_free(struct save_listed_list *l)
{
   size_t i;
   for (i = 0; i < l->num; i++)
   {
      free(l->rows[i].path);
      free(l->rows[i].expected);
      free(l->rows[i].core);
   }
   free(l->rows);
   memset(l, 0, sizeof(*l));
}

/* Discovery's offered rows not in the listing, and the listing's */
static void save_find_recount(void)
{
   size_t i, j;
   size_t n = save_find_listed_rows.num;
   for (i = 0; i < save_find_list.num; i++)
   {
      const struct save_found *row = &save_find_list.found[i];
      if (row->flags & SAVE_FOUND_COPIED)
         continue;
      for (j = 0; j < save_find_listed_rows.num; j++)
         if (save_files_path_equal(row->path,
                  save_find_listed_rows.rows[j].path))
            break;
      if (j == save_find_listed_rows.num)
         n++;
   }
   save_find_num_rows = n;
}

/* Save Backups' rows changed. Menu flags are a plain read-modify-write:
 * set here, in a task callback on the main thread. */
static void save_find_menu_refresh(void)
{
#ifdef HAVE_MENU
   struct menu_state *menu_st = menu_state_get_ptr();
   if (menu_st)
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                      | MENU_ST_FLAG_PREVENT_POPULATE;
#endif
}

const struct save_listed_list *save_find_listed(void)
{
   return save_find_listed_rows.num ? &save_find_listed_rows : NULL;
}

size_t save_find_count(void)
{
   return save_find_num_rows;
}

void save_find_clear(void)
{
   retro_atomic_fetch_add_int(&save_find_clears, 1);
   save_find_rows_free(&save_find_list);
   save_find_listed_free(&save_find_listed_rows);
   string_list_free(save_find_lost);
   save_find_lost          = NULL;
   save_find_num_rows      = 0;
   save_find_listing_armed = false;
   free(save_find_use_path);
   save_find_use_path      = NULL;
}

/* @mtime as local time into @s, "" when it has none */
static void save_find_time(char *s, int64_t mtime)
{
   struct tm tm_;
   time_t t = (time_t)mtime;
   /* rtime_localtime leaves tm_ unwritten when localtime() fails */
   memset(&tm_, 0, sizeof(tm_));
   rtime_localtime(&t, &tm_);
   if (!strftime(s, 20, "%Y-%m-%d %H:%M:%S", &tm_))
      s[0] = '\0';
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
static bool save_find_known(const struct save_find_state *st,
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
 * record declines it, unless the user picked its folder, or a save that
 * holds none. Its own record is read when @d has a root. */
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
   if (     (   !in->extra
             && save_find_declined(&st->records[file], st->path, at->size,
                at->mtime))
         || (   !(flags & SAVE_FOUND_STATE)
             && save_find_fresh(&in->files[file], st->path, at->size)))
      return;
   row->path     = strdup(st->path);
   row->expected = strdup(in->files[file].path);
   row->size     = at->size;
   row->mtime    = at->mtime;
   row->row      = d->row;
   row->flags    = flags;
   save_find_time(row->time, at->mtime);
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
   if (save_find_known(st, st->path, &at))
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
      if (     !save_find_known(st, st->path, &at)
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
      /* A picked folder: missing as the push marked it; what is there
       * now, so that no spelling of it is a candidate */
      if (in->extra)
      {
         struct save_find_stat *at = &st->there[st->file];
         if ((at->size = path_get_size(f->path)) >= 0)
            path_get_mtime(f->path, &at->mtime);
         save_find_file_next(st);
         return false;
      }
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
         if (save_find_known(st, st->path, &at))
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
      /* Nothing from a picked folder is copied */
      if (in->extra)
         return true;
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
   char s[DIR_MAX_LENGTH + 64];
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

/* @msg as it is, on screen and in the log */
static void save_find_tell(enum msg_hash_enums msg)
{
   const char *_msg = msg_hash_to_str(msg);
   RARCH_LOG("[SRAM] %s\n", _msg);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

/* The source's folder */
static void save_find_copied_notice(const char *path)
{
   char dir[NAME_MAX_LENGTH];
   fill_pathname_parent_dir_name(dir, path, sizeof(dir));
   save_find_notice(MSG_SAVE_FOUND_COPIED, dir, path);
}

/* The configured save folder @dir, as its fallback notice shows it */
static void save_find_fallback_notice(const char *dir)
{
   if (!dir)
      dir = "";
   save_find_notice(MSG_SAVE_FALLBACK_OFFER, dir, dir);
}

/* The files @st found missing, for a search of a picked folder */
static void save_find_lost_keep(const struct save_find_state *st)
{
   size_t i;
   union string_list_elem_attr attr;
   attr.i = 0;
   string_list_free(save_find_lost);
   save_find_lost = NULL;
   for (i = 0; i < st->in->num_files; i++)
      if (     st->missing[i]
            && (save_find_lost || (save_find_lost = string_list_new())))
         string_list_append(save_find_lost, st->in->files[i].path, attr);
}

/* A picked folder's rows after those listed, offered only, each path
 * once, or a notice that it has none; for the load it was pushed for
 * only */
static void save_find_append(struct save_find_state *st, unsigned gen)
{
   size_t i, j, had;
   struct save_found *found;
   struct save_found_list *l = &save_find_list;
   if (!st->done || st->in->gen != gen)
      return;
   if (!st->list.num)
   {
      save_find_tell(MSG_SAVE_SEARCH_NONE);
      return;
   }
   if (     (l->num && l->gen != gen)
         || !(found = (struct save_found*)realloc(l->found,
               (l->num + st->list.num) * sizeof(*found))))
      return;
   l->found = found;
   l->gen   = gen;
   had      = l->num;
   for (i = 0; i < st->list.num; i++)
   {
      struct save_found *row = &st->list.found[i];
      for (j = 0; j < l->num; j++)
         if (save_files_path_equal(row->path, found[j].path))
            break;
      if (j < l->num)
         continue;
      RARCH_LOG("[SRAM] Found \"%s\" for \"%s\".\n", row->path,
            row->expected);
      found[l->num]        = *row;
      found[l->num].flags |= SAVE_FOUND_SEARCHED;
      l->num++;
      memset(row, 0, sizeof(*row));
   }
   if (l->num == had)
      save_find_tell(MSG_SAVE_SEARCH_NONE);
   save_find_recount();
   save_find_menu_refresh();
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
   if (in->extra)
   {
      save_find_append(st, runloop_st->save_load_gen);
      return;
   }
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
      save_find_lost_keep(st);
   }
   save_find_recount();
   save_find_menu_refresh();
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
      save_find_tell(MSG_SAVES_FOUND_ELSEWHERE);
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
   if (in->extra)
   {
      size_t i, j;
      /* The files missing at the load, as discovery found them */
      for (i = 0; save_find_lost && i < in->num_files; i++)
         for (j = 0; j < save_find_lost->size; j++)
            if (save_files_path_equal(in->files[i].path,
                     save_find_lost->elems[j].data))
               st->missing[i] = true;
   }
   else
      runloop_save_load_hold(SAVE_LOAD_HOLD_DISCOVERY);
   task_queue_push(task);
   return true;
}

static struct save_listed *save_find_listed_add(
      struct save_find_list_state *st, const char *path, size_t file)
{
   struct save_listed *row;
   if (st->list.num == st->room)
   {
      size_t room = st->room ? st->room * 2 : 8;
      struct save_listed *rows = (struct save_listed*)realloc(
            st->list.rows, room * sizeof(*rows));
      if (!rows)
         return NULL;
      st->list.rows = rows;
      st->room      = room;
   }
   row = &st->list.rows[st->list.num];
   memset(row, 0, sizeof(*row));
   row->path     = strdup(path);
   row->expected = strdup(st->in->files[file]);
   if (!row->path || !row->expected)
   {
      free(row->path);
      free(row->expected);
      return NULL;
   }
   st->list.num++;
   return row;
}

/* @e, found for file @file, stat'ed, as a row of @kind */
static void save_find_listed_take(struct save_find_list_state *st,
      size_t file, struct save_backups_entry *e, unsigned kind)
{
   struct save_listed *row;
   const struct save_backup_name *name = &e->name;
   const char *base = path_basename_nocompression(e->path);
   save_backups_entry_stat(e);
   if (!(row = save_find_listed_add(st, e->path, file)))
      return;
   row->size   = e->size;
   row->mtime  = e->mtime;
   row->kind   = kind;
   row->reason = (int)name->reason;
   memcpy(row->time, name->time, sizeof(row->time));
   row->time[13] = ':';
   row->time[16] = ':';
   if ((row->core = (char*)malloc(name->core_len + 1)))
   {
      memcpy(row->core, base + name->core_off, name->core_len);
      row->core[name->core_len] = '\0';
   }
}

/* Backups, then unsaved; each newest first */
static int save_find_listed_cmp(const void *a, const void *b)
{
   int c;
   const struct save_listed *x = (const struct save_listed*)a;
   const struct save_listed *y = (const struct save_listed*)b;
   if (x->kind != y->kind)
      return x->kind < y->kind ? -1 : 1;
   if ((c = strcmp(y->time, x->time)))
      return c;
   if (x->mtime != y->mtime)
      return x->mtime > y->mtime ? -1 : 1;
   return strcmp(y->path, x->path);
}

/* One listing or one stat; true when all are done */
static bool save_find_list_step(struct save_find_list_state *st)
{
   size_t i;
   const struct save_list_input *in = st->in;
   size_t pairs = in->num_files * SAVE_BACKUPS_PLACES;
   for (;;)
   {
      if (st->entry < st->copies.num + st->unsaved.num)
      {
         size_t file = (st->next - 1) / SAVE_BACKUPS_PLACES;
         i           = st->entry++;
         if (i < st->copies.num)
            save_find_listed_take(st, file, &st->copies.list[i],
                  SAVE_LISTED_BACKUP);
         else
            save_find_listed_take(st, file,
                  &st->unsaved.list[i - st->copies.num],
                  SAVE_LISTED_UNSAVED);
         return false;
      }
      save_backups_entries_free(&st->copies);
      save_backups_entries_free(&st->unsaved);
      st->entry = 0;
      if (st->next < pairs)
      {
         i = st->next++;
         if (!st->places[i / SAVE_BACKUPS_PLACES].dirs[
               i % SAVE_BACKUPS_PLACES])
            continue;
         save_backups_list_place(in->files[i / SAVE_BACKUPS_PLACES],
               &st->places[i / SAVE_BACKUPS_PLACES],
               (unsigned)(i % SAVE_BACKUPS_PLACES), &st->copies,
               &st->unsaved);
         return false;
      }
      break;
   }
   if (st->list.num)
      qsort(st->list.rows, st->list.num, sizeof(*st->list.rows),
            save_find_listed_cmp);
   for (i = 0; i < st->list.num; i++)
      if (st->list.rows[i].kind == SAVE_LISTED_BACKUP)
         st->list.num_backups++;
   return true;
}

static void save_find_list_handler(retro_task_t *task)
{
   struct save_find_list_state *st = (struct save_find_list_state*)
      task->state;
   bool all                        = false;
#ifdef HAVE_THREADS
   all = task_queue_is_threaded();
#endif
   do
   {
      if (     (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
            || retro_atomic_load_acquire_int(&save_find_clears)
               != st->clears)
      {
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
      if (save_find_list_step(st))
      {
         st->done = true;
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
         return;
      }
   } while (all);
}

/* Main thread. A load other than the one it was pushed for, or none,
 * gets nothing. */
static void save_find_list_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   struct save_find_list_state *st = (struct save_find_list_state*)
      task->state;
   (void)task_data; (void)user_data; (void)err;
   if (save_find_listings_out)
      save_find_listings_out--;
   if (     !st->done
         || st->in->gen != runloop_state_get_ptr()->save_load_gen
         || retro_atomic_load_acquire_int(&save_find_clears) != st->clears)
      return;
   save_find_listed_free(&save_find_listed_rows);
   save_find_listed_rows     = st->list;
   save_find_listed_rows.gen = st->in->gen;
   memset(&st->list, 0, sizeof(st->list));
   save_find_recount();
   save_find_menu_refresh();
}

static void save_find_list_input_free(struct save_list_input *in)
{
   size_t i;
   if (!in)
      return;
   for (i = 0; i < in->num_files; i++)
      free(in->files[i]);
   free(in->files);
   free(in);
}

static void save_find_list_state_free(struct save_find_list_state *st)
{
   size_t i;
   if (!st)
      return;
   for (i = 0; st->places && i < st->in->num_files; i++)
      save_backups_places_free(&st->places[i]);
   free(st->places);
   save_find_list_input_free(st->in);
   save_find_listed_free(&st->list);
   save_backups_entries_free(&st->copies);
   save_backups_entries_free(&st->unsaved);
   free(st);
}

static void save_find_list_cleanup(retro_task_t *task)
{
   save_find_list_state_free((struct save_find_list_state*)task->state);
}

bool task_push_save_list(struct save_list_input *in)
{
   size_t i;
   retro_task_t *task              = NULL;
   struct save_find_list_state *st = NULL;
   if (     !in
         || !(st = (struct save_find_list_state*)calloc(1, sizeof(*st))))
   {
      save_find_list_input_free(in);
      return false;
   }
   st->in = in;
   if (     !(st->places = (struct save_backups_places*)calloc(
               in->num_files + 1, sizeof(*st->places)))
         || !(task = task_init()))
   {
      save_find_list_state_free(st);
      return false;
   }
   /* The roots, read here: the next load sets them while a task may
    * still list */
   for (i = 0; i < in->num_files; i++)
      save_backups_places_of(in->files[i], &st->places[i]);
   task->handler             = save_find_list_handler;
   task->callback            = save_find_list_callback;
   task->cleanup             = save_find_list_cleanup;
   task->state               = st;
   task->flags              |= RETRO_TASK_FLG_MUTE;
   st->clears                = retro_atomic_load_acquire_int(
         &save_find_clears);
   save_find_listing_changes = in->changes;
   save_find_listing_armed   = true;
   save_find_listings_out++;
   task_queue_push(task);
   return true;
}

bool save_find_listing_stale(void)
{
   int changes;
   if (!save_find_listing_armed || save_find_listings_out)
      return false;
   changes = save_backups_changes();
   if (changes == save_find_listing_changes)
      return false;
   /* Once a move: a start that pushes nothing is not tried each frame */
   save_find_listing_changes = changes;
   return true;
}

bool save_find_row_of(const char *path, char *expected, size_t len,
      unsigned *flags)
{
   size_t i;
   for (i = 0; i < save_find_listed_rows.num; i++)
      if (save_files_path_equal(save_find_listed_rows.rows[i].path, path))
      {
         strlcpy(expected, save_find_listed_rows.rows[i].expected, len);
         *flags = 0;
         return true;
      }
   for (i = 0; i < save_find_list.num; i++)
   {
      const struct save_found *row = &save_find_list.found[i];
      if (     !(row->flags & SAVE_FOUND_COPIED)
            && save_files_path_equal(row->path, path))
      {
         strlcpy(expected, row->expected, len);
         *flags = row->flags;
         return true;
      }
   }
   return false;
}

void save_find_use_select(const char *path)
{
   free(save_find_use_path);
   save_find_use_path = path ? strdup(path) : NULL;
}

bool save_find_start_fresh(void)
{
   size_t i, j, n;
   bool stored                    = false;
   struct save_found *rows        = save_find_list.found;
   size_t num                     = save_find_list.num;
   struct save_record_declined *d = NULL;
   /* Per row: 1 its expected file tried, 2 declined */
   unsigned char *done            = NULL;
   if (     !num
         || !(d = (struct save_record_declined*)malloc(num * sizeof(*d)))
         || !(done = (unsigned char*)calloc(num, 1)))
   {
      free(d);
      return false;
   }
   for (i = 0; i < num; i++)
   {
      if (done[i] || (rows[i].flags & SAVE_FOUND_COPIED))
         continue;
      for (n = 0, j = i; j < num; j++)
         if (     !(rows[j].flags & SAVE_FOUND_COPIED)
               && save_files_path_equal(rows[j].expected, rows[i].expected))
         {
            d[n].path  = rows[j].path;
            d[n].size  = rows[j].size;
            d[n].mtime = rows[j].mtime;
            done[j]    = 1;
            n++;
         }
      if (!event_save_records_decline(rows[i].expected, d, n))
      {
         RARCH_WARN("[SRAM] Could not decline the saves found for \"%s\".\n",
               rows[i].expected);
         continue;
      }
      stored = true;
      for (j = i; j < num; j++)
         if (     done[j] == 1
               && save_files_path_equal(rows[j].expected, rows[i].expected))
            done[j] = 2;
   }
   for (i = j = 0; i < num; i++)
   {
      if (done[i] == 2)
      {
         RARCH_LOG("[SRAM] Declined \"%s\" for \"%s\".\n", rows[i].path,
               rows[i].expected);
         free(rows[i].path);
         free(rows[i].expected);
         free(rows[i].core);
      }
      else
         rows[j++] = rows[i];
   }
   save_find_list.num = j;
   save_find_recount();
   free(d);
   free(done);
   return stored;
}

static void save_find_use_free(struct save_find_use *u)
{
   if (!u)
      return;
   free(u->chosen);
   free(u->expected);
   free(u->core);
   free(u->content);
   free(u->data);
   free(u->old);
   free(u->kept);
   free(u->state);
   free(u->state_kept);
   save_backups_places_free(&u->places);
   save_backups_places_free(&u->state_places);
   free(u);
}

/* MSG_SAVE_USE_FAILED on screen, or with @cut MSG_SAVE_USE_CUT, and
 * with @moved the folder the old auto state went to; both files in the
 * log */
static void save_find_use_notice(const char *why, const char *chosen,
      const char *expected, const char *moved, bool cut)
{
   char msg[256];
   unsigned waiting = runloop_state_get_ptr()->notices.count;
   RARCH_ERR("[Save] Couldn't use \"%s\" for \"%s\": %s.\n",
         chosen ? chosen : "", expected ? expected : "", why);
   if (cut)
   {
      const char *_msg = msg_hash_to_str(MSG_SAVE_USE_CUT);
      /* As save_file_notice_in() */
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180,
            !waiting, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      if (!moved)
         return;
   }
   if (moved)
      snprintf(msg, sizeof(msg),
            msg_hash_to_str(MSG_SAVE_USE_FAILED_STATE_MOVED), moved);
   else
      strlcpy(msg, msg_hash_to_str(MSG_SAVE_USE_FAILED), sizeof(msg));
   runloop_msg_queue_push(msg, strlen(msg), 1, 180,
         !cut && !waiting, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

/* The save stays as it was, but for an auto state already set aside
 * and a write in place that failed */
static void save_find_use_failed(const struct save_find_use *u)
{
   char *name = NULL;
   char *dir  = u->state_kept ? strdup(u->state_kept) : NULL;
   if (u->kept)
      RARCH_LOG("[Save] \"%s\" kept as \"%s\".\n", u->chosen, u->kept);
   if (dir && (name = (char*)path_basename_nocompression(dir)) > dir)
      name[-1] = '\0';
   save_find_use_notice(u->error ? u->error : "out of memory", u->chosen,
         u->expected, dir ? dir : u->state_kept, u->cut);
   free(dir);
}

static bool save_find_use_target(char *target, size_t len, const char *path)
{
   bool link = retro_vfs_path_is_link_impl(path);
#if defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)
   /* _wfullpath() alone does not follow the save's link. */
   if (     !strstr(path, "://")
         && (   link
             || !(PATH_CHAR_IS_SLASH(path[0]) && PATH_CHAR_IS_SLASH(path[1])))
         && strlcpy(target, path, len) < len
         && path_resolve_realpath_weak(target, len))
      return !link || (   !retro_vfs_path_is_link_impl(target)
                       && path_is_valid(target));
#elif !defined(_WIN32)
   if (link)
      return    strlcpy(target, path, len) < len
             && path_resolve_realpath(target, len, true)
             && strlen(target) + 1 < len;
#endif
   return !link && content_write_target(target, len, path);
}

bool save_find_use_relaunches(void)
{
#ifdef HAVE_MENU
   return    path_is_empty(RARCH_PATH_SUBSYSTEM)
          && !core_session_pending()
          && !string_is_empty(path_get(RARCH_PATH_CONTENT));
#else
   return false;
#endif
}

bool save_find_use(void)
{
   unsigned flags              = 0;
   const char *why             = NULL;
   bool busy                   = false;
   bool relaunch               = false;
   char *path                  = save_find_use_path;
   char *expected              = (char*)malloc(PATH_MAX_LENGTH);
   struct save_find_use *u     = NULL;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   save_find_use_path          = NULL;
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
   {
      const char *_msg = msg_hash_to_str(
            MSG_CHEEVOS_LOAD_SAVEFILE_PREVENTED_BY_HARDCORE_MODE);
      runloop_msg_queue_push(_msg, strlen(_msg), 0, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      free(expected);
      free(path);
      return false;
   }
#endif
#ifdef HAVE_NETWORKING
   busy = netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL);
#endif
#ifdef HAVE_BSV_MOVIE
   busy = busy || (input_state_get_ptr()->bsv_movie_state.flags
         & (  BSV_FLAG_MOVIE_START_RECORDING | BSV_FLAG_MOVIE_START_PLAYBACK
            | BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_PLAYBACK)) != 0;
#endif
#ifdef HAVE_CLOUDSYNC
   busy = busy || task_cloud_sync_in_progress();
#endif
   relaunch = save_find_use_relaunches();
   if (expected)
      expected[0] = '\0';
   if (     !expected || !path
         || !save_find_row_of(path, expected, PATH_MAX_LENGTH, &flags))
      why = "no such row";
   else if (flags & SAVE_FOUND_STATE)
      why = "a state";
   else if (runloop_st->save_load_hold || save_find_use_due
         || save_find_use_out)
      why = "its saves are held";
   else if (busy)
      why = "netplay, a replay or a cloud sync";
   else if (     runloop_save_files_off()
              || (runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED))
      why = "saves are off";
   else if (!relaunch)
      why = "no relaunch";
   else if (   !(u = (struct save_find_use*)calloc(1, sizeof(*u)))
            || !(u->expected = strdup(expected))
            || !(u->core     = strdup(path_get(RARCH_PATH_CORE)))
            || !(u->content  = strdup(path_get(RARCH_PATH_CONTENT)))
            || !(u->state    = (char*)malloc(PATH_MAX_LENGTH)))
      why = "out of memory";
   /* Check before either flush can write to disk. */
   else if (     retro_vfs_path_is_link_impl(expected)
              && !save_find_use_target(u->state, PATH_MAX_LENGTH, expected))
      why = "its save link could not be resolved";
   /* Set aside a pending Auto state along with the old save. */
   else if (     content_ram_state_pending()
              && (   !runloop_get_current_savestate_path(u->state,
                        PATH_MAX_LENGTH)
                  || !command_event_ram_state_to_file(u->state, true)))
      why = "its pending state could not be saved";
   if (why)
   {
      save_find_use_notice(why, path, expected, NULL, false);
      save_find_use_free(u);
      free(expected);
      free(path);
      return false;
   }
   free(expected);
   if (!runloop_get_savestate_path(u->state, PATH_MAX_LENGTH, -1))
      u->state[0]    = '\0';
   u->chosen         = path;
   u->gen            = runloop_st->save_load_gen;
   save_find_use_due = u;
   content_savefile_set_replacing(u->expected);
   runloop_flush_save_files();
   runloop_st->save_load_hold |= SAVE_LOAD_HOLD_REPLACED;
   save_find_use_check();
   return true;
}

/* The content's .state.auto moved to its backups as a "replaced" copy
 * (kept), as a not-loaded one is, before the chosen save lands: no
 * state of the old save loads over it, after a crash or a quit too.
 * True when none is left in its place. */
static bool save_find_use_set_aside(struct save_find_use *u)
{
   unsigned i;
   int claim;
   enum save_backup_result r = SAVE_BACKUP_FAILED;
   char *s                   = NULL;
   if (!*u->state || !path_is_valid(u->state))
      return true;
   if (!(s = (char*)malloc(2 * PATH_MAX_LENGTH)))
      return false;
   /* The backups, else where its recovery files go */
   for (i = 0; r == SAVE_BACKUP_FAILED && i < 3; i++)
   {
      const char *dir = u->state_places.dirs[i];
      if (string_is_empty(dir))
         continue;
      r = save_backups_move_begin(dir, u->state, u->state_places.core,
            SAVE_BACKUP_REPLACED, s, PATH_MAX_LENGTH, NULL, NULL, &claim);
      /* Across drives: copied synced, then it goes */
      if (r == SAVE_BACKUP_COPY_OWED)
         r = (  save_backups_copy_synced(u->state, s)
             && save_backups_move_finish(u->state, s))
            ? SAVE_BACKUP_MADE : SAVE_BACKUP_FAILED;
      else if (r == SAVE_BACKUP_MADE)
         retro_vfs_dir_sync_impl(dir);
      else if (r == SAVE_BACKUP_FAILED && i)
         path_rmdir(dir);
      save_backups_unclaim(claim);
   }
   if (r == SAVE_BACKUP_MADE)
   {
      /* Gone from its folder on the disk before the save is written */
      fill_pathname_basedir(s + PATH_MAX_LENGTH, u->state, PATH_MAX_LENGTH);
      retro_vfs_dir_sync_impl(s + PATH_MAX_LENGTH);
      u->state_kept = s;
      return true;
   }
   free(s);
   return r == SAVE_BACKUP_NO_FILE;
}

static bool save_find_use_write(struct save_find_use *u)
{
   RFILE *file;
   char target[PATH_MAX_LENGTH];
   if (!save_find_use_target(target, sizeof(target), u->expected))
      return false;
   if (!filestream_atomic_in_place(target))
      return filestream_write_file_atomic_synced(target, u->data, u->len);
   /* Opened here: a save whose open failed is whole */
   if (!(file = filestream_open(target, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
      return false;
   u->cut =    filestream_write(file, u->data, u->len) != u->len
            || filestream_sync(file) != 0;
   if (filestream_close(file) != 0)
      u->cut = true;
   return !u->cut;
}

/* One read or one write a call: the chosen file, the save, the save's
 * "replaced" copy, the old auto state aside, the chosen bytes over the
 * save. A cancel ends it before the copy; after it, as a failed step,
 * it keeps the chosen bytes in a recovery file, since retention may have
 * pruned their file. */
static void save_find_use_handler(retro_task_t *task)
{
   enum save_backup_result r;
   struct save_find_use *u = (struct save_find_use*)task->state;
   bool cancelled          =
      (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED) != 0;
   bool end                = true;
   if (cancelled && u->step < 3)
      u->error = "cancelled";
   else if (u->step == 0)
   {
      if (filestream_read_file(u->chosen, &u->data, &u->len))
         end = false;
      else
         u->error = "unreadable";
   }
   else if (u->step == 1)
   {
      char target[PATH_MAX_LENGTH];
      if (!save_find_use_target(target, sizeof(target), u->expected))
         u->error = "its save link could not be resolved";
      else if (filestream_read_file(u->expected, &u->old, &u->old_len))
         end = false;
      else
      {
         /* No save yet, so nothing to copy, only where its folder is
          * seen first: a share whose server is away shows neither */
         size_t len = fill_pathname_basedir(target, u->expected,
               sizeof(target));
         if (len > 1 && PATH_CHAR_IS_SLASH(target[len - 1]))
            target[len - 1] = '\0';
         if (path_is_directory(target) && !path_is_valid(u->expected))
            end = false;
         else
            u->error = "its save is unreadable";
      }
   }
   else if (u->step == 2)
   {
      r = u->old
         ? save_backups_copy_image_places(u->expected, &u->places,
               SAVE_BACKUP_REPLACED, u->old, (size_t)u->old_len, true)
         : SAVE_BACKUP_NO_FILE;
      free(u->old);
      u->old = NULL;
      if (r == SAVE_BACKUP_MADE || r == SAVE_BACKUP_NO_FILE)
         end = false;
      else
         u->error = "no backup";
   }
   else if (u->step == 3 && !cancelled && save_find_use_set_aside(u))
      end = false;
   else if (u->step == 4 && !cancelled && save_find_use_write(u))
      u->ok = true;
   else
   {
      char *s = (char*)malloc(PATH_MAX_LENGTH);
      if (s && save_backups_recover_places(s, PATH_MAX_LENGTH, u->expected,
               &u->places, u->data, (size_t)u->len, true))
         u->kept = s;
      else
         free(s);
      /* Over an old save, that is in its backups; with none there, what
       * the write left goes, or stays as a cut save when it can't */
      if (u->cut && u->old_len <= 0)
         u->cut = filestream_delete(u->expected) != 0;
      u->error = cancelled ? "cancelled"
         : u->step == 3   ? "its auto state could not be set aside"
         : "unwritable";
   }
   u->step++;
   if (end)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void save_find_use_callback(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   struct save_find_use *u     = (struct save_find_use*)task->state;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef HAVE_MENU
   content_ctx_info_t info;
#endif
   (void)task_data; (void)user_data; (void)err;
   save_find_use_out = false;
   content_savefile_set_replacing(NULL);
   if (u->state_kept)
      RARCH_LOG("[Save] \"%s\" set aside as \"%s\".\n", u->state,
            u->state_kept);
   /* Closed meanwhile: the close let the hold go; a load that waited
    * for the file goes on */
   if (     u->gen != runloop_st->save_load_gen
         || !(runloop_st->save_load_hold & SAVE_LOAD_HOLD_REPLACED))
   {
      if (runloop_st->save_load_hold & SAVE_LOAD_HOLD_USE_JOB)
         runloop_save_load_release(SAVE_LOAD_HOLD_USE_JOB);
      if (!u->ok)
         save_find_use_failed(u);
      return;
   }
   if (!u->ok)
   {
      if (u->cut)
         content_savefile_cut(u->expected);
      runloop_save_load_release(SAVE_LOAD_HOLD_REPLACED);
      save_find_use_failed(u);
      return;
   }
   /* A quit's: the chosen bytes are in place, held until the close */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      RARCH_LOG("[Save] Used \"%s\" for \"%s\"; cancelled, not "
            "relaunched.\n", u->chosen, u->expected);
      return;
   }
#ifdef HAVE_MENU
   memset(&info, 0, sizeof(info));
   free(save_find_relaunch);
   if (     (save_find_relaunch = strdup(u->content))
         && task_push_load_content_with_new_core_from_menu(u->core,
            u->content, &info, CORE_TYPE_PLAIN, NULL, NULL))
      return;
   free(save_find_relaunch);
   save_find_relaunch = NULL;
#endif
   /* The chosen bytes are in place: held, nothing writes them until
    * the close */
   RARCH_ERR("[Save] Couldn't relaunch \"%s\" after using \"%s\".\n",
         u->content, u->chosen);
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
}

static void save_find_use_cleanup(retro_task_t *task)
{
   save_find_use_free((struct save_find_use*)task->state);
}

void save_find_use_check(void)
{
   retro_task_t *task          = NULL;
   struct save_find_use *u     = save_find_use_due;
   runloop_state_t *runloop_st = NULL;
   if (!u)
      return;
   runloop_st = runloop_state_get_ptr();
   if (     u->gen != runloop_st->save_load_gen
         || !(runloop_st->save_load_hold & SAVE_LOAD_HOLD_REPLACED))
   {
      save_find_use_due = NULL;
      content_savefile_set_replacing(NULL);
      save_find_use_free(u);
      return;
   }
   /* A state task pushed before the hold may yet write the .state.auto
    * (a save over a file loads the old one for undo first) */
   if (     !autosave_quiet(u->expected)
         || content_save_state_in_progress(NULL)
         || content_load_state_in_progress(NULL))
      return;
   save_find_use_due = NULL;
   /* Memory goes at the relaunch, and nothing writes it until then */
   if (     (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
         && !event_save_files_landed())
      u->error = "what the game holds could not be saved first";
   if (     u->error
         || !save_backups_places_of(u->expected, &u->places)
         || (   *u->state
             && !save_backups_places_of(u->state, &u->state_places))
         || !(task = task_init()))
   {
      content_savefile_set_replacing(NULL);
      runloop_save_load_release(SAVE_LOAD_HOLD_REPLACED);
      save_find_use_failed(u);
      save_find_use_free(u);
      return;
   }
   task->handler     = save_find_use_handler;
   task->callback    = save_find_use_callback;
   task->cleanup     = save_find_use_cleanup;
   task->state       = u;
   task->flags      |= RETRO_TASK_FLG_MUTE;
   save_find_use_out = true;
   task_queue_push(task);
}

void save_find_use_close(void)
{
   struct save_find_use *u = save_find_use_due;
   if (!u)
      return;
   RARCH_LOG("[Save] Closed before \"%s\" took the place of \"%s\".\n",
         u->chosen, u->expected);
   save_find_use_due = NULL;
   content_savefile_set_replacing(NULL);
   runloop_save_load_release(SAVE_LOAD_HOLD_REPLACED);
   save_find_use_free(u);
}

bool save_find_use_running(void)
{
   return save_find_use_out;
}

bool save_find_use_relaunching(void)
{
   return    save_find_relaunch
          && string_is_equal(save_find_relaunch,
                path_get(RARCH_PATH_CONTENT));
}

bool save_find_use_reload(void)
{
   bool same = save_find_use_relaunching();
   free(save_find_relaunch);
   save_find_relaunch = NULL;
   return same;
}
