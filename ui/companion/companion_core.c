/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2026 - libretro team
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

#include <compat/posix_string.h>
#ifdef _WIN32
#include <windows.h> /* GetLogicalDrives, for the browser's top level */
#else
#include <sys/stat.h>
#endif
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif
#include <ctype.h>
#include <time.h>
#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#include "companion_thumbs.h"
#include "../../core_option_manager.h"
#include "../../gfx/video_shader_parse.h"
#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/archive_file.h>
#include <file/file_path.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <vfs/vfs_implementation.h>
#ifdef HAVE_NETWORKING
#include <net/net_http.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_X11
#include "../../gfx/common/x11_common.h"
#endif

#include "../../configuration.h"
#include "../../config.def.h"
#include "../../content.h"
#include "../../core_info.h"
#include "../../gfx/video_driver.h"
#include "../../input/input_driver.h"
#include "../../msg_hash.h"
#include "../../retroarch_types.h"
#include "../../file_path_special.h"
#include "../../paths.h"
#include "../../runloop.h"
#include "../../verbosity.h"
#include "../../version.h"
#include "../../tasks/task_content.h"
#include "../../tasks/tasks_internal.h"
#include "../../tasks/task_file_transfer.h"
#include "../../gfx/gfx_thumbnail_results.h"
#ifdef HAVE_MENU
#include "../../menu/menu_rows.h"
#include "../../menu/menu_driver.h"
#include "../../menu/menu_cbs.h"
#include "../../menu/menu_displaylist.h"
#include "../../menu/menu_entries.h"
#include "../../menu/menu_setting.h"
#endif

#include "companion_core.h"
#include "companion_cheats.h"

/* the entries and macros there can be (input_driver.c) */
#define COMPANION_SHORTCUTS_MAX 16

#define COMPANION_NO_SELECTION ((size_t)-1)

#ifdef HAVE_NETWORKING
static void companion_core_download_orphan(companion_core_t *core);
#endif

#ifdef HAVE_LIBRETRODB
/* The requesting core, kept here rather than passed as the scan's
 * user data so that freeing the core clears it. Only one desktop
 * companion is active at a time. */
static companion_core_t *companion_core_scan_owner = NULL;
#endif

struct companion_playlist_file
{
   char *path;
   char *name;
};

struct companion_opt_row
{
   const char *cat;
   size_t opt;
   size_t heading;
};

struct companion_browse_job
{
   char dir[PATH_MAX_LENGTH];
   struct companion_rows *list;
   uint64_t *size;
   int64_t  *mtime;
   /* A search of @dir (as browse_pattern), or NULL. */
   char *pattern;
   /* Removed before @dir is listed, or NULL. */
   char *remove;
   int gen;
   /* Stored by the worker, release, after everything above. */
   retro_atomic_int_t done;
   bool ok;
   bool removed;
};

struct companion_all_ref { uint32_t list, idx; };

struct companion_core
{
   companion_callbacks_t cb;
   void *ud;
   enum companion_cycle_window cycle_window;
   /* a step under way (its windows still showing and hiding), the
    * enable hotkey held in a companion window */
   bool cycle_stepping;
   bool cycle_hotkey_held;

   /* Controller shortcuts as last read: each row's number, combinations
    * first; 0 is an empty row's, which adds the lowest number free */
   uint8_t shortcut_number[2 * (COMPANION_SHORTCUTS_MAX + 1)];
   uint8_t shortcut_new[2];   /* the empty rows' numbers */
   uint8_t shortcut_combos;   /* rows that are combinations */
   uint8_t shortcut_rows;

   /* Playlist files (*.lpl) in the playlist directory. */
   struct companion_playlist_file *playlist_files;
   size_t playlist_file_count;

   /* Selected playlist. */
   playlist_t *playlist;
   playlist_parse_t *pending_parse;
   size_t selected;
   /* The thumbnail store's generation its playlists were pushed under */
   unsigned results_gen;
   /* Files appended before it: held, by path only */
   struct companion_rows *appended;

   /* File the selected playlist was loaded from (select_playlist_path
    * may name a file outside the playlist directory). */
   char selected_path[PATH_MAX_LENGTH];
   /* Scratch playlist_config_t for opening and parsing playlists.
    * playlist_init()/playlist_parse_begin() copy it, so one is enough
    * for the whole core; it stays off the stack because it carries
    * two path buffers. Used from the UI thread only. */
   playlist_config_t playlist_cfg;

   /* "All Playlists": every playlist file parsed in turn; entries are
    * referenced, not copied, through a (list, index) table sorted by
    * label. all_next is the next file to parse while loading. */
   bool all_mode;
   playlist_t **all_lists;
   size_t all_n;
   struct companion_all_ref *all_index;
   size_t all_count;
   size_t all_next;

   /* File-system browser listing. */
   struct companion_rows *browse;
   /* The search every listing is made with: folded terms, each ended by
    * a NUL, the last by two (NULL: the folder as it is). */
   char *browse_pattern;
   /* Deletes finished on the worker, path and outcome (attr), told
    * from iterate() in order. */
   struct companion_rows *delete_done;
   char browse_dir[PATH_MAX_LENGTH];
   /* Per entry of @browse: size and mtime, gathered with the listing. */
   uint64_t *browse_size;
   int64_t  *browse_mtime;
   /* browse_open() enumerates on a worker (HAVE_THREADS) so a large or
    * slow directory never stalls the UI: the result lands in iterate().
    * One job at a time; a newer open supersedes it (generation), and
    * the worker abandons a superseded enumeration between entries. */
   struct companion_browse_job *browse_job;
   /* Written by the UI thread only; the worker reads it between
    * entries to see whether its job has been superseded. */
   retro_atomic_int_t browse_gen;
   enum companion_browse_column browse_sort_col;
   bool browse_sort_desc;
   /* The landed listing is a search: its rows are from many folders. */
   bool browse_is_search;
#ifdef HAVE_THREADS
   sthread_t *browse_thread;
#endif

   /* Core Options rows, laid out from the manager whose serial is
    * opt_serial: an option's index, or a category's key with the
    * options under it naming its row as their heading */
   struct companion_opt_row *opt_rows;
   size_t opt_rows_count;
   size_t opt_rows_cap;
   /* Keys of the categories shown open, NUL-separated end to end */
   char *opt_open;
   size_t opt_open_len;
#ifdef HAVE_MENU
   /* Each menu action list as last built and which of its entries show;
    * the entries' calls go to the one built last. An INFO entry's value
    * is written here and lent out (companion_core_actions_file). */
   menu_rows_t *actions[COMPANION_ACTIONS_COUNT];
   uint8_t action_idx[COMPANION_ACTIONS_COUNT][32];
   uint8_t action_count[COMPANION_ACTIONS_COUNT];
   uint8_t action_list;
   char action_file[COMPANION_ACTIONS_COUNT][PATH_MAX_LENGTH];
#endif
   unsigned opt_serial;
   retro_atomic_int_t opt_changed;

   /* Budget for the parse step currently running. */
   retro_time_t budget_end;

#ifdef HAVE_NETWORKING
   /* The one download in flight (see companion_download_t). */
   struct companion_download *download;
#endif
};

/* --- Helpers --------------------------------------------------------- */

static void companion_core_clear_playlist(companion_core_t *core)
{
   size_t i;
   if (core->pending_parse)
   {
      playlist_parse_abort(core->pending_parse);
      core->pending_parse = NULL;
   }
   if (core->playlist)
   {
      playlist_free(core->playlist);
      core->playlist = NULL;
   }
   companion_rows_free(core->appended);
   core->appended = NULL;
   for (i = 0; i < core->all_n; i++)
      if (core->all_lists[i])
         playlist_free(core->all_lists[i]);
   free(core->all_lists);
   free(core->all_index);
   core->all_lists = NULL;
   core->all_index = NULL;
   core->all_n     = core->all_count = core->all_next = 0;
   core->all_mode  = false;
   gfx_thumbnail_results_release(GFX_THUMBNAIL_RESULTS_HOLD_COMPANION);
}

static bool companion_core_budget_cb(void *ud)
{
   companion_core_t *core = (companion_core_t*)ud;
   return cpu_features_get_time_usec() < core->budget_end;
}

static void companion_core_playlist_config_init(playlist_config_t *cfg,
      const char *path)
{
   settings_t *settings      = config_get_ptr();

   memset(cfg, 0, sizeof(*cfg));
   cfg->capacity             = COLLECTION_SIZE;
   cfg->old_format           = settings->bools.playlist_use_old_format;
   cfg->compress             = settings->bools.playlist_compression;
   cfg->fuzzy_archive_match  = settings->bools.playlist_fuzzy_archive_match;
   cfg->autofix_paths        = false;

   playlist_config_set_base_content_directory(cfg,
         settings->bools.playlist_portable_paths
         ? settings->paths.directory_menu_content
         : NULL);
   playlist_config_set_path(cfg, path);
}

/* --- Lifecycle ------------------------------------------------------- */

/* One-time migration of the Qt companion's former private settings
 * file. Older builds kept the desktop companion's presentation settings
 * in retroarch_qt.cfg (QSettings INI: "[General]" then key=value lines)
 * beside retroarch.cfg. Those now live in retroarch.cfg. On the first
 * companion start that still finds the old file, the values that have
 * a home are imported into settings_t and the file is deleted, so it
 * does not linger as dead configuration. Qt-only blobs (geometry,
 * dock_positions, table headers, options-dialog geometry) have no home
 * and are dropped with it. Runs once per process at most. */
static void companion_core_migrate_qt_cfg(void)
{
   static bool done = false;
   char path[PATH_MAX_LENGTH];
   const char *cfg      = path_get(RARCH_PATH_CONFIG);
   settings_t *settings = config_get_ptr();
   int64_t len          = 0;
   char *buf            = NULL;
   char *line, *next;

   if (done)
      return;
   done = true;

   if (string_is_empty(cfg))
      return;
   fill_pathname_basedir(path, cfg, sizeof(path));
   fill_pathname_join_special(path, path, "retroarch_qt.cfg", sizeof(path));
   if (!path_is_valid(path))
      return;
   if (!filestream_read_file(path, (void**)&buf, &len) || !buf)
      return;

   RARCH_LOG("[Companion] Importing %s into retroarch.cfg and removing it.\n",
         path);

   for (line = buf; line && *line; line = next)
   {
      char *eq, *end;
      next = strchr(line, '\n');
      if (next)
         *next++ = '\0';
      while (*line == ' ' || *line == '\t' || *line == '\r')
         line++;
      end = line + strlen(line);
      while (end > line && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
         *--end = '\0';
      if (*line == '\0' || *line == '[' || *line == ';' || *line == '#')
         continue;
      if (!(eq = strchr(line, '=')))
         continue;
      *eq = '\0';
      end = eq;
      while (end > line && (end[-1] == ' ' || end[-1] == '\t'))
         *--end = '\0';
      eq++;
      while (*eq == ' ' || *eq == '\t')
         eq++;

#define QT_BOOL(v) (string_is_equal((v), "true") || string_is_equal((v), "1"))
      if (string_is_equal(line, "view_type"))
         settings->uints.desktop_menu_view_type = string_is_equal(eq, "icons") ? 1 : 0;
      else if (string_is_equal(line, "icon_view_thumbnail_type"))
         settings->uints.desktop_menu_thumbnail_type =
              string_is_equal(eq, "screenshot") ? 1
            : string_is_equal(eq, "title")      ? 2
            : string_is_equal(eq, "logo")       ? 3 : 0;
      else if (string_is_equal(line, "initial_playlist"))
         strlcpy(settings->paths.desktop_menu_initial_playlist, eq,
               sizeof(settings->paths.desktop_menu_initial_playlist));
      else if (string_is_equal(line, "suggest_loaded_core_first"))
         settings->bools.desktop_menu_suggest_loaded_core_first = QT_BOOL(eq);
      else if (string_is_equal(line, "show_hidden_files"))
         settings->bools.show_hidden_files = QT_BOOL(eq);
      else if (string_is_equal(line, "save_last_tab"))
         settings->bools.desktop_menu_save_last_tab = QT_BOOL(eq);
      else if (string_is_equal(line, "last_tab"))
         settings->uints.desktop_menu_last_tab = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "save_geometry"))
         settings->bools.desktop_menu_save_geometry = QT_BOOL(eq);
      else if (string_is_equal(line, "save_dock_positions"))
         settings->bools.desktop_menu_save_dock_positions = QT_BOOL(eq);
      else if (string_is_equal(line, "show_welcome_screen"))
         settings->bools.desktop_menu_show_welcome_screen = QT_BOOL(eq);
      else if (string_is_equal(line, "scan_finish_confirm"))
         settings->bools.desktop_menu_scan_finish_confirm = QT_BOOL(eq);
      else if (string_is_equal(line, "thumbnail_cache_limit"))
         settings->uints.desktop_menu_thumbnail_cache_limit = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "thumbnail_max_size"))
         settings->uints.desktop_menu_thumbnail_max_size = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "thumbnail_quality"))
         settings->uints.desktop_menu_thumbnail_quality = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "icon_view_zoom"))
         settings->uints.desktop_menu_icon_view_zoom = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "all_playlists_list_max_count"))
         settings->uints.desktop_menu_all_playlists_list_max_count = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "all_playlists_grid_max_count"))
         settings->uints.desktop_menu_all_playlists_grid_max_count = (unsigned)strtoul(eq, NULL, 10);
      else if (string_is_equal(line, "theme"))
         settings->uints.desktop_menu_theme =
              string_is_equal(eq, "dark")   ? 1
            : string_is_equal(eq, "custom") ? 2 : 0;
      else if (string_is_equal(line, "custom_theme"))
         strlcpy(settings->paths.desktop_menu_custom_theme, eq,
               sizeof(settings->paths.desktop_menu_custom_theme));
      else if (string_is_equal(line, "highlight_color"))
         strlcpy(settings->arrays.desktop_menu_highlight_color, eq,
               sizeof(settings->arrays.desktop_menu_highlight_color));
      else if (string_is_equal(line, "hidden_playlists"))
      {
         /* QSettings writes a QStringList as "a, b, c". */
         char *p;
         strlcpy(settings->arrays.desktop_menu_hidden_playlists, eq,
               sizeof(settings->arrays.desktop_menu_hidden_playlists));
         for (p = settings->arrays.desktop_menu_hidden_playlists; *p; )
         {
            if (*p == ' ' && p > settings->arrays.desktop_menu_hidden_playlists
                  && p[-1] == ',')
               memmove(p, p + 1, strlen(p + 1) + 1); /* drop the space */
            else
               p++;
         }
      }
      /* geometry, dock_positions, options_dialog_geometry,
       * file_browser_table_headers: Qt blobs, dropped. */
#undef QT_BOOL
   }
   free(buf);

   filestream_delete(path);
}

const char *companion_core_selected_playlist_path(companion_core_t *core);
bool companion_core_select_playlist_path(companion_core_t *core, const char *path);
static void companion_core_browse_worker_stop(companion_core_t *core);
static void companion_core_browse_poll(companion_core_t *core);
static void companion_core_delete_tell(companion_core_t *core);
static long companion_core_browse_real(companion_core_t *core, size_t i);

companion_core_t *companion_core_new(const companion_callbacks_t *cb,
      void *ud)
{
   companion_core_t *core = (companion_core_t*)calloc(1, sizeof(*core));
   if (!core)
      return NULL;
   if (cb)
      core->cb    = *cb;
   core->ud       = ud;
   core->selected = COMPANION_NO_SELECTION;

   companion_core_migrate_qt_cfg();
   return core;
}

void companion_core_set_ud(companion_core_t *core, void *ud)
{
   if (core)
      core->ud = ud;
}

void companion_core_free(companion_core_t *core)
{
   if (!core)
      return;
#ifdef HAVE_NETWORKING
   companion_core_download_orphan(core);
#endif
#ifdef HAVE_LIBRETRODB
   if (companion_core_scan_owner == core)
      companion_core_scan_owner = NULL;
#endif
   companion_core_clear_playlist(core);
   free(core->playlist_files);
   companion_core_browse_worker_stop(core);
   if (core->browse)
      companion_rows_free(core->browse);
   free(core->browse_size);
   free(core->browse_mtime);
   free(core->browse_pattern);
   if (core->delete_done)
      companion_rows_free(core->delete_done);
   free(core->opt_rows);
   free(core->opt_open);
#ifdef HAVE_MENU
   {
      unsigned l;
      for (l = 0; l < COMPANION_ACTIONS_COUNT; l++)
         menu_rows_free(core->actions[l]);
   }
#endif
   free(core);
}

/* --- Controller shortcuts ------------------------------------------------ */

static size_t companion_shortcut_spec(bool macro, unsigned n, char *s, size_t len)
{
   return macro ? input_macro_spec(n, s, len) : input_entry_spec(n, s, len);
}

size_t companion_core_shortcut_count(companion_core_t *core)
{
   unsigned kind;
   if (!core)
      return 0;
   core->shortcut_rows = 0;
   for (kind = 0; kind < 2; kind++)
   {
      unsigned n, had = 0;
      char buf[8];
      core->shortcut_new[kind] = 0;
      for (n = 1; n <= 255; n++)
      {
         if (companion_shortcut_spec(kind == 1, n, buf, sizeof(buf)))
         {
            if (had < COMPANION_SHORTCUTS_MAX)
               core->shortcut_number[core->shortcut_rows++] = (uint8_t)n;
            had++;
         }
         else if (!core->shortcut_new[kind])
            core->shortcut_new[kind] = (uint8_t)n;
      }
      /* the empty row, while there is room for another */
      if (had < COMPANION_SHORTCUTS_MAX && core->shortcut_new[kind])
         core->shortcut_number[core->shortcut_rows++] = 0;
      if (!kind)
         core->shortcut_combos = core->shortcut_rows;
   }
   return core->shortcut_rows;
}

bool companion_core_shortcut_is_macro(companion_core_t *core, size_t i)
{
   return core && i < core->shortcut_rows && i >= core->shortcut_combos;
}

/* Row @i's number: its own, or the one the empty row adds */
static unsigned companion_shortcut_number(companion_core_t *core, size_t i)
{
   if (!core || i >= core->shortcut_rows)
      return 0;
   if (core->shortcut_number[i])
      return core->shortcut_number[i];
   return core->shortcut_new[i >= core->shortcut_combos ? 1 : 0];
}

const char *companion_core_shortcut_label(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   bool macro = companion_core_shortcut_is_macro(core, i);
   if (!s || !len)
      return "";
   s[0] = '\0';
   if (!core || i >= core->shortcut_rows)
      return s;
   if (!core->shortcut_number[i])
      strlcpy(s, macro ? "New macro" : "New combination", len);
   else
      snprintf(s, len, "%s %u", macro ? "Macro" : "Combination",
            (unsigned)core->shortcut_number[i]);
   return s;
}

const char *companion_core_shortcut_get(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   if (!s || !len)
      return "";
   s[0] = '\0';
   if (core && i < core->shortcut_rows && core->shortcut_number[i])
      companion_shortcut_spec(companion_core_shortcut_is_macro(core, i),
            core->shortcut_number[i], s, len);
   return s;
}

bool companion_core_shortcut_set(companion_core_t *core, size_t i,
      const char *text)
{
   bool macro    = companion_core_shortcut_is_macro(core, i);
   unsigned n    = companion_shortcut_number(core, i);
   bool done;
   if (!n || !text)
      return false;
   while (*text == ' ' || *text == '\t')
      text++;
   if (!*text)
      done = macro ? input_macro_remove(n) : input_entry_remove(n);
   else
      done = macro ? input_macro_set(n, text) : input_entry_add(n, text);
   return done || !*text;
}

const char *companion_core_shortcut_help(companion_core_t *core, bool macro,
      char *s, size_t len)
{
   size_t at;
   (void)core;
   if (!s || !len)
      return "";
   if (macro)
   {
      strlcpy(s, "Steps with commas between, each buttons of the RetroPad"
            " with + between them (or - for none) and the frames it lasts:"
            " \"down 2, down+right 2, - 1, a 4\". A combination starts it"
            " with the target macro_N.", len);
      return s;
   }
   at = strlcpy(s, "Buttons and a key with + between them, then : and what"
         " it does; before the colon \"held 2s\" or \"pressed 80%\" if"
         " wanted: \"l3+r3 : menu_toggle\", \"start held 2s : quit\"."
         " It can do: ", len);
   if (at < len)
      input_entry_targets(s + at, len - at);
   return s;
}

/* --- Options table (Qt's View > Options) --------------------------------- */

enum { CS_SAVE_GEOMETRY, CS_SAVE_LAST_TAB, CS_THEME, CS_SHOW_HIDDEN,
       CS_HIGHLIGHT, CS_SUGGEST_LOADED, CS_INITIAL_PLAYLIST,
       CS_THUMB_CACHE, CS_THUMB_MAX, CS_CUSTOM_THEME, CS_ALL_LIST_MAX,
       CS_ALL_GRID_MAX, CS_SCAN_CONFIRM, CS_TOGGLE_CYCLE,
       CS_QUICK_MENU_OPACITY, CS_COUNT };

static const char *cs_theme_choices[] = { "System default", "Dark", "Custom" };

static const struct { const char *label; enum companion_setting_kind kind; } cs_rows[CS_COUNT] = {
   { "Remember window position and size", COMPANION_SETTING_BOOL },
   { "Remember last tab",                  COMPANION_SETTING_BOOL },
   { "Theme",                              COMPANION_SETTING_CHOICE },
   { "Show hidden files and folders",      COMPANION_SETTING_BOOL },
   { "Highlight color (#rrggbb)",          COMPANION_SETTING_STRING },
   { "Suggest loaded core first",          COMPANION_SETTING_BOOL },
   { "Startup playlist",                   COMPANION_SETTING_STRING },
   { "Thumbnail cache limit (MB)",         COMPANION_SETTING_UINT },
   { "Dropped thumbnail max size (px, 0 = unlimited)", COMPANION_SETTING_UINT },
   { "Custom theme file",                  COMPANION_SETTING_STRING },
   { "All Playlists: max entries (list)",  COMPANION_SETTING_UINT },
   { "All Playlists: max entries (grid)",  COMPANION_SETTING_UINT },
   { "Confirm when a scan finishes",       COMPANION_SETTING_BOOL },
   { "Toggle hotkey cycles windows",       COMPANION_SETTING_BOOL },
   { "Quick Menu windows opacity (%, 20-100)", COMPANION_SETTING_UINT },
};

size_t companion_core_setting_count(companion_core_t *core)
{
   (void)core;
   return CS_COUNT;
}

const char *companion_core_setting_label(companion_core_t *core, size_t i)
{
   (void)core;
   return i < CS_COUNT ? cs_rows[i].label : "";
}

const char *companion_core_setting_sublabel(companion_core_t *core, size_t i)
{
   static const enum msg_hash_enums cs_help[CS_COUNT] = {
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SAVE_GEOMETRY,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SAVE_LAST_TAB,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THEME,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SHOW_HIDDEN_FILES,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_HIGHLIGHT_COLOR,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SUGGEST_LOADED_CORE_FIRST,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_STARTUP_PLAYLIST,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THUMBNAIL_CACHE_LIMIT,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_THUMBNAIL_DROP_SIZE_LIMIT,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_CUSTOM_THEME,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_ALL_PLAYLISTS_LIST_MAX_COUNT,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_ALL_PLAYLISTS_GRID_MAX_COUNT,
      MENU_ENUM_SUBLABEL_QT_MENU_VIEW_OPTIONS_SCAN_FINISH_CONFIRM,
      MENU_ENUM_SUBLABEL_DESKTOP_MENU_TOGGLE_CYCLE,
      MENU_ENUM_SUBLABEL_DESKTOP_MENU_QUICK_MENU_OPACITY,
   };
   (void)core;
   return i < CS_COUNT ? msg_hash_to_str(cs_help[i]) : "";
}

enum companion_setting_kind companion_core_setting_kind(companion_core_t *core, size_t i)
{
   (void)core;
   return i < CS_COUNT ? cs_rows[i].kind : COMPANION_SETTING_STRING;
}

size_t companion_core_setting_choice_count(companion_core_t *core, size_t i)
{
   (void)core;
   return i == CS_THEME ? 3 : 0;
}

const char *companion_core_setting_choice(companion_core_t *core, size_t i, size_t c)
{
   (void)core;
   return (i == CS_THEME && c < 3) ? cs_theme_choices[c] : "";
}

