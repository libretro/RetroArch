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

/* The commands that look after the library: the BIOS the cores want,
 * the playlists, scans, the Online Updater's downloads and cheats. A
 * client - an assistant over MCP, a script over the network command
 * interface - can then put the library in order with RetroArch's own
 * code rather than by editing its files behind its back.
 *
 * They run on the main thread: what they change - a playlist the menu
 * holds, the cheats of the running content - is the main thread's. */

#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include <boolean.h>
#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <lrc_hash.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "command.h"
#include "configuration.h"
#include "content.h"
#include "core.h"
#include "core_info.h"
#include "defaults.h"
#include "file_path_special.h"
#include "paths.h"
#include "playlist.h"
#include "retroarch.h"
#include "verbosity.h"

#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#endif

#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#endif

#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#include "menu/menu_cbs.h"
#endif

#include "tasks/tasks_internal.h"

#if defined(HAVE_NETWORKING) && defined(HAVE_MENU)
#include "core_updater_list.h"
#endif

#ifdef HAVE_COMMAND

/* The longest reply; a list that would run past it ends with MORE */
#define LIB_REPLY_MAX      60000
/* BIOS files larger than this are not hashed: none of the known ones is */
#define LIB_MD5_SIZE_MAX   (64 * 1024 * 1024)
/* The cheat files FIND names at most */
#define LIB_CHEAT_FIND_MAX 100

typedef struct
{
   char  *s;
   size_t len;
   bool   full;
} lib_reply_t;

static bool lib_reply_init(lib_reply_t *r)
{
   r->len  = 0;
   r->full = false;
   if (!(r->s = (char*)malloc(LIB_REPLY_MAX + 32)))
      return false;
   r->s[0] = '\0';
   return true;
}

/* Appends a line; once one does not fit, nothing more is taken and the
 * reply ends with MORE */
static void lib_printf(lib_reply_t *r, const char *fmt, ...)
{
   va_list ap;
   int n;

   if (r->full)
      return;
   va_start(ap, fmt);
   n = vsnprintf(r->s + r->len, LIB_REPLY_MAX - r->len, fmt, ap);
   va_end(ap);
   if (n < 0 || (size_t)n >= LIB_REPLY_MAX - r->len)
   {
      r->s[r->len] = '\0';
      r->full      = true;
      r->len      += strlcpy(r->s + r->len, "MORE\n", 32);
      return;
   }
   r->len += (size_t)n;
}

static void lib_reply_send(command_t *cmd, lib_reply_t *r)
{
   cmd->replier(cmd, r->s, r->len);
   free(r->s);
   r->s = NULL;
}

/* A field on a row: tabs and line breaks would split it */
static void lib_field(char *s, size_t len, const char *src)
{
   size_t i;
   strlcpy(s, src ? src : "", len);
   for (i = 0; s[i]; i++)
      if (s[i] == '\t' || s[i] == '\n' || s[i] == '\r')
         s[i] = ' ';
}

/* The first word of @arg into @word; returns what follows it */
static const char *lib_word(const char *arg, char *word, size_t len)
{
   size_t i = 0;
   while (arg && *arg == ' ')
      arg++;
   if (!arg)
   {
      word[0] = '\0';
      return "";
   }
   while (*arg && *arg != ' ' && i + 1 < len)
      word[i++] = (char)tolower((unsigned char)*arg++);
   word[i] = '\0';
   while (*arg == ' ')
      arg++;
   return arg;
}

static void lib_menu_refresh(void)
{
#ifdef HAVE_MENU
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_st->flags            |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
#endif
}

/* ---------------------------------------------------------------------
 * BIOS
 * ------------------------------------------------------------------- */

static bool lib_is_hex32(const char *s)
{
   unsigned i;
   for (i = 0; i < 32; i++)
      if (!isxdigit((unsigned char)s[i]))
         return false;
   return !isxdigit((unsigned char)s[32]);
}

/* Whether @name stands on its own in @s: not part of a longer name */
static const char *lib_find_name(const char *s, const char *name)
{
   size_t      len = strlen(name);
   const char *p   = s;

   while (len && (p = compat_strcasestr(p, name)))
   {
      bool before = p == s || !(isalnum((unsigned char)p[-1])
            || p[-1] == '_' || p[-1] == '-');
      bool after  = !(isalnum((unsigned char)p[len]) || p[len] == '_');
      if (before && after)
         return p;
      p++;
   }
   return NULL;
}

/* The MD5 sums a core's notes give for @file, written as
 * "(!) scph5501.bin (md5): 490f666e1afb15b7362b406ed1cea246":
 * how many were found, at most @max */
static unsigned lib_bios_md5_known(const core_info_t *ci, const char *file,
      char sums[][33], unsigned max)
{
   size_t      i;
   unsigned    n    = 0;
   const char *base = path_basename(file);

   if (!ci->note_list || !base || !*base)
      return 0;
   for (i = 0; i < ci->note_list->size && n < max; i++)
   {
      const char *note = ci->note_list->elems[i].data;
      const char *p;
      if (!note || !(p = lib_find_name(note, base)))
         continue;
      for (p += strlen(base); *p && n < max; p++)
      {
         if (     isxdigit((unsigned char)*p)
               && (p == note || !isxdigit((unsigned char)p[-1]))
               && lib_is_hex32(p))
         {
            unsigned k;
            for (k = 0; k < 32; k++)
               sums[n][k] = (char)tolower((unsigned char)p[k]);
            sums[n][32] = '\0';
            n++;
            p += 31;
         }
      }
   }
   return n;
}

