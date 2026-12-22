/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2022 - Daniel De Matteis
 *  Copyright (C) 2019-2022 - James Leaver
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
#include <compat/strcasestr.h>
#include <compat/strl.h>
#include <stdlib.h>
#include <string.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "menu_driver.h"
#include "menu_displaylist.h"
#include "../file_path_special.h"
#include "../core_info.h"
#include "../msg_hash_lbl_str.h"
#include "../gfx/gfx_surface.h"

#define CONTENTLESS_CORE_ICON_DEFAULT "default.png"

struct contentless_record
{
   const char *id;
   union
   {
      contentless_core_info_entry_t info;
      gfx_surface_t *icon;
   } data;
};

struct contentless_table
{
   struct contentless_record *rows;
   size_t count;
};

typedef struct
{
   struct contentless_table info_entries;
   struct contentless_table icons;
   gfx_surface_t *fallback;
   bool icons_enabled;
} contentless_cores_state_t;

static contentless_cores_state_t *contentless_cores_state = NULL;

static int contentless_compare_id(const void *a, const void *b)
{
   return strcmp(((const struct contentless_record*)a)->id,
         ((const struct contentless_record*)b)->id);
}

/* Core info can be reloaded independently. Keep the keys in the same
 * allocation as the records, in each table's own lifetime. */
static bool contentless_table_init(struct contentless_table *table,
      core_info_list_t *list)
{
   size_t i, n = 0, bytes = 0;
   char *text;
   if (!list)
      return false;
   for (i = 0; i < list->count; i++)
   {
      core_info_t *core = core_info_get(list, i);
      if (core && (core->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME) && core->core_file_id.str)
      {
         size_t len = strlen(core->core_file_id.str) + 1;
         if (len > SIZE_MAX - bytes)
            return false;
         bytes += len;
         n++;
      }
   }
   if (!n || n > (SIZE_MAX - bytes) / sizeof(*table->rows))
      return false;
   table->rows = (struct contentless_record*)calloc(1, n * sizeof(*table->rows) + bytes);
   if (!table->rows)
      return false;
   text = (char*)(table->rows + n);
   for (i = 0; i < list->count; i++)
   {
      core_info_t *core = core_info_get(list, i);
      if (core && (core->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME) && core->core_file_id.str)
      {
         size_t len = strlen(core->core_file_id.str) + 1;
         table->rows[table->count++].id = text;
         memcpy(text, core->core_file_id.str, len);
         text += len;
      }
   }
   qsort(table->rows, n, sizeof(*table->rows), contentless_compare_id);
   return true;
}

static struct contentless_record *contentless_lookup(struct contentless_table *table,
      const char *id)
{
   size_t lo = 0, hi = table->count;
   if (!id)
      return NULL;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = strcmp(id, table->rows[mid].id);
      if (!cmp)
         return &table->rows[mid];
      if (cmp < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

static void contentless_cores_free_runtime_info(
      contentless_core_runtime_info_t *runtime_info)
{
   if (!runtime_info)
      return;

   if (runtime_info->runtime_str)
   {
      free(runtime_info->runtime_str);
      runtime_info->runtime_str = NULL;
   }

   if (runtime_info->last_played_str)
   {
      free(runtime_info->last_played_str);
      runtime_info->last_played_str = NULL;
   }

   runtime_info->status = CONTENTLESS_CORE_RUNTIME_UNKNOWN;
}

static void contentless_cores_free_info_entries(
      contentless_cores_state_t *state)
{
   size_t i;
   for (i = 0; i < state->info_entries.count; i++)
   {
      contentless_core_info_entry_t *entry = &state->info_entries.rows[i].data.info;
      free(entry->licenses_str);
      contentless_cores_free_runtime_info(&entry->runtime);
   }
   free(state->info_entries.rows);
   state->info_entries.rows = NULL;
   state->info_entries.count = 0;
}

static void contentless_cores_init_info_entries(
      contentless_cores_state_t *state)
{
   size_t i;
   core_info_list_t *core_info_list = NULL;

   if (!state)
      return;

   /* Free any existing entries */
   contentless_cores_free_info_entries(state);

   /* Create an entry for each contentless core */
   core_info_get_list(&core_info_list);

   if (!contentless_table_init(&state->info_entries, core_info_list))
      return;

   for (i = 0; i < core_info_list->count; i++)
   {
      core_info_t *core_info = core_info_get(core_info_list, i);

      if (    core_info
          && (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME))
      {
         char licenses_str[MENU_LABEL_MAX_LENGTH];
         struct contentless_record *row = contentless_lookup(&state->info_entries,
               core_info->core_file_id.str);
         contentless_core_info_entry_t *entry;
         size_t _len;
         if (!row)
            continue;
         entry = &row->data.info;
         free(entry->licenses_str);

         _len                 = strlcpy(licenses_str,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INFO_LICENSES),
               sizeof(licenses_str) - 3);
         licenses_str[  _len] = ':';
         licenses_str[++_len] = ' ';
         licenses_str[++_len] = '\0';

         /* Populate licences string */
         if (core_info->licenses)
            core_info_format_list(
                          licenses_str + _len,
                  sizeof(licenses_str) - _len,
                  core_info->licenses);
         /* No license found - set to N/A */
         else
            strlcpy(licenses_str       + _len,
                  msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE),
                  sizeof(licenses_str) - _len);

         entry->licenses_str            = strdup(licenses_str);

         /* Initialise runtime info */
         entry->runtime.runtime_str     = NULL;
         entry->runtime.last_played_str = NULL;
         entry->runtime.status          = CONTENTLESS_CORE_RUNTIME_UNKNOWN;
      }
   }
}

