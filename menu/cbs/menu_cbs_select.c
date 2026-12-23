/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <queues/task_queue.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../menu_driver.h"
#include "../menu_cbs.h"
#include "../menu_entries.h"
#include "../menu_setting.h"
#include "../../tasks/tasks_internal.h"

#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay.h"
#endif

#ifndef BIND_ACTION_SELECT
#define BIND_ACTION_SELECT(cbs, name) (cbs)->action_select = (name)
#endif

static int action_select_default(struct menu_row_view *entry, size_t idx)
{
   int ret                    = 0;
   enum menu_action action    = MENU_ACTION_NOOP;
   menu_file_list_cbs_t *cbs  = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_list_t *menu_list     = menu_st->entries.list;
   menu_rows_t *selection_buf = menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;

   if (selection_buf)
      if (!(cbs = (menu_file_list_cbs_t*)
         menu_rows_get_actiondata_at_offset(selection_buf, idx)))
         return -1;

   if (cbs)
   {
      if (cbs->setting)
      {
         switch (cbs->setting->type)
         {
            case ST_BOOL:
            case ST_INT:
            case ST_UINT:
            case ST_SIZE:
            case ST_FLOAT:
            case ST_STRING_OPTIONS:
               if (cbs->action_ok)
                  action     = MENU_ACTION_OK;
               else
                  action     = MENU_ACTION_RIGHT;
               break;
            case ST_PATH:
            case ST_DIR:
            case ST_ACTION:
            case ST_STRING:
            case ST_BIND:
               action        = MENU_ACTION_OK;
               break;
            default:
               break;
         }
      }

      if (action == MENU_ACTION_NOOP)
      {
         if (cbs->action_ok)
            action     = MENU_ACTION_OK;
         else
         {
            if (cbs->action_start)
               action = MENU_ACTION_START;
            if (cbs->action_right)
               action = MENU_ACTION_RIGHT;
         }
      }
   }

   if (action != MENU_ACTION_NOOP)
   {
      /* The iterate loop already resolved the raw action fields.
       * Pointer and search callers may supply a display-only view.
       * Keep the nested action independent of that view and its lifetime. */
      if (entry != &menu_st->iterate_entry)
      {
         struct menu_row_view nested;
         char action_label[MENU_LABEL_MAX_LENGTH];
         char action_path[NAME_MAX_LENGTH];
         MENU_ENTRY_INITIALIZE(nested);
         nested.path_buffer = action_path;
         nested.flags = MENU_ENTRY_FLAG_PATH_ENABLED | MENU_ENTRY_FLAG_LABEL_ENABLED;
         menu_entry_get(&nested, 0, idx, NULL, false);
         menu_entry_keep_label(&nested, action_label);
         ret = menu_entry_action(&nested, idx, action);
      }
      else
         ret = menu_entry_action(entry, idx, action);
   }

   task_queue_check();

   return ret;
}

static int action_select_path_use_directory(struct menu_row_view *entry, size_t idx)
{
   return action_ok_path_use_directory(entry->path, entry->label,
         entry->type, idx, 0 /* unused */);
}

static int action_select_core_setting(struct menu_row_view *entry, size_t idx)
{
   return action_ok_core_option_dropdown_list(entry->path, entry->label,
         entry->type, idx, 0);
}

static int menu_cbs_init_bind_select_compare_type(
      menu_file_list_cbs_t *cbs, unsigned type)
{
   switch (type)
   {
      case FILE_TYPE_USE_DIRECTORY:
         BIND_ACTION_SELECT(cbs, action_select_path_use_directory);
         break;
      default:
         return -1;
   }

   return 0;
}

int menu_cbs_init_bind_select(menu_file_list_cbs_t *cbs,
      const char *path, const char *label, unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   BIND_ACTION_SELECT(cbs, action_select_default);

   if ((type >= MENU_SETTINGS_CORE_OPTION_START) &&
       (type < MENU_SETTINGS_CHEEVOS_START))
   {
      BIND_ACTION_SELECT(cbs, action_select_core_setting);
      return 0;
   }

   if (menu_cbs_init_bind_select_compare_type(cbs, type) == 0)
      return 0;

   return -1;
}
