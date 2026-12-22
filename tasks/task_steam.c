/*  RetroArch - A frontend for libretro.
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

#include <compat/strl.h>

#include "tasks_internal.h"
#include "../menu/menu_entries.h"
#include "../runloop.h"
#include "../steam/steam.h"

/* Between asks for the download's progress. */
#define STEAM_DLC_PROGRESS_PARK_USEC 250000

typedef struct steam_core_dlc_install_state
{
   AppId app_id;
   bool has_downloaded;
} steam_core_dlc_install_state_t;

static void task_steam_core_dlc_install_handler(retro_task_t *task)
{
   uint8_t flg;
   int8_t progress;
   steam_core_dlc_install_state_t *state = NULL;
   MistResult result                     = MistResult_Success;
   bool downloading                      = false;
   uint64_t bytes_downloaded             = 0;
   uint64_t bytes_total                  = 0;
   bool cancelled                        = false;

   if (!task)
      return;
   state = (steam_core_dlc_install_state_t*)task->state;

   flg = task_get_flags(task);

   if ((flg & RETRO_TASK_FLG_CANCELLED) > 0)
   {
      cancelled = true;
      goto task_finished;
   }

   result = mist_steam_apps_get_dlc_download_progress(state->app_id, &downloading, &bytes_downloaded, &bytes_total);
   if (MIST_IS_ERROR(result))
      goto task_finished;
   if (!downloading)
   {
      if (state->has_downloaded)
         goto task_finished;
   }
   else
      state->has_downloaded = true;

   /* Min bytes total to avoid division by zero at start */
   if (bytes_total < 1)
      bytes_total = 1;

   progress = (int8_t)((bytes_downloaded * 100) / bytes_total);
   if (progress < 0)
      progress = 0;
   else if (progress > 100)
      progress = 100;

   task_set_progress(task, progress);

   /* Steam has nothing to wake the task with, so it asks again at the
    * rate a progress bar wants. */
   task_queue_park(task, STEAM_DLC_PROGRESS_PARK_USEC);
   return;
task_finished:
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   /* If finished successfully; a cancelled install did not finish */
   if (MIST_IS_SUCCESS(result) && !cancelled)
   {
      char msg[128];
      strlcpy(msg, msg_hash_to_str(MSG_CORE_INSTALLED), sizeof(msg));
      strlcat(msg, (const char*)(state + 1), sizeof(msg));

      runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

}

void task_push_steam_core_dlc_install(
      AppId app_id,
      const char *name)
{
   size_t name_size = strlen(name) + 1;
   char task_title[128];
   retro_task_t *task;
   steam_core_dlc_install_state_t *state;

   if (name_size > (size_t)-1 - sizeof(*state)
         || !(task = task_init_with_state(sizeof(*state) + name_size)))
      return;
   state                 = (steam_core_dlc_install_state_t*)task->state;
   state->app_id         = app_id;
   state->has_downloaded = false;
   memcpy(state + 1, name, name_size);

   strlcpy(task_title, msg_hash_to_str(MSG_CORE_STEAM_INSTALLING), sizeof(task_title));
   strlcat(task_title, name, sizeof(task_title));

   task->handler  = task_steam_core_dlc_install_handler;
   task->title    = strdup(task_title);
   task->progress = 0;
   task->callback = NULL;

   task_queue_push(task);
}