const char *companion_core_setting_get(companion_core_t *core, size_t i, char *s, size_t len)
{
   settings_t *st = config_get_ptr();
   (void)core;
   if (!s || !len)
      return "";
   s[0] = '\0';
   switch (i)
   {
      case CS_SAVE_GEOMETRY:    strlcpy(s, st->bools.desktop_menu_save_geometry ? "1" : "0", len); break;
      case CS_SAVE_LAST_TAB:    strlcpy(s, st->bools.desktop_menu_save_last_tab ? "1" : "0", len); break;
      case CS_THEME:            strlcpy(s, cs_theme_choices[st->uints.desktop_menu_theme < 3 ? st->uints.desktop_menu_theme : 0], len); break;
      case CS_SHOW_HIDDEN:      strlcpy(s, st->bools.show_hidden_files ? "1" : "0", len); break;
      case CS_HIGHLIGHT:        strlcpy(s, st->arrays.desktop_menu_highlight_color, len); break;
      case CS_SUGGEST_LOADED:   strlcpy(s, st->bools.desktop_menu_suggest_loaded_core_first ? "1" : "0", len); break;
      case CS_INITIAL_PLAYLIST: strlcpy(s, st->paths.desktop_menu_initial_playlist, len); break;
      case CS_THUMB_CACHE:      snprintf(s, len, "%u", st->uints.desktop_menu_thumbnail_cache_limit); break;
      case CS_THUMB_MAX:        snprintf(s, len, "%u", st->uints.desktop_menu_thumbnail_max_size); break;
      case CS_CUSTOM_THEME:     strlcpy(s, st->paths.desktop_menu_custom_theme, len); break;
      case CS_ALL_LIST_MAX:     snprintf(s, len, "%u", st->uints.desktop_menu_all_playlists_list_max_count); break;
      case CS_ALL_GRID_MAX:     snprintf(s, len, "%u", st->uints.desktop_menu_all_playlists_grid_max_count); break;
      case CS_SCAN_CONFIRM:     strlcpy(s, st->bools.desktop_menu_scan_finish_confirm ? "1" : "0", len); break;
      case CS_TOGGLE_CYCLE:     strlcpy(s, st->bools.desktop_menu_toggle_cycle ? "1" : "0", len); break;
      case CS_QUICK_MENU_OPACITY:
         snprintf(s, len, "%u", (unsigned)(companion_core_quick_menu_opacity() * 100.0f + 0.5f));
         break;
      default: break;
   }
   return s;
}

static bool cs_parse_bool(const char *t, bool *out)
{
   if (string_is_equal(t, "1") || string_is_equal_case_insensitive(t, "true")
         || string_is_equal_case_insensitive(t, "yes") || string_is_equal_case_insensitive(t, "on"))
      *out = true;
   else if (string_is_equal(t, "0") || string_is_equal_case_insensitive(t, "false")
         || string_is_equal_case_insensitive(t, "no") || string_is_equal_case_insensitive(t, "off"))
      *out = false;
   else
      return false;
   return true;
}

bool companion_core_setting_set(companion_core_t *core, size_t i, const char *text)
{
   settings_t *st = config_get_ptr();
   bool b = false;
   unsigned u = 0;
   (void)core;
   if (!text)
      return false;
   if (i < CS_COUNT && cs_rows[i].kind == COMPANION_SETTING_BOOL && !cs_parse_bool(text, &b))
      return false;
   if (i < CS_COUNT && cs_rows[i].kind == COMPANION_SETTING_UINT)
   {
      char *end = NULL;
      unsigned long v = strtoul(text, &end, 10);
      if (!*text || (end && *end))
         return false;
      u = (unsigned)v;
   }
   switch (i)
   {
      case CS_SAVE_GEOMETRY:    st->bools.desktop_menu_save_geometry = b; break;
      case CS_SAVE_LAST_TAB:    st->bools.desktop_menu_save_last_tab = b; break;
      case CS_THEME:
         {
            size_t c;
            for (c = 0; c < 3; c++)
               if (string_is_equal_case_insensitive(text, cs_theme_choices[c]))
                  break;
            if (c == 3)
            {
               char *end = NULL;
               unsigned long v = strtoul(text, &end, 10);
               if (!*text || (end && *end) || v > 2)
                  return false;
               c = (size_t)v;
            }
            st->uints.desktop_menu_theme = (unsigned)c;
         }
         break;
      case CS_SHOW_HIDDEN:      st->bools.show_hidden_files = b; break;
      case CS_HIGHLIGHT:        strlcpy(st->arrays.desktop_menu_highlight_color, text, sizeof(st->arrays.desktop_menu_highlight_color)); break;
      case CS_SUGGEST_LOADED:   st->bools.desktop_menu_suggest_loaded_core_first = b; break;
      case CS_INITIAL_PLAYLIST: strlcpy(st->paths.desktop_menu_initial_playlist, text, sizeof(st->paths.desktop_menu_initial_playlist)); break;
      case CS_THUMB_CACHE:      st->uints.desktop_menu_thumbnail_cache_limit = u; break;
      case CS_THUMB_MAX:        st->uints.desktop_menu_thumbnail_max_size = u; break;
      case CS_CUSTOM_THEME:     strlcpy(st->paths.desktop_menu_custom_theme, text, sizeof(st->paths.desktop_menu_custom_theme)); break;
      case CS_ALL_LIST_MAX:     st->uints.desktop_menu_all_playlists_list_max_count = u; break;
      case CS_ALL_GRID_MAX:     st->uints.desktop_menu_all_playlists_grid_max_count = u; break;
      case CS_SCAN_CONFIRM:     st->bools.desktop_menu_scan_finish_confirm = b; break;
      case CS_TOGGLE_CYCLE:     st->bools.desktop_menu_toggle_cycle = b; break;
      case CS_QUICK_MENU_OPACITY:
         if (u < 20 || u > 100)
            return false;
         st->floats.desktop_menu_quick_menu_opacity = (float)u / 100.0f;
         break;
      default: return false;
   }
   return true;
}

bool companion_core_setting_row_reset(companion_core_t *core, size_t i)
{
   static const unsigned char cs_reset[CS_COUNT] = {
      COMPANION_DESKTOP_SAVE_GEOMETRY,
      COMPANION_DESKTOP_SAVE_LAST_TAB,
      COMPANION_DESKTOP_THEME,
      COMPANION_DESKTOP_SHOW_HIDDEN_FILES,
      COMPANION_DESKTOP_HIGHLIGHT_COLOR,
      COMPANION_DESKTOP_SUGGEST_CORE,
      COMPANION_DESKTOP_INITIAL_PLAYLIST,
      COMPANION_DESKTOP_THUMBNAIL_CACHE,
      COMPANION_DESKTOP_THUMBNAIL_SIZE,
      COMPANION_DESKTOP_CUSTOM_THEME,
      COMPANION_DESKTOP_ALL_PLAYLISTS_LIST_MAX,
      COMPANION_DESKTOP_ALL_PLAYLISTS_GRID_MAX,
      COMPANION_DESKTOP_SCAN_FINISH_CONFIRM,
      COMPANION_DESKTOP_TOGGLE_CYCLE,
      COMPANION_DESKTOP_QUICK_MENU_OPACITY
   };
   (void)core;
   return i < CS_COUNT && companion_core_desktop_option_reset(
         (enum companion_desktop_option)cs_reset[i]);
}

/* --- Core Options / shader parameters ------------------------------------ */

static core_option_manager_t *companion_core_opts(void)
{
   runloop_state_t *st = runloop_state_get_ptr();
   return st ? st->core_options : NULL;
}

static bool companion_core_opt_row_add(companion_core_t *core,
      const char *cat, size_t opt, size_t heading)
{
   struct companion_opt_row *row;
   if (core->opt_rows_count == core->opt_rows_cap)
   {
      size_t cap = core->opt_rows_cap ? core->opt_rows_cap * 2 : 64;
      struct companion_opt_row *rows = (struct companion_opt_row*)
         realloc(core->opt_rows, cap * sizeof(*rows));
      if (!rows)
         return false;
      core->opt_rows     = rows;
      core->opt_rows_cap = cap;
   }
   row          = &core->opt_rows[core->opt_rows_count++];
   row->cat     = cat;
   row->opt     = opt;
   row->heading = heading;
   return true;
}

/* An option the menu would list: visible, named, with values */
static bool companion_core_opt_shown(const struct core_option *option)
{
   return option && option->visible && option->vals && option->num_values
      && option->desc && *option->desc;
}

static void companion_core_opt_layout(companion_core_t *core,
      core_option_manager_t *o)
{
   size_t i;

   core->opt_rows_count = 0;
   core->opt_serial     = o ? o->serial : 0;
   if (!o)
      return;

   for (i = 0; i < o->size; i++)
   {
      const struct core_option *option = &o->opts[i];
      const struct core_category *category = option->category;
      if (!category)
      {
         if (companion_core_opt_shown(option))
            companion_core_opt_row_add(core, NULL, i, (size_t)-1);
      }
      else if (category->first_member == i + 1)
      {
         uint32_t member;
         size_t heading = core->opt_rows_count;
         if (!companion_core_opt_row_add(core, category->key, 0, (size_t)-1))
            continue;
         for (member = category->first_member; member;
               member = o->opts[member - 1].next_member)
            if (companion_core_opt_shown(&o->opts[member - 1]))
               companion_core_opt_row_add(core, NULL, member - 1, heading);
         /* a category with nothing to show is not listed */
         if (core->opt_rows_count == heading + 1)
            core->opt_rows_count = heading;
      }
   }
}

size_t companion_core_option_rows(companion_core_t *core, unsigned *serial)
{
   core_option_manager_t *o = companion_core_opts();
   if (!core)
      return 0;
   if (!o || o->serial != core->opt_serial)
      companion_core_opt_layout(core, o);
   if (serial)
      *serial = core->opt_serial;
   return core->opt_rows_count;
}

/* The offset of @key in the open list, or (size_t)-1 */
static size_t companion_core_opt_open_find(const companion_core_t *core,
      const char *key)
{
   size_t i = 0;
   while (i < core->opt_open_len)
   {
      if (string_is_equal(core->opt_open + i, key))
         return i;
      i += strlen(core->opt_open + i) + 1;
   }
   return (size_t)-1;
}

bool companion_core_option_category_open(companion_core_t *core,
      const char *key)
{
   return core && key && companion_core_opt_open_find(core, key) != (size_t)-1;
}

void companion_core_option_category_set_open(companion_core_t *core,
      const char *key, bool open)
{
   size_t at, len;
   if (!core || !key || !*key)
      return;
   at = companion_core_opt_open_find(core, key);
   if (!open)
   {
      if (at == (size_t)-1)
         return;
      len = strlen(core->opt_open + at) + 1;
      memmove(core->opt_open + at, core->opt_open + at + len,
            core->opt_open_len - at - len);
      core->opt_open_len -= len;
   }
   else if (at == (size_t)-1)
   {
      char *buf;
      len = strlen(key) + 1;
      if (!(buf = (char*)realloc(core->opt_open, core->opt_open_len + len)))
         return;
      memcpy(buf + core->opt_open_len, key, len);
      core->opt_open     = buf;
      core->opt_open_len += len;
   }
}

uint32_t companion_core_option_extras(companion_core_t *core,
      companion_option_extras_t *ex)
{
   size_t i, j, len;
   const char *layer;
   uint32_t hash = 2166136261u;
   ex->options   = companion_core_actions_file(core,
         COMPANION_ACTIONS_CORE_OPTIONS, &ex->options_label, &ex->options_file);
   ex->overrides = companion_core_actions_file(core,
         COMPANION_ACTIONS_OVERRIDES, &ex->overrides_label, &ex->overrides_file);
   hash = (hash ^ (uint32_t)ex->options) * 16777619u;
   hash = (hash ^ (uint32_t)ex->overrides) * 16777619u;
   for (i = 0; (len = companion_core_override_layer(core, i, &layer)); i++)
   {
      for (j = 0; j < len; j++)
         hash = (hash ^ (uint8_t)layer[j]) * 16777619u;
      hash = (hash ^ 0xffu) * 16777619u;
   }
   return hash;
}

bool companion_core_option_row(companion_core_t *core, size_t r,
      companion_option_row_t *row)
{
   core_option_manager_t *o = companion_core_opts();
   const struct companion_opt_row *slot;
   const char *s;

   if (     !core || !row || !o || o->serial != core->opt_serial
         || r >= core->opt_rows_count)
      return false;
   slot = &core->opt_rows[r];
   if (slot->cat)
   {
      s            = core_option_manager_get_category_desc(o, slot->cat);
      row->desc    = (s && *s) ? s : slot->cat;
      s            = core_option_manager_get_category_info(o, slot->cat);
      row->info    = s ? s : "";
      row->key     = slot->cat;
      row->option  = (size_t)-1;
      row->heading = (size_t)-1;
      row->kind    = COMPANION_OPTION_ROW_CATEGORY;
   }
   else
   {
      row->desc    = core_option_manager_get_desc(o, slot->opt, true);
      s            = core_option_manager_get_info(o, slot->opt, true);
      row->info    = s ? s : "";
      row->key     = o->opts[slot->opt].key;
      row->option  = slot->opt;
      row->heading = slot->heading;
      row->kind    = COMPANION_OPTION_ROW_OPTION;
   }
   return true;
}

bool companion_core_option_mark_changed(companion_core_t *core)
{
   return core && retro_atomic_exchange_int(&core->opt_changed, 1) == 0;
}

void companion_core_option_take_changed(companion_core_t *core)
{
   if (core)
      retro_atomic_exchange_int(&core->opt_changed, 0);
}

size_t companion_core_option_value_count(companion_core_t *core, size_t i)
{
   core_option_manager_t *o = companion_core_opts();
   (void)core;
   if (!o || i >= o->size || !o->opts[i].vals)
      return 0;
   return o->opts[i].num_values;
}

const char *companion_core_option_value_label(companion_core_t *core, size_t i, size_t v)
{
   core_option_manager_t *o = companion_core_opts();
   struct core_option *opt;
   (void)core;
   if (!o || i >= o->size)
      return "";
   opt = &o->opts[i];
   if (!opt->vals || v >= opt->num_values)
      return "";
   return core_option_value_label(opt, v);
}

size_t companion_core_option_current(companion_core_t *core, size_t i)
{
   core_option_manager_t *o = companion_core_opts();
   (void)core;
   if (!o || i >= o->size)
      return 0;
   return o->opts[i].index;
}

void companion_core_option_set(companion_core_t *core, size_t i, size_t v)
{
   core_option_manager_t *o = companion_core_opts();
   (void)core;
   if (!o || i >= o->size || !o->opts[i].vals || v >= o->opts[i].num_values)
      return;
   core_option_manager_set_val(o, i, v, true);
}

void companion_core_option_reset(companion_core_t *core, size_t i)
{
   core_option_manager_t *o = companion_core_opts();
   (void)core;
   if (!o || i >= o->size)
      return;
   core_option_manager_set_val(o, i, o->opts[i].default_index, true);
}

/* --- Menu action lists ---------------------------------------------------- */

size_t companion_core_actions_build(companion_core_t *core,
      enum companion_action_list which)
{
#ifdef HAVE_MENU
   size_t i;
   menu_rows_t *list;
   uint8_t *count, *idx;
   settings_t *settings = config_get_ptr();
   if (!core || (unsigned)which >= COMPANION_ACTIONS_COUNT)
      return 0;
   if (core->actions[which])
      menu_rows_deinitialize(core->actions[which]);
   else if (!(core->actions[which] = (menu_rows_t*)calloc(1,
               sizeof(menu_rows_t))))
      return 0;
   list              = core->actions[which];
   count             = &core->action_count[which];
   idx               = core->action_idx[which];
   *count            = 0;
   core->action_list = (uint8_t)which;

   switch (which)
   {
      case COMPANION_ACTIONS_CORE_OPTIONS:
         menu_displaylist_parse_core_option_override_list(list,
               settings->bools.quick_menu_show_core_options_flush);
         break;
      case COMPANION_ACTIONS_OVERRIDES:
         menu_displaylist_build_list(list, settings,
               DISPLAYLIST_OPTIONS_OVERRIDES, true);
         break;
      case COMPANION_ACTIONS_SHADER_PRESETS:
         menu_displaylist_build_list(list, settings,
               DISPLAYLIST_SHADER_PRESET_MANAGER, true);
         break;
      case COMPANION_ACTIONS_REMAPS:
         menu_displaylist_parse_remap_file_manager_list(list,
               settings->bools.remap_save_on_exit);
         break;
   }

   for (i = 0; i < list->size && *count < ARRAY_SIZE(core->action_idx[0]); i++)
   {
      const rarch_setting_t *setting;
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[i].actiondata;
      if (!cbs)
         continue;
      /* A setting with a value has its own widget in every companion;
       * an action setting (Save Core Overrides) runs from the list */
      setting = menu_setting_find_enum((enum msg_hash_enums)cbs->enum_idx);
      if (!setting || setting->type == ST_ACTION)
         idx[(*count)++] = (uint8_t)i;
   }
   return *count;
#else
   (void)core;
   (void)which;
   return 0;
#endif
}

size_t companion_core_actions_file(companion_core_t *core,
      enum companion_action_list which, const char **label, const char **file)
{
   size_t i, n = companion_core_actions_build(core, which);
   *label = NULL;
   *file  = NULL;
#ifdef HAVE_MENU
   for (i = 0; i < n; i++)
   {
      enum companion_action_kind kind;
      const char *l = companion_core_action(core, i, &kind,
            core->action_file[which], sizeof(core->action_file[which]));
      if (l && kind == COMPANION_ACTION_INFO)
      {
         *label = l;
         *file  = core->action_file[which];
         break;
      }
   }
#else
   (void)i;
#endif
   return n;
}

#ifdef HAVE_MENU
static const menu_file_list_cbs_t *companion_core_action_cbs(
      companion_core_t *core, size_t i, size_t *idx)
{
   const menu_rows_t *list = core ? core->actions[core->action_list] : NULL;
   if (!list || i >= core->action_count[core->action_list])
      return NULL;
   *idx = core->action_idx[core->action_list][i];
   if (*idx >= list->size)
      return NULL;
   return (const menu_file_list_cbs_t*)list->list[*idx].actiondata;
}

static enum companion_action_kind companion_core_action_kind(
      enum msg_hash_enums id)
{
   switch (id)
   {
      case MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_INFO:
      case MENU_ENUM_LABEL_OVERRIDE_FILE_INFO:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_FILE_INFO:
      case MENU_ENUM_LABEL_REMAP_FILE_INFO:
         return COMPANION_ACTION_INFO;
      case MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD:
      case MENU_ENUM_LABEL_REMAP_FILE_LOAD:
         return COMPANION_ACTION_OPEN_FILE;
      case MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS:
      case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_AS:
      case MENU_ENUM_LABEL_REMAP_FILE_SAVE_AS:
         return COMPANION_ACTION_NAME;
      default:
         break;
   }
   return COMPANION_ACTION_RUN;
}
#endif

const char *companion_core_action(companion_core_t *core, size_t i,
      enum companion_action_kind *kind, char *s, size_t len)
{
#ifdef HAVE_MENU
   size_t idx;
   enum companion_action_kind k;
   const menu_file_list_cbs_t *cbs = companion_core_action_cbs(core, i, &idx);
   const struct menu_row *item;
   if (s && len)
      *s = '\0';
   if (!cbs)
      return NULL;
   item = &core->actions[core->action_list]->list[idx];
   k    = companion_core_action_kind((enum msg_hash_enums)cbs->enum_idx);
   if (kind)
      *kind = k;
   if (s && len)
   {
      if (k == COMPANION_ACTION_INFO)
      {
         if (cbs->action_get_value)
         {
            char unused_path = 0;
            unsigned w = 0;
            cbs->action_get_value(core->actions[core->action_list], &w,
                  item->type,
                  (unsigned)idx, item->label, s, len, item->path,
                  &unused_path, 0);
         }
      }
      else if (cbs->action_sublabel)
         cbs->action_sublabel(core->actions[core->action_list], item->type,
               (unsigned)idx,
               item->label, item->path, s, len);
   }
   return item->path;
#else
   (void)core; (void)i; (void)kind;
   if (s && len)
      *s = '\0';
   return NULL;
#endif
}

const char *companion_core_action_browse(companion_core_t *core, size_t i,
      char *dir, size_t len)
{
#ifdef HAVE_MENU
   size_t idx;
   const menu_file_list_cbs_t *cbs = companion_core_action_cbs(core, i, &idx);
   if (dir && len)
      *dir = '\0';
   if (     !dir || !cbs
         || (     cbs->enum_idx != MENU_ENUM_LABEL_OVERRIDE_FILE_LOAD
               && cbs->enum_idx != MENU_ENUM_LABEL_REMAP_FILE_LOAD))
      return NULL;
   {
      /* where the menu's own browser for it starts: the core's folder
       * under the configs or remaps, else that folder itself */
      settings_t *settings  = config_get_ptr();
      const char *core_name = runloop_state_get_ptr()->system.info.library_name;
      const char *base      = cbs->enum_idx == MENU_ENUM_LABEL_REMAP_FILE_LOAD
         ? settings->paths.directory_input_remapping
         : settings->paths.directory_menu_config;
      if (core_name && *core_name && *base)
      {
         fill_pathname_join_special(dir, base, core_name, len);
         if (!path_is_directory(dir))
            *dir = '\0';
      }
      if (!*dir)
         strlcpy(dir, base, len);
   }
   return cbs->enum_idx == MENU_ENUM_LABEL_REMAP_FILE_LOAD ? "rmp" : "cfg";
#else
   (void)core; (void)i;
   if (dir && len)
      *dir = '\0';
   return NULL;
#endif
}

bool companion_core_action_run(companion_core_t *core, size_t i,
      const char *arg)
{
#ifdef HAVE_MENU
   size_t idx;
   const struct menu_row *item;
   rarch_setting_t *setting;
   const menu_file_list_cbs_t *cbs = companion_core_action_cbs(core, i, &idx);
   if (!cbs)
      return false;
   switch (companion_core_action_kind((enum msg_hash_enums)cbs->enum_idx))
   {
      case COMPANION_ACTION_INFO:
         return false;
      case COMPANION_ACTION_OPEN_FILE:
         if (!arg || !*arg)
            return false;
         if (cbs->enum_idx == MENU_ENUM_LABEL_REMAP_FILE_LOAD)
            return menu_remap_file_load(arg);
         return menu_override_file_load(arg);
      case COMPANION_ACTION_NAME:
         if (!arg || !*arg)
            return false;
         if (cbs->enum_idx == MENU_ENUM_LABEL_OVERRIDE_FILE_SAVE_AS)
            return menu_override_file_save_as(arg) == 1;
         if (cbs->enum_idx == MENU_ENUM_LABEL_REMAP_FILE_SAVE_AS)
            return menu_remap_file_save_as(arg) == 0;
         return menu_shader_preset_save_as(arg);
      case COMPANION_ACTION_RUN:
         break;
   }
   item = &core->actions[core->action_list]->list[idx];
   /* An action setting (Save Core Overrides) runs by the setting itself:
    * its list callback runs whatever setting the menu has selected */
   if (     (setting = menu_setting_find_enum((enum msg_hash_enums)cbs->enum_idx))
         && setting->type == ST_ACTION)
      return menu_action_handle_setting(setting, item->type,
            MENU_ACTION_OK, false) != -1;
   return cbs->action_ok && cbs->action_ok(item->path, item->label,
         item->type, idx, idx) == 0;
#else
   (void)core; (void)i; (void)arg;
   return false;
#endif
}

size_t companion_core_override_layer(companion_core_t *core, size_t i,
      const char **s)
{
   const char *p = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   const char *end;
   (void)core;
   if (s)
      *s = NULL;
   if (!p)
      return 0;
   /* config_load_override() joins the files it applied with '|' */
   for (; i && *p; i--)
   {
      if (!(p = strchr(p, '|')))
         return 0;
      p++;
   }
   if (!*p)
      return 0;
   end = strchr(p, '|');
   if (s)
      *s = p;
   return end ? (size_t)(end - p) : strlen(p);
}

/* menu_shader_get() is only compiled when a shader stack is; without
 * one the companions simply have no shader parameters to show. */
#if defined(HAVE_MENU) && (defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL))
#define COMPANION_HAVE_SHADERS 1
#include "../../menu/menu_shader.h"
#endif

static struct video_shader *companion_core_shader(void)
{
#ifdef COMPANION_HAVE_SHADERS
   return menu_shader_get();
#else
   return NULL;
#endif
}

size_t companion_core_shader_param_count(companion_core_t *core)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   return s ? s->num_parameters : 0;
}

const char *companion_core_shader_param_desc(companion_core_t *core, size_t i)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return "";
   return s->parameters[i].desc[0] ? s->parameters[i].desc : s->parameters[i].id;
}

bool companion_core_shader_param_range(companion_core_t *core, size_t i,
      float *min, float *max, float *step, float *initial)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return false;
   if (min)     *min     = s->parameters[i].minimum;
   if (max)     *max     = s->parameters[i].maximum;
   if (step)    *step    = s->parameters[i].step;
   if (initial) *initial = s->parameters[i].initial;
   return true;
}

float companion_core_shader_param_current(companion_core_t *core, size_t i)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return 0.0f;
   return video_shader_param_get(&s->parameters[i]);
}

/* As the menu does: the menu copy and the driver's own, which takes
 * it with one atomic store and no reload */
static void companion_core_shader_param_store(struct video_shader *s,
      size_t i, float v)
{
   video_shader_ctx_t live;
   video_shader_param_set(&s->parameters[i], v);
   s->flags |= SHDR_FLAG_MODIFIED;
   if (video_shader_driver_get_current_shader(&live) && live.data)
   {
      size_t j = i;
      if (     j >= live.data->num_parameters
            || !string_is_equal(live.data->parameters[j].id,
               s->parameters[i].id))
         for (j = 0; j < live.data->num_parameters; j++)
            if (string_is_equal(live.data->parameters[j].id,
                     s->parameters[i].id))
               break;
      video_shader_driver_set_parameter(live.data, (unsigned)j, v);
   }
}

void companion_core_shader_param_set(companion_core_t *core, size_t i, float v)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return;
   if (v < s->parameters[i].minimum) v = s->parameters[i].minimum;
   if (v > s->parameters[i].maximum) v = s->parameters[i].maximum;
   companion_core_shader_param_store(s, i, v);
}

void companion_core_shader_param_reset(companion_core_t *core, size_t i)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return;
   companion_core_shader_param_store(s, i, s->parameters[i].initial);
}

