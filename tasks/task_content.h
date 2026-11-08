/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Higor Euripedes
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
#ifndef TASKS_HANDLER_CONTENT_H
#define TASKS_HANDLER_CONTENT_H

#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>

#include <queues/task_queue.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../content.h"
#include "../retroarch_types.h"

RETRO_BEGIN_DECLS

enum content_mode_load
{
   CONTENT_MODE_LOAD_NONE = 0,
   CONTENT_MODE_LOAD_CONTENT_WITH_CURRENT_CORE_FROM_MENU,
   CONTENT_MODE_LOAD_CONTENT_WITH_FFMPEG_CORE_FROM_MENU,
   CONTENT_MODE_LOAD_CONTENT_WITH_IMAGEVIEWER_CORE_FROM_MENU
};

bool task_push_load_content_with_current_core_from_companion_ui(
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

/* The command line's content, staged: its launch waited for the
 * startup cloud sync on the dummy core. */
bool task_push_load_content_from_cli_staged(content_ctx_info_t *content_info);

bool task_push_load_content_from_cli(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

bool task_push_load_new_core(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

#ifdef HAVE_IMAGEVIEWER
struct clipboard_image;
bool task_push_clipboard_image(struct clipboard_image *image);
struct clipboard_image *task_content_pending_image(void);
#endif

bool task_push_start_builtin_core(content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

bool task_push_start_current_core(content_ctx_info_t *content_info);

bool task_push_start_dummy_core(content_ctx_info_t *content_info);
bool task_push_unload_dummy_core(content_ctx_info_t *content_info);

/* True for the task of a content load stage that runs the core's own
 * load or unload, or the driver rebuild - work no slicing can shorten
 * (the slow-handler watchdog does not count it).  The close's wait
 * for a state task is not one: it only polls. */
bool task_content_is_load_stage(const retro_task_t *task);

/* Whether a content load is in progress. */
bool task_content_load_pending(void);

/* A staged session owns the next core selection. */
bool task_content_session_load_pending(void);

#if defined(_WIN32) && defined(HAVE_THREADS)
/* Native pickers reserve the paths until their load request returns. */
bool task_content_win32_load_begin(void);
void task_content_win32_load_end(void);
#endif

/* Filesystem check for an explicit core path; run from a task handler. */
bool task_content_explicit_core_exists(const char *path);

enum content_session_cancel
{
   CONTENT_SESSION_CANCEL_CLOSE,
   CONTENT_SESSION_CANCEL_UNLOAD,
   CONTENT_SESSION_CANCEL_QUIT
};

/* Revoke a session launch. True if the job took over the unload request. */
bool task_content_cancel_session_load(enum content_session_cancel reason);

/* The staged launch's drivers are ready for session bring-up. */
bool task_content_session_waiting(void);

/* Finish a staged launch, including closing a failed session.
 * Returns false if no staged launch is waiting for bring-up. */
bool task_content_session_finished(bool ok);
#ifdef HAVE_CORE_LOAD_CHECK
/* After a refused probe of core_path from a user's action with no load
 * after it: parks a core load for when its check passes or the user
 * answers the Security Warning */
bool task_content_park_core_load(const char *core_path);
/* As task_content_park_core_load(), and the answered load starts a core
 * that runs without content */
bool task_content_park_core_start(const char *core_path);
/* The companion UI's Load Core: opens core_path, then parks it if the
 * check refused it, else starts it if it runs without content */
void task_content_load_core_start(const char *core_path);
/* After a refused probe of core_path from a user's action that can't
 * park it: says it wasn't loaded and how to trust it. False when the
 * check didn't refuse it. */
bool task_content_core_refused_notify(const char *core_path);
/* Marks the staged load in flight: if the check refuses its core,
 * refused() takes it, with the core's path, before the dummy core
 * starts in its place, and the load is not parked */
void task_content_load_no_park(bool (*refused)(const char *core_path));
/* A load's core init failed, before its dummy core starts: hands a
 * marked load's refused core to its refused(). True when that took it. */
bool task_content_load_refused(const char *core_path);
/* A startup load refused, or waiting for the first run's seed: runs
 * again from the dummy core, as a menu load, or with no menu as a
 * staged load that quits RetroArch if it fails */
bool task_content_park_startup(const char *core_path,
      const char *content_path);
/* A load of path from outside the menu while a Security Warning waits:
 * says to answer it first and returns true, so the caller refuses it
 * before it writes anything */
bool task_content_warning_waits(const char *path);
#endif

#ifdef HAVE_MENU
void task_content_firmware_download(void);
#endif

/* Every task_push_load_* entry point below (the CLI one excepted, which
 * is startup itself and loads in one go) starts the load as a chain of
 * main-thread tasks of the frontend's queue and returns; the load is
 * done when runloop_is_content_switching() reads false again. */

bool task_push_load_content_with_new_core_from_companion_ui(
      const char *core_path,
      const char *fullpath,
      const char *label,
      const char *db_name,
      const char *crc32,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data);

#ifdef HAVE_MENU
bool task_push_load_content_with_new_core_from_menu(
      const char *core_path,
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);


bool task_push_load_content_from_playlist_from_menu(
      const char *core_path,
      const char *fullpath,
      const char *label,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data);

bool task_push_load_contentless_core_from_menu(
      const char *core_path);
#endif

bool task_push_load_content_with_core(
      const char *fullpath,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

bool task_push_load_subsystem_with_core(
      const char *fullpath,
      const char *label,
      content_ctx_info_t *content_info,
      enum rarch_core_type type,
      retro_task_callback_t cb,
      void *user_data);

/* Main-thread request. True reserves a load and queues ROM validation;
 * false invokes no callback. Validation failure completes
 * via cb before any switch. The request copies the paths and takes only
 * the optional environ_get from content_info (no startup arguments).
 * On completion cb receives user_data as its user_data. */
bool task_push_load_session_with_core(
      const char *core_path,
      const char *const *roms,
      unsigned count,
      content_ctx_info_t *content_info,
      retro_task_callback_t cb,
      void *user_data);


RETRO_END_DECLS

#endif