void menu_contentless_cores_set_runtime(const char *core_id,
      const contentless_core_runtime_info_t *runtime_info)
{
   struct contentless_record *row;
   contentless_core_info_entry_t *info_entry;

   if (   !contentless_cores_state
       || !runtime_info
       || (!core_id || !*core_id))
      return;

   row = contentless_lookup(&contentless_cores_state->info_entries, core_id);
   if (!row)
      return;
   info_entry = &row->data.info;

   if (runtime_info->runtime_str && *runtime_info->runtime_str)
   {
      if (info_entry->runtime.runtime_str)
         free(info_entry->runtime.runtime_str);

      info_entry->runtime.runtime_str = strdup(runtime_info->runtime_str);
   }

   if (runtime_info->last_played_str && *runtime_info->last_played_str)
   {
      if (info_entry->runtime.last_played_str)
         free(info_entry->runtime.last_played_str);

      info_entry->runtime.last_played_str = strdup(runtime_info->last_played_str);
   }

   info_entry->runtime.status = runtime_info->status;
}

void menu_contentless_cores_get_info(const char *core_id,
      const contentless_core_info_entry_t **info)
{
   struct contentless_record *row;
   if (!info)
      return;
   row = contentless_cores_state ? contentless_lookup(
         &contentless_cores_state->info_entries, core_id) : NULL;
   *info = row ? &row->data.info : NULL;
}

void menu_contentless_cores_flush_runtime(void)
{
   size_t i;
   contentless_cores_state_t *state = contentless_cores_state;
   if (state)
      for (i = 0; i < state->info_entries.count; i++)
         contentless_cores_free_runtime_info(&state->info_entries.rows[i].data.info.runtime);
}

static void contentless_cores_unload_icons(contentless_cores_state_t *state)
{
   size_t i;
   if (!state)
      return;
   gfx_surface_free(state->fallback);
   state->fallback = NULL;
   for (i = 0; i < state->icons.count; i++)
      gfx_surface_free(state->icons.rows[i].data.icon);
   free(state->icons.rows);
   state->icons.rows = NULL;
   state->icons.count = 0;
}

static void contentless_cores_load_icons(contentless_cores_state_t *state)
{
   size_t i;
   char icon_path[PATH_MAX_LENGTH];
   char icon_directory[DIR_MAX_LENGTH];
   bool rgba_supported              = gfx_surface_wants_rgba();
   core_info_list_t *core_info_list = NULL;

   if (!state)
      return;

   /* Unload any existing icons */
   contentless_cores_unload_icons(state);

   if (!state->icons_enabled)
      return;

   /* Get icon directory */
   fill_pathname_application_special(icon_directory,
         sizeof(icon_directory),
         APPLICATION_SPECIAL_DIRECTORY_ASSETS_SYSICONS);

   if (!*icon_directory)
      return;

   /* Load fallback icon */
   fill_pathname_join_special(icon_path, icon_directory,
         CONTENTLESS_CORE_ICON_DEFAULT, sizeof(icon_path));

   if (path_is_valid(icon_path))
   {
      state->fallback = gfx_surface_new_still(
            gfx_display_texture_filter());
      gfx_surface_submit_path(state->fallback, icon_path,
            rgba_supported);
   }

   /* Get icons for all contentless cores */
   core_info_get_list(&core_info_list);

   if (!contentless_table_init(&state->icons, core_info_list))
      return;

   for (i = 0; i < core_info_list->count; i++)
   {
      core_info_t *core_info = core_info_get(core_info_list, i);

      size_t name_len = 0;
      const char *icon_name = core_info
            ? core_info_first_database(core_info, false, &name_len) : NULL;

      if (icon_name && (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME))
      {
         size_t _len = fill_pathname_join_special(icon_path, icon_directory,
               "", sizeof(icon_path));
         if (_len >= sizeof(icon_path) || name_len >= sizeof(icon_path) - _len)
            continue;
         core_info_copy_token(icon_path + _len, sizeof(icon_path) - _len,
               icon_name, name_len);
         _len += name_len;
         /* The join returns the length it wanted, not what fit: a
          * database name too long for the buffer and ".png" would be
          * written past its end. No such file can be opened anyway. */
         if (_len + 5 > sizeof(icon_path))
            continue;
         icon_path[  _len]       = '.';
         icon_path[++_len]       = 'p';
         icon_path[++_len]       = 'n';
         icon_path[++_len]       = 'g';
         icon_path[++_len]       = '\0';

         if (!path_is_valid(icon_path))
            continue;

         {
            struct contentless_record *row = contentless_lookup(&state->icons,
                  core_info->core_file_id.str);
            gfx_surface_t *icon;
            if (!row)
               continue;
            icon = gfx_surface_new_still(
                  gfx_display_texture_filter());
            if (!icon)
               continue;

            gfx_surface_free(row->data.icon);
            row->data.icon = icon;
            gfx_surface_submit_path(icon, icon_path, rgba_supported);
         }
      }
   }
}