enum companion_shader_param_kind companion_core_shader_param_kind(
      companion_core_t *core, size_t i)
{
   const struct video_shader_parameter *p;
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || i >= s->num_parameters)
      return COMPANION_SHADER_PARAM_NONE;
   p = &s->parameters[i];
   if (p->minimum == p->maximum)
      return COMPANION_SHADER_PARAM_HEADING;
   if (p->minimum == 0.0f && p->maximum == p->minimum + p->step)
      return COMPANION_SHADER_PARAM_CHECK;
   if (p->step == (float)(long)p->step)
      return COMPANION_SHADER_PARAM_INT;
   return COMPANION_SHADER_PARAM_FLOAT;
}

/* The digits after the point a step takes */
static int companion_core_step_decimals(float step)
{
   int d;
   double scaled = step < 0.0f ? -step : step;
   if (scaled == 0.0)
      return 2;
   for (d = 0; d < 6; d++, scaled *= 10.0)
   {
      double r = scaled - (double)(long)(scaled + 0.5);
      if (r < 0.001 && r > -0.001)
         break;
   }
   return d;
}

void companion_core_shader_param_text(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   float min, max, step;
   int decimals = 0;
   if (     companion_core_shader_param_kind(core, i)
         != COMPANION_SHADER_PARAM_INT
         && companion_core_shader_param_range(core, i, &min, &max, &step,
            NULL))
      decimals = companion_core_step_decimals(step);
   snprintf(s, len, "%.*f", decimals,
         (double)companion_core_shader_param_current(core, i));
}

int companion_core_shader_param_pass(companion_core_t *core, size_t i)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   return (s && i < s->num_parameters) ? s->parameters[i].pass : -1;
}

unsigned companion_core_shader_param_slider(companion_core_t *core, size_t i)
{
   const struct video_shader_parameter *p;
   struct video_shader *s = companion_core_shader();
   double pos;
   (void)core;
   if (!s || i >= s->num_parameters
         || s->parameters[i].maximum == s->parameters[i].minimum)
      return 0;
   p   = &s->parameters[i];
   pos = ((double)video_shader_param_get(p) - p->minimum)
      * COMPANION_SHADER_SLIDER_MAX / ((double)p->maximum - p->minimum);
   if (pos < 0.0)
      pos = 0.0;
   if (pos > COMPANION_SHADER_SLIDER_MAX)
      pos = COMPANION_SHADER_SLIDER_MAX;
   return (unsigned)(pos + 0.5);
}

void companion_core_shader_param_set_slider(companion_core_t *core,
      size_t i, unsigned pos)
{
   const struct video_shader_parameter *p;
   struct video_shader *s = companion_core_shader();
   double v;
   if (!s || i >= s->num_parameters)
      return;
   p = &s->parameters[i];
   v = p->minimum + (double)pos * ((double)p->maximum - p->minimum)
      / COMPANION_SHADER_SLIDER_MAX;
   if (p->step > 0.0f)
   {
      double n = v / p->step;
      v = (double)(long)(n < 0.0 ? n - 0.5 : n + 0.5) * p->step;
   }
   companion_core_shader_param_set(core, i, (float)v);
}

void companion_core_shader_param_reset_pass(companion_core_t *core, int pass)
{
   size_t i;
   struct video_shader *s = companion_core_shader();
   for (i = 0; s && i < s->num_parameters; i++)
      if (pass < 0 || s->parameters[i].pass == pass)
         companion_core_shader_param_reset(core, i);
}

void companion_core_shader_pass_name(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   struct video_shader *shader = companion_core_shader();
   (void)core;
   if (!len)
      return;
   s[0] = '\0';
   if (!shader || i >= shader->passes)
      return;
   strlcpy(s, path_basename(shader->pass[i].source.path), len);
   path_remove_extension(s);
}

void companion_core_shader_title(companion_core_t *core, char *s, size_t len)
{
   const char *preset = companion_core_shader_path(core);
   if (*preset)
      snprintf(s, len, "%s: %s", msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_FILE_INFO),
            path_basename_nocompression(preset));
   else
      strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS), len);
}

static uint32_t companion_fnv(uint32_t hash, const void *data, size_t len)
{
   const uint8_t *b = (const uint8_t*)data;
   size_t i;
   for (i = 0; i < len; i++)
      hash = (hash ^ b[i]) * 16777619u;
   return hash;
}

static uint32_t companion_fnv_str(uint32_t hash, const char *s)
{
   if (s)
      hash = companion_fnv(hash, s, strlen(s));
   return (hash ^ 0xffu) * 16777619u;
}

uint32_t companion_core_shader_structure(companion_core_t *core)
{
   size_t i;
   uint32_t hash          = 2166136261u;
   struct video_shader *s = companion_core_shader();
   hash = companion_fnv_str(hash, companion_core_shader_path(core));
   if (!s)
      return hash;
   hash = companion_fnv(hash, &s->passes, sizeof(s->passes));
   for (i = 0; i < s->passes; i++)
      hash = companion_fnv_str(hash, s->pass[i].source.path);
   hash = companion_fnv(hash, &s->num_parameters, sizeof(s->num_parameters));
   for (i = 0; i < s->num_parameters; i++)
   {
      const struct video_shader_parameter *p = &s->parameters[i];
      hash = companion_fnv_str(hash, p->id);
      hash = companion_fnv_str(hash, p->desc);
      hash = companion_fnv(hash, &p->pass, sizeof(p->pass));
      hash = companion_fnv(hash, &p->minimum, sizeof(p->minimum));
      hash = companion_fnv(hash, &p->maximum, sizeof(p->maximum));
      hash = companion_fnv(hash, &p->step, sizeof(p->step));
   }
   return hash;
}

const char *companion_core_shader_path(companion_core_t *core)
{
#ifdef COMPANION_HAVE_SHADERS
   /* for a simple preset the shader's own path is its first pass */
   const char *s = video_shader_get_current_shader_preset();
   (void)core;
   return s ? s : "";
#else
   (void)core;
   return "";
#endif
}

void companion_core_shader_apply(companion_core_t *core)
{
   (void)core;
   command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
}

unsigned companion_core_shader_sim_res(companion_core_t *core,
      enum companion_sim_res which)
{
   settings_t *settings = config_get_ptr();
#ifdef HAVE_MENU
   if (which != COMPANION_SIM_RES_CURRENT)
   {
      const rarch_setting_t *w = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_WIDTH);
      const rarch_setting_t *h = menu_setting_find_enum(
            MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_HEIGHT);
      if (w && h)
      {
         if (which == COMPANION_SIM_RES_MIN)
            return VIDEO_SCALE_PACK((unsigned)w->aux.range.min, (unsigned)h->aux.range.min);
         if (which == COMPANION_SIM_RES_MAX)
            return VIDEO_SCALE_PACK((unsigned)w->aux.range.max, (unsigned)h->aux.range.max);
         return VIDEO_SCALE_PACK(w->data.number.initial.unsigned_integer,
               h->data.number.initial.unsigned_integer);
      }
   }
#endif
   (void)core;
   if (which == COMPANION_SIM_RES_MIN)
      return VIDEO_SCALE_PACK(1, 1);
   if (which == COMPANION_SIM_RES_MAX)
      return VIDEO_SCALE_PACK(VIDEO_SCALE_DIM_MAX, VIDEO_SCALE_DIM_MAX);
   return VIDEO_SCALE_PACK(
         settings->uints.video_shader_simulated_input_resolution_width,
         settings->uints.video_shader_simulated_input_resolution_height);
}

void companion_core_shader_sim_res_set(companion_core_t *core,
      unsigned dims)
{
   settings_t *settings = config_get_ptr();
   unsigned min         = companion_core_shader_sim_res(core,
         COMPANION_SIM_RES_MIN);
   unsigned max         = companion_core_shader_sim_res(core,
         COMPANION_SIM_RES_MAX);
   unsigned w           = VIDEO_SCALE_W(dims);
   unsigned h           = VIDEO_SCALE_H(dims);
   if (w < VIDEO_SCALE_W(min))
      w = VIDEO_SCALE_W(min);
   if (w > VIDEO_SCALE_W(max))
      w = VIDEO_SCALE_W(max);
   if (h < VIDEO_SCALE_H(min))
      h = VIDEO_SCALE_H(min);
   if (h > VIDEO_SCALE_H(max))
      h = VIDEO_SCALE_H(max);
   if (     w == settings->uints.video_shader_simulated_input_resolution_width
         && h == settings->uints.video_shader_simulated_input_resolution_height)
      return;
   configuration_set_uint(settings,
         settings->uints.video_shader_simulated_input_resolution_width, w);
   configuration_set_uint(settings,
         settings->uints.video_shader_simulated_input_resolution_height, h);
   /* One apply for both */
   command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
}

void companion_core_shader_preset_browse(companion_core_t *core,
      bool pass, char *dir, size_t dir_len, char *exts, size_t exts_len)
{
   size_t _len = 0;
   (void)core;
   if (dir && dir_len)
   {
      const char *last = NULL;
#ifdef COMPANION_HAVE_SHADERS
      if (pass)
         menu_driver_get_last_shader_pass_path(&last, NULL);
      else
         menu_driver_get_last_shader_preset_path(&last, NULL);
#endif
      strlcpy(dir, (last && *last) ? last
            : config_get_ptr()->paths.directory_video_shader, dir_len);
   }
   if (exts && exts_len)
   {
      gfx_ctx_flags_t flags;
      *exts       = '\0';
      flags.flags = 0;
      video_context_driver_get_flags(&flags);
      if (BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_CG))
         _len += strlcpy(exts + _len, pass ? "cg " : "cgp ", exts_len - _len);
      if (_len < exts_len && BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_GLSL))
         _len += strlcpy(exts + _len, pass ? "glsl " : "glslp ", exts_len - _len);
      if (_len < exts_len && BIT32_GET(flags.flags, GFX_CTX_FLAGS_SHADERS_SLANG))
         _len += strlcpy(exts + _len, pass ? "slang " : "slangp ", exts_len - _len);
      if (_len && _len < exts_len)
         exts[_len - 1] = '\0';
   }
}

size_t companion_core_shader_pass_count(companion_core_t *core)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   return s ? s->passes : 0;
}

bool companion_core_shader_pass(companion_core_t *core, size_t i,
      companion_shader_pass_t *pass)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || !pass || i >= s->passes)
      return false;
   pass->path   = s->pass[i].source.path;
   pass->filter = s->pass[i].filter;
   pass->scale  = (s->pass[i].fbo.flags & FBO_SCALE_FLAG_VALID)
      ? s->pass[i].fbo.scale_x : 0;
   return true;
}

const char *companion_core_shader_filter_label(unsigned filter)
{
   switch (filter)
   {
      case RARCH_FILTER_UNSPEC:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE);
      case RARCH_FILTER_LINEAR:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LINEAR);
      case RARCH_FILTER_NEAREST:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NEAREST);
      default:
         break;
   }
   return NULL;
}

/* Marks the menu copy changed and applies it, as Apply Changes does */
static bool companion_core_shader_changed(struct video_shader *s)
{
   s->flags |= SHDR_FLAG_MODIFIED;
   command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
   return true;
}

/* Parameters come from the passes' sources: found again after the
 * passes change, they keep the values they had, matched by id. The
 * ids are copied, the resolve rewrites them in place. */
static void companion_core_shader_reresolve(struct video_shader *s)
{
#ifdef COMPANION_HAVE_SHADERS
   struct companion_param_kept { char id[64]; float value; } *kept = NULL;
   unsigned i, j, n = s->num_parameters;
   if (n && (kept = (struct companion_param_kept*)malloc(n * sizeof(*kept))))
      for (i = 0; i < n; i++)
      {
         strlcpy(kept[i].id, s->parameters[i].id, sizeof(kept[i].id));
         kept[i].value = video_shader_param_get(&s->parameters[i]);
      }
   video_shader_resolve_parameters(s);
   for (i = 0; kept && i < s->num_parameters; i++)
      for (j = 0; j < n; j++)
         if (string_is_equal(kept[j].id, s->parameters[i].id))
         {
            video_shader_param_set(&s->parameters[i], kept[j].value);
            break;
         }
   free(kept);
#else
   /* video_shader_parse.c is a shader stack's; without one there is
    * no shader to come here with */
   (void)s;
#endif
}

bool companion_core_shader_pass_set(companion_core_t *core, size_t i,
      unsigned filter, unsigned scale)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (     !s || i >= s->passes || !companion_core_shader_filter_label(filter)
         || scale > COMPANION_SHADER_SCALE_MAX)
      return false;
   s->pass[i].filter      = filter;
   s->pass[i].fbo.scale_x = scale;
   s->pass[i].fbo.scale_y = scale;
   if (scale)
      s->pass[i].fbo.flags |=  FBO_SCALE_FLAG_VALID;
   else
      s->pass[i].fbo.flags &= ~FBO_SCALE_FLAG_VALID;
   return companion_core_shader_changed(s);
}

bool companion_core_shader_pass_move(companion_core_t *core, size_t i,
      bool up)
{
   struct video_shader_pass tmp;
   struct video_shader *s = companion_core_shader();
   size_t j               = up ? i - 1 : i + 1;
   (void)core;
   if (!s || i >= s->passes || (up && !i) || (!up && j >= s->passes))
      return false;
   tmp          = s->pass[i];
   s->pass[i]   = s->pass[j];
   s->pass[j]   = tmp;
   companion_core_shader_reresolve(s);
   return companion_core_shader_changed(s);
}

bool companion_core_shader_pass_remove(companion_core_t *core, size_t i)
{
   struct video_shader_pass gone;
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || !s->passes)
      return false;
   if (i == (size_t)-1)
      s->passes = 0;
   else
   {
      if (i >= s->passes)
         return false;
      /* the removed pass goes past the end, its sources still owned */
      gone = s->pass[i];
      memmove(&s->pass[i], &s->pass[i + 1],
            (s->passes - i - 1) * sizeof(s->pass[0]));
      s->pass[--s->passes] = gone;
   }
   return companion_core_shader_changed(s);
}

bool companion_core_shader_pass_add(companion_core_t *core, const char *path)
{
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || !path || !*path || s->passes >= GFX_MAX_SHADERS)
      return false;
   strlcpy(s->pass[s->passes].source.path, path,
         sizeof(s->pass[s->passes].source.path));
   s->passes++;
#ifdef COMPANION_HAVE_SHADERS
   menu_driver_set_last_shader_pass_path(path);
#endif
   companion_core_shader_reresolve(s);
   return companion_core_shader_changed(s);
}

bool companion_core_shader_preset_load(companion_core_t *core,
      const char *path, enum companion_shader_load mode)
{
#ifdef COMPANION_HAVE_SHADERS
   struct video_shader *s = companion_core_shader();
   (void)core;
   if (!s || !path || !*path)
      return false;
   menu_driver_set_last_shader_preset_path(path);
   if (mode == COMPANION_SHADER_LOAD)
      return menu_shader_manager_set_preset(s,
            video_shader_parse_type(path), path, true);
   return menu_shader_manager_append_preset(s, path,
         mode == COMPANION_SHADER_PREPEND);
#else
   (void)core; (void)path; (void)mode;
   return false;
#endif
}

/* --- hidden playlists ----------------------------------------------------- */

bool companion_core_playlist_is_hidden(companion_core_t *core, const char *path)
{
   settings_t *settings = config_get_ptr();
   const char *entry = settings->arrays.desktop_menu_hidden_playlists;
   const char *name;
   size_t name_len;
   (void)core;
   if (string_is_empty(path) || !*entry)
      return false;
   name     = path_basename(path);
   name_len = strlen(name);
   while (*entry)
   {
      size_t len = strcspn(entry, ",");
      if (len && len == name_len && !memcmp(entry, name, len))
         return true;
      entry += len;
      if (*entry)
         entry++;
   }
   return false;
}

void companion_core_playlist_set_hidden(companion_core_t *core,
      const char *path, bool hidden)
{
   settings_t *settings = config_get_ptr();
   char *setting = settings->arrays.desktop_menu_hidden_playlists;
   size_t capacity = sizeof(settings->arrays.desktop_menu_hidden_playlists);
   char *write = setting;
   const char *read = setting;
   const char *name;
   char *saved = NULL;
   size_t name_len;
   (void)core;
   if (string_is_empty(path))
      return;
   name = path_basename(path);
   /* Keep a name borrowed from the setting valid during compaction. */
   if ((uintptr_t)name - (uintptr_t)setting < capacity)
   {
      if (!(saved = strdup(name)))
         return;
      name = saved;
   }
   name_len = strlen(name);
   while (*read)
   {
      size_t len = strcspn(read, ",");
      const char *next = read + len;
      if (*next)
         next++;
      if (len && (len != name_len || memcmp(read, name, len)))
      {
         if (write != setting)
            *write++ = ',';
         if (write != read)
            memmove(write, read, len);
         write += len;
      }
      read = next;
   }
   if (hidden && (size_t)(write - setting) < capacity - 1)
   {
      if (write != setting)
         *write++ = ',';
      strlcpy(write, name, capacity - (size_t)(write - setting));
   }
   else
      *write = '\0';
   free(saved);
}

/* --- rename / add files / thumbnail install ------------------------------ */

bool companion_core_playlist_rename(companion_core_t *core,
      const char *path, const char *new_name, char *out_path, size_t len)
{
   settings_t *settings = config_get_ptr();
   char basedir[PATH_MAX_LENGTH], dir_playlist[PATH_MAX_LENGTH];
   char new_path[PATH_MAX_LENGTH];
   const char *ext;
   size_t l;
   if (!core || string_is_empty(path) || string_is_empty(new_name))
      return false;
   if (strchr(new_name, '/') || strchr(new_name, '\\'))
      return false;
   strlcpy(basedir, path, sizeof(basedir));
   path_basedir(basedir);
   strlcpy(dir_playlist, settings->paths.directory_playlist, sizeof(dir_playlist));
   fill_pathname_slash(dir_playlist, sizeof(dir_playlist));
   /* Special playlists (history etc.) live outside: not renamable. */
   if (!string_is_equal_case_insensitive(basedir, dir_playlist))
      return false;
   ext = path_get_extension(path);
   l   = strlcpy(new_path, basedir, sizeof(new_path));
   l  += strlcpy(new_path + l, new_name, sizeof(new_path) - l);
   if (ext && *ext && l + 1 < sizeof(new_path))
   {
      new_path[l++] = '.';
      strlcpy(new_path + l, ext, sizeof(new_path) - l);
   }
   if (path_is_valid(new_path))
      return false;                /* a playlist by that name exists */
   if (filestream_rename(path, new_path) != 0)
      return false;
   gfx_thumbnail_results_rename(path, new_path);
   if (out_path)
      strlcpy(out_path, new_path, len);
   companion_core_refresh_playlists(core);
   return true;
}

static bool companion_core_push_entry(playlist_t *playlist,
      playlist_dedup_t *dedup, const char *content_path, const char *label,
      const char *core_path, const char *core_name, const char *db_name);

struct companion_playlist_import
{
   playlist_t *pl;
   playlist_dedup_t *dedup;
   const char *db_name;
   const char *core_path;
   const char *core_name;
   size_t added;
   unsigned depth;
};

static bool companion_core_add_path(void *ctx, const char *path, bool is_dir)
{
   struct companion_playlist_import *scan = (struct companion_playlist_import*)ctx;
   /* Import follows filesystem directories, including Apple frameworks
    * which the directory listing presents as files. */
   (void)is_dir;
   if (path_is_directory(path))
   {
      if (scan->depth <= 32)
      {
         scan->depth++;
         dir_list_visit_children(path, false, companion_core_add_path, scan);
         scan->depth--;
      }
   }
   else if (path_is_valid(path))
   {
      char label[NAME_MAX_LENGTH];
      fill_pathname(label, path_basename(path), "", sizeof(label));
      if (companion_core_push_entry(scan->pl, scan->dedup, path, label,
               scan->core_path, scan->core_name, scan->db_name))
         scan->added++;
   }
   return true;
}

size_t companion_core_playlist_add_files(companion_core_t *core,
      const char *playlist_path, const char *const *paths, size_t n,
      const char *core_path, const char *core_name)
{
   struct companion_playlist_import scan = {0};
   char db_name[NAME_MAX_LENGTH];
   size_t i;
   if (!core || string_is_empty(playlist_path) || !paths || !n)
      return 0;
   if (string_is_equal(playlist_path, COMPANION_ALL_PLAYLISTS_TOKEN))
      return 0;
   scan.pl = companion_core_playlist_open_private(core, playlist_path);
   if (!scan.pl)
      return 0;
   strlcpy(db_name, path_basename(playlist_path), sizeof(db_name));
   scan.db_name = db_name;
   scan.core_path = core_path ? core_path : "DETECT";
   scan.core_name = core_name ? core_name : "DETECT";
   /* NULL on failure: every add then takes the full push */
   if ((scan.dedup = playlist_dedup_init()))
      playlist_dedup_seed_step(scan.dedup, scan.pl, NULL, NULL);
   for (i = 0; i < n; i++)
      if (paths[i] && *paths[i])
         companion_core_add_path(&scan, paths[i], false);
   playlist_dedup_free(scan.dedup);
   companion_core_playlist_release(core, scan.pl, true, scan.added > 0);
   if (scan.added && string_is_equal(companion_core_selected_playlist_path(core), playlist_path))
      companion_core_select_playlist_path(core, playlist_path); /* reload */
   return scan.added;
}

bool companion_core_thumbnail_install(companion_core_t *core,
      const char *db_name, const char *type, const char *label,
      const char *content_path, const char *image_path,
      char *out_path, size_t len)
{
   settings_t *settings = config_get_ptr();
   char dst[PATH_MAX_LENGTH];
   struct texture_image img;
   char *slash;
   uint32_t *bits = NULL;
   unsigned w, h;
   size_t _len;
   bool ok;
   if (!core || string_is_empty(image_path) || string_is_empty(db_name)
         || string_is_empty(type) || string_is_empty(label))
      return false;
   /* the repository path, which also names the directory */
   if (!companion_core_thumbnail_save_path(core, db_name, type, label,
            content_path, dst, sizeof(dst)))
      return false;
   /* The directory, cut from the path in place: a second path buffer
    * would pass 4 KiB. */
   if ((slash = find_last_slash(dst)))
   {
      char kept = slash[1];
      slash[1]  = '\0';
      ok        = path_is_directory(dst) || path_mkdir(dst);
      slash[1]  = kept;
      if (!ok)
         return false;
   }
   memset(&img, 0, sizeof(img));
   if (!image_texture_load(&img, image_path) || !img.pixels || !img.width || !img.height)
   {
      image_texture_free(&img);
      return false;
   }
   w = img.width;
   h = img.height;
   {
      unsigned max = settings->uints.desktop_menu_thumbnail_max_size;
      if (max && (w > max || h > max) && VIDEO_SCALE_FITS(w, h))
      {
         /* fit inside max x max, keep aspect */
         unsigned nw = w >= h ? max : (unsigned)((uint64_t)w * max / h);
         unsigned nh = h >= w ? max : (unsigned)((uint64_t)h * max / w);
         if (nw < 1) nw = 1;
         if (nh < 1) nh = 1;
         bits = companion_thumbs_scale(img.pixels, VIDEO_SCALE_PACK(w, h),
               VIDEO_SCALE_PACK(nw, nh), 0);
         w = nw;
         h = nh;
      }
   }
   /* to the name filestream_atomic_temp_name() makes, in place too */
   _len = strlen(dst);
   if ((ok = _len + sizeof(".tmp") <= sizeof(dst)))
   {
      memcpy(dst + _len, ".tmp", sizeof(".tmp"));
      ok        = rpng_save_image_argb(dst, bits ? bits : img.pixels, w, h,
            w * sizeof(uint32_t));
      dst[_len] = '\0';
      ok        = content_finish_tmp(dst, ok);
   }
   free(bits);
   image_texture_free(&img);
   if (ok && out_path)
      strlcpy(out_path, dst, len);
   return ok;
}

/* --- "All Playlists" aggregation ---------------------------------------- */

const char *companion_core_entry_playlist_path(companion_core_t *core,
      size_t i)
{
   if (!core)
      return NULL;
   if (core->all_mode)
   {
      /* The entry's own list; its conf path is the file it came from. */
      const struct companion_all_ref *r;
      if (i >= core->all_count)
         return NULL;
      r = &core->all_index[i];
      if (r->list >= core->all_n || !core->all_lists[r->list])
         return NULL;
      return playlist_get_conf_path(core->all_lists[r->list]);
   }
   return core->selected_path[0] ? core->selected_path : NULL;
}

size_t companion_core_entry_index_in_playlist(companion_core_t *core, size_t i)
{
   if (!core)
      return (size_t)-1;
   if (core->all_mode)
      return (i < core->all_count) ? core->all_index[i].idx : (size_t)-1;
   return i;
}

/* Take ownership of a parsed playlist and reference all its entries. */
static void companion_core_all_add(companion_core_t *core, playlist_t *pl)
{
   size_t n = playlist_size(pl), i;
   playlist_t **lists;
   struct companion_all_ref *index;

   lists = (playlist_t**)realloc(core->all_lists,
         (core->all_n + 1) * sizeof(*lists));
   if (!lists)
   {
      playlist_free(pl);
      return;
   }
   core->all_lists               = lists;
   core->all_lists[core->all_n]  = pl;

   index = (struct companion_all_ref*)realloc(core->all_index,
         (core->all_count + n) * sizeof(*index));
   if (!index)
   {
      core->all_n++; /* keep the list for freeing; entries just not shown */
      return;
   }
   core->all_index = index;
   for (i = 0; i < n; i++)
   {
      core->all_index[core->all_count].list = (uint32_t)core->all_n;
      core->all_index[core->all_count].idx  = (uint32_t)i;
      core->all_count++;
   }
   core->all_n++;
}