static bool lib_md5_file(const char *path, char *out)
{
   static const char hex[] = "0123456789abcdef";
   unsigned char digest[16];
   MD5_CTX ctx;
   int64_t got;
   unsigned i;
   unsigned char *buf;
   RFILE *f;

   if (path_get_size(path) > LIB_MD5_SIZE_MAX)
      return false;
   if (!(f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   if (!(buf = (unsigned char*)malloc(65536)))
   {
      filestream_close(f);
      return false;
   }
   MD5_Init(&ctx);
   while ((got = filestream_read(f, buf, 65536)) > 0)
      MD5_Update(&ctx, buf, (unsigned long)got);
   MD5_Final(digest, &ctx);
   free(buf);
   filestream_close(f);
   for (i = 0; i < 16; i++)
   {
      out[2 * i]     = hex[digest[i] >> 4];
      out[2 * i + 1] = hex[digest[i] & 15];
   }
   out[32] = '\0';
   return true;
}

/* Whether a core is the one @filter names: its path, or a part of its
 * name or system */
static bool lib_core_matches(const core_info_t *ci, const char *filter)
{
   if (!filter || !*filter)
      return true;
   if (strchr(filter, '/') || strchr(filter, '\\'))
      return ci->path && string_is_equal(ci->path, filter);
   return    (ci->display_name && compat_strcasestr(ci->display_name, filter))
          || (ci->systemname   && compat_strcasestr(ci->systemname,   filter))
          || (ci->core_name    && compat_strcasestr(ci->core_name,    filter));
}

/* BIOS <missing|required|all> [core]
 *
 * The system files the installed cores ask for, looked for in the
 * system directory: one row each - core, file, state, required or
 * optional, description. The state is ok where the file's MD5 is one
 * the core's notes give, bad_md5 where it is none of them, present
 * where the notes give none, and missing. missing lists only what is
 * missing or bad, required only that of it the core cannot do
 * without. */
bool command_bios(command_t *cmd, const char *arg)
{
   char action[16];
   char sums[4][33];
   char md5[33];
   char path[PATH_MAX_LENGTH];
   char name[128];
   char desc[256];
   lib_reply_t r;
   size_t i, j;
   unsigned rows          = 0;
   core_info_list_t *list = NULL;
   settings_t *settings   = config_get_ptr();
   const char *sysdir     = settings->paths.directory_system;
   const char *filter     = lib_word(arg, action, sizeof(action));
   bool only_missing, only_required;

   if (!*action)
      strlcpy(action, "missing", sizeof(action));
   if (     !string_is_equal(action, "all")
         && !string_is_equal(action, "missing")
         && !string_is_equal(action, "required"))
   {
      command_reply_error(cmd, "BIOS", "missing, required or all, then a "
            "core");
      return false;
   }
   only_required = string_is_equal(action, "required");
   only_missing  = only_required || string_is_equal(action, "missing");

   /* Left empty, RetroArch looks next to the content */
   if (!sysdir || !*sysdir)
   {
      command_reply_error(cmd, "BIOS",
            "no system directory is set: the files are looked for "
            "next to the content");
      return false;
   }
   if (!core_info_get_list(&list) || !list || !list->count)
   {
      command_reply_error(cmd, "BIOS", "no core info: update the core "
            "info files");
      return false;
   }
   if (!lib_reply_init(&r))
      return false;

   for (i = 0; i < list->count && !r.full; i++)
   {
      const core_info_t *ci = &list->list[i];
      if (!ci->firmware_count || !lib_core_matches(ci, filter))
         continue;
      for (j = 0; j < ci->firmware_count && !r.full; j++)
      {
         const core_info_firmware_t *fw = &ci->firmware[j];
         const char *state;
         unsigned    known;
         if (!fw->path || !*fw->path)
            continue;
         fill_pathname_join_special(path, sysdir, fw->path, sizeof(path));
         if (!path_is_valid(path))
            state = "missing";
         else if (!(known = lib_bios_md5_known(ci, fw->path, sums, 4)))
            state = "present";
         else if (!lib_md5_file(path, md5))
            state = "present";
         else
         {
            unsigned k;
            state = "bad_md5";
            for (k = 0; k < known; k++)
               if (string_is_equal(sums[k], md5))
                  state = "ok";
         }
         if (     only_missing
               && !string_is_equal(state, "missing")
               && !string_is_equal(state, "bad_md5"))
            continue;
         if (only_required && fw->optional)
            continue;
         lib_field(name, sizeof(name), ci->display_name
               ? ci->display_name : path_basename(ci->path));
         lib_field(desc, sizeof(desc), fw->desc);
         lib_printf(&r, "%s\t%s\t%s\t%s\t%s\n", name, fw->path, state,
               fw->optional ? "optional" : "required", desc);
         rows++;
      }
   }

   if (!rows)
      lib_printf(&r, "BIOS %s\n", only_missing
            ? "none missing" : "none asked for");
   lib_printf(&r, "SYSTEM %s\n", sysdir);
   lib_reply_send(cmd, &r);
   return true;
}

/* ---------------------------------------------------------------------
 * PLAYLIST
 * ------------------------------------------------------------------- */

/* The playlist named @name, in the playlist directory: the copy the
 * menu or the history holds where one does, so what is changed is not
 * written over by it later; else read from disk (*@owned) */
static playlist_t *lib_playlist_open(const char *name,
      playlist_config_t *config, bool *owned)
{
   settings_t *settings = config_get_ptr();
   playlist_t *held[6];
   unsigned i, n        = 0;

   *owned = false;
   fill_pathname_join_special(config->path,
         settings->paths.directory_playlist, name, sizeof(config->path));
   if (!string_ends_with_size(config->path, ".lpl",
            strlen(config->path), 4))
      strlcat(config->path, ".lpl", sizeof(config->path));

   held[n++] = playlist_get_cached();
#ifndef IS_SALAMANDER
   held[n++] = g_defaults.content_history;
   held[n++] = g_defaults.content_favorites;
   held[n++] = g_defaults.music_history;
#if defined(HAVE_IMAGEVIEWER) || defined(HAVE_MENU)
   held[n++] = g_defaults.image_history;
#endif
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
   held[n++] = g_defaults.video_history;
#endif
#endif
   for (i = 0; i < n; i++)
      if (     held[i]
            && string_is_equal(playlist_get_conf_path(held[i]),
               config->path))
         return held[i];

   if (!path_is_valid(config->path))
      return NULL;
   config->capacity            = COLLECTION_SIZE;
   config->old_format          = settings->bools.playlist_use_old_format;
   config->compress            = settings->bools.playlist_compression;
   config->fuzzy_archive_match = settings->bools.playlist_fuzzy_archive_match;
   playlist_config_set_base_content_directory(config,
         settings->bools.playlist_portable_paths
         ? settings->paths.directory_menu_content : NULL);
   *owned = true;
   return playlist_init(config);
}

enum lib_problem
{
   LIB_OK = 0,
   LIB_MISSING,
   LIB_DUPLICATE,
   LIB_NO_CORE
};

static const char *lib_problem_names[] =
{
   "ok", "missing", "duplicate", "no_core"
};

/* What is wrong with entry @i: its file is gone, an entry before it
 * has the same file, or the core it names is not installed */
static enum lib_problem lib_entry_problem(playlist_t *pl, size_t i)
{
   const struct playlist_entry *e = NULL;
   const char *delim;
   size_t k;

   playlist_get_index(pl, i, &e);
   if (!e || !e->path || !*e->path)
      return LIB_MISSING;

   /* "game.zip#game.bin": the archive is what is on disk */
   if ((delim = path_get_archive_delim(e->path)))
   {
      char archive[PATH_MAX_LENGTH];
      size_t len = (size_t)(delim - e->path) + 1;
      if (len > sizeof(archive))
         len = sizeof(archive);
      strlcpy(archive, e->path, len);
      if (!path_is_valid(archive))
         return LIB_MISSING;
   }
   else if (!path_is_valid(e->path))
      return LIB_MISSING;

   for (k = 0; k < i; k++)
   {
      const struct playlist_entry *o = NULL;
      playlist_get_index(pl, k, &o);
      if (o && o->path && string_is_equal(o->path, e->path))
         return LIB_DUPLICATE;
   }

   if (     e->core_path && *e->core_path
         && !string_is_equal(e->core_path, FILE_PATH_DETECT)
         && !string_is_equal(e->core_path, "builtin")
         && !path_is_valid(e->core_path))
      return LIB_NO_CORE;
   return LIB_OK;
}

static void lib_entry_row(lib_reply_t *r, playlist_t *pl, size_t i,
      const char *what)
{
   char label[256];
   const struct playlist_entry *e = NULL;
   playlist_get_index(pl, i, &e);
   lib_field(label, sizeof(label), e ? e->label : NULL);
   lib_printf(r, "%u\t%s\t%s\t%s\n", (unsigned)i, what, label,
         (e && e->path) ? e->path : "");
}

/* Removes what is missing or twice; a core that is gone is replaced
 * by detection. Rows say what was done to which entry, by the index it
 * had before. */
static void lib_playlist_clean(lib_reply_t *r, playlist_t *pl,
      bool apply)
{
   size_t i, n = playlist_size(pl);
   unsigned counts[4];
   unsigned char *problem;

   memset(counts, 0, sizeof(counts));
   if (!(problem = (unsigned char*)calloc(n ? n : 1, 1)))
      return;
   for (i = 0; i < n; i++)
   {
      problem[i] = (unsigned char)lib_entry_problem(pl, i);
      counts[problem[i]]++;
      if (problem[i] != LIB_OK)
         lib_entry_row(r, pl, i, lib_problem_names[problem[i]]);
   }

   if (apply)
   {
      /* from the end, so the indexes still ahead stay put */
      for (i = n; i-- > 0;)
      {
         if (problem[i] == LIB_MISSING || problem[i] == LIB_DUPLICATE)
            playlist_delete_index(pl, i);
         else if (problem[i] == LIB_NO_CORE)
         {
            struct playlist_entry update = {0};
            update.core_path = (char*)FILE_PATH_DETECT;
            update.core_name = (char*)FILE_PATH_DETECT;
            playlist_update(pl, i, &update);
         }
      }
      playlist_write_file(pl);
      lib_printf(r, "PLAYLIST removed %u missing and %u duplicate, "
            "%u set to detect their core; %u entries\n",
            counts[LIB_MISSING], counts[LIB_DUPLICATE],
            counts[LIB_NO_CORE], (unsigned)playlist_size(pl));
   }
   else
      lib_printf(r, "PLAYLIST %u entries: %u missing, %u duplicate, "
            "%u with a core not installed\n", (unsigned)n,
            counts[LIB_MISSING], counts[LIB_DUPLICATE],
            counts[LIB_NO_CORE]);
   free(problem);
}

static bool lib_index(const char *s, playlist_t *pl, size_t *idx,
      const char **rest)
{
   char *end         = NULL;
   unsigned long val = strtoul(s, &end, 10);
   if (!end || end == s || val >= playlist_size(pl))
      return false;
   *idx = (size_t)val;
   if (rest)
   {
      while (*end == ' ')
         end++;
      *rest = end;
   }
   return true;
}

/* PLAYLIST <action> <playlist>[|<value>]
 *
 * check lists the entries whose file is gone, that repeat one before
 * them, or that name a core not installed; clean removes the first two
 * and sets the third to detect its core. sort orders it by name (value
 * off: kept in the file's order). remove <index>, rename <index>
 * <label>. core sets the playlist's default core (a core path, or
 * DETECT); reset_cores sets every entry to detect its core. thumbnails
 * downloads the thumbnails of every entry. */
bool command_playlist(command_t *cmd, const char *arg)
{
   char action[16];
   char name[NAME_MAX_LENGTH];
   char msg[256];
   const char *value      = "";
   const char *rest       = lib_word(arg, action, sizeof(action));
   const char *bar        = strchr(rest, '|');
   playlist_config_t *config;
   playlist_t *pl;
   lib_reply_t r;
   bool owned;
   bool ok                = true;

   if (bar)
   {
      size_t len = (size_t)(bar - rest) + 1;
      strlcpy(name, rest, len < sizeof(name) ? len : sizeof(name));
      value = bar + 1;
      while (*value == ' ')
         value++;
   }
   else
      strlcpy(name, rest, sizeof(name));
   string_trim_whitespace_right(name);

   if (!*action || !*name || strchr(name, '/') || strchr(name, '\\'))
   {
      command_reply_error(cmd, "PLAYLIST",
            "an action and a playlist name, as LIST_PLAYLISTS gives");
      return false;
   }

   if (!(config = (playlist_config_t*)calloc(1, sizeof(*config))))
      return false;
   if (!(pl = lib_playlist_open(name, config, &owned)))
   {
      free(config);
      command_reply_error(cmd, "PLAYLIST", "no such playlist");
      return false;
   }
   if (!lib_reply_init(&r))
   {
      if (owned)
         playlist_free(pl);
      free(config);
      return false;
   }

   if (string_is_equal(action, "check"))
      lib_playlist_clean(&r, pl, false);
   else if (string_is_equal(action, "clean"))
      lib_playlist_clean(&r, pl, true);
   else if (string_is_equal(action, "sort"))
   {
      if (string_is_equal_noncase(value, "off"))
         playlist_set_sort_mode(pl, PLAYLIST_SORT_MODE_OFF);
      else
      {
         /* Set back and forth so the file is written even where the
          * mode was alphabetical already: only a change marks it */
         playlist_set_sort_mode(pl, PLAYLIST_SORT_MODE_DEFAULT);
         playlist_set_sort_mode(pl, PLAYLIST_SORT_MODE_ALPHABETICAL);
         playlist_qsort(pl);
      }
      playlist_write_file(pl);
      lib_printf(&r, "PLAYLIST %s, %u entries\n",
            string_is_equal_noncase(value, "off")
            ? "kept in the file's order" : "sorted by name",
            (unsigned)playlist_size(pl));
   }
   else if (string_is_equal(action, "remove"))
   {
      size_t idx;
      if ((ok = lib_index(value, pl, &idx, NULL)))
      {
         lib_entry_row(&r, pl, idx, "removed");
         playlist_delete_index(pl, idx);
         playlist_write_file(pl);
      }
   }
   else if (string_is_equal(action, "rename"))
   {
      size_t idx;
      const char *label = NULL;
      if ((ok = lib_index(value, pl, &idx, &label) && *label))
      {
         struct playlist_entry update = {0};
         update.label = (char*)label;
         playlist_update(pl, idx, &update);
         playlist_write_file(pl);
         lib_entry_row(&r, pl, idx, "renamed");
      }
   }
   else if (string_is_equal(action, "core"))
   {
      core_info_t *ci = NULL;
      if (string_is_equal_noncase(value, FILE_PATH_DETECT))
      {
         playlist_set_default_core_path(pl, FILE_PATH_DETECT);
         playlist_set_default_core_name(pl, FILE_PATH_DETECT);
      }
      else if ((ok = *value && core_info_find(value, &ci) && ci))
      {
         playlist_set_default_core_path(pl, ci->path);
         playlist_set_default_core_name(pl, ci->display_name
               ? ci->display_name : path_basename(ci->path));
      }
      if (ok)
      {
         playlist_write_file(pl);
         lib_printf(&r, "PLAYLIST default core %s\n",
               playlist_get_default_core_name(pl));
      }
   }
   else if (string_is_equal(action, "reset_cores"))
   {
      size_t i, n = playlist_size(pl);
      struct playlist_entry update = {0};
      update.core_path = (char*)FILE_PATH_DETECT;
      update.core_name = (char*)FILE_PATH_DETECT;
      for (i = 0; i < n; i++)
         playlist_update(pl, i, &update);
      playlist_write_file(pl);
      lib_printf(&r, "PLAYLIST %u entries detect their core\n",
            (unsigned)n);
   }
   else if (string_is_equal(action, "thumbnails"))
   {
#if defined(HAVE_NETWORKING) && defined(HAVE_MENU)
      settings_t *settings = config_get_ptr();
      char system[NAME_MAX_LENGTH];
      strlcpy(system, path_basename(config->path), sizeof(system));
      path_remove_extension(system);
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      if ((ok = task_push_pl_thumbnail_download(system,
                  playlist_get_config(pl),
                  settings->paths.directory_thumbnails)))
         lib_printf(&r, "PLAYLIST downloading the thumbnails of %s; "
               "GET_LOG tells when it is done\n", system);
#else
      ok = false;
#endif
   }
   else
      ok = false;

   if (owned)
      playlist_free(pl);
   free(config);

   if (!ok)
   {
      free(r.s);
      snprintf(msg, sizeof(msg), "%s failed: an action of check, clean, "
            "sort, remove, rename, core, reset_cores or thumbnails, with "
            "a valid index or core after \"|\"", action);
      command_reply_error(cmd, "PLAYLIST", "%s", msg);
      return false;
   }
   lib_menu_refresh();
   lib_reply_send(cmd, &r);
   return true;
}

/* ---------------------------------------------------------------------
 * SCAN
 * ------------------------------------------------------------------- */

/* SCAN <folder or file|refresh>
 *
 * Scans content against the databases into the playlists of the
 * systems it finds, as Import Content does; refresh scans again every
 * playlist that keeps how it was scanned. Answered at once: the scan
 * runs on, and GET_LOG and LIST_PLAYLISTS show what it found. */
bool command_scan(command_t *cmd, const char *arg)
{
#ifdef HAVE_LIBRETRODB
   char reply[PATH_MAX_LENGTH + 128];
   char path[PATH_MAX_LENGTH];
   size_t _len;

   while (arg && *arg == ' ')
      arg++;
   if (!arg || !*arg)
   {
      command_reply_error(cmd, "SCAN", "a folder or file, or refresh");
      return false;
   }
   strlcpy(path, arg, sizeof(path));
   string_trim_whitespace_right(path);

   if (string_is_equal(path, "refresh"))
   {
      task_dbscan_item_t *items = (task_dbscan_item_t*)calloc(1,
            sizeof(*items));
      if (!items)
         return false;
      items[0].kind = TASK_DBSCAN_ITEM_REFRESH_ALL;
      if (!task_push_dbscan_chain(items, 1, NULL, NULL, NULL))
      {
         command_reply_error(cmd, "SCAN", "a scan is running already");
         return false;
      }
      _len = strlcpy(reply, "SCAN refreshing every playlist\n",
            sizeof(reply));
   }
   else
   {
      bool is_dir = path_is_directory(path);
      if (!is_dir && !path_is_valid(path))
      {
         command_reply_error(cmd, "SCAN", "no such folder or file");
         return false;
      }
      if (!task_push_dbscan_known(path, is_dir, NULL, NULL))
      {
         command_reply_error(cmd, "SCAN", "a scan is running already");
         return false;
      }
      _len = (size_t)snprintf(reply, sizeof(reply),
            "SCAN scanning %s; GET_LOG and LIST_PLAYLISTS show what it "
            "finds\n", path);
   }
   cmd->replier(cmd, reply, _len);
   return true;
#else
   command_reply_error(cmd, "SCAN", "built without the databases");
   return false;
#endif
}

/* ---------------------------------------------------------------------
 * UPDATE
 * ------------------------------------------------------------------- */

#if defined(HAVE_NETWORKING) && defined(HAVE_MENU)
static const struct
{
   const char *name;
   enum msg_hash_enums id;
} lib_bundles[] =
{
   { "core_info", MENU_ENUM_LABEL_CB_UPDATE_CORE_INFO_FILES },
   { "databases", MENU_ENUM_LABEL_CB_UPDATE_DATABASES },
   { "cheats",    MENU_ENUM_LABEL_CB_UPDATE_CHEATS },
   { "assets",    MENU_ENUM_LABEL_CB_UPDATE_ASSETS },
   { "joypads",   MENU_ENUM_LABEL_CB_UPDATE_AUTOCONFIG_PROFILES },
   { "overlays",  MENU_ENUM_LABEL_CB_UPDATE_OVERLAYS },
#if defined(HAVE_SLANG)
   { "shaders",   MENU_ENUM_LABEL_CB_UPDATE_SHADERS_SLANG },
#elif defined(HAVE_GLSL)
   { "shaders",   MENU_ENUM_LABEL_CB_UPDATE_SHADERS_GLSL },
#elif defined(HAVE_CG)
   { "shaders",   MENU_ENUM_LABEL_CB_UPDATE_SHADERS_CG },
#endif
   { NULL,        MSG_UNKNOWN }
};

/* The buildbot's core list, fetched first when it has not been: false
 * while it is on its way */
/* The buildbot's core list, or NULL when it is still being fetched:
 * then a list asked for answers so, with no rows, and an install fails */
static core_updater_list_t *lib_core_list(command_t *cmd, bool listing)
{
   core_updater_list_t *list = core_updater_list_get_cached();
   if (!list)
   {
      core_updater_list_init_cached();
      list = core_updater_list_get_cached();
   }
   if (list && core_updater_list_size(list))
      return list;
   if (list)
   {
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      task_push_get_core_updater_list(list, true, false);
   }
   if (listing)
   {
      static const char msg[] = "UPDATE the core list is being fetched; "
         "ask again in a few seconds\n";
      cmd->replier(cmd, msg, sizeof(msg) - 1);
   }
   else
      command_reply_error(cmd, "UPDATE", "the core list is being fetched; "
            "ask again in a few seconds");
   return NULL;
}
#endif

/* UPDATE <what> [name]
 *
 * The Online Updater: core_info, databases, cheats, assets, joypads,
 * overlays and shaders download their bundle; system_files <name>
 * the files a core needs that the buildbot carries (PPSSPP.zip,
 * Dolphin.zip, ScummVM.zip), into the system directory; cores updates the
 * installed cores; core_list lists the cores the buildbot has, those
 * whose name holds name; core installs one by the file name core_list
 * gives. Answered at once: the download runs on, and GET_LOG says when
 * it is done. */
bool command_update(command_t *cmd, const char *arg)
{
#if defined(HAVE_NETWORKING) && defined(HAVE_MENU)
   char what[16];
   char reply[512];
   settings_t *settings = config_get_ptr();
   const char *name     = lib_word(arg, what, sizeof(what));
   size_t i;
   int n;

   for (i = 0; lib_bundles[i].name; i++)
   {
      if (!string_is_equal(what, lib_bundles[i].name))
         continue;
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      action_ok_download_bundle(lib_bundles[i].id);
      n = snprintf(reply, sizeof(reply), "UPDATE downloading %s; GET_LOG "
            "tells when it is done\n", what);
      cmd->replier(cmd, reply, (size_t)n);
      return true;
   }

   if (string_is_equal(what, "cores"))
   {
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      task_push_update_installed_cores(
            settings->bools.core_updater_auto_backup,
            settings->uints.core_updater_auto_backup_history_size,
            settings->paths.directory_libretro,
            settings->paths.directory_core_assets);
      n = snprintf(reply, sizeof(reply), "UPDATE updating the installed "
            "cores; GET_LOG tells when it is done\n");
      cmd->replier(cmd, reply, (size_t)n);
      return true;
   }

   if (string_is_equal(what, "system_files"))
   {
      if (     !*name || strchr(name, '/') || strchr(name, '\\')
            || !string_ends_with_size(name, ".zip", strlen(name), 4))
      {
         command_reply_error(cmd, "UPDATE", "a bundle name as the "
               "buildbot's Core System Files list it: PPSSPP.zip");
         return false;
      }
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      action_ok_download_system_files(name);
      n = snprintf(reply, sizeof(reply), "UPDATE downloading %s into the "
            "system directory; GET_LOG tells when it is done\n", name);
      cmd->replier(cmd, reply, (size_t)n);
      return true;
   }

   if (string_is_equal(what, "core_list"))
   {
      lib_reply_t r;
      core_updater_list_t *list = lib_core_list(cmd, true);
      size_t count;
      if (!list)
         return true;
      if (!lib_reply_init(&r))
         return false;
      count = core_updater_list_size(list);
      for (i = 0; i < count && !r.full; i++)
      {
         const core_updater_list_entry_t *e = NULL;
         char display[256];
         if (     !core_updater_list_get_index(list, i, &e) || !e
               || !e->remote_filename)
            continue;
         if (     *name
               && !(e->display_name && compat_strcasestr(e->display_name, name))
               && !compat_strcasestr(e->remote_filename, name))
            continue;
         lib_field(display, sizeof(display), e->display_name);
         lib_printf(&r, "%s\t%s\t%s\n", display, e->remote_filename,
               (e->local_core_path && path_is_valid(e->local_core_path))
               ? "installed" : "available");
      }
      if (!r.len)
         lib_printf(&r, "UPDATE no such core\n");
      lib_reply_send(cmd, &r);
      return true;
   }

   if (string_is_equal(what, "core"))
   {
      const core_updater_list_entry_t *e = NULL;
      core_updater_list_t *list;
      if (!*name)
      {
         command_reply_error(cmd, "UPDATE", "a file name, as core_list "
               "gives");
         return false;
      }
      if (!(list = lib_core_list(cmd, false)))
         return false;
      if (!core_updater_list_get_filename(list, name, &e) || !e)
      {
         command_reply_error(cmd, "UPDATE", "no core %s on the buildbot",
               name);
         return false;
      }
      command_event(CMD_EVENT_NETWORK_INIT, NULL);
      task_push_core_updater_download(list, e->remote_filename, 0, false,
            settings->bools.core_updater_auto_backup,
            (size_t)settings->uints.core_updater_auto_backup_history_size,
            settings->paths.directory_libretro,
            settings->paths.directory_core_assets);
      n = snprintf(reply, sizeof(reply), "UPDATE installing %s; GET_LOG "
            "tells when it is done\n", e->remote_filename);
      cmd->replier(cmd, reply, (size_t)n);
      return true;
   }

   command_reply_error(cmd, "UPDATE", "one of core_info, databases, "
         "cheats, assets, joypads, overlays, shaders, system_files, cores, "
         "core_list, core");
   return false;
#else
   command_reply_error(cmd, "UPDATE", "built without the Online Updater");
   return false;
#endif
}

/* ---------------------------------------------------------------------
 * CHEAT
 * ------------------------------------------------------------------- */

#ifdef HAVE_CHEATS
static void lib_cheat_rows(lib_reply_t *r)
{
   unsigned i;
   char desc[256];
   for (i = 0; cheat_manager_state.cheats && i < cheat_manager_state.size
         && !r->full; i++)
   {
      const struct item_cheat *c = &cheat_manager_state.cheats[i];
      lib_field(desc, sizeof(desc), c->desc);
      lib_printf(r, "%u\t%s\t%s\t%s\n", i, c->state ? "on" : "off", desc,
            c->code ? c->code : "");
   }
   if (!cheat_manager_state.cheats || !cheat_manager_state.size)
      lib_printf(r, "CHEAT none\n");
}

static void lib_cheat_apply(void)
{
   settings_t *settings = config_get_ptr();
   if (cheat_manager_state.cheats && cheat_manager_state.size)
      cheat_manager_apply_cheats(
            settings->bools.notification_show_cheats_applied);
   else
      core_reset_cheat();
}

/* The cheat files whose path holds @text, under the cheat database */
static void lib_cheat_find(lib_reply_t *r, const char *dir,
      const char *text)
{
   struct string_list *files = dir_list_new(dir, "cht",
         false, false, false, true);
   size_t i, dir_len         = strlen(dir);
   unsigned found            = 0;

   for (i = 0; files && i < files->size && found < LIB_CHEAT_FIND_MAX; i++)
   {
      const char *p   = files->elems[i].data;
      const char *rel = p;
      if (!strncmp(p, dir, dir_len))
         for (rel = p + dir_len; *rel == '/' || *rel == '\\'; rel++);
      if (*text && !compat_strcasestr(rel, text))
         continue;
      lib_printf(r, "%s\n", rel);
      found++;
   }
   if (files)
      string_list_free(files);
   if (!found)
      lib_printf(r, "FIND_CHEATS none\n");
   else if (found >= LIB_CHEAT_FIND_MAX)
      lib_printf(r, "MORE\n");
}
#endif

/* CHEAT <action> [value]
 *
 * The running content's cheats. show lists them: index, on or off,
 * description, code. load <file> replaces the cheats with a file's, append adds them;
 * set <index|all> <on|off>; add <code>|<description> adds one, on;
 * remove <index>; apply sends them to the core again; save keeps them
 * for the game, loaded with it next time; clear removes them all. */
bool command_cheat(command_t *cmd, const char *arg)
{
#ifdef HAVE_CHEATS
   char action[16];
   char path[PATH_MAX_LENGTH];
   lib_reply_t r;
   settings_t *settings = config_get_ptr();
   const char *db       = settings->paths.path_cheat_database;
   const char *value    = lib_word(arg, action, sizeof(action));
   bool running         = (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
      && !string_is_empty(path_get(RARCH_PATH_BASENAME));
   bool ok              = true;
   const char *why;

   if (!*action)
      strlcpy(action, "show", sizeof(action));

   if (string_is_equal(action, "find"))
   {
      char name[NAME_MAX_LENGTH];
      if (!lib_reply_init(&r))
         return false;
      if (!*value && running)
      {
         /* the content's name, without its tags: "Game (USA)" */
         char *paren;
         strlcpy(name, path_basename(path_get(RARCH_PATH_BASENAME)),
               sizeof(name));
         path_remove_extension(name);
         if ((paren = strchr(name, '(')))
            *paren = '\0';
         string_trim_whitespace_right(name);
         value = name;
      }
      lib_cheat_find(&r, db, value);
      lib_reply_send(cmd, &r);
      return true;
   }

   if (!string_is_equal(action, "show"))
   {
      if ((why = command_tools_refused()))
      {
         command_reply_error(cmd, "CHEAT", "%s", why);
         return false;
      }
#ifdef HAVE_CHEEVOS
      if (rcheevos_hardcore_active())
      {
         command_reply_error(cmd, "CHEAT", "achievements hardcore mode "
               "is on; the player can turn it off");
         return false;
      }
#endif
      if (!running)
      {
         command_reply_error(cmd, "CHEAT", "no content is running");
         return false;
      }
   }

   if (string_is_equal(action, "show"))
      ;
   else if (     string_is_equal(action, "load")
            || string_is_equal(action, "append"))
   {
      bool append = string_is_equal(action, "append");
      if (path_is_absolute(value))
         strlcpy(path, value, sizeof(path));
      else
         fill_pathname_join_special(path, db, value, sizeof(path));
      if ((ok = *value && path_is_valid(path)))
      {
         if (!append)
            cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
         ok = cheat_manager_load(path, append);
      }
      if (ok)
      {
         RARCH_LOG("[Cheats] Loaded \"%s\" for a client.\n", path);
         lib_cheat_apply();
      }
   }
   else if (string_is_equal(action, "set"))
   {
      char *end         = NULL;
      bool all          = !strncmp(value, "all", 3);
      unsigned long idx = all ? 0 : strtoul(value, &end, 10);
      const char *state = all ? value + 3 : end;
      bool on;
      while (state && *state == ' ')
         state++;
      on = state && string_is_equal(state, "on");
      if ((ok = state && (on || string_is_equal(state, "off"))
               && cheat_manager_state.cheats
               && (all || (end != value && idx < cheat_manager_state.size))))
      {
         unsigned i;
         for (i = 0; i < cheat_manager_state.size; i++)
            if (all || i == idx)
               cheat_manager_state.cheats[i].state = on;
         lib_cheat_apply();
      }
   }
   else if (string_is_equal(action, "add"))
   {
      char code[1024];
      const char *bar = strchr(value, '|');
      size_t len      = bar ? (size_t)(bar - value) + 1 : strlen(value) + 1;
      strlcpy(code, value, len < sizeof(code) ? len : sizeof(code));
      string_trim_whitespace_right(code);
      if ((ok = *code != '\0'))
      {
         unsigned idx = cheat_manager_get_size();
         cheat_manager_alloc_if_empty();
         if ((ok = cheat_manager_realloc(idx + 1, CHEAT_HANDLER_TYPE_EMU)))
         {
            cheat_manager_set_code(idx, code);
            if (bar && bar[1])
            {
               free(cheat_manager_state.cheats[idx].desc);
               cheat_manager_state.cheats[idx].desc = strdup(bar + 1);
            }
            lib_cheat_apply();
         }
      }
   }
   else if (string_is_equal(action, "remove"))
   {
      char *end         = NULL;
      unsigned long idx = strtoul(value, &end, 10);
      if ((ok = end != value && cheat_manager_state.cheats
               && idx < cheat_manager_state.size))
      {
         unsigned i, size       = cheat_manager_state.size;
         struct item_cheat *c   = cheat_manager_state.cheats;
         free(c[idx].code);
         free(c[idx].desc);
         memmove(&c[idx], &c[idx + 1], (size - idx - 1) * sizeof(*c));
         /* the last slot's strings moved down: not to be freed twice */
         c[size - 1].code = NULL;
         c[size - 1].desc = NULL;
         cheat_manager_realloc(size - 1, CHEAT_HANDLER_TYPE_EMU);
         for (i = 0; i < cheat_manager_state.size; i++)
            cheat_manager_state.cheats[i].idx = i;
         lib_cheat_apply();
      }
   }
   else if (string_is_equal(action, "apply"))
      lib_cheat_apply();
   else if (string_is_equal(action, "save"))
      cheat_manager_save_game_specific_cheats(db,
            settings->paths.path_cheat_user);
   else if (string_is_equal(action, "clear"))
   {
      cheat_manager_realloc(0, CHEAT_HANDLER_TYPE_EMU);
      core_reset_cheat();
   }
   else
      ok = false;

   if (!ok)
   {
      command_reply_error(cmd, "CHEAT", "%s failed: show, load, "
            "append, set, add, remove, apply, save or clear, with a file, "
            "an index or a code that is valid", action);
      return false;
   }
   if (!lib_reply_init(&r))
      return false;
   lib_cheat_rows(&r);
   if (string_is_equal(action, "save"))
      lib_printf(&r, "CHEAT saved for the game\n");
   lib_menu_refresh();
   lib_reply_send(cmd, &r);
   return true;
#else
   command_reply_error(cmd, "CHEAT", "built without cheats");
   return false;
#endif
}

/* FIND_CHEATS [text]
 *
 * The cheat files under the cheat database whose path holds the text,
 * as CHEAT load takes them; with none, those for the running content's
 * name, its tags left out. */
bool command_find_cheats(command_t *cmd, const char *arg)
{
#ifdef HAVE_CHEATS
   char name[NAME_MAX_LENGTH];
   lib_reply_t r;
   settings_t *settings = config_get_ptr();
   const char *db       = settings->paths.path_cheat_database;
   const char *base     = path_get(RARCH_PATH_BASENAME);

   while (arg && *arg == ' ')
      arg++;
   if (!db || !*db || !path_is_directory(db))
   {
      command_reply_error(cmd, "FIND_CHEATS", "no cheat database: "
            "UPDATE cheats downloads it");
      return false;
   }
   if (     (!arg || !*arg)
         && (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
         && !string_is_empty(base))
   {
      /* "Game (USA) (Rev 1).bin": "Game" */
      char *paren;
      strlcpy(name, path_basename(base), sizeof(name));
      path_remove_extension(name);
      if ((paren = strchr(name, '(')))
         *paren = '\0';
      string_trim_whitespace_right(name);
      arg = name;
   }
   if (!lib_reply_init(&r))
      return false;
   lib_cheat_find(&r, db, arg ? arg : "");
   lib_reply_send(cmd, &r);
   return true;
#else
   command_reply_error(cmd, "FIND_CHEATS", "built without cheats");
   return false;
#endif
}
#endif /* HAVE_COMMAND */