uintptr_t menu_contentless_cores_get_entry_icon(const char *core_id)
{
   contentless_cores_state_t *state = contentless_cores_state;
   struct contentless_record *row;
   if (   !state
       || !state->icons_enabled
       || (!core_id || !*core_id))
      return 0;
   row = contentless_lookup(&state->icons, core_id);
   if (row && row->data.icon)
      return GFX_SURFACE_HANDLE(row->data.icon);
   return GFX_SURFACE_HANDLE(state->fallback);
}

void menu_contentless_cores_context_init(void)
{
   if (contentless_cores_state)
      contentless_cores_load_icons(contentless_cores_state);
}

void menu_contentless_cores_context_deinit(void)
{
   if (contentless_cores_state)
      contentless_cores_unload_icons(contentless_cores_state);
}

void menu_contentless_cores_free(void)
{
   if (!contentless_cores_state)
      return;

   contentless_cores_free_info_entries(contentless_cores_state);
   contentless_cores_unload_icons(contentless_cores_state);
   free(contentless_cores_state);
   contentless_cores_state = NULL;
}

unsigned menu_displaylist_contentless_cores(menu_rows_t *list,
      enum menu_contentless_cores_display_type core_display_type)
{
   unsigned count                   = 0;
   core_info_list_t *core_info_list = NULL;

   /* Get core list */
   core_info_get_list(&core_info_list);

   if (core_info_list)
   {
      size_t i;
      size_t menu_index = 0;

      /* Sort cores alphabetically */
      core_info_qsort(core_info_list, CORE_INFO_LIST_SORT_DISPLAY_NAME);

      /* Loop through cores */
      for (i = 0; i < core_info_list->count; i++)
      {
         core_info_t *core_info = core_info_get(core_info_list, i);

         if (core_info)
         {
            switch (core_display_type)
            {
               case MENU_CONTENTLESS_CORES_DISPLAY_ALL:
                  if (!(core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME))
                     continue;
                  break;
               case MENU_CONTENTLESS_CORES_DISPLAY_SINGLE_PURPOSE:
                  if (!(     (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME)
                          && (core_info->flags & CORE_INFO_FLAG_SINGLE_PURPOSE)))
                     continue;
                  break;
               case MENU_CONTENTLESS_CORES_DISPLAY_CUSTOM:
                  if (!(      (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME)
                          && !(core_info->flags & CORE_INFO_FLAG_IS_STANDALONE_EXEMPT)))
                     continue;
                  break;
               default:
                  break;
            }

            /* Valid core if we have reached here */
            if (menu_entries_append(list,
                     core_info->path,
                     core_info->core_file_id.str,
                     MENU_ENUM_LABEL_CONTENTLESS_CORE,
                     MENU_SETTING_ACTION_CONTENTLESS_CORE_RUN,
                     0, 0, NULL))
            {
               menu_rows_set_alt_at_offset(
                     list, menu_index, core_info->display_name);

               menu_index++;
               count++;
            }
         }
      }
   }

   /* Initialise global state, if required */
   if (!contentless_cores_state && (count > 0))
   {
      contentless_cores_state = (contentless_cores_state_t*)calloc(1,
            sizeof(*contentless_cores_state));

      if (!contentless_cores_state)
         return count;

      /* Disable icons when using menu drivers without
       * icon support */
      contentless_cores_state->icons_enabled =
            !string_is_equal(menu_driver_ident(), "rgui");

      contentless_cores_init_info_entries(contentless_cores_state);
      contentless_cores_load_icons(contentless_cores_state);
   }

   if (  (count == 0)
       && menu_entries_append(list,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORES_AVAILABLE),
            MENU_ENUM_LABEL_NO_CORES_AVAILABLE_STR,
            MENU_ENUM_LABEL_NO_CORES_AVAILABLE,
            0, 0, 0, NULL))
      count++;

   return count;
}