/* Start parsing the next playlist file; false when none is left. */
static bool companion_core_all_next(companion_core_t *core)
{
   playlist_config_t *cfg = &core->playlist_cfg;
   while (core->playlist_files && core->all_next < core->playlist_file_count)
   {
      const char *path = core->playlist_files[core->all_next++].path;
      companion_core_playlist_config_init(cfg, path);
      core->pending_parse = playlist_parse_begin(cfg);
      if (core->pending_parse)
         return true;
      /* allocation failure for this one: skip it */
   }
   return false;
}

/* qsort needs the lists to resolve a ref to its label; single-threaded. */
static companion_core_t *companion_all_sort_core;
static int companion_core_all_cmp(const void *a, const void *b)
{
   const struct companion_all_ref *ra = (const struct companion_all_ref*)a;
   const struct companion_all_ref *rb = (const struct companion_all_ref*)b;
   const struct playlist_entry *ea = NULL, *eb = NULL;
   const char *la, *lb;
   playlist_get_index(companion_all_sort_core->all_lists[ra->list], ra->idx, &ea);
   playlist_get_index(companion_all_sort_core->all_lists[rb->list], rb->idx, &eb);
   la = (ea && !string_is_empty(ea->label)) ? ea->label : (ea && ea->path ? ea->path : "");
   lb = (eb && !string_is_empty(eb->label)) ? eb->label : (eb && eb->path ? eb->path : "");
   return strcasecmp(la, lb);
}

/* All files parsed: sort by label like the Qt companion, apply the cap. */
static void companion_core_all_finish(companion_core_t *core)
{
   settings_t *settings = config_get_ptr();
   unsigned cap;
   if (core->all_count > 1)
   {
      companion_all_sort_core = core;
      qsort(core->all_index, core->all_count, sizeof(*core->all_index),
            companion_core_all_cmp);
      companion_all_sort_core = NULL;
   }
   /* Qt caps the list and grid views separately, 0 meaning no cap. The
    * model here is shared by both views, so a cap applies only when both
    * are set, and then the larger one. */
   {
      unsigned l = settings->uints.desktop_menu_all_playlists_list_max_count;
      unsigned g = settings->uints.desktop_menu_all_playlists_grid_max_count;
      cap = (l && g) ? (l > g ? l : g) : 0;
   }
   if (cap && core->all_count > cap)
      core->all_count = cap;
}

static void companion_core_push_match(const playlist_config_t *cfg,
      playlist_t *pl)
{
   settings_t *settings = config_get_ptr();
   task_push_pl_thumbnail_match(cfg, pl,
         settings->paths.directory_thumbnails,
         settings->paths.path_content_database,
         settings->bools.playlist_allow_non_png,
         settings->bools.playlist_thumbnail_other_regions);
   gfx_thumbnail_results_hold(cfg->path,
         GFX_THUMBNAIL_RESULTS_HOLD_COMPANION);
}

/* The shown playlists keep their thumbnail matches in the store. */
static void companion_core_push_matches(companion_core_t *core)
{
   size_t i;
   core->results_gen = gfx_thumbnail_results_generation();
   if (core->playlist)
      companion_core_push_match(playlist_get_config(core->playlist),
            core->playlist);
   for (i = 0; i < core->all_n; i++)
      if (core->all_lists[i])
         companion_core_push_match(playlist_get_config(core->all_lists[i]),
               core->all_lists[i]);
   /* Without its playlist, history and favorites only load their cache;
    * rows added since get their art when shown again. */
   for (i = 0; core->appended && i < core->appended->size; i++)
   {
      companion_core_playlist_config_init(&core->playlist_cfg,
            core->appended->rows[i].text);
      companion_core_push_match(&core->playlist_cfg, NULL);
   }
}

void companion_core_iterate(companion_core_t *core, unsigned budget_us)
{
   int ret;

   if (!core)
      return;
   if ((ret = (int)companion_cheats_changes()) && core->cb.on_cheats_changed)
      core->cb.on_cheats_changed(core->ud, (unsigned)ret);
   companion_core_browse_poll(core);
   if (core->delete_done && core->delete_done->size)
      companion_core_delete_tell(core);
   if (!core->pending_parse)
   {
      /* The store started over */
      if (core->results_gen != gfx_thumbnail_results_generation())
         companion_core_push_matches(core);
      return;
   }

   core->budget_end = cpu_features_get_time_usec() + (retro_time_t)budget_us;
   ret              = playlist_parse_step(core->pending_parse,
         companion_core_budget_cb, core);

   if (ret == 0)
      return; /* Budget exhausted; resume next iterate. */

   /* Finished (1) or failed (-1): playlist_parse_end() frees the
    * handle in either case and yields NULL on failure. */
   if (core->all_mode)
   {
      playlist_t *pl      = playlist_parse_end(core->pending_parse);
      core->pending_parse = NULL;
      if (pl)
         companion_core_all_add(core, pl);
      if (companion_core_all_next(core))
         return; /* another file started; keeps going next iterate */
      companion_core_all_finish(core);
   }
   else
   {
      core->playlist      = playlist_parse_end(core->pending_parse);
      core->pending_parse = NULL;
   }
   /* Those appended before were pushed under this generation */
   if (     core->all_mode
         || core->results_gen != gfx_thumbnail_results_generation())
      companion_core_push_matches(core);
   else if (core->playlist)
      companion_core_push_match(playlist_get_config(core->playlist),
            core->playlist);

   if (core->cb.on_playlist_changed)
      core->cb.on_playlist_changed(core->ud);
}

/* --- Playlist files -------------------------------------------------- */

void companion_core_refresh_playlists(companion_core_t *core)
{
   size_t i;
   settings_t *settings = config_get_ptr();
   const char *dir      = settings->paths.directory_playlist;

   if (!core)
      return;

   free(core->playlist_files);
   core->playlist_files      = NULL;
   core->playlist_file_count = 0;
   if (!string_is_empty(dir))
   {
      size_t count;
      dir_list_sorted_paths_t *paths = dir_list_sorted_paths_new(
            dir, "lpl", false, true, &count);
      if (paths && count && count <= SIZE_MAX / sizeof(*core->playlist_files))
      {
         size_t bytes = count * sizeof(*core->playlist_files);
         for (i = 0; i < count; i++)
         {
            const char *path = dir_list_sorted_path_at(paths, i);
            size_t row_bytes = strlen(path) + strlen(path_basename(path)) + 2;
            if (row_bytes > SIZE_MAX - bytes)
               break;
            bytes += row_bytes;
         }
         if (i == count && (core->playlist_files =
                  (struct companion_playlist_file*)malloc(bytes)))
         {
            char *out = (char*)(core->playlist_files + count);
            for (i = 0; i < count; i++)
            {
               const char *path = dir_list_sorted_path_at(paths, i);
               const char *base = path_basename(path);
               size_t path_len  = strlen(path) + 1;
               size_t name_len  = strlen(base) + 1;
               core->playlist_files[i].path = out;
               memcpy(out, path, path_len);
               out += path_len;
               core->playlist_files[i].name = out;
               memcpy(out, base, name_len);
               path_remove_extension(out);
               out += name_len;
            }
            core->playlist_file_count = count;
         }
      }
      dir_list_sorted_paths_free(paths);
   }

   /* The previously selected playlist may have moved or vanished;
    * keep its contents but drop the index so the UI reselects. */
   core->selected = COMPANION_NO_SELECTION;

   if (core->cb.on_playlists_changed)
      core->cb.on_playlists_changed(core->ud);
}

/* The special playlists that lead the list, in the Qt companion's order:
 * Favorites, History, Images, Music, Videos. Each is a real .lpl at a
 * configured path (unlike Qt's synthetic "All Playlists", which is not
 * a file and is left to the presentation). A path that is empty in the
 * config is skipped, so the count is not always five. */
static const char *companion_core_special_path(companion_core_t *core,
      size_t i)
{
   settings_t *settings = config_get_ptr();
   const char *paths[5];
   paths[0] = settings->paths.path_content_favorites;
   paths[1] = settings->paths.path_content_history;
   paths[2] = settings->paths.path_content_image_history;
   paths[3] = settings->paths.path_content_music_history;
   paths[4] = settings->paths.path_content_video_history;
   (void)core;
   if (i >= 5)
      return NULL;
   return string_is_empty(paths[i]) ? NULL : paths[i];
}

static enum msg_hash_enums companion_core_special_label(size_t i)
{
   switch (i)
   {
      case 0: return MENU_ENUM_LABEL_VALUE_FAVORITES_TAB;
      case 1: return MENU_ENUM_LABEL_VALUE_HISTORY_TAB;
      case 2: return MENU_ENUM_LABEL_VALUE_IMAGES_TAB;
      case 3: return MENU_ENUM_LABEL_VALUE_MUSIC_TAB;
      case 4: return MENU_ENUM_LABEL_VALUE_VIDEO_TAB;
      default: break;
   }
   return MSG_UNKNOWN;
}

/* How many of the five special playlists are configured (lead the list). */
static size_t companion_core_special_count(companion_core_t *core)
{
   size_t i, n = 0;
   for (i = 0; i < 5; i++)
      if (companion_core_special_path(core, i))
         n++;
   return n;
}

/* Map a public playlist index to (special i) or (file index), returning
 * whether it is special via *is_special. */
/* Public index 0 is "All Playlists"; specials and files follow. */
#define COMPANION_ALL_SLOT 1

/* Hidden rows are not in the listing at all - count, name and path all
 * run through this map, so every backend sees the same list and the
 * same indices (Qt hid rows in its own widget, which the natives have
 * no equivalent of). @hidden_only walks the hidden ones instead, for
 * the "Hidden Playlists" menu that puts them back. */
static bool companion_core_playlist_map_ex(companion_core_t *core, size_t idx,
      size_t *out, bool *is_special, bool hidden_only)
{
   size_t i, seen = 0;
   if (!hidden_only)
   {
      if (idx < COMPANION_ALL_SLOT)
         return false; /* callers handle the All slot before mapping */
      idx -= COMPANION_ALL_SLOT;
   }
   for (i = 0; i < 5; i++)
   {
      const char *p = companion_core_special_path(core, i);
      if (!p)
         continue;
      if (companion_core_playlist_is_hidden(core, p) != hidden_only)
         continue;
      if (seen == idx)
      {
         *is_special = true;
         *out        = i;
         return true;
      }
      seen++;
   }
   idx -= seen;
   if (core->playlist_files)
   {
      seen = 0;
      for (i = 0; i < core->playlist_file_count; i++)
      {
         if (companion_core_playlist_is_hidden(core,
                  core->playlist_files[i].path) != hidden_only)
            continue;
         if (seen == idx)
         {
            *is_special = false;
            *out        = i;
            return true;
         }
         seen++;
      }
   }
   return false;
}

static bool companion_core_playlist_map(companion_core_t *core, size_t idx,
      size_t *out, bool *is_special)
{
   return companion_core_playlist_map_ex(core, idx, out, is_special, false);
}

size_t companion_core_playlist_count(companion_core_t *core)
{
   size_t i, r, n = COMPANION_ALL_SLOT;
   bool special;
   if (!core)
      return 0;
   /* the visible rows, counted through the same map that names them */
   for (i = COMPANION_ALL_SLOT;
         companion_core_playlist_map(core, i, &r, &special); i++)
      n++;
   return n;
}

const char *companion_core_playlist_name(companion_core_t *core, size_t i)
{
   size_t r;
   bool special;
   if (!core)
      return NULL;
   if (i == 0)
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ALL_PLAYLISTS);
   if (!companion_core_playlist_map(core, i, &r, &special))
      return NULL;
   if (special)
      return msg_hash_to_str(companion_core_special_label(r));
   return core->playlist_files[r].name;
}

const char *companion_core_playlist_path(companion_core_t *core, size_t i)
{
   size_t r;
   bool special;
   if (!core)
      return NULL;
   if (i == 0)
      return COMPANION_ALL_PLAYLISTS_TOKEN;
   if (!companion_core_playlist_map(core, i, &r, &special))
      return NULL;
   if (special)
      return companion_core_special_path(core, r);
   return core->playlist_files[r].path;
}

/* --- Hidden playlists, new and delete ---------------------------------- */

size_t companion_core_hidden_count(companion_core_t *core)
{
   size_t i, r, n = 0;
   bool special;
   if (!core)
      return 0;
   for (i = 0; companion_core_playlist_map_ex(core, i, &r, &special, true); i++)
      n++;
   return n;
}

const char *companion_core_hidden_name(companion_core_t *core, size_t i)
{
   size_t r;
   bool special;
   if (!core || !companion_core_playlist_map_ex(core, i, &r, &special, true))
      return NULL;
   if (special)
      return msg_hash_to_str(companion_core_special_label(r));
   return core->playlist_files[r].name;
}

const char *companion_core_hidden_path(companion_core_t *core, size_t i)
{
   size_t r;
   bool special;
   if (!core || !companion_core_playlist_map_ex(core, i, &r, &special, true))
      return NULL;
   if (special)
      return companion_core_special_path(core, r);
   return core->playlist_files[r].path;
}

bool companion_core_playlist_new(companion_core_t *core, const char *name,
      char *out_path, size_t len)
{
   settings_t *settings = config_get_ptr();
   char path[PATH_MAX_LENGTH];
   RFILE *f;
   size_t l;
   if (!core || string_is_empty(name)
         || strchr(name, '/') || strchr(name, '\\'))
      return false;
   l  = strlcpy(path, settings->paths.directory_playlist, sizeof(path));
   if (!l)
      return false;
   fill_pathname_slash(path, sizeof(path));
   l  = strlen(path);
   l += strlcpy(path + l, name, sizeof(path) - l);
   if (l + STRLEN_CONST(".lpl") >= sizeof(path))
      return false;
   if (!string_is_equal_case_insensitive(path_get_extension(path), "lpl"))
      strlcpy(path + l, ".lpl", sizeof(path) - l);
   if (path_is_valid(path))
      return false;                 /* one by that name exists */
   /* an empty playlist file, in the format playlist.c reads back */
   if (!(f = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;
   filestream_printf(f,
         "{\n  \"version\": \"1.5\",\n  \"default_core_path\": \"\",\n"
         "  \"default_core_name\": \"\",\n  \"label_display_mode\": 0,\n"
         "  \"right_thumbnail_mode\": 0,\n  \"left_thumbnail_mode\": 0,\n"
         "  \"sort_mode\": 0,\n  \"items\": [\n  ]\n}\n");
   filestream_close(f);
   if (out_path)
      strlcpy(out_path, path, len);
   companion_core_refresh_playlists(core);
   return true;
}

bool companion_core_playlist_delete(companion_core_t *core, const char *path)
{
   char dir[PATH_MAX_LENGTH], dir_playlist[PATH_MAX_LENGTH];
   if (!core || string_is_empty(path))
      return false;
   if (string_is_equal(path, COMPANION_ALL_PLAYLISTS_TOKEN))
      return false;
   /* only files in the playlists directory, as Qt's delete does */
   strlcpy(dir, path, sizeof(dir));
   path_basedir(dir);
   strlcpy(dir_playlist, config_get_ptr()->paths.directory_playlist,
         sizeof(dir_playlist));
   fill_pathname_slash(dir_playlist, sizeof(dir_playlist));
   if (!string_is_equal_case_insensitive(dir, dir_playlist))
      return false;
   if (!path_is_valid(path) || filestream_delete(path) != 0)
      return false;
   gfx_thumbnail_results_forget(path);
   companion_core_playlist_set_hidden(core, path, false); /* forget it */
   companion_core_refresh_playlists(core);
   return true;
}

/* --- Selected playlist ----------------------------------------------- */

static bool companion_core_begin_playlist(companion_core_t *core,
      const char *path, size_t index, bool keep)
{
   playlist_config_t *cfg = &core->playlist_cfg;

   if (!keep)
      companion_core_clear_playlist(core);
   core->selected = index;
   /* @path may be the core's own selected_path (a backend reloading
    * the shown playlist hands companion_core_selected_playlist_path()
    * straight back in); a fortified strlcpy() traps on that overlap,
    * and the buffer already holds the path, so skip the copy. */
   if (path != core->selected_path)
      strlcpy(core->selected_path, path, sizeof(core->selected_path));

   if (string_is_equal(path, COMPANION_ALL_PLAYLISTS_TOKEN))
   {
      /* Every playlist file, one budgeted parse after another. */
      core->all_mode = true;
      core->all_next = 0;
      if (!companion_core_all_next(core) && core->cb.on_playlist_changed)
         core->cb.on_playlist_changed(core->ud); /* no files: empty */
      return true;
   }

   companion_core_playlist_config_init(cfg, path);
   core->pending_parse = playlist_parse_begin(cfg);

   /* The parse advances from companion_core_iterate(); a NULL handle
    * here is an allocation failure, reported as an empty playlist. */
   if (!core->pending_parse && core->cb.on_playlist_changed)
      core->cb.on_playlist_changed(core->ud);

   return true;
}

bool companion_core_select_playlist(companion_core_t *core, size_t i)
{
   const char *path = companion_core_playlist_path(core, i);
   if (!path)
      return false;
   return companion_core_begin_playlist(core, path, i, false);
}

static bool companion_core_select_path(companion_core_t *core,
      const char *path, bool keep)
{
   size_t i;
   size_t n = companion_core_playlist_count(core);
   for (i = 0; i < n; i++)
   {
      const char *p_i = companion_core_playlist_path(core, i);
      if (p_i && string_is_equal(path, p_i))
         return companion_core_begin_playlist(core, path, i, keep);
   }
   return companion_core_begin_playlist(core, path, COMPANION_NO_SELECTION,
         keep);
}

bool companion_core_select_playlist_path(companion_core_t *core,
      const char *path)
{
   if (!core || string_is_empty(path))
      return false;
   return companion_core_select_path(core, path, false);
}

/* The playlists listed before keep only their paths, held: pushed again
 * when the store starts over, released with the listing. */
bool companion_core_append_playlist_path(companion_core_t *core,
      const char *path)
{
   int attr;

   if (!core || string_is_empty(path))
      return false;
   if (     core->all_mode || core->pending_parse
         || string_is_equal(path, COMPANION_ALL_PLAYLISTS_TOKEN))
      return companion_core_select_path(core, path, false);
   if (core->playlist)
   {
      attr = 0;
      if (!core->appended)
         core->appended = companion_rows_new();
      if (     !core->appended
            || !companion_rows_append(core->appended,
               playlist_get_conf_path(core->playlist), attr))
         return companion_core_select_path(core, path, false);
      playlist_free(core->playlist);
      core->playlist = NULL;
   }
   return companion_core_select_path(core, path, true);
}

size_t companion_core_selected_playlist(companion_core_t *core)
{
   if (!core)
      return COMPANION_NO_SELECTION;
   return core->selected;
}

const char *companion_core_selected_playlist_path(companion_core_t *core)
{
   if (!core || (!core->playlist && !core->pending_parse))
      return "";
   return core->selected_path;
}

bool companion_core_playlist_loading(companion_core_t *core)
{
   return core && core->pending_parse;
}

size_t companion_core_entry_count(companion_core_t *core)
{
   if (!core)
      return 0;
   if (core->all_mode)
      return core->all_count;
   if (!core->playlist)
      return 0;
   return playlist_size(core->playlist);
}

const struct playlist_entry *companion_core_entry(companion_core_t *core,
      size_t i)
{
   const struct playlist_entry *entry = NULL;
   if (!core)
      return NULL;
   if (core->all_mode)
   {
      const struct companion_all_ref *r;
      if (i >= core->all_count)
         return NULL;
      r = &core->all_index[i];
      if (r->list >= core->all_n || !core->all_lists[r->list])
         return NULL;
      playlist_get_index(core->all_lists[r->list], r->idx, &entry);
      return entry;
   }
   if (!core->playlist || i >= playlist_size(core->playlist))
      return NULL;
   playlist_get_index(core->playlist, i, &entry);
   return entry;
}

/* --- Commands -------------------------------------------------------- */

bool companion_core_entry_needs_core(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   const char *core_path;
   const struct playlist_entry *entry = companion_core_entry(core, i);

   if (s && len)
      s[0] = '\0';
   if (!entry || string_is_empty(entry->path))
      return false;
   if (s && len)
      strlcpy(s, entry->path, len);

   core_path = entry->core_path;
   if (string_is_empty(core_path) || string_is_equal(core_path, "DETECT"))
      core_path = path_get(RARCH_PATH_CORE);
   return string_is_empty(core_path);
}

bool companion_core_request_load_entry(companion_core_t *core, size_t i)
{
   const char *core_path;
   const struct playlist_entry *entry = companion_core_entry(core, i);

   if (!entry || string_is_empty(entry->path))
      return false;

   /* "DETECT" (or no core) in a playlist means: use whatever core is
    * currently loaded, exactly as the menu does. */
   core_path = entry->core_path;
   if (string_is_empty(core_path) || string_is_equal(core_path, "DETECT"))
      core_path = path_get(RARCH_PATH_CORE);
   if (string_is_empty(core_path))
      return false;

   return companion_core_request_load_content(core, core_path,
         entry->path, entry->label, entry->db_name, entry->crc32);
}

bool companion_core_request_load_content(companion_core_t *core,
      const char *core_path, const char *content_path,
      const char *label, const char *db_name, const char *crc32)
{
   content_ctx_info_t content_info;
   char core_path_cached[PATH_MAX_LENGTH];
   char db_name_full[PATH_MAX_LENGTH];
   core_info_t *info = NULL;

   if (!core || string_is_empty(core_path) || string_is_empty(content_path))
      return false;
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(core_path))
      return false;
#endif
   /* Asked before the unload below, which would cancel the launch */
   if (task_content_session_load_pending())
      return false;

   /* Search for the specified core - ensures the path is sanitised. */
   if (core_info_find(core_path, &info) && !string_is_empty(info->path))
      core_path = info->path;

   /* CMD_EVENT_UNLOAD_CORE below frees the global core_info list, and
    * with it the string core_path may point into; keep a copy. */
   strlcpy(core_path_cached, core_path, sizeof(core_path_cached));

   db_name_full[0] = '\0';
   if (!string_is_empty(db_name))
   {
      /* Qt hands the name without its .lpl, Win32 and Cocoa with it;
       * a dot inside the name stays (Tiger - Game.com). */
      size_t _len = strlcpy(db_name_full, db_name, sizeof(db_name_full));
      if (     _len < sizeof(db_name_full)
            && !string_ends_with_size(db_name_full, ".lpl", _len,
               STRLEN_CONST(".lpl")))
         strlcpy_lit(db_name_full + _len, ".lpl",
               sizeof(db_name_full) - _len);
   }

   memset(&content_info, 0, sizeof(content_info));

   companion_core_unload_core(core);

   if (!task_push_load_content_with_new_core_from_companion_ui(
         core_path_cached, content_path, label,
         db_name_full[0] ? db_name_full : NULL, crc32,
         &content_info, NULL, NULL))
      return false;

#ifdef HAVE_MENU
   menu_driver_ctl(RARCH_MENU_CTL_SET_PENDING_QUICK_MENU, NULL);
#endif
   return true;
}

bool companion_core_start_core(companion_core_t *core)
{
   content_ctx_info_t content_info;
   if (!core)
      return false;
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(path_get(RARCH_PATH_CORE)))
      return false;
#endif
   memset(&content_info, 0, sizeof(content_info));
   return task_push_start_current_core(&content_info);
}

bool companion_core_load_core(companion_core_t *core, const char *path)
{
#ifdef HAVE_DYNAMIC
   content_ctx_info_t content_info;
   if (!core || string_is_empty(path))
      return false;
#ifdef HAVE_CORE_LOAD_CHECK
   if (task_content_warning_waits(path))
      return false;
#endif
   memset(&content_info, 0, sizeof(content_info));
   /* As the menu's Load Core: the probe loads the core's info */
   if (task_push_load_new_core(path, NULL, &content_info,
            CORE_TYPE_PLAIN, NULL, NULL))
      return true;
#ifdef HAVE_CORE_LOAD_CHECK
   task_content_park_core_load(path);
#endif
   return false;
#else
   (void)core;
   (void)path;
   return false;
#endif
}

bool companion_core_unload_core(companion_core_t *core)
{
   if (!core)
      return false;
#ifdef HAVE_MENU
   menu_state_get_ptr()->selection_ptr = 0;
#endif
   return command_event(CMD_EVENT_UNLOAD_CORE, NULL);
}

const char *companion_core_current_core_path(companion_core_t *core)
{
   const char *p = core ? path_get(RARCH_PATH_CORE) : NULL;
   return p ? p : "";
}

size_t companion_core_playlist_default_core(companion_core_t *core,
      const char *name, char *s, size_t len)
{
   size_t _len;
   char playlist_path[PATH_MAX_LENGTH];
   settings_t *settings  = config_get_ptr();
   playlist_t *playlist  = NULL;
   bool owned            = false;
   const char *def       = NULL;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || string_is_empty(name))
      return 0;

   _len = fill_pathname_join_special(playlist_path,
         settings->paths.directory_playlist, name, sizeof(playlist_path));
   strlcpy_lit(playlist_path + _len, ".lpl", sizeof(playlist_path) - _len);

   playlist = companion_core_playlist_open(core, playlist_path, &owned);
   if (!playlist)
      return 0;

   def = playlist_get_default_core_path(playlist);
   if (!string_is_empty(def) && !string_is_equal(def, "DETECT"))
      strlcpy(s, def, len);

   companion_core_playlist_release(core, playlist, owned, false);
   return strlen(s);
}

