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

#ifndef __RARCH_FILE_H
#define __RARCH_FILE_H

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_miscellaneous.h>
#include <queues/task_queue.h>

#include "frontend/frontend_driver.h"

RETRO_BEGIN_DECLS

typedef struct content_ctx_info
{
   char **argv;                    /* Argument variable list. */
   void *args;                     /* Arguments passed from callee */
   environment_get_t environ_get;  /* Function passed for environment_get function */
   int argc;                       /* Argument count. */
} content_ctx_info_t;

/* Load a state from memory. */
bool content_load_state_from_ram(void);

/* Save a state to memory. */
bool content_save_state_to_ram(void);

/* Finishes a save written to filestream_atomic_temp_name(@path): moved
 * over @path if @ok, deleted otherwise. A temporary file that could not
 * be moved is kept only when it holds the one complete copy left. */
bool content_finish_tmp(const char *path, bool ok);

/* Save a ram state from memory to disk. */
bool content_ram_state_to_file(const char *path);

/* Load a state from disk to memory. */
bool content_load_state(const char* path, bool load_to_backup_buffer, bool autoload);

/* @cb, when this returns true, is told once the state is applied:
 * task_data is its path, and error is set if it was not. */
bool content_load_state_notify(const char* path, bool load_to_backup_buffer,
      bool autoload, retro_task_callback_t cb, void *user_data);

/* Save a state from memory to disk. */
bool content_save_state(const char *path, bool save_to_disk);

/* @cb, when this returns true having saved to disk, is told once the
 * state is written: task_data is its path, and error is set if it was
 * not. */
bool content_save_state_notify(const char *path, bool save_to_disk,
      retro_task_callback_t cb, void *user_data);

/* Automatically save a state if the interval has elapsed. */
bool content_save_state_automatic(retro_time_t now_us);

/* Save an automatic savestate to disk. */
bool content_auto_save_state(const char *path);

/* A state whose share did not take it is kept on this device, and loaded
 * from there until the share has it. True if there is one for @path;
 * @aside: the share may have another there, which was never seen. */
bool content_state_is_kept(const char *path, bool *aside);

/* Gives the states kept for @name_savestate to their share. One that is
 * newer there, or was never seen, stays: the kept one gets a slot of its
 * own. Waits for the writes. */
void content_send_kept_states(const char *name_savestate);

/* What became of something kept on this device for its share */
enum kept_result
{
   KEPT_NO_ANSWER = -1, /* it is still to go there */
   KEPT_LEFT,           /* it is not for its share as things are */
   KEPT_SENT
};

/* Gives the state in the local file @kept to its share, from any thread */
enum kept_result content_send_kept_state(const char *kept,
      bool show_hidden_files, unsigned savestate_max_keep);

/* Check a ram state write to disk. */
bool content_ram_state_pending(void);

/* Gets the number of bytes required to serialize the state. */
size_t content_get_serialized_size(void);

/* Gets the number of bytes required to serialize the state for rewind. */
size_t content_get_serialized_size_rewind(void);

/* Serializes the current state for rewinding. buffer must be at least content_get_serialized_size bytes */
bool content_serialize_state_rewind(void* buffer, size_t buffer_size);

/* Where the core's own block lies in a rewind state */
#define CONTENT_REWIND_CORE_OFFSET 16

/* Makes a rewind state of a buffer that holds the core's state at
 * CONTENT_REWIND_CORE_OFFSET, @core_size bytes saved in @context: the rest
 * is written around it. False when that is not the state's layout now. */
bool content_wrap_state_rewind(void *buffer, size_t buffer_size,
      size_t core_size, int context);

/* The core's own block in a state content_serialize_state_rewind()
 * wrote into @state, @len bytes; its size in @core_size. NULL when
 * @state holds none. */
const void *content_rewind_state_core(const void *state, size_t len,
      size_t *core_size);

/* Loads a rewind state, in the savestate context it was saved in */
bool content_deserialize_state_rewind(const void *state, size_t len);

/* Deserializes the current state. */
bool content_deserialize_state(const void* serialized_data, size_t serialized_size);

/* True while a save state task is in progress, i.e. while
 * content_wait_for_save_state_task() would block. */
bool content_save_state_in_progress(void* data);

/* Waits for any in-progress save state tasks to finish */
void content_wait_for_save_state_task(void);
/* Waits for any in-progress load state tasks to finish */
void content_wait_for_load_state_task(void);

/* True from the moment a load state task is pushed until its
 * main-thread callback has applied the state. */
bool content_load_state_in_progress(void* data);

/* Frame-thread query, including state tasks waiting for their callback. */
bool content_state_file_in_use(const char *path);

/* Undoes the last load state operation that was done */
bool content_undo_load_state(void);

/* Restores the last savestate file which was overwritten */
bool content_undo_save_state(void);

uint8_t content_get_flags(void);

void content_set_does_not_need_content(void);

void content_unset_does_not_need_content(void);


void content_deinit(void);

/* Initializes and loads a content file for the currently
 * selected libretro core. */
bool content_init(void);

/* Resets the state and savefile backup buffers */
void content_reset_savestate_backups(void);

/* Checks if the buffers are empty, or undo feature is disabled */
bool content_undo_load_buf_is_empty(void);
bool content_undo_save_buf_is_empty(void);
bool content_undo_save_disabled(void);

/* Check whether a subsystem load is pending. */
bool content_is_subsystem_pending_load(void);

/* Clear the pending subsystem content paths. */
void content_clear_subsystem(void);

/* Set the current subsystem*/
void content_set_subsystem(unsigned subsystem);

/* Get the current subsystem*/
int content_get_subsystem(void);

/* Append a pending subsystem content path. */
void content_add_subsystem(const char* path);

/* Get the current subsystem rom id */
unsigned content_get_subsystem_rom_id(void);

/* Set environment variables before a subsystem load */
void content_set_subsystem_info(void);

/* Borrow a pending subsystem content path until the selection is cleared. */
const char *content_get_subsystem_rom(unsigned index);

/* Sets the subsystem by name */
bool content_set_subsystem_by_name(const char* subsystem_name);

/* Get the current subsystem "friendly name" */
size_t content_get_subsystem_friendly_name(const char* subsystem_name, char *s, size_t len);

/* Sets overrides which modify frontend handling of
 * specific content file types */
bool content_file_override_set(const struct retro_system_content_info_override *overrides);

struct content_file_list;
/* A session console's list, its temporary files removed. */
void content_console_list_free(struct content_file_list *list);
/* Load or clear console 0's deferred RetroAchievements state. */
void content_session_cheevos_load(void);
void content_session_cheevos_clear(void);

RETRO_END_DECLS

#endif
