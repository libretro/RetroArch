/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2016-2017 - Jean-André Santoni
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

#include <stdio.h>
#include <string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "tasks_internal.h"

#include "../msg_hash.h"
#include "../network/wifi_driver.h"
#include "../verbosity.h"

#define FUNC_PUSH_TASK(funcname, handlerfunc, message) \
   bool funcname(retro_task_callback_t cb) \
   { \
      retro_task_t *task = task_wifi_new(handlerfunc, cb); \
      if (!task) \
         return false; \
      task->title = strdup(msg_hash_to_str(message)); \
      task_wifi_push(task); \
      return true; \
   }

static void task_wifi_scan_handler(retro_task_t *task)
{
   if (!task)
      return;

   driver_wifi_scan();

   task_set_progress(task, 100);
   task_free_title(task);
   task_set_title(task, strdup(msg_hash_to_str(MSG_WIFI_SCAN_COMPLETE)));
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_wifi_enable_handler(retro_task_t *task)
{
   if (!task)
      return;

   driver_wifi_enable(true);

   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_wifi_disable_handler(retro_task_t *task)
{
   if (!task)
      return;

   driver_wifi_enable(false);

   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_wifi_disconnect_handler(retro_task_t *task)
{
   wifi_network_info_t netinfo;
   if (!task)
      return;

   if (driver_wifi_connection_info(&netinfo))
     driver_wifi_disconnect_ssid(&netinfo);

   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void task_wifi_connect_handler(retro_task_t *task)
{
   if (!task)
      return;

   driver_wifi_connect_ssid((const wifi_network_info_t*)task->user_data);

   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* One Wi-Fi task at a time, the driver being used by one at a time,
 * and among themselves only. The rest are held, in order, and pushed
 * as the one ahead of them finishes. Turned away, Connect, Disconnect
 * and the Wi-Fi Enabled toggle did nothing while the networks list's
 * periodic scan ran - the toggle leaving the setting and the driver
 * apart. A scan behind a scan is refused: it would find the same.
 * Frame thread only: the menu pushes them and their callbacks run
 * there. Bounded: past it a task is refused, as all were. */
#define WIFI_TASKS_HELD_MAX 4
static retro_task_t *wifi_tasks_held[WIFI_TASKS_HELD_MAX];
static unsigned      wifi_tasks_held_count = 0;
/* the handler of the Wi-Fi task in flight, or NULL */
static retro_task_handler_t wifi_task_live = NULL;

/* Held requests keep their own callback until submitted. Only the live
 * request needs a saved callback while task_wifi_done occupies its slot. */
static retro_task_callback_t wifi_live_cb;

static void task_wifi_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error);

static void task_wifi_start(retro_task_t *task)
{
   wifi_task_live = task->handler;
   wifi_live_cb   = task->callback;
   task->callback = task_wifi_done;
   task_queue_push(task);
}

static void task_wifi_done(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   retro_task_callback_t cb = wifi_live_cb;
   wifi_task_live = NULL;
   wifi_live_cb   = NULL;
   if (cb)
      cb(task, task_data, user_data, error);

   /* Connect owns the network copy through the caller's callback. */
   if (user_data)
   {
      task->user_data = NULL;
      free(user_data);
   }

   /* A callback with no backlog may already have started another task. */
   if (!wifi_task_live && wifi_tasks_held_count)
   {
      unsigned i;
      retro_task_t *next = wifi_tasks_held[0];
      for (i = 1; i < wifi_tasks_held_count; i++)
         wifi_tasks_held[i - 1] = wifi_tasks_held[i];
      wifi_tasks_held[--wifi_tasks_held_count] = NULL;
      task_wifi_start(next);
   }
}

static retro_task_t *task_wifi_new(retro_task_handler_t handler,
      retro_task_callback_t cb)
{
   retro_task_t *task;
   unsigned i;

   if (wifi_tasks_held_count >= WIFI_TASKS_HELD_MAX)
      return NULL;
   if (handler == task_wifi_scan_handler)
   {
      if (wifi_task_live == task_wifi_scan_handler)
         return NULL;
      for (i = 0; i < wifi_tasks_held_count; i++)
         if (wifi_tasks_held[i]->handler == task_wifi_scan_handler)
            return NULL;
   }
   if (!(task = task_init()))
      return NULL;
   task->handler  = handler;
   task->callback = cb;
   return task;
}

static void task_wifi_push(retro_task_t *task)
{
   if (wifi_task_live || wifi_tasks_held_count)
      wifi_tasks_held[wifi_tasks_held_count++] = task;
   else
      task_wifi_start(task);
}

bool task_push_wifi_connect(retro_task_callback_t cb, void *netptr)
{
   char msg[128];
   retro_task_t *task = task_wifi_new(task_wifi_connect_handler, cb);
   wifi_network_info_t *netinfo = (wifi_network_info_t*)netptr;
   if (!task)
      return false;
   if (!(task->user_data = malloc(sizeof(*netinfo))))
   {
      free(task);
      return false;
   }
   memcpy(task->user_data, netinfo, sizeof(*netinfo));
   snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_WIFI_CONNECTING_TO), netinfo->ssid);
   task->title = strdup(msg);
   task_wifi_push(task);
   return true;
}

FUNC_PUSH_TASK(task_push_wifi_scan,       task_wifi_scan_handler,       MSG_SCANNING_WIRELESS_NETWORKS)
FUNC_PUSH_TASK(task_push_wifi_enable,     task_wifi_enable_handler,     MSG_ENABLING_WIRELESS)
FUNC_PUSH_TASK(task_push_wifi_disable,    task_wifi_disable_handler,    MSG_DISABLING_WIRELESS)
FUNC_PUSH_TASK(task_push_wifi_disconnect, task_wifi_disconnect_handler, MSG_DISCONNECTING_WIRELESS)