/* --- Scan -------------------------------------------------------------- */

#ifdef HAVE_LIBRETRODB
static void companion_core_scan_finished(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   companion_core_t *core = companion_core_scan_owner;

   (void)task;
   (void)task_data;
   (void)user_data;
   (void)err;

#ifdef HAVE_MENU
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      if (menu_st->driver_ctx && menu_st->driver_ctx->environ_cb)
         menu_st->driver_ctx->environ_cb(MENU_ENVIRON_RESET_HORIZONTAL_LIST,
               NULL, menu_st->userdata);
   }
#endif

   if (core && core->cb.on_scan_finished)
      core->cb.on_scan_finished(core->ud);
}
#endif

const char *companion_core_scan_refusal(void)
{
#ifdef HAVE_LIBRETRODB
   if (task_dbscan_chain_is_running())
      return msg_hash_to_str(MSG_MANUAL_CONTENT_SCAN_ALREADY_RUNNING);
#endif
   return "Scanning is not available in this build.";
}

bool companion_core_request_scan(companion_core_t *core, const char *path)
{
#ifdef HAVE_LIBRETRODB
   if (!core || string_is_empty(path))
      return false;

   companion_core_scan_owner = core;
   return task_push_dbscan(path, companion_core_scan_finished, NULL);
#else
   (void)core;
   (void)path;
   return false;
#endif
}

/* --- Companion settings (retroarch.cfg) -------------------------------- */

bool companion_core_pref_icon_view(companion_core_t *core)
{
   return core && config_get_ptr()->uints.desktop_menu_view_type == 1;
}

void companion_core_pref_set_icon_view(companion_core_t *core, bool icons)
{
   if (core)
      config_get_ptr()->uints.desktop_menu_view_type = icons ? 1 : 0;
}

const char *companion_core_pref_thumbnail_subdir(companion_core_t *core)
{
   if (!core)
      return COMPANION_THUMB_BOXART;
   switch (config_get_ptr()->uints.desktop_menu_thumbnail_type)
   {
      case 1:  return COMPANION_THUMB_SCREENSHOT;
      case 2:  return COMPANION_THUMB_TITLE;
      case 3:  return COMPANION_THUMB_LOGO;
      default: break;
   }
   return COMPANION_THUMB_BOXART;
}

const char *companion_core_pref_initial_playlist(companion_core_t *core)
{
   const char *p = core ? config_get_ptr()->paths.desktop_menu_initial_playlist : NULL;
   return p ? p : "";
}

bool companion_core_pref_suggest_loaded_core_first(companion_core_t *core)
{
   return core && config_get_ptr()->bools.desktop_menu_suggest_loaded_core_first;
}

int companion_core_pref_last_tab(companion_core_t *core)
{
   settings_t *settings = config_get_ptr();
   if (!core || !settings->bools.desktop_menu_save_last_tab)
      return -1;
   return settings->uints.desktop_menu_last_tab == 1 ? 1 : 0;
}

void companion_core_pref_set_last_tab(companion_core_t *core, int tab)
{
   settings_t *settings = config_get_ptr();
   if (core && settings->bools.desktop_menu_save_last_tab)
      settings->uints.desktop_menu_last_tab = (tab == 1) ? 1 : 0;
}

unsigned companion_core_pref_icon_view_zoom(companion_core_t *core)
{
   unsigned z = core ? config_get_ptr()->uints.desktop_menu_icon_view_zoom : 50;
   return z > 100 ? 100 : z;
}

void companion_core_pref_set_icon_view_zoom(companion_core_t *core, unsigned z)
{
   if (core)
      config_get_ptr()->uints.desktop_menu_icon_view_zoom = z > 100 ? 100 : z;
}

unsigned companion_core_pref_thumbnail_type(companion_core_t *core)
{
   unsigned t = core ? config_get_ptr()->uints.desktop_menu_thumbnail_type : 0;
   return t > 3 ? 0 : t;
}

void companion_core_pref_set_thumbnail_type(companion_core_t *core, unsigned t)
{
   if (core)
      config_get_ptr()->uints.desktop_menu_thumbnail_type = t > 3 ? 0 : t;
}

/* --- Playlist icons ---------------------------------------------------- */

#define COMPANION_ICON_DIR "xmb/dot-art/png"

size_t companion_core_folder_icon_path(companion_core_t *core,
      char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || string_is_empty(settings->paths.directory_assets))
      return 0;
   fill_pathname_join_special(s, settings->paths.directory_assets,
         COMPANION_ICON_DIR, len);
   fill_pathname_join_special(s, s, "folder.png", len);
   return path_is_valid(s) ? strlen(s) : 0;
}

size_t companion_core_playlist_icon_path(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   const char *name;
   size_t _len;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || string_is_empty(settings->paths.directory_assets))
      return 0;

   fill_pathname_join_special(s, settings->paths.directory_assets,
         COMPANION_ICON_DIR, len);

   /* <name>.png for a system playlist; the specials have no asset of
    * their own and take the folder. */
   name = companion_core_playlist_name(core, i);
   if (name && i >= COMPANION_ALL_SLOT + companion_core_special_count(core))
   {
      char tmp[PATH_MAX_LENGTH];
      _len = fill_pathname_join_special(tmp, s, name, sizeof(tmp));
      strlcpy(tmp + _len, ".png", sizeof(tmp) - _len);
      if (path_is_valid(tmp))
         return strlcpy(s, tmp, len);
   }

   _len = fill_pathname_join_special(s, s, "folder.png", len);
   return path_is_valid(s) ? _len : 0;
}

/* --- Thumbnails -------------------------------------------------------- */

size_t companion_core_thumbnail_dir(companion_core_t *core,
      const char *db_name, const char *subdir, char *s, size_t len)
{
   settings_t *settings = config_get_ptr();

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || !db_name || !subdir)
      return 0;

   fill_pathname_join_special(s,
         settings->paths.directory_thumbnails, db_name, len);
   return fill_pathname_join_special(s, s, subdir, len);
}

/* Keep the directory and its separator in place across probes. */
static size_t companion_core_thumbnail_png(char *s, size_t len,
      size_t dir_len, const char *name, size_t name_len)
{
   if (dir_len >= len || name_len + sizeof(FILE_PATH_PNG_EXTENSION) > len - dir_len)
   {
      s[0] = '\0';
      return 0;
   }
   memcpy(s + dir_len, name, name_len);
   memcpy(s + dir_len + name_len, FILE_PATH_PNG_EXTENSION,
         sizeof(FILE_PATH_PNG_EXTENSION));
   return dir_len + name_len + sizeof(FILE_PATH_PNG_EXTENSION) - 1;
}

static size_t companion_core_thumbnail_probe(char *s, size_t len,
      size_t dir_len, const char *name, size_t name_len)
{
   size_t i, _len = dir_len + name_len;
   if (_len >= len)
      return 0;
   memcpy(s + dir_len, name, name_len);
   for (i = 0; gfx_thumbnail_image_exts[i].len; i++)
   {
      size_t suffix_len = gfx_thumbnail_image_exts[i].len;
      if (_len + suffix_len >= len)
         continue;
      memcpy(s + _len, gfx_thumbnail_image_exts[i].suffix, suffix_len + 1);
      if (path_is_valid(s))
         return _len + suffix_len;
   }
   return 0;
}

/* Front ends may pass the path or file name as a missing label.
 * For an explicit label, lend the basename until a local miss. */
static const char *companion_core_thumbnail_key(const char *label,
      const char *content_path, char *stem, size_t capacity,
      size_t *stem_len, const char **fallback)
{
   if (fallback)
      *fallback = NULL;
   if (!string_is_empty(content_path))
   {
      const char *base = path_basename(content_path);
      if (!*label || string_is_equal(label, content_path)
            || string_is_equal(label, base))
      {
         size_t written = fill_pathname(stem, base, "", capacity);
         if (stem_len)
            *stem_len = written;
         if (written)
            return stem;
      }
      else if (fallback)
         *fallback = base;
   }
   return label;
}

size_t companion_core_thumbnail_save_path(companion_core_t *core,
      const char *db_name, const char *subdir, const char *label,
      const char *content_path, char *s, size_t len)
{
   char name[NAME_MAX_LENGTH];
   const char *key;
   size_t dir_len, name_len = 0;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || !label)
      return 0;

   key = companion_core_thumbnail_key(label, content_path,
         name, sizeof(name), &name_len, NULL);
   if (key == name)
      gfx_thumbnail_scrub_name_in_place(name);
   else
      key = gfx_thumbnail_name_span(key, name, sizeof(name), &name_len);
   companion_core_thumbnail_dir(core, db_name, subdir, s, len);
   dir_len = *s ? fill_pathname_slash(s, len) : 0;
   return companion_core_thumbnail_png(s, len, dir_len, key, name_len);
}

size_t companion_core_entry_thumbnail_system(companion_core_t *core,
      size_t i, char *s, size_t len)
{
   playlist_t *playlist               = NULL;
   const char *db_name;
   size_t written;
   const struct playlist_entry *entry = NULL;
   size_t idx                         = i;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core)
      return 0;
   if (core->all_mode)
   {
      if (i >= core->all_count || core->all_index[i].list >= core->all_n)
         return 0;
      playlist = core->all_lists[core->all_index[i].list];
      idx      = core->all_index[i].idx;
   }
   else
      playlist = core->playlist;
   playlist_get_index(playlist, idx, &entry);
   if (!entry)
      return 0;
   db_name = entry->db_name;
   if (string_is_empty(db_name))
      playlist_get_db_name(playlist, idx, &db_name);
   written = gfx_thumbnail_system_name(s, len, db_name);
   /* History and favourites, a core naming no database: the content's
    * folder, as the menu and the thumbnail task have it */
   if (!written && string_is_empty(entry->db_name) && !string_is_empty(entry->path))
      written = fill_pathname_parent_dir_name(s, entry->path, len);
   /* MAME normalization can report the untruncated source length. */
   return written < len ? written : len - 1;
}

size_t companion_core_thumbnail_path(companion_core_t *core,
      const char *db_name, const char *subdir, const char *label,
      const char *content_path, char *s, size_t len)
{
   char name[NAME_MAX_LENGTH];
   char stem[NAME_MAX_LENGTH];
   const char *key;
   const char *filename;
   const char *match;
   const char *fallback;
   size_t _len, dir_len, name_len;
   bool allow_non_png;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || !label)
      return 0;

   /* Image content is its own thumbnail. */
   if (     !string_is_empty(content_path)
         && image_texture_get_type(content_path) != IMAGE_TYPE_NONE)
      return strlcpy(s, content_path, len);

   /* Label, file name, then the match the thumbnail task stored */
   dir_len = companion_core_thumbnail_dir(core, db_name, subdir, s, len);
   if (dir_len >= len)
   {
      s[0] = '\0';
      return 0;
   }
   if (dir_len)
      dir_len = fill_pathname_slash(s, len);
   key = companion_core_thumbnail_key(label, content_path,
         stem, sizeof(stem), NULL, &fallback);
   filename = gfx_thumbnail_name_span(key, name, sizeof(name), &name_len);
   if ((_len = companion_core_thumbnail_probe(s, len, dir_len, filename, name_len)))
      return _len;
   if (fallback)
   {
      size_t stem_len = fill_pathname(stem, fallback, "", sizeof(stem));
      gfx_thumbnail_scrub_name_in_place(stem);
      if (     stem_len
            && (stem_len != name_len || memcmp(stem, filename, name_len))
            && (_len = companion_core_thumbnail_probe(s, len, dir_len,
                  stem, stem_len)))
         return _len;
   }
   /* Scrubbing preserves byte count. Only the results lookup needs
    * a clipped, unscrubbed key. The stem buffer is free after probing. */
   if (key != stem && name_len == sizeof(name) - 1 && key[name_len])
   {
      memcpy(stem, key, name_len);
      stem[name_len] = '\0';
      key = stem;
   }
   allow_non_png = config_get_ptr()->bools.playlist_allow_non_png;
   if (     (match = gfx_thumbnail_results_lookup(
               content_path ? content_path : "", key, db_name,
               gfx_thumbnail_result_type_of(subdir), allow_non_png))
         && gfx_thumbnail_name_allowed(match, allow_non_png))
   {
      _len = dir_len + strlcpy(s + dir_len, match, len - dir_len);
      if (_len < len && path_is_valid(s))
         return _len;
   }

   return companion_core_thumbnail_png(s, len, dir_len, filename, name_len);
}

/* --- Running core ------------------------------------------------------ */

const char *companion_core_current_core_name(companion_core_t *core)
{
   const char *s = core ? runloop_state_get_ptr()->system.info.library_name : NULL;
   return s ? s : "";
}

const char *companion_core_current_core_version(companion_core_t *core)
{
   const char *s = core ? runloop_state_get_ptr()->system.info.library_version : NULL;
   return s ? s : "";
}

bool companion_core_current_core_supports_no_content(companion_core_t *core)
{
   return core && runloop_state_get_ptr()->system.load_no_content;
}

/* --- "Launch with" candidates ------------------------------------------ */

static bool companion_core_launch_option_present(
      const companion_launch_option_t *opts, size_t n,
      const char *path, const char *name, const char *display_name,
      const char *file_id)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      if (!string_is_empty(path) && string_is_equal(opts[i].path, path))
         return true;
      if (!string_is_empty(name) && string_is_equal(opts[i].name, name))
         return true;
      if (!string_is_empty(display_name)
            && string_is_equal(opts[i].name, display_name))
         return true;
      /* Same core file under another directory / suffix. */
      if (!string_is_empty(file_id)
            && string_starts_with(path_basename(opts[i].path), file_id))
         return true;
   }
   return false;
}

static void companion_core_launch_option_set(companion_launch_option_t *o,
      const char *name, const char *path,
      enum companion_launch_selection sel)
{
   strlcpy(o->name, name ? name : "", sizeof(o->name));
   strlcpy(o->path, path ? path : "", sizeof(o->path));
   o->selection = sel;
}

size_t companion_core_launch_options(companion_core_t *core,
      const char *entry_core_path, const char *entry_core_name,
      const char *playlist_name, bool suggest_loaded_first,
      companion_launch_option_t *out, size_t max)
{
   size_t n = 0;
   char default_core[PATH_MAX_LENGTH];

   if (!core || !out || !max)
      return 0;

   /* The running core first, when asked for and one is loaded. */
   if (suggest_loaded_first)
   {
      const char *cur = companion_core_current_core_name(core);
      if (!string_is_empty(cur) && n < max)
         companion_core_launch_option_set(&out[n++], cur,
               path_get(RARCH_PATH_CORE), COMPANION_LAUNCH_CURRENT);
   }

   /* The entry's own core. */
   if (     !string_is_empty(entry_core_name)
         && !string_is_equal(entry_core_name, "DETECT")
         && n < max
         && !companion_core_launch_option_present(out, n,
               entry_core_path, entry_core_name, NULL, NULL))
      companion_core_launch_option_set(&out[n++], entry_core_name,
            entry_core_path, COMPANION_LAUNCH_PLAYLIST_SAVED);

   /* The playlist's default core. */
   if (     !string_is_empty(playlist_name)
         && companion_core_playlist_default_core(core, playlist_name,
               default_core, sizeof(default_core)))
   {
      core_info_t *info = NULL;
      if (     core_info_find(default_core, &info) && info
            && n < max
            && !companion_core_launch_option_present(out, n,
                  info->path, info->core_name, info->display_name,
                  info->core_file_id.str))
         companion_core_launch_option_set(&out[n++], info->core_name,
               info->path, COMPANION_LAUNCH_PLAYLIST_DEFAULT);
   }

   return n;
}

/* --- Core information panel -------------------------------------------- */

/* Append a single (key, value) row.  status applies to value->type. */
static void cc_info_append_row(
      struct companion_rows *keys,
      struct companion_rows *values,
      const char *key, const char *value,
      enum companion_core_info_row_status status)
{
   int attr;
   attr = 0;
   if (!companion_rows_append(keys, key ? key : "", attr))
      return;
   attr = (int)status;
   if (!companion_rows_append(values, value ? value : "", attr))
      keys->size--;
}

/* Append a row whose key is "<msg_hash>:" and whose value is plain. */
static void cc_info_append_kv(
      struct companion_rows *keys,
      struct companion_rows *values,
      enum msg_hash_enums label_enum, const char *value)
{
   char key[256];
   size_t _len = strlcpy(key, msg_hash_to_str(label_enum), sizeof(key));
   strlcpy_lit(key + _len, ":", sizeof(key) - _len);
   cc_info_append_row(keys, values, key, value,
         COMPANION_CORE_INFO_ROW_NORMAL);
}

/* Append a row built from a list of strings joined by ", ". */
static void cc_info_append_joined(
      struct companion_rows *keys,
      struct companion_rows *values,
      enum msg_hash_enums label_enum,
      const char *src)
{
   char buf[NAME_MAX_LENGTH * 4];
   core_info_format_list(buf, sizeof(buf), src);
   cc_info_append_kv(keys, values, label_enum, buf);
}

/* Collect a list of human-readable rows describing the currently-selected
 * core. Output: two parallel row lists. values->rows[i].type holds
 * a qt_core_info_row_status for that row.
 *
 * Returns false if no core is selected or its info isn't loaded; in that
 * case a single row with the "no info available" message is appended. */
bool companion_core_core_info_rows(
      const char *current_core_path,
      struct companion_rows *keys,
      struct companion_rows *values)
{
   size_t i;
   core_info_t *core_info = NULL;

   core_info_find(current_core_path, &core_info);

   if (    !current_core_path
        || !*current_core_path
        || !core_info
        || !(core_info->flags & CORE_INFO_FLAG_HAS_INFO))
   {
      cc_info_append_row(keys, values,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE_INFORMATION_AVAILABLE),
            "", COMPANION_CORE_INFO_ROW_NORMAL);
      return false;
   }

   if (core_info->core_name)
      cc_info_append_kv(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_CORE_NAME, core_info->core_name);
   if (core_info->display_name)
      cc_info_append_kv(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_CORE_LABEL, core_info->display_name);
   if (core_info->systemname)
      cc_info_append_kv(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_SYSTEM_NAME, core_info->systemname);
   if (core_info->system_manufacturer)
      cc_info_append_kv(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_SYSTEM_MANUFACTURER,
            core_info->system_manufacturer);

   if (core_info->categories)
      cc_info_append_joined(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_CATEGORIES,
            core_info->categories);
   if (core_info->authors)
      cc_info_append_joined(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_AUTHORS,
            core_info->authors);
   if (core_info->permissions)
      cc_info_append_joined(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_PERMISSIONS,
            core_info->permissions);
   if (core_info->licenses)
      cc_info_append_joined(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_LICENSES,
            core_info->licenses);
   if (core_info->supported_extensions)
      cc_info_append_joined(keys, values,
            MENU_ENUM_LABEL_VALUE_CORE_INFO_SUPPORTED_EXTENSIONS,
            core_info->supported_extensions);

   if (core_info->firmware_count > 0)
   {
      char tmp_path[PATH_MAX_LENGTH];
      core_info_ctx_firmware_t firmware_info;
      bool update_missing_firmware    = false;
      settings_t *settings            = config_get_ptr();
      uint8_t flags                   = content_get_flags();
      bool systemfiles_in_content_dir = settings->bools.systemfiles_in_content_dir;
      bool content_is_inited          = flags & CONTENT_ST_FLAG_IS_INITED;

      firmware_info.path              = core_info->path;

      if (systemfiles_in_content_dir && content_is_inited)
      {
         fill_pathname_basedir(tmp_path,
               path_get(RARCH_PATH_CONTENT),
               sizeof(tmp_path));
         if (!*tmp_path)
            firmware_info.directory.system = settings->paths.directory_system;
         else
         {
            size_t _len = strlen(tmp_path);
            if (     string_count_occurrences_single_character(tmp_path, PATH_DEFAULT_SLASH_C()) > 1
                  && tmp_path[_len - 1] == PATH_DEFAULT_SLASH_C())
                     tmp_path[_len - 1] = '\0';
            firmware_info.directory.system = tmp_path;
         }
      }
      else
         firmware_info.directory.system = settings->paths.directory_system;

      update_missing_firmware = core_info_list_update_missing_firmware(&firmware_info);

      if (update_missing_firmware)
      {
         char firmware_label[256];
         char tmp[PATH_MAX_LENGTH];
         size_t _len = strlcpy(firmware_label,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_FIRMWARE),
               sizeof(firmware_label));
         strlcpy_lit(firmware_label + _len, ":",
               sizeof(firmware_label) - _len);

         cc_info_append_row(keys, values,
               firmware_label, "", COMPANION_CORE_INFO_ROW_FIRMWARE_NOTE);

         if (systemfiles_in_content_dir)
            cc_info_append_row(keys, values,
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_FIRMWARE_IN_CONTENT_DIRECTORY),
                  "", COMPANION_CORE_INFO_ROW_FIRMWARE_NOTE);

         snprintf(tmp, sizeof(tmp),
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_FIRMWARE_PATH),
               firmware_info.directory.system);
         cc_info_append_row(keys, values,
               tmp, "", COMPANION_CORE_INFO_ROW_FIRMWARE_NOTE);

         for (i = 0; i < core_info->firmware_count; i++)
         {
            char lbl_txt[256];
            const char *val_txt          = NULL;
            bool missing                 = false;
            enum companion_core_info_row_status status;
            size_t lbl_len               = 0;

            if (!core_info->firmware[i].desc)
               continue;

            lbl_len = strlcpy_lit(lbl_txt, "(!) ", sizeof(lbl_txt));

            if (core_info->firmware[i].missing)
            {
               missing = true;
               if (core_info->firmware[i].optional)
                  strlcpy(lbl_txt + lbl_len,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_OPTIONAL),
                        sizeof(lbl_txt) - lbl_len);
               else
                  strlcpy(lbl_txt + lbl_len,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MISSING_REQUIRED),
                        sizeof(lbl_txt) - lbl_len);
            }
            else
            {
               if (core_info->firmware[i].optional)
                  strlcpy(lbl_txt + lbl_len,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_OPTIONAL),
                        sizeof(lbl_txt) - lbl_len);
               else
                  strlcpy(lbl_txt + lbl_len,
                        msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PRESENT_REQUIRED),
                        sizeof(lbl_txt) - lbl_len);
            }

            val_txt = core_info->firmware[i].desc
                  ? core_info->firmware[i].desc
                  : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_RDB_ENTRY_NAME);
            status  = missing
                  ? COMPANION_CORE_INFO_ROW_FIRMWARE_MISSING
                  : COMPANION_CORE_INFO_ROW_FIRMWARE_PRESENT;
            cc_info_append_row(keys, values,
                  lbl_txt, val_txt, status);
         }
      }
   }

   if (core_info->notes_size)
   {
      const char *note = NULL;
      while ((note = core_info_next_note(core_info, note)))
         cc_info_append_row(keys, values,
               "", note,
               COMPANION_CORE_INFO_ROW_NOTE_NO_KEY);
   }

   return true;
}

/* --- Installed cores --------------------------------------------------- */

static const core_info_t *companion_core_installed_core(size_t i)
{
   core_info_list_t *list = NULL;
   if (!core_info_get_list(&list) || !list || i >= list->count)
      return NULL;
   return &list->list[i];
}

size_t companion_core_installed_core_count(companion_core_t *core)
{
   core_info_list_t *list = NULL;
   if (!core || !core_info_get_list(&list) || !list)
      return 0;
   return list->count;
}

const char *companion_core_installed_core_path(companion_core_t *core,
      size_t i)
{
   const core_info_t *info = core ? companion_core_installed_core(i) : NULL;
   return info ? info->path : NULL;
}

const char *companion_core_installed_core_name(companion_core_t *core,
      size_t i)
{
   const core_info_t *info = core ? companion_core_installed_core(i) : NULL;
   if (!info)
      return NULL;
   if (!string_is_empty(info->display_name))
      return info->display_name;
   if (!string_is_empty(info->core_name))
      return info->core_name;
   return path_basename(info->path);
}

const char *companion_core_installed_core_version(companion_core_t *core,
      size_t i)
{
   const core_info_t *info = core ? companion_core_installed_core(i) : NULL;
   return (info && info->display_version) ? info->display_version : "";
}

size_t companion_core_installed_cores_supporting(companion_core_t *core,
      const char *content_path)
{
   core_info_list_t *list       = NULL;
   const core_info_t *supported = NULL;
   size_t n                     = 0;

   if (!core || !core_info_get_list(&list) || !list)
      return 0;
   if (string_is_empty(content_path))
      return list->count;

   core_info_list_get_supported_cores(list, content_path, &supported, &n);
   return n;
}

/* --- Playlist editing -------------------------------------------------- */

playlist_t *companion_core_playlist_open(companion_core_t *core,
      const char *path, bool *owned)
{
   playlist_config_t *cfg = &core->playlist_cfg;
   playlist_t *cached = playlist_get_cached();

   if (owned)
      *owned = false;
   /* The All Playlists token is not a file; an edit must name the
    * entry's own playlist (companion_core_entry_playlist_path). */
   if (!core || string_is_empty(path)
         || string_is_equal(path, COMPANION_ALL_PLAYLISTS_TOKEN))
      return NULL;

   /* Borrow the menu's cached playlist when it is the same file: an
    * edit then goes through the object the menu reads, and the write
    * keeps disk coherent with it. */
   if (cached && string_is_equal(path, playlist_get_conf_path(cached)))
      return cached;

   companion_core_playlist_config_init(cfg, path);
   if (owned)
      *owned = true;
   return playlist_init(cfg);
}

void companion_core_playlist_release(companion_core_t *core,
      playlist_t *playlist, bool owned, bool write)
{
   if (!core || !playlist)
      return;
   if (write)
      playlist_write_file(playlist);
   if (owned)
      playlist_free(playlist);
}

bool companion_core_playlist_update_entry(companion_core_t *core,
      const char *path, size_t index, const struct playlist_entry *entry)
{
   bool owned           = false;
   playlist_t *playlist = companion_core_playlist_open(core, path, &owned);

   if (!playlist || !entry)
      return false;
   if (index >= playlist_size(playlist))
   {
      companion_core_playlist_release(core, playlist, owned, false);
      return false;
   }

   playlist_update(playlist, index, entry);
   companion_core_playlist_release(core, playlist, owned, true);
   return true;
}

bool companion_core_playlist_delete_entry(companion_core_t *core,
      const char *path, size_t index)
{
   bool owned           = false;
   playlist_t *playlist = companion_core_playlist_open(core, path, &owned);

   if (!playlist)
      return false;
   if (index >= playlist_size(playlist))
   {
      companion_core_playlist_release(core, playlist, owned, false);
      return false;
   }

   playlist_delete_index(playlist, index);
   companion_core_playlist_release(core, playlist, owned, true);
   return true;
}

bool companion_core_playlist_set_default_core(companion_core_t *core,
      const char *path, const char *core_path)
{
   core_info_t *info    = NULL;
   bool owned           = false;
   playlist_t *playlist = companion_core_playlist_open(core, path, &owned);

   if (!playlist)
      return false;

   if (!string_is_empty(core_path) && core_info_find(core_path, &info))
   {
      playlist_set_default_core_path(playlist, info->path);
      playlist_set_default_core_name(playlist, info->display_name);
   }
   else
   {
      playlist_set_default_core_path(playlist, "DETECT");
      playlist_set_default_core_name(playlist, "DETECT");
   }

   companion_core_playlist_release(core, playlist, owned, true);
   return true;
}

bool companion_core_request_load(companion_core_t *core,
      const char *core_path, const char *content_path)
{
   content_ctx_info_t content_info;

   if (!core)
      return false;

   memset(&content_info, 0, sizeof(content_info));

   if (!string_is_empty(core_path))
      return task_push_load_content_with_new_core_from_companion_ui(
            core_path, content_path, NULL, NULL, NULL,
            &content_info, NULL, NULL);

   return task_push_load_content_with_current_core_from_companion_ui(
         content_path, &content_info, CORE_TYPE_PLAIN, NULL, NULL);
}

void companion_core_event_command(companion_core_t *core,
      enum event_command cmd)
{
   if (!core)
      return;
   command_event(cmd, NULL);
}

/* --- File-system browser ----------------------------------------------- */

/* Size and mtime of @path (a file), without the VFS: one stat. */
static void companion_core_stat(const char *path, bool is_dir,
      uint64_t *size, int64_t *mtime)
{
   *size  = 0;
   *mtime = 0;
#ifdef _WIN32
   {
      WIN32_FIND_DATAA fd;
      HANDLE h = FindFirstFileA(path, &fd);
      if (h != INVALID_HANDLE_VALUE)
      {
         ULARGE_INTEGER t;
         FindClose(h);
         if (!is_dir)
            *size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
         t.LowPart  = fd.ftLastWriteTime.dwLowDateTime;
         t.HighPart = fd.ftLastWriteTime.dwHighDateTime;
         /* FILETIME (100 ns since 1601) -> seconds since 1970 */
         *mtime = (int64_t)(t.QuadPart / 10000000ULL) - 11644473600LL;
      }
   }
#else
   {
      struct stat st;
      if (stat(path, &st) == 0)
      {
         if (!is_dir)
            *size = (uint64_t)st.st_size;
         *mtime = (int64_t)st.st_mtime;
      }
   }
#endif
}

/* Enumerate @job->dir into the job (list sorted folders first, then
 * per-entry size / mtime). Runs on the worker; between entries it
 * checks whether it has been superseded and stops early if so. Sets
 * job->done last. @core is only read for the generation. */
/* Folds @s in place for a search: ASCII, Latin-1, Latin Extended-A,
 * Greek and Cyrillic capitals to small letters, and katakana to
 * hiragana. Every fold keeps a character's UTF-8 length. */
static void companion_core_search_fold(char *s)
{
   unsigned char *p = (unsigned char*)s;
   while (*p)
   {
      if (*p < 0x80)
      {
         if (*p >= 'A' && *p <= 'Z')
            *p += 'a' - 'A';
         p++;
      }
      else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80)
      {
         unsigned c = ((unsigned)(p[0] & 0x1F) << 6) | (p[1] & 0x3F);
         if (     (c >= 0xC0  && c <= 0xDE  && c != 0xD7)
               || (c >= 0x391 && c <= 0x3AB && c != 0x3A2)
               || (c >= 0x410 && c <= 0x42F))
            c += 0x20;
         else if (c >= 0x400 && c <= 0x40F)
            c += 0x50;
         else if (   (c >= 0x100 && c <= 0x137 && !(c & 1) && c != 0x130)
                  || (c >= 0x14A && c <= 0x177 && !(c & 1))
                  || (c >= 0x139 && c <= 0x148 &&  (c & 1))
                  || (c >= 0x179 && c <= 0x17E &&  (c & 1)))
            c++;
         p[0] = (unsigned char)(0xC0 | (c >> 6));
         p[1] = (unsigned char)(0x80 | (c & 0x3F));
         p   += 2;
      }
      else if ( (p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80
            &&  (p[2] & 0xC0) == 0x80)
      {
         unsigned c = ((unsigned)(p[0] & 0x0F) << 12)
            | ((unsigned)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
         if (c >= 0x30A1 && c <= 0x30F6)
         {
            c   -= 0x60;
            p[0] = (unsigned char)(0xE0 | (c >> 12));
            p[1] = (unsigned char)(0x80 | ((c >> 6) & 0x3F));
            p[2] = (unsigned char)(0x80 | (c & 0x3F));
         }
         p += 3;
      }
      else
         p++;
   }
}

/* A search's terms from what was typed: folded, split on white space,
 * each ended by a NUL and the last by two; NULL for no terms. */
static char *companion_core_search_pattern(const char *text)
{
   size_t len = text ? strlen(text) : 0;
   char *out, *w;
   const char *r;
   if (!len || !(out = (char*)malloc(len + 2)))
      return NULL;
   w = out;
   for (r = text; *r; )
   {
      while (*r && ISSPACE((unsigned char)*r))
         r++;
      if (!*r)
         break;
      while (*r && !ISSPACE((unsigned char)*r))
         *w++ = *r++;
      *w++ = '\0';
   }
   if (w == out)
   {
      free(out);
      return NULL;
   }
   *w = '\0';
   for (w = out; *w; w += strlen(w) + 1)
      companion_core_search_fold(w);
   return out;
}

/* Every term of @pattern is in @name, folded the same way. */
static bool companion_core_search_match(const char *pattern,
      const char *name)
{
   char folded[NAME_MAX_LENGTH];
   const char *t;
   strlcpy(folded, name, sizeof(folded));
   companion_core_search_fold(folded);
   for (t = pattern; *t; t += strlen(t) + 1)
      if (!strstr(folded, t))
         return false;
   return true;
}

/* Each pending directory owns its path until the worker finishes it. */
struct companion_walk_dir
{
   struct companion_walk_dir *next;
};

static bool companion_walk_push(struct companion_walk_dir **head, const char *path)
{
   size_t len = strlen(path) + 1;
   struct companion_walk_dir *dir;
   if (len > SIZE_MAX - sizeof(*dir) ||
         !(dir = (struct companion_walk_dir*)malloc(sizeof(*dir) + len)))
      return false;
   memcpy(dir + 1, path, len);
   dir->next = *head;
   *head = dir;
   return true;
}

static void companion_walk_clear(struct companion_walk_dir *head)
{
   while (head)
   {
      struct companion_walk_dir *next = head->next;
      free(head);
      head = next;
   }
}

/* The matches of @job's search under @job->dir, never through a link;
 * NULL when superseded between entries or out of memory. */
static struct companion_rows *companion_core_browse_search_walk(
      companion_core_t *core, struct companion_browse_job *job)
{
   int attr;
   struct companion_rows *list    = companion_rows_new();
   struct companion_walk_dir *pending = NULL;
   char *full                  = (char*)malloc(PATH_MAX_LENGTH);
   bool ok                     = list && full;
   attr = 0;
   if (ok)
      ok = companion_walk_push(&pending, job->dir);
   while (ok && pending)
   {
      struct companion_walk_dir *item = pending;
      const char *dir = (const char*)(item + 1);
      libretro_vfs_implementation_dir *rdir =
         retro_vfs_opendir_impl(dir, false);
      pending = item->next;
      while (ok && rdir && retro_vfs_readdir_impl(rdir))
      {
         const char *name = retro_vfs_dirent_get_name_impl(rdir);
         bool is_dir;
         if (retro_atomic_load_acquire_int(&core->browse_gen) != job->gen)
         {
            ok = false;
            break;
         }
         if (!name || string_is_equal(name, ".") || string_is_equal(name, ".."))
            continue;
         fill_pathname_join_special(full, dir, name, PATH_MAX_LENGTH);
         is_dir = retro_vfs_dirent_is_dir_impl(rdir);
         if (companion_core_search_match(job->pattern, name))
         {
            attr = is_dir ? RARCH_DIRECTORY
               : path_is_compressed_file(full) ? RARCH_COMPRESSED_ARCHIVE
               : RARCH_PLAIN_FILE;
            ok = companion_rows_append(list, full, attr);
         }
         if (ok && is_dir && !retro_vfs_dirent_is_link_impl(rdir))
         {
            attr = 0;
            ok     = companion_walk_push(&pending, full);
         }
      }
      if (rdir)
         retro_vfs_closedir_impl(rdir);
      free(item);
   }
   free(full);
   companion_walk_clear(pending);
   if (!ok)
   {
      if (list)
         companion_rows_free(list);
      return NULL;
   }
   if (list->size > 1)
      qsort(list->rows, list->size, sizeof(*list->rows), companion_row_compare);
   return list;
}

/* Removes @path: a link or file itself, a folder with everything in it.
 * A link is never followed, so nothing outside the folder is touched.
 * Not superseded: a delete that was asked for is carried through. */
static bool companion_core_remove_tree(const char *path)
{
   int attr;
   struct companion_walk_dir *pending = NULL;
   struct companion_rows *dirs;
   char *full;
   bool ok = true;
   size_t i;

   if (retro_vfs_path_is_link_impl(path) || !path_is_directory(path))
      return filestream_delete(path) == 0;

   dirs    = companion_rows_new();
   full    = (char*)malloc(PATH_MAX_LENGTH);
   attr  = 0;
   if (!dirs || !full || !companion_walk_push(&pending, path))
      ok = false;
   /* folders in the order found, a parent ahead of what is in it */
   while (ok && pending)
   {
      struct companion_walk_dir *item = pending;
      const char *dir = (const char*)(item + 1);
      libretro_vfs_implementation_dir *rdir;
      pending = item->next;
      ok   = companion_rows_append(dirs, dir, attr);
      rdir = ok ? retro_vfs_opendir_impl(dir, true) : NULL;
      while (rdir && retro_vfs_readdir_impl(rdir))
      {
         const char *name = retro_vfs_dirent_get_name_impl(rdir);
         if (!name || string_is_equal(name, ".") || string_is_equal(name, ".."))
            continue;
         fill_pathname_join_special(full, dir, name, PATH_MAX_LENGTH);
         if (     !retro_vfs_dirent_is_link_impl(rdir)
               &&  retro_vfs_dirent_is_dir_impl(rdir))
         {
            if (!companion_walk_push(&pending, full))
               ok = false;
         }
         else if (filestream_delete(full) != 0)
            ok = false;
      }
      if (rdir)
         retro_vfs_closedir_impl(rdir);
      free(item);
   }
   /* the deepest first */
   if (dirs)
      for (i = dirs->size; i-- > 0; )
         if (filestream_delete(dirs->rows[i].text) != 0)
            ok = false;
   free(full);
   companion_walk_clear(pending);
   if (dirs)
      companion_rows_free(dirs);
   return ok;
}

static void companion_core_browse_enumerate(companion_core_t *core,
      struct companion_browse_job *job)
{
   struct companion_rows *list;
   size_t i, n;

   if (job->remove)
      job->removed = companion_core_remove_tree(job->remove);

#ifdef _WIN32
   if (!job->dir[0])
   {
      /* the drive list */
      int attr;
      unsigned mask = (unsigned)GetLogicalDrives();
      char drv[4];
      int  d;
      list = companion_rows_new();
      if (!list)
         goto fail;
      attr = RARCH_DIRECTORY;
      for (d = 0; d < 26; d++)
      {
         if (!(mask & (1u << d)))
            continue;
         drv[0] = (char)('A' + d);
         drv[1] = ':';
         drv[2] = '\\';
         drv[3] = '\0';
         companion_rows_append(list, drv, attr);
      }
   }
   else
#endif
   if (job->pattern)
   {
      if (!(list = companion_core_browse_search_walk(core, job)))
         goto fail;
   }
   else
   {
      list = companion_rows_read(job->dir, false, true);
      if (!list)
         goto fail;
      if (list->size > 1)
         qsort(list->rows, list->size, sizeof(*list->rows), companion_row_compare);
   }
   /* Every listing carries its metadata arrays (a drive list's are
    * zero): the sort comparators and accessors index them freely. */
   n          = list->size;
   job->size  = (uint64_t*)calloc(n ? n : 1, sizeof(uint64_t));
   job->mtime = (int64_t*)calloc(n ? n : 1, sizeof(int64_t));
   if (!job->size || !job->mtime)
   {
      companion_rows_free(list);
      goto fail;
   }
   for (i = 0; i < n; i++)
   {
      const char *p = list->rows[i].text;
#ifdef _WIN32
      if (strlen(p) <= 3 && p[1] == ':')
         continue; /* a drive root: nothing to stat */
#endif
      companion_core_stat(p,
            list->rows[i].type == RARCH_DIRECTORY, &job->size[i], &job->mtime[i]);
      /* superseded? stop enumerating this directory, after one stat
       * at most, so the UI thread's join returns at once */
      if (retro_atomic_load_acquire_int(&core->browse_gen) != job->gen)
      {
         companion_rows_free(list);
         goto fail;
      }
   }
   job->list = list;
   job->ok   = true;
   return;
fail:
   job->ok = false;
}

#ifdef HAVE_THREADS
static void companion_core_browse_thread(void *ud)
{
   companion_core_t *core = (companion_core_t*)ud;
   /* Set before this thread was created and left alone until it is
    * joined. */
   struct companion_browse_job *job = core->browse_job;
   if (!job)
      return;
   companion_core_browse_enumerate(core, job);
   retro_atomic_store_release_int(&job->done, 1);
}
#endif

static void companion_core_browse_job_free(struct companion_browse_job *job)
{
   if (!job)
      return;
   if (job->list)
      companion_rows_free(job->list);
   free(job->size);
   free(job->mtime);
   free(job->pattern);
   free(job->remove);
   free(job);
}

/* A finished job's delete, kept to be told from iterate(), then the job
 * itself dropped. */
static void companion_core_browse_job_finish(companion_core_t *core,
      struct companion_browse_job *job)
{
   if (!job)
      return;
   if (job->remove)
   {
      int attr;
      attr = job->removed;
      if (!core->delete_done)
         core->delete_done = companion_rows_new();
      if (core->delete_done)
         companion_rows_append(core->delete_done, job->remove, attr);
   }
   companion_core_browse_job_free(job);
}

static void companion_core_delete_tell(companion_core_t *core)
{
   /* taken first: a callback may ask for another delete */
   struct companion_rows *done = core->delete_done;
   size_t i;
   core->delete_done = NULL;
   for (i = 0; i < done->size; i++)
      if (core->cb.on_delete_finished)
         core->cb.on_delete_finished(core->ud, done->rows[i].text,
               done->rows[i].type);
   companion_rows_free(done);
}

/* Join the worker (if any) and drop its job. */
static void companion_core_browse_worker_stop(companion_core_t *core)
{
#ifdef HAVE_THREADS
   if (core->browse_thread)
   {
      /* Make whatever it is doing stale so it stops between entries. */
      retro_atomic_store_release_int(&core->browse_gen,
            retro_atomic_load_relaxed_int(&core->browse_gen) + 1);
      sthread_join(core->browse_thread);
      core->browse_thread = NULL;
   }
#endif
   companion_core_browse_job_free(core->browse_job);
   core->browse_job = NULL;
}

/* --- browser sorting ---------------------------------------------------- */

/* qsort has no context argument in C89; the UI thread is the only
 * caller, so the arrays being sorted sit in statics for the comparator. */
static struct
{
   struct companion_rows *list;
   const uint64_t *size;
   const int64_t  *mtime;
   enum companion_browse_column col;
   bool desc;
} cb_sort;

static int companion_core_browse_cmp(const void *a, const void *b)
{
   size_t ia = *(const size_t*)a, ib = *(const size_t*)b;
   const struct companion_row *ea = &cb_sort.list->rows[ia];
   const struct companion_row *eb = &cb_sort.list->rows[ib];
   bool da = ea->type == RARCH_DIRECTORY, db = eb->type == RARCH_DIRECTORY;
   int r = 0;

   /* Folders before files, whatever the column or direction. */
   if (da != db)
      return da ? -1 : 1;

   switch (cb_sort.col)
   {
      case COMPANION_BROWSE_SORT_SIZE:
         if (!da && cb_sort.size)
            r = (cb_sort.size[ia] > cb_sort.size[ib]) - (cb_sort.size[ia] < cb_sort.size[ib]);
         break;
      case COMPANION_BROWSE_SORT_TYPE:
         if (!da)
            r = strcasecmp(path_get_extension(ea->text), path_get_extension(eb->text));
         break;
      case COMPANION_BROWSE_SORT_DATE:
         if (cb_sort.mtime)
            r = (cb_sort.mtime[ia] > cb_sort.mtime[ib]) - (cb_sort.mtime[ia] < cb_sort.mtime[ib]);
         break;
      default:
         break;
   }
   if (r == 0)
      r = strcasecmp(path_basename(ea->text), path_basename(eb->text));
   return cb_sort.desc ? -r : r;
}

/* Reorder @list / @size / @mtime in place by the core's sort setting. */
static void companion_core_browse_apply_sort(companion_core_t *core,
      struct companion_rows *list, uint64_t *size, int64_t *mtime)
{
   size_t n, i, *idx;
   struct companion_row *elems;
   uint64_t *nsize;
   int64_t  *nmtime;
   if (!list || list->size < 2)
      return;
   n     = list->size;
   idx   = (size_t*)malloc(n * sizeof(*idx));
   elems = (struct companion_row*)malloc(n * sizeof(*elems));
   nsize = size  ? (uint64_t*)malloc(n * sizeof(*nsize))  : NULL;
   nmtime= mtime ? (int64_t*)malloc(n * sizeof(*nmtime))  : NULL;
   if (!idx || !elems || (size && !nsize) || (mtime && !nmtime))
   {
      free(idx); free(elems); free(nsize); free(nmtime);
      return;
   }
   for (i = 0; i < n; i++)
      idx[i] = i;
   cb_sort.list  = list;
   cb_sort.size  = size;
   cb_sort.mtime = mtime;
   cb_sort.col   = core->browse_sort_col;
   cb_sort.desc  = core->browse_sort_desc;
   qsort(idx, n, sizeof(*idx), companion_core_browse_cmp);
   for (i = 0; i < n; i++)
   {
      elems[i] = list->rows[idx[i]];
      if (nsize)  nsize[i]  = size[idx[i]];
      if (nmtime) nmtime[i] = mtime[idx[i]];
   }
   memcpy(list->rows, elems, n * sizeof(*elems));
   if (nsize)  memcpy(size,  nsize,  n * sizeof(*nsize));
   if (nmtime) memcpy(mtime, nmtime, n * sizeof(*nmtime));
   free(idx); free(elems); free(nsize); free(nmtime);
}

#ifdef COMPANION_CORE_TESTING
/* Test hook: sort @list with @size / @mtime (either may be NULL, as a
 * listing built without metadata would be) by @column. */
void companion_core_test_sort_listing(companion_core_t *core,
      struct companion_rows *list, uint64_t *size, int64_t *mtime,
      enum companion_browse_column column, bool ascending)
{
   core->browse_sort_col  = column;
   core->browse_sort_desc = !ascending;
   companion_core_browse_apply_sort(core, list, size, mtime);
}
#endif

void companion_core_browse_sort(companion_core_t *core,
      enum companion_browse_column column, bool ascending)
{
   if (!core)
      return;
   /* Unchanged: nothing to do, and no callback. A view that re-applies
    * its sort when it is told the listing changed would otherwise loop
    * through this forever (Qt's table does exactly that on a reset). */
   if (core->browse_sort_col == column && core->browse_sort_desc == !ascending)
      return;
   core->browse_sort_col  = column;
   core->browse_sort_desc = !ascending;
   if (core->browse)
   {
      companion_core_browse_apply_sort(core, core->browse,
            core->browse_size, core->browse_mtime);
      if (core->cb.on_browse_changed)
         core->cb.on_browse_changed(core->ud);
   }
}

enum companion_browse_column companion_core_browse_sort_column(companion_core_t *core)
{
   return core ? core->browse_sort_col : COMPANION_BROWSE_SORT_NAME;
}

bool companion_core_browse_sort_ascending(companion_core_t *core)
{
   return core ? !core->browse_sort_desc : true;
}

/* Install a finished job as the listing. */
static void companion_core_browse_install(companion_core_t *core,
      struct companion_browse_job *job)
{
   /* A landed listing takes the chosen order (the worker's own sort is
    * the default name order; only re-sort when something else is set). */
   if (core->browse_sort_col != COMPANION_BROWSE_SORT_NAME || core->browse_sort_desc)
      companion_core_browse_apply_sort(core, job->list, job->size, job->mtime);
   if (core->browse)
      companion_rows_free(core->browse);
   free(core->browse_size);
   free(core->browse_mtime);
   core->browse       = job->list;
   core->browse_size  = job->size;
   core->browse_mtime = job->mtime;
   job->list  = NULL;
   job->size  = NULL;
   job->mtime = NULL;
   core->browse_is_search = job->pattern != NULL;
   strlcpy(core->browse_dir, job->dir, sizeof(core->browse_dir));
}

/* Called from iterate(): land a finished enumeration. */
static void companion_core_browse_poll(companion_core_t *core)
{
   struct companion_browse_job *job;
   bool done, current;
#ifdef HAVE_THREADS
   if (!core->browse_job)
      return;
   job     = core->browse_job;
   done    = retro_atomic_load_acquire_int(&job->done) != 0;
   current = (job->gen == retro_atomic_load_relaxed_int(&core->browse_gen));
   if (!done)
      return;
   sthread_join(core->browse_thread);
   core->browse_thread = NULL;
   core->browse_job    = NULL;
   if (current && job->ok)
   {
      companion_core_browse_install(core, job);
      if (core->cb.on_browse_changed)
         core->cb.on_browse_changed(core->ud);
   }
   companion_core_browse_job_finish(core, job);
#else
   (void)core; (void)job; (void)done; (void)current;
#endif
}

/* Lists @path (searched, when browse_pattern is set), removing @remove
 * first; takes @remove. */
static bool companion_core_browse_start(companion_core_t *core,
      const char *path, char *remove)
{
   settings_t *settings     = config_get_ptr();
   struct companion_browse_job *job;
   const char *dir          = path;

   if (string_is_empty(dir))
      dir = !string_is_empty(settings->paths.directory_menu_content)
         ? settings->paths.directory_menu_content : NULL;

   job = (struct companion_browse_job*)calloc(1, sizeof(*job));
   if (!job)
   {
      free(remove);
      return false;
   }
   job->remove = remove;
   if (core->browse_pattern)
   {
      size_t len = 0;
      while (core->browse_pattern[len])
         len += strlen(core->browse_pattern + len) + 1;
      if ((job->pattern = (char*)malloc(len + 1)))
         memcpy(job->pattern, core->browse_pattern, len + 1);
   }
   /* @path may point into the current listing (descending into one of
    * its own entries), which is replaced later: it goes into the job
    * before anything is. */
   if (dir)
      strlcpy(job->dir, dir, sizeof(job->dir));
#ifndef _WIN32
   if (!job->dir[0])
      strlcpy(job->dir, "/", sizeof(job->dir));
#endif

#ifdef HAVE_THREADS
   {
      /* Supersede whatever is running: it stops between entries and
       * its result is discarded in poll(); this one starts once it has
       * been joined (a second thread is never spawned alongside). */
      job->gen = retro_atomic_load_relaxed_int(&core->browse_gen) + 1;
      retro_atomic_store_release_int(&core->browse_gen, job->gen);
      if (core->browse_thread)
      {
         sthread_join(core->browse_thread);  /* returns promptly: stale */
         core->browse_thread = NULL;
         companion_core_browse_job_finish(core, core->browse_job);
         core->browse_job = NULL;
      }
      core->browse_job    = job;
      core->browse_thread = sthread_create(companion_core_browse_thread, core);
      if (core->browse_thread)
         return true;
      /* could not start a thread: enumerate here */
      core->browse_job = NULL;
   }
#endif
   job->gen = retro_atomic_load_relaxed_int(&core->browse_gen);
   companion_core_browse_enumerate(core, job);
   if (job->ok)
   {
      companion_core_browse_install(core, job);
      companion_core_browse_job_finish(core, job);
      if (core->cb.on_browse_changed)
         core->cb.on_browse_changed(core->ud);
      return true;
   }
   companion_core_browse_job_finish(core, job);
   return false;
}

bool companion_core_browse_open(companion_core_t *core, const char *path)
{
   if (!core)
      return false;
   return companion_core_browse_start(core, path, NULL);
}

/* The folder being listed: the one asked for last, landed or not. A
 * job's folder is set before its worker starts and never changed. */
static const char *companion_core_browse_target(companion_core_t *core)
{
   return core->browse_job ? core->browse_job->dir : core->browse_dir;
}

bool companion_core_browse_search(companion_core_t *core, const char *text)
{
   if (!core)
      return false;
   free(core->browse_pattern);
   core->browse_pattern = companion_core_search_pattern(text);
   return companion_core_browse_start(core,
         companion_core_browse_target(core), NULL);
}

bool companion_core_browse_is_search(companion_core_t *core)
{
   return core && core->browse && core->browse_is_search;
}

bool companion_core_browse_delete(companion_core_t *core, const char *path)
{
   size_t len;
   char *remove;
   if (!core || string_is_empty(path))
      return false;
   /* never a file system's root */
   len = strlen(path);
#ifdef _WIN32
   if (len <= 3 && path[1] == ':')
      return false;
#endif
   if (len == 1 && (path[0] == '/' || path[0] == '\\'))
      return false;
   if (!(remove = strdup(path)))
      return false;
   return companion_core_browse_start(core,
         companion_core_browse_target(core), remove);
}

const char *companion_core_browse_dir(companion_core_t *core)
{
   return (core && core->browse) ? core->browse_dir : "";
}

bool companion_core_browse_busy(companion_core_t *core)
{
   return core && core->browse_job != NULL;
}

uint64_t companion_core_browse_size(companion_core_t *core, size_t i)
{
   long r;
   if (!core || !core->browse || !core->browse_size)
      return 0;
   r = companion_core_browse_real(core, i);
   if (r < 0 || (size_t)r >= core->browse->size)
      return 0;
   return core->browse_size[r];
}

const char *companion_core_browse_size_str(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   uint64_t sz;
   if (!s || !len)
      return "";
   s[0] = '\0';
   if (!core || companion_core_browse_is_dir(core, i))
      return s;
   sz = companion_core_browse_size(core, i);
   if (sz >= 1024u * 1024 * 1024)
      snprintf(s, len, "%.1f GB", (double)sz / (1024.0 * 1024 * 1024));
   else if (sz >= 1024u * 1024)
      snprintf(s, len, "%.1f MB", (double)sz / (1024.0 * 1024));
   else
      snprintf(s, len, "%u KB", (unsigned)((sz + 1023) / 1024));
   return s;
}

const char *companion_core_browse_type_str(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   const char *p, *name, *ext;
   if (!s || !len)
      return "";
   s[0] = '\0';
   if (!core)
      return s;
   name = companion_core_browse_name(core, i);
   p    = companion_core_browse_path(core, i);
   if (name && !strcmp(name, ".."))
      return s;
   if (companion_core_browse_is_dir(core, i))
   {
      strlcpy(s, (p && strlen(p) <= 3 && p[1] == ':') ? "Drive" : "File Folder", len);
      return s;
   }
   ext = p ? path_get_extension(p) : "";
   if (ext && *ext)
   {
      size_t k;
      snprintf(s, len, "%s File", ext);
      for (k = 0; s[k] && s[k] != ' '; k++)
         s[k] = (char)toupper((unsigned char)s[k]);
   }
   else
      strlcpy(s, "File", len);
   return s;
}

const char *companion_core_browse_date_str(companion_core_t *core, size_t i,
      char *s, size_t len)
{
   int64_t t;
   time_t tt;
   struct tm *lt;
   if (!s || !len)
      return "";
   s[0] = '\0';
   if (!core)
      return s;
   t = companion_core_browse_mtime(core, i);
   if (!t)
      return s;
   tt = (time_t)t;
   lt = localtime(&tt);
   if (lt)
      strftime(s, len, "%Y-%m-%d %H:%M", lt);
   return s;
}

int64_t companion_core_browse_mtime(companion_core_t *core, size_t i)
{
   long r;
   if (!core || !core->browse || !core->browse_mtime)
      return 0;
   r = companion_core_browse_real(core, i);
   if (r < 0 || (size_t)r >= core->browse->size)
      return 0;
   return core->browse_mtime[r];
}

static bool companion_core_browse_has_parent(companion_core_t *core)
{
   const char *d = core->browse_dir;
   size_t len    = strlen(d);
   if (len == 0 || core->browse_is_search)
      return false;
#ifdef _WIN32
   /* "C:\" is a drive root; its parent is the drive list (""), which
    * has none. */
   if (len <= 3 && d[1] == ':')
      return true;
#else
   if (len == 1 && d[0] == '/')
      return false;
#endif
   return true;
}

bool companion_core_browse_up(companion_core_t *core)
{
   if (!core || !core->browse || !companion_core_browse_has_parent(core))
      return false;
   /* The parent link is public index 0 when there is one. */
   return companion_core_browse_activate(core, 0, NULL, NULL, NULL, 0) == 0;
}

size_t companion_core_browse_dir_count(companion_core_t *core)
{
   size_t i, n;
   if (!core || !core->browse)
      return 0;
   /* Sorted directories-first, so count the leading directories. */
   for (i = 0; i < core->browse->size; i++)
      if (core->browse->rows[i].type != RARCH_DIRECTORY)
         break;
   n = i;
   if (companion_core_browse_has_parent(core))
      n++;
   return n;
}

size_t companion_core_browse_count(companion_core_t *core)
{
   size_t n;
   if (!core || !core->browse)
      return 0;
   n = core->browse->size;
   if (companion_core_browse_has_parent(core))
      n++;
   return n;
}

/* Maps a public index to a browse->rows index, or -1 for the parent. */
static long companion_core_browse_real(companion_core_t *core, size_t i)
{
   if (companion_core_browse_has_parent(core))
   {
      if (i == 0)
         return -1;
      return (long)(i - 1);
   }
   return (long)i;
}

const char *companion_core_browse_name(companion_core_t *core, size_t i)
{
   long r;
   if (!core || !core->browse)
      return NULL;
   r = companion_core_browse_real(core, i);
   if (r < 0)
      return "..";
   if ((size_t)r >= core->browse->size)
      return NULL;
   {
      const char *p = core->browse->rows[r].text;
      const char *b = path_basename(p);
#ifdef _WIN32
      /* A drive root: name it like the Qt companion's tree does, the
       * volume label and the letter - "SSD-1 (C:)". */
      if (strlen(p) <= 3 && p[1] == ':')
      {
         static char drive_name[64];
         char label[MAX_PATH];
         label[0] = '\0';
         if (!GetVolumeInformationA(p, label, sizeof(label), NULL, NULL,
                  NULL, NULL, 0))
            label[0] = '\0';
         /* Volume labels are at most 32 characters; the precision
          * bounds the label so " (C:)" always fits in drive_name. */
         snprintf(drive_name, sizeof(drive_name), "%.56s (%c:)",
               label[0] ? label : "Local Disk", p[0]);
         return drive_name;
      }
#endif
      return (b && *b) ? b : p;
   }
}

const char *companion_core_browse_path(companion_core_t *core, size_t i)
{
   long r;
   if (!core || !core->browse)
      return NULL;
   r = companion_core_browse_real(core, i);
   if (r < 0)
      return core->browse_dir; /* parent handled in _activate */
   if ((size_t)r >= core->browse->size)
      return NULL;
   return core->browse->rows[r].text;
}

bool companion_core_browse_is_dir(companion_core_t *core, size_t i)
{
   long r;
   if (!core || !core->browse)
      return false;
   r = companion_core_browse_real(core, i);
   if (r < 0)
      return true; /* parent */
   if ((size_t)r >= core->browse->size)
      return false;
   return core->browse->rows[r].type == RARCH_DIRECTORY;
}

int companion_core_browse_activate(companion_core_t *core, size_t i,
      const char *pick_core_path, bool *needs_core,
      char *content, size_t content_len)
{
   const char *core_path;
   long r;

   if (needs_core)
      *needs_core = false;
   if (content && content_len)
      content[0] = '\0';
   if (!core || !core->browse)
      return -1;

   r = companion_core_browse_real(core, i);

   /* Parent link. */
   if (r < 0)
   {
      char parent[PATH_MAX_LENGTH];
      size_t plen;
      strlcpy(parent, core->browse_dir, sizeof(parent));
#ifdef _WIN32
      if (strlen(parent) <= 3 && parent[1] == ':')
         parent[0] = '\0'; /* drive root -> the drive list */
      else
#endif
      {
         path_parent_dir(parent, strlen(parent));
         /* path_parent_dir leaves a trailing separator, and turns the
          * root into "": keep browse_dir canonical (no trailing slash
          * below the root) so it compares and so "" is never mistaken
          * for "use the default directory". */
         plen = strlen(parent);
#ifndef _WIN32
         if (!plen)
            strlcpy(parent, "/", sizeof(parent));
         else
#endif
         if (plen > 1 && (parent[plen - 1] == '/' || parent[plen - 1] == '\\')
#ifdef _WIN32
               && !(plen == 3 && parent[1] == ':')
#endif
            )
            parent[plen - 1] = '\0';
      }
      return companion_core_browse_open(core, parent) ? 0 : -1;
   }

   if ((size_t)r >= core->browse->size)
      return -1;

   if (core->browse->rows[r].type == RARCH_DIRECTORY)
      return companion_core_browse_open(core,
            core->browse->rows[r].text) ? 0 : -1;

   /* A file: load it. */
   {
      const char *file = core->browse->rows[r].text;
      if (content && content_len)
         strlcpy(content, file, content_len);

      core_path = pick_core_path;
      if (string_is_empty(core_path))
         core_path = path_get(RARCH_PATH_CORE);
      if (string_is_empty(core_path))
      {
         if (needs_core)
            *needs_core = true;
         return -1;
      }
      return companion_core_request_load_content(core, core_path,
            file, NULL, NULL, NULL) ? 1 : -1;
   }
}

/* --- Window hand-off ---------------------------------------------------- */

static void companion_core_prepare_show_window_internal(
      companion_core_t *core, bool toggle_fullscreen)
{
   settings_t *settings           = config_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();

   if (!core)
      return;

   if (input_driver_mouse_grabbed())
      command_event(CMD_EVENT_GRAB_MOUSE_TOGGLE, NULL);
   if (video_st && video_st->poke && video_st->poke->show_mouse)
      video_st->poke->show_mouse(video_st->data, true);
   if (toggle_fullscreen && settings->bools.video_fullscreen)
      command_event(CMD_EVENT_FULLSCREEN_TOGGLE, NULL);
}

void companion_core_prepare_show_window(companion_core_t *core)
{
   companion_core_prepare_show_window_internal(core, true);
}

void companion_core_prepare_show_window_no_fullscreen(companion_core_t *core)
{
   companion_core_prepare_show_window_internal(core, false);
}

void companion_core_cycle_reset(companion_core_t *core)
{
   if (core)
      core->cycle_window = COMPANION_CYCLE_INACTIVE;
}

enum companion_cycle_window companion_core_cycle_current(companion_core_t *core)
{
   return core ? core->cycle_window : COMPANION_CYCLE_INACTIVE;
}

enum companion_cycle_window companion_core_cycle_next(companion_core_t *core)
{
   if (!core)
      return COMPANION_CYCLE_INACTIVE;
   if (core->cycle_window == COMPANION_CYCLE_CHEATS)
      core->cycle_window = COMPANION_CYCLE_MAIN;
   else
      core->cycle_window = (enum companion_cycle_window)(core->cycle_window + 1);
   return core->cycle_window;
}

static bool companion_cycle_enabled(void)
{
   settings_t *settings = config_get_ptr();
   return settings && settings->bools.desktop_menu_toggle_cycle;
}

static bool companion_cycle_is_quick(enum companion_cycle_window window)
{
   return window >= COMPANION_CYCLE_CORE_OPTIONS
       && window <= COMPANION_CYCLE_CHEATS;
}

/* Whether a window the backend has can be shown now: Controls are a
 * running core's (Qt's View > Controls is greyed out without one). */
static bool companion_cycle_available(enum companion_cycle_window window)
{
   if (window == COMPANION_CYCLE_CONTROLS || window == COMPANION_CYCLE_CHEATS)
   {
      const char *core_path = path_get(RARCH_PATH_CORE);
      return core_path && *core_path
         && retroarch_ctl(RARCH_CTL_IS_CORE_LOADED, (void*)core_path);
   }
   return true;
}

bool companion_core_cycle_step(companion_core_t *core, bool from_retroarch,
      unsigned windows, enum companion_cycle_window *show,
      enum companion_cycle_window *hide)
{
   enum companion_cycle_window previous, next;
   *show = COMPANION_CYCLE_INACTIVE;
   *hide = COMPANION_CYCLE_INACTIVE;
   if (!core)
      return false;
   if (!companion_cycle_enabled())
   {
      core->cycle_window = COMPANION_CYCLE_INACTIVE;
      return false;
   }
   core->cycle_stepping = true;
   previous             = core->cycle_window;
   if (from_retroarch)
      core->cycle_window = COMPANION_CYCLE_INACTIVE;
   else if (companion_cycle_is_quick(previous))
      *hide = previous;
   /* Ends within a round: the main window is always there */
   for (;;)
   {
      next = companion_core_cycle_next(core);
      if (next == COMPANION_CYCLE_MAIN)
         break;
      if (     (windows & COMPANION_CYCLE_MASK(next))
            && companion_cycle_available(next))
         break;
   }
   /* From RetroArch the video stays as it is: fullscreen stays */
   if (next == COMPANION_CYCLE_MAIN && from_retroarch)
      companion_core_prepare_show_window_no_fullscreen(core);
   if (*hide == next)
      *hide = COMPANION_CYCLE_INACTIVE;
   *show = next;
   return true;
}

void companion_core_cycle_step_done(companion_core_t *core)
{
   if (core)
      core->cycle_stepping = false;
}

bool companion_core_cycle_key(companion_core_t *core, unsigned key, bool down)
{
   const struct retro_keybind *toggle_bind, *enable_bind;
   unsigned toggle_key, enable_key;
   if (!core || key == RETROK_UNKNOWN || !companion_cycle_enabled())
      return false;
   toggle_bind = input_config_bind(0, RARCH_UI_COMPANION_TOGGLE);
   enable_bind = input_config_bind(0, RARCH_ENABLE_HOTKEY);
   toggle_key  = toggle_bind ? RETRO_KEYBIND_KEY(toggle_bind) : RETROK_UNKNOWN;
   enable_key  = enable_bind ? RETRO_KEYBIND_KEY(enable_bind) : RETROK_UNKNOWN;
   if (enable_key != RETROK_UNKNOWN && key == enable_key)
      core->cycle_hotkey_held = down;
   return down
      && toggle_key != RETROK_UNKNOWN
      && key == toggle_key
      && (     !enable_bind
            || !RETRO_KEYBIND_VALID(enable_bind)
            || enable_key == RETROK_UNKNOWN
            || enable_key == toggle_key
            || core->cycle_hotkey_held);
}

void companion_core_cycle_deactivate(companion_core_t *core)
{
   if (!core)
      return;
   core->cycle_hotkey_held = false;
   if (!core->cycle_stepping)
      core->cycle_window = COMPANION_CYCLE_INACTIVE;
}

unsigned companion_core_cycle_window_hidden(companion_core_t *core,
      enum companion_cycle_window window, bool was_active)
{
   unsigned flags = 0;
   if (!core || core->cycle_stepping)
      return 0;
   if (companion_cycle_enabled())
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      settings_t *settings           = config_get_ptr();
      if (was_active && companion_cycle_is_quick(window))
         flags |= COMPANION_CYCLE_RETURN_FOCUS;
      /* Core Options closed by hand over fullscreen video: the main
       * window goes back behind it */
      if (     window == COMPANION_CYCLE_CORE_OPTIONS
            && core->cycle_window == COMPANION_CYCLE_CORE_OPTIONS
            && video_st
            && (settings->bools.video_fullscreen
               || ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
                  & VIDEO_FLAG_FORCE_FULLSCREEN)))
         flags |= COMPANION_CYCLE_LOWER_MAIN;
   }
   core->cycle_window = COMPANION_CYCLE_INACTIVE;
   return flags;
}

void companion_core_cycle_focus_video(uintptr_t main_window, uintptr_t dialog_window)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   if (!video_st || !video_st->window)
   {
      RARCH_WARN("[Companion] Cannot return focus: no video window.\n");
      return;
   }
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   if (video_st->display_type == RARCH_DISPLAY_WIN32)
   {
      HWND foreground = GetForegroundWindow();
      HWND video      = (HWND)video_st->window;
      if (foreground != (HWND)main_window && foreground != (HWND)dialog_window
            && foreground != video)
         return;
      if (!SetForegroundWindow(video) && GetForegroundWindow() != video)
         RARCH_WARN("[Companion] Could not return focus to the video window.\n");
      return;
   }
#endif
#ifdef HAVE_X11
   if (video_st->display_type == RARCH_DISPLAY_X11)
   {
      x11_video_refocus_from(main_window, dialog_window);
      return;
   }
#endif
   (void)main_window;
   (void)dialog_window;
   RARCH_WARN("[Companion] Video focus handoff is not supported by this display driver.\n");
}

bool companion_core_video_started_fullscreen(companion_core_t *core)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   return core && video_st && ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) & VIDEO_FLAG_STARTED_FULLSCREEN);
}

float companion_core_quick_menu_opacity(void)
{
   float value = config_get_ptr()->floats.desktop_menu_quick_menu_opacity;
   if (!(value >= 0.2f))
      return 0.2f;
   return value > 1.0f ? 1.0f : value;
}

bool companion_core_setting_reset(struct rarch_setting *setting)
{
#ifdef HAVE_MENU
   return menu_setting_reset_to_default(setting);
#else
   (void)setting;
   return false;
#endif
}

bool companion_core_desktop_option_reset(enum companion_desktop_option option)
{
   settings_t *settings = config_get_ptr();
   switch (option)
   {
      case COMPANION_DESKTOP_SAVE_GEOMETRY:
         settings->bools.desktop_menu_save_geometry = DEFAULT_DESKTOP_MENU_SAVE_GEOMETRY;
         break;
      case COMPANION_DESKTOP_SAVE_DOCK_POSITIONS:
         settings->bools.desktop_menu_save_dock_positions = DEFAULT_DESKTOP_MENU_SAVE_DOCK_POSITIONS;
         break;
      case COMPANION_DESKTOP_SAVE_LAST_TAB:
         settings->bools.desktop_menu_save_last_tab = DEFAULT_DESKTOP_MENU_SAVE_LAST_TAB;
         break;
      case COMPANION_DESKTOP_TOGGLE_CYCLE:
         settings->bools.desktop_menu_toggle_cycle = DEFAULT_DESKTOP_MENU_TOGGLE_CYCLE;
         break;
      case COMPANION_DESKTOP_QUICK_MENU_OPACITY:
         settings->floats.desktop_menu_quick_menu_opacity = DEFAULT_DESKTOP_MENU_QUICK_MENU_OPACITY;
         break;
      case COMPANION_DESKTOP_SHOW_HIDDEN_FILES:
         settings->bools.show_hidden_files = DEFAULT_SHOW_HIDDEN_FILES;
         break;
      case COMPANION_DESKTOP_SUGGEST_CORE:
         settings->bools.desktop_menu_suggest_loaded_core_first = DEFAULT_DESKTOP_MENU_SUGGEST_LOADED_CORE_FIRST;
         break;
      case COMPANION_DESKTOP_INITIAL_PLAYLIST:
         settings->paths.desktop_menu_initial_playlist[0] = '\0';
         break;
      case COMPANION_DESKTOP_THUMBNAIL_CACHE:
         settings->uints.desktop_menu_thumbnail_cache_limit = DEFAULT_DESKTOP_MENU_THUMBNAIL_CACHE_LIMIT;
         break;
      case COMPANION_DESKTOP_THUMBNAIL_SIZE:
         settings->uints.desktop_menu_thumbnail_max_size = DEFAULT_DESKTOP_MENU_THUMBNAIL_MAX_SIZE;
         break;
      case COMPANION_DESKTOP_THEME:
         settings->uints.desktop_menu_theme = DEFAULT_DESKTOP_MENU_THEME;
         break;
      case COMPANION_DESKTOP_HIGHLIGHT_COLOR:
         settings->arrays.desktop_menu_highlight_color[0] = '\0';
         break;
      case COMPANION_DESKTOP_CUSTOM_THEME:
         settings->paths.desktop_menu_custom_theme[0] = '\0';
         break;
      case COMPANION_DESKTOP_ALL_PLAYLISTS_LIST_MAX:
         settings->uints.desktop_menu_all_playlists_list_max_count = DEFAULT_DESKTOP_MENU_ALL_PLAYLISTS_LIST_MAX_COUNT;
         break;
      case COMPANION_DESKTOP_ALL_PLAYLISTS_GRID_MAX:
         settings->uints.desktop_menu_all_playlists_grid_max_count = DEFAULT_DESKTOP_MENU_ALL_PLAYLISTS_GRID_MAX_COUNT;
         break;
      case COMPANION_DESKTOP_SCAN_FINISH_CONFIRM:
         settings->bools.desktop_menu_scan_finish_confirm = DEFAULT_DESKTOP_MENU_SCAN_FINISH_CONFIRM;
         break;
      default:
         return false;
   }
   settings->flags |= SETTINGS_FLG_MODIFIED;
   return true;
}

/* --- Inbound notifications ------------------------------------------- */

void companion_core_status_message(companion_core_t *core,
      const char *msg, unsigned prio, unsigned duration, bool flush)
{
   if (core && core->cb.on_status_message)
      core->cb.on_status_message(core->ud, msg, prio, duration, flush);
}

void companion_core_log_message(companion_core_t *core, const char *msg)
{
   if (core && core->cb.on_log_message)
      core->cb.on_log_message(core->ud, msg);
}

/* --- Dock layout rows ----------------------------------------------- */

static const char * const companion_dock_area_names[] = {
   "left", "right", "top", "bottom", "float"
};

static const char * const companion_dock_key_names[COMPANION_DOCK_COUNT] = {
   "search", "playlists", "core", "boxart", "title", "screenshot",
   "logo", "core_info", "log", "shortcuts"
};

const char *companion_dock_key(enum companion_dock_id id)
{
   if ((unsigned)id >= COMPANION_DOCK_COUNT)
      return "";
   return companion_dock_key_names[id];
}

char *companion_dock_row(struct settings *settings,
      enum companion_dock_id id, size_t *len)
{
   if (!settings || (unsigned)id >= COMPANION_DOCK_COUNT)
      return NULL;
   *len = sizeof(settings->arrays.desktop_menu_dock_search);
   switch (id)
   {
      case COMPANION_DOCK_SEARCH:     return settings->arrays.desktop_menu_dock_search;
      case COMPANION_DOCK_PLAYLISTS:  return settings->arrays.desktop_menu_dock_playlists;
      case COMPANION_DOCK_CORE:       return settings->arrays.desktop_menu_dock_core;
      case COMPANION_DOCK_BOXART:     return settings->arrays.desktop_menu_dock_boxart;
      case COMPANION_DOCK_TITLE:      return settings->arrays.desktop_menu_dock_title;
      case COMPANION_DOCK_SCREENSHOT: return settings->arrays.desktop_menu_dock_screenshot;
      case COMPANION_DOCK_LOGO:       return settings->arrays.desktop_menu_dock_logo;
      case COMPANION_DOCK_CORE_INFO:  return settings->arrays.desktop_menu_dock_core_info;
      case COMPANION_DOCK_LOG:        return settings->arrays.desktop_menu_dock_log;
      case COMPANION_DOCK_SHORTCUTS:  return settings->arrays.desktop_menu_dock_shortcuts;
      default:                        break;
   }
   return NULL;
}

size_t companion_dock_row_format(char *s, size_t len,
      const companion_dock_state_t *st)
{
   int w = (int)VIDEO_SCALE_W(st->dims), h = (int)VIDEO_SCALE_H(st->dims);
   size_t n;
   if (w <= 1 || w > 32767) w = 0;
   if (h <= 1 || h > 32767) h = 0;
   n = (size_t)snprintf(s, len, "%s,%d,%d,%d,%s,%d,%d",
         companion_dock_area_names[st->area <= COMPANION_DOCK_FLOAT
            ? st->area : COMPANION_DOCK_FLOAT],
         st->shown ? 1 : 0, w, h,
         string_is_empty(st->tabbed_with) ? "-" : st->tabbed_with,
         st->raised ? 1 : 0,
         (st->order < 0 || st->order >= COMPANION_DOCK_COUNT) ? 0 : st->order);
   /* A floating dock is a window of its own: keep where it was. */
   if (st->area == COMPANION_DOCK_FLOAT && n < len)
      n += (size_t)snprintf(s + n, len - n, ",%d,%d",
            VIDEO_POS_X(st->pos) < 0 ? 0 : VIDEO_POS_X(st->pos),
            VIDEO_POS_Y(st->pos) < 0 ? 0 : VIDEO_POS_Y(st->pos));
   return n;
}

/* --- Shortcuts --------------------------------------------------------- */

/* Windows first, then the docks in the order Qt's View menu lists
 * them. */
static const companion_shortcut_t companion_shortcuts[COMPANION_SHORTCUT_COUNT] = {
   { "core_options",  "core-options",                 MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS,
      COMPANION_SHORTCUT_WINDOW, COMPANION_WINDOW_CORE_OPTIONS },
   { "controls",      "core-input-remapping-options", MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS,
      COMPANION_SHORTCUT_WINDOW, COMPANION_WINDOW_CONTROLS },
   { "shader_params", "core-shader-options",          MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS,
      COMPANION_SHORTCUT_WINDOW, COMPANION_WINDOW_SHADER_PARAMS },
   { "cheats",        "core-cheat-options",           MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS,
      COMPANION_SHORTCUT_WINDOW, COMPANION_WINDOW_CHEATS },
   { "playlists",     "menu_ui",                      MENU_ENUM_LABEL_VALUE_QT_MENU_DOCK_CONTENT_BROWSER,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_PLAYLISTS },
   { "search",        "explore-content",              MENU_ENUM_LABEL_VALUE_SEARCH,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_SEARCH },
   { "core",          "menu_help",                    MENU_ENUM_LABEL_VALUE_QT_CORE,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_CORE },
   { "screenshot",    "image",                        MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_SCREENSHOT },
   { "boxart",        "image",                        MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_BOXART },
   { "title",         "image",                        MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_TITLE },
   { "logo",          "image",                        MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_LOGO },
   { "core_info",     "core-infos",                   MENU_ENUM_LABEL_VALUE_QT_CORE_INFO,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_CORE_INFO },
   { "log",           "menu_log",                     MENU_ENUM_LABEL_VALUE_QT_LOG,
      COMPANION_SHORTCUT_DOCK, COMPANION_DOCK_LOG }
};

const companion_shortcut_t *companion_shortcut_get(size_t i)
{
   if (i >= COMPANION_SHORTCUT_COUNT)
      return NULL;
   return &companion_shortcuts[i];
}

bool companion_shortcut_icon_path(const struct settings *settings,
      size_t i, char *s, size_t len)
{
   char dir[PATH_MAX_LENGTH];
   if (     !settings || i >= COMPANION_SHORTCUT_COUNT
         || string_is_empty(settings->paths.directory_assets))
      return false;
   fill_pathname_join_special(dir, settings->paths.directory_assets,
         "xmb" PATH_DEFAULT_SLASH() "monochrome" PATH_DEFAULT_SLASH() "png",
         sizeof(dir));
   fill_pathname_join_special(s, dir, companion_shortcuts[i].icon, len);
   strlcat(s, ".png", len);
   return true;
}

int companion_list_index(const char *list, const char *token)
{
   size_t tlen;
   int    idx = 0;
   if (string_is_empty(list) || string_is_empty(token))
      return -1;
   tlen = strlen(token);
   while (*list)
   {
      const char *end = strchr(list, ',');
      size_t      n   = end ? (size_t)(end - list) : strlen(list);
      if (n == tlen && !strncmp(list, token, n))
         return idx;
      if (!end)
         break;
      list = end + 1;
      idx++;
   }
   return -1;
}

bool companion_list_add(char *list, size_t len, const char *token)
{
   size_t used, tlen;
   if (!list || string_is_empty(token) || strchr(token, ','))
      return false;
   if (companion_list_index(list, token) >= 0)
      return true;
   used = strlen(list);
   tlen = strlen(token);
   if (used + (used ? 1 : 0) + tlen + 1 > len)
      return false;
   if (used)
      list[used++] = ',';
   memcpy(list + used, token, tlen + 1);
   return true;
}

void companion_list_remove(char *list, const char *token)
{
   char  *p;
   size_t tlen;
   int    idx;
   if (!list || (idx = companion_list_index(list, token)) < 0)
      return;
   tlen = strlen(token);
   p    = list;
   while (idx-- > 0)
      p = strchr(p, ',') + 1;
   if (p[tlen] == ',')
      memmove(p, p + tlen + 1, strlen(p + tlen + 1) + 1);
   else if (p > list)
      p[-1] = '\0';   /* the last token: drop its leading comma too */
   else
      *p    = '\0';
}

void companion_list_merge_order(char *list, size_t len,
      const char * const *keys, size_t n)
{
   char        out[1024];
   const char *p = list;
   size_t      k = 0;
   if (!list || !len)
      return;
   out[0] = '\0';
   /* Walk the old row: a foreign token stays in its slot, a slot of
    * ours takes our next key; our keys left over go at the end. */
   while (p && *p)
   {
      const char *end = strchr(p, ',');
      size_t      tl  = end ? (size_t)(end - p) : strlen(p);
      char        tok[128];
      size_t      j;
      bool        ours = false;
      if (tl && tl < sizeof(tok))
      {
         memcpy(tok, p, tl);
         tok[tl] = '\0';
         for (j = 0; j < n && !ours; j++)
            ours = keys[j] && string_is_equal(keys[j], tok);
         if (!ours)
            companion_list_add(out, sizeof(out), tok);
         else if (k < n)
            companion_list_add(out, sizeof(out), keys[k++]);
      }
      p = end ? end + 1 : NULL;
   }
   while (k < n)
      companion_list_add(out, sizeof(out), keys[k++]);
   strlcpy(list, out, len);
}

bool companion_shortcut_removed(const struct settings *settings, size_t i)
{
   if (!settings || i >= COMPANION_SHORTCUT_COUNT)
      return false;
   return companion_list_index(settings->arrays.desktop_menu_shortcuts_removed,
         companion_shortcuts[i].key) >= 0;
}

void companion_shortcuts_order(const struct settings *settings,
      unsigned char *out)
{
   int    pos[COMPANION_SHORTCUT_COUNT];
   size_t i, j, n = 0;
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
      pos[i] = settings ? companion_list_index(
            settings->arrays.desktop_menu_shortcuts_order,
            companion_shortcuts[i].key) : -1;
   /* Saved keys by their position; insertion into a dozen slots. */
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
   {
      if (pos[i] < 0)
         continue;
      for (j = n; j > 0 && pos[out[j - 1]] > pos[i]; j--)
         out[j] = out[j - 1];
      out[j] = (unsigned char)i;
      n++;
   }
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
      if (pos[i] < 0)
         out[n++] = (unsigned char)i;
}

bool companion_dock_row_parse(const char *s, companion_dock_state_t *st)
{
   char buf[64];
   char *tok = buf;
   /* Fields by position; a row with six or eight of them predates the
    * order field, so its x,y sit one place earlier. */
   const char *f[9];
   int n     = 0;
   int w     = 0, h = 0, x = 0, y = 0;
   unsigned i;

   if (string_is_empty(s))
      return false;
   strlcpy(buf, s, sizeof(buf));
   memset(st, 0, sizeof(*st));
   st->shown = true;
   /* Comma-split by hand: strtok_r is not on MSVC, strtok is not
    * re-entrant. */
   while (tok && n < 9)
   {
      char *next = strchr(tok, ',');
      if (next)
         *next++ = '\0';
      f[n++] = tok;
      tok    = next;
   }
   if (n < 2)
      return false;
   for (i = 0; i <= COMPANION_DOCK_FLOAT; i++)
      if (string_is_equal(f[0], companion_dock_area_names[i]))
         break;
   if (i > COMPANION_DOCK_FLOAT)
      return false;
   st->area  = (enum companion_dock_area)i;
   st->shown = (atoi(f[1]) != 0);
   if (n > 2)
      w = atoi(f[2]);
   if (n > 3)
   {
      /* Four-field rows from the first shipped format carried the
       * thumbnail group's raised tab index there; that is not a size
       * and is dropped. */
      if (n == 4)
         n = 3;
      else
         h = atoi(f[3]);
   }
   if (n > 4 && !string_is_equal(f[4], "-"))
      strlcpy(st->tabbed_with, f[4], sizeof(st->tabbed_with));
   if (n > 5)
      st->raised = (atoi(f[5]) != 0);
   if (n == 7 || n == 9)
   {
      st->order = atoi(f[6]);
      if (n == 9)
      {
         x = atoi(f[7]);
         y = atoi(f[8]);
      }
   }
   else if (n == 8)
   {
      x = atoi(f[6]);
      y = atoi(f[7]);
   }
   if (w <= 1 || w > 32767) w = 0;
   if (h <= 1 || h > 32767) h = 0;
   if (x < 0 || x > 32767) x = 0;
   if (y < 0 || y > 32767) y = 0;
   st->dims = VIDEO_SCALE_PACK(w, h);
   st->pos  = VIDEO_POS_PACK(x, y);
   if (st->order < 0 || st->order >= COMPANION_DOCK_COUNT) st->order = 0;
   return true;
}

void companion_place_window(const companion_rect_t *avail,
      const companion_rect_t *owner, unsigned need_dims,
      unsigned min_dims, companion_rect_t *out)
{
   /* Keep a little of the screen visible around the window. */
   int margin  = 16;
   int avail_x = VIDEO_POS_X(avail->pos);
   int avail_y = VIDEO_POS_Y(avail->pos);
   int avail_w = (int)VIDEO_SCALE_W(avail->dims);
   int avail_h = (int)VIDEO_SCALE_H(avail->dims);
   int min_w   = (int)VIDEO_SCALE_W(min_dims);
   int min_h   = (int)VIDEO_SCALE_H(min_dims);
   int max_w   = avail_w - 2 * margin;
   int max_h   = avail_h - 2 * margin;
   int w       = (int)VIDEO_SCALE_W(need_dims);
   int h       = (int)VIDEO_SCALE_H(need_dims);
   int x, y;
   if (max_w < min_w) max_w = min_w;
   if (max_h < min_h) max_h = min_h;
   if (w < min_w) w = min_w;
   if (h < min_h) h = min_h;
   if (w > max_w) w = max_w;
   if (h > max_h) h = max_h;
   /* Centred over the owner, inside the available area. */
   x = VIDEO_POS_X(owner->pos) + ((int)VIDEO_SCALE_W(owner->dims) - w) / 2;
   y = VIDEO_POS_Y(owner->pos) + ((int)VIDEO_SCALE_H(owner->dims) - h) / 2;
   if (x + w > avail_x + avail_w - margin)
      x = avail_x + avail_w - margin - w;
   if (y + h > avail_y + avail_h - margin)
      y = avail_y + avail_h - margin - h;
   if (x < avail_x + margin) x = avail_x + margin;
   if (y < avail_y + margin) y = avail_y + margin;
   out->pos  = VIDEO_POS_PACK(x, y);
   out->dims = VIDEO_SCALE_PACK(w, h);
}

/* --- Utility window rows ------------------------------------------------ */

char *companion_window_row(struct settings *settings,
      enum companion_window id, size_t *len)
{
   if (!settings)
      return NULL;
   switch (id)
   {
      case COMPANION_WINDOW_CORE_OPTIONS:
         *len = sizeof(settings->arrays.desktop_menu_core_options_window);
         return settings->arrays.desktop_menu_core_options_window;
      case COMPANION_WINDOW_CONTROLS:
         *len = sizeof(settings->arrays.desktop_menu_controls_window);
         return settings->arrays.desktop_menu_controls_window;
      case COMPANION_WINDOW_SHADER_PARAMS:
         *len = sizeof(settings->arrays.desktop_menu_shader_params_window);
         return settings->arrays.desktop_menu_shader_params_window;
      case COMPANION_WINDOW_CHEATS:
         *len = sizeof(settings->arrays.desktop_menu_cheats_window);
         return settings->arrays.desktop_menu_cheats_window;
      default:
         break;
   }
   return NULL;
}

size_t companion_window_row_format(char *s, size_t len,
      const companion_rect_t *r)
{
   return (size_t)snprintf(s, len, "%d,%d,%u,%u",
         VIDEO_POS_X(r->pos), VIDEO_POS_Y(r->pos),
         VIDEO_SCALE_W(r->dims), VIDEO_SCALE_H(r->dims));
}

bool companion_window_row_parse(const char *s, companion_rect_t *r)
{
   long v[4];
   int  i;
   char *end;
   if (string_is_empty(s))
      return false;
   for (i = 0; i < 4; i++)
   {
      v[i] = strtol(s, &end, 10);
      if (end == s || (i < 3 ? *end != ',' : *end != '\0'))
         return false;
      s = end + 1;
   }
   if (     v[0] < -32768 || v[0] > 32767 || v[1] < -32768 || v[1] > 32767
         || v[2] <= 0     || v[2] > 32767 || v[3] <= 0     || v[3] > 32767)
      return false;
   r->pos  = VIDEO_POS_PACK((int)v[0], (int)v[1]);
   r->dims = VIDEO_SCALE_PACK((unsigned)v[2], (unsigned)v[3]);
   return true;
}

bool companion_theme_is_dark(unsigned theme, bool system_dark)
{
   return theme == COMPANION_THEME_DARK
      || (theme == COMPANION_THEME_SYSTEM && system_dark);
}

bool companion_theme_parse_color(const char *s, uint32_t *rgb)
{
   uint32_t v = 0;
   size_t   n = 0;
   if (!s)
      return false;
   if (*s == '#')
      s++;
   for (; s[n]; n++)
   {
      if (!isxdigit((unsigned char)s[n]))
         return false;
      v = (v << 4) | (uint32_t)(s[n] <= '9' ? s[n] - '0' : (s[n] | 0x20) - 'a' + 10);
   }
   if (n == 3)
      v = ((v >> 8) & 0xf) * 0x110000 + ((v >> 4) & 0xf) * 0x1100 + (v & 0xf) * 0x11;
   else if (n != 6)
      return false;
   *rgb = v;
   return true;
}

uint32_t companion_theme_color(enum companion_color color,
      uint32_t highlight_fallback)
{
   /* The values of the dark style sheet of the Qt frontend */
   switch (color)
   {
      case COMPANION_COLOR_WINDOW:         return 0x353535;
      case COMPANION_COLOR_PANEL:          return 0x424242;
      case COMPANION_COLOR_INPUT:          return 0x191919;
      case COMPANION_COLOR_TEXT:           return 0xffffff;
      case COMPANION_COLOR_DISABLED:       return 0x7f7f7f;
      case COMPANION_COLOR_BORDER:         return 0x505050;
      case COMPANION_COLOR_BUTTON:         return 0x464646;
      case COMPANION_COLOR_BUTTON_HOT:     return 0x5a5a5a;
      case COMPANION_COLOR_BUTTON_DOWN:    return 0x2d2d2d;
      case COMPANION_COLOR_HIGHLIGHT_TEXT: return 0xffffff;
      case COMPANION_COLOR_HIGHLIGHT:
         {
            uint32_t rgb;
            settings_t *settings = config_get_ptr();
            if (settings && companion_theme_parse_color(
                     settings->arrays.desktop_menu_highlight_color, &rgb))
               return rgb;
         }
         return highlight_fallback;
      default:
         break;
   }
   return 0;
}

void companion_core_notify_refresh(companion_core_t *core)
{
   if (core && core->cb.on_notify_refresh)
      core->cb.on_notify_refresh(core->ud);
}

void companion_core_notify_thumbnails(companion_core_t *core,
      const char *playlist_path)
{
   size_t i, n;
   if (!core || !core->cb.on_thumbnails_changed)
      return;
   /* All Playlists shows rows of every playlist */
   if (     !core->all_mode
         && (!core->playlist || !string_is_equal(playlist_path,
               playlist_get_conf_path(core->playlist))))
   {
      /* or an appended one */
      n = core->appended ? core->appended->size : 0;
      for (i = 0; i < n; i++)
         if (string_is_equal(playlist_path, core->appended->rows[i].text))
            break;
      if (i == n)
         return;
   }
   core->cb.on_thumbnails_changed(core->ud);
}

playlist_t *companion_core_playlist_open_private(companion_core_t *core,
      const char *path)
{
   playlist_config_t *cfg = &core->playlist_cfg;
   if (!core || string_is_empty(path))
      return NULL;
   companion_core_playlist_config_init(cfg, path);
   return playlist_init(cfg);
}

struct companion_archive_member
{
   char *name;
   size_t capacity;
   size_t length;
   unsigned count;
};

static void companion_core_first_member(const char *name, void *ctx)
{
   struct companion_archive_member *member = (struct companion_archive_member*)ctx;
   if (!member->count)
      member->length = strlcpy(member->name, name, member->capacity);
   if (member->count < 2)
      member->count++;
}

size_t companion_core_resolve_content_path(companion_core_t *core,
      const char *path, char *s, size_t len)
{
   size_t _len;

   if (!s || !len)
      return 0;
   s[0] = '\0';
   if (!core || string_is_empty(path))
      return 0;

   _len = strlcpy(s, path, len);

   if (_len < len - 1 && path_is_compressed_file(path))
   {
      struct companion_archive_member member;
      /* Keep the archive path terminated until the complete listing
       * confirms that the borrowed name was the only member. */
      member.name     = s + _len + 1;
      member.capacity = len - _len - 1;
      member.length   = 0;
      member.count    = 0;
      if (file_archive_visit_names(path, companion_core_first_member, &member)
            && member.count == 1)
      {
         s[_len++] = '#';
         _len += member.length;
      }
   }
   return _len;
}

/* As playlist_push(); with @dedup, a path it shows absent is pushed
 * without the push's own search of every entry, which would find
 * nothing - the outcome the same, a bulk add linear rather than
 * quadratic. A path it shows present takes the full push, which moves
 * an entry for the same core to the top or adds one for another. */
static bool companion_core_push_entry(playlist_t *playlist,
      playlist_dedup_t *dedup, const char *content_path, const char *label,
      const char *core_path, const char *core_name, const char *db_name)
{
   struct playlist_entry entry;

   memset(&entry, 0, sizeof(entry));
   /* playlist_push() reads the entry as const; the casts are safe. */
   entry.path      = (char*)content_path;
   entry.label     = (char*)label;
   entry.core_path = (char*)(string_is_empty(core_path) ? "DETECT" : core_path);
   entry.core_name = (char*)(string_is_empty(core_name) ? "DETECT" : core_name);
   entry.crc32     = (char*)"00000000|crc";
   entry.db_name   = (char*)db_name;

   if (dedup && !playlist_dedup_check_add(dedup, playlist, content_path, true))
      return playlist_push_unchecked(playlist, &entry);
   return playlist_push(playlist, &entry);
}

bool companion_core_playlist_push(companion_core_t *core,
      playlist_t *playlist, const char *content_path, const char *label,
      const char *core_path, const char *core_name, const char *db_name)
{
   if (!core || !playlist || string_is_empty(content_path))
      return false;
   return companion_core_push_entry(playlist, NULL, content_path, label,
         core_path, core_name, db_name);
}

/* --- Thumbnail downloads ----------------------------------------------- */

#ifdef HAVE_NETWORKING

/* Sent as a request header: the download keeps its own User-Agent */
#define COMPANION_DL_USER_AGENT   "User-Agent: RetroArch-WIMP/" \
   PACKAGE_VERSION "\r\n"
#define COMPANION_DL_THUMB_EXT    ".png"

/* Task user data. Owned by the task chain; the core only points at it
 * while the transfer is in flight, and clears d->core if it goes away
 * first (companion_core_download_orphan), so a late callback finds no
 * one to notify and just frees it. */
typedef struct companion_download
{
   companion_core_t *core;
   retro_task_t *task;
   char db_name[NAME_MAX_LENGTH];
   char label[NAME_MAX_LENGTH];
   char subdir[64];
   char output_path[PATH_MAX_LENGTH];
} companion_download_t;

static void companion_core_download_orphan(companion_core_t *core)
{
   if (core->download)
   {
      core->download->core = NULL;
      core->download       = NULL;
   }
}

static companion_download_t *companion_core_download_new(
      companion_core_t *core, const char *db_name, const char *label,
      const char *subdir)
{
   companion_download_t *d = (companion_download_t*)calloc(1, sizeof(*d));
   if (!d)
      return NULL;
   d->core = core;
   strlcpy(d->db_name, db_name ? db_name : "", sizeof(d->db_name));
   strlcpy(d->label,   label   ? label   : "", sizeof(d->label));
   strlcpy(d->subdir,  subdir  ? subdir  : "", sizeof(d->subdir));
   return d;
}

/* Detach @d from its core (the transfer is over) and free it. */
static void companion_core_download_done(companion_download_t *d)
{
   if (d->core && d->core->download == d)
      d->core->download = NULL;
   free(d);
}

/* The transfer streamed the image to d->output_path as it arrived and
 * replaced any file there only if it finished cleanly with a 2xx. */
static void companion_core_download_http_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   const http_transfer_data_t *data = (const http_transfer_data_t*)task_data;
   companion_download_t *d          = (companion_download_t*)user_data;
   companion_core_t *core;
   bool ok;

   (void)task;
   if (!d)
      return;

   ok   = data && data->status >= 200 && data->status <= 299
      && (!err || !*err);
   if (!ok)
      RARCH_ERR("[Companion] Download failed (HTTP %d)%s%s.\n",
            data ? data->status : 0, err && *err ? ": " : "",
            err ? err : "");
   core = d->core;

   if (core && core->cb.on_thumbnail_downloaded)
      core->cb.on_thumbnail_downloaded(core->ud, d->db_name, d->label,
            d->subdir, ok ? d->output_path : NULL, ok);
   companion_core_download_done(d);
}

bool companion_core_thumbnail_download(companion_core_t *core,
      const char *db_name, const char *label, const char *content_path,
      const char *subdir)
{
   char url[PATH_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   char *encoded = NULL;
   size_t _len;
   companion_download_t *d;
   settings_t *settings = config_get_ptr();

   if (!core || core->download || string_is_empty(db_name)
         || string_is_empty(label) || string_is_empty(subdir))
      return false;

   /* Saved where the display looks first; the server names its file
    * by the same key, as the menu's downloader asks for it. */
   if (!companion_core_thumbnail_save_path(core, db_name, subdir, label,
            content_path, url, sizeof(url)))
      return false;
   /* <name>: the file name less its .png */
   _len = strlen(path_basename(url)) - STRLEN_CONST(COMPANION_DL_THUMB_EXT);
   strlcpy(name, path_basename(url), MIN(_len + 1, sizeof(name)));

   d = companion_core_download_new(core, db_name, name, subdir);
   if (!d)
      return false;

   /* <thumbnails>/<db>/<subdir>/<name>.png */
   companion_core_thumbnail_dir(core, db_name, subdir,
         d->output_path, sizeof(d->output_path));
   path_mkdir(d->output_path);
   strlcpy(d->output_path, url, sizeof(d->output_path));

   /* <thumbnail server>/<db>/<subdir>/<name>.png, each path
    * component percent-encoded. */
   _len  = strlcpy(url, (settings && *settings->paths.network_thumbnails_url)
         ? settings->paths.network_thumbnails_url
         : FILE_PATH_CORE_THUMBNAILS_URL, sizeof(url));
   if (!_len || url[_len - 1] != '/')
      _len += strlcpy(url + _len, "/", sizeof(url) - _len);
   net_http_urlencode(&encoded, db_name);
   _len += strlcpy(url + _len, encoded ? encoded : db_name, sizeof(url) - _len);
   free(encoded); encoded = NULL;
   _len += strlcpy(url + _len, "/", sizeof(url) - _len);
   _len += strlcpy(url + _len, subdir, sizeof(url) - _len);
   _len += strlcpy(url + _len, "/", sizeof(url) - _len);
   net_http_urlencode(&encoded, name);
   _len += strlcpy(url + _len, encoded ? encoded : name, sizeof(url) - _len);
   free(encoded);
   strlcpy(url + _len, COMPANION_DL_THUMB_EXT, sizeof(url) - _len);

   RARCH_LOG("[Companion] Downloading \"%s\".\n", url);

   d->task = (retro_task_t*)task_push_http_download_file_with_headers(url,
         d->output_path, true, NULL, COMPANION_DL_USER_AGENT,
         companion_core_download_http_cb, d);
   if (!d->task)
   {
      RARCH_ERR("[Companion] Failed to start thumbnail transfer.\n");
      free(d);
      return false;
   }
   core->download = d;
   return true;
}

void companion_core_download_cancel(companion_core_t *core)
{
   if (!core || !core->download)
      return;
   if (core->download->task)
      task_set_flags(core->download->task, RETRO_TASK_FLG_CANCELLED, true);
   /* The task's callback still runs and frees the user data; it must
    * not report into a UI that considers the transfer gone. */
   companion_core_download_orphan(core);
}

bool companion_core_download_active(companion_core_t *core)
{
   return core && core->download;
}

#else /* !HAVE_NETWORKING */

bool companion_core_thumbnail_download(companion_core_t *core,
      const char *db_name, const char *label, const char *content_path,
      const char *subdir)
{
   (void)core; (void)db_name; (void)label; (void)content_path; (void)subdir;
   return false;
}

void companion_core_download_cancel(companion_core_t *core) { (void)core; }
bool companion_core_download_active(companion_core_t *core)
{
   (void)core;
   return false;
}

#endif
