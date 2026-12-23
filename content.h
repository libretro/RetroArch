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

#define CONTENT_LEND_MAX  (64 * 1024 * 1024)
#define CONTENT_LEND_STEP (1024 * 1024)

struct content_lend;

/* Main thread, during the load: the CRC of the load's playlist entry
 * or companion-UI entry when it is a real value */
bool task_content_load_crc32(uint32_t *crc);
/* Main thread, after content_init(): the loaded content's buffer lent
 * for one CRC; NULL when not one file, over CONTENT_LEND_MAX,
 * soft-patched, or fullpath. Handed to exactly one task. */
struct content_lend *content_lend_take(void);
size_t content_lend_size(const struct content_lend *lend);
/* The borrower's thread: up to @step more bytes (0: the rest); true
 * with *crc once all are done */
bool content_lend_crc(struct content_lend *lend, uint32_t *crc, size_t step);
/* Each share's holder, once: the last one frees the bytes */
void content_lend_return(struct content_lend *lend);

/* Load a state from memory. */
bool content_load_state_from_ram(void);

/* Save a state to memory. */
bool content_save_state_to_ram(void);

/* Finishes a save written to filestream_atomic_temp_name(@path): moved
 * over @path if @ok, deleted otherwise. A temporary file that could not
 * be moved is kept only when it holds the one complete copy left.
 * @sync waits for the disk first (filestream_finish_atomic_synced). */
bool content_finish_tmp(const char *path, bool ok, bool sync);

/* The file a write of @path replaces, into @s: a symbolic link's
 * target, so the link stays. @path as given when it can't be
 * resolved or is a URL ("smb://"). 0 when @path does not fit. */
size_t content_write_target(char *s, size_t len, const char *path);

/* Save a ram state from memory to disk; @sync, as at a close. */
bool content_ram_state_to_file(const char *path, bool sync);

/* At a close, the ram state @path could not be given goes to a recovery
 * file, and the user is told. */
void content_ram_state_recover(const char *path);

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

/* Copies the held names of the not-loaded @path (a ".state.auto") into
 * its backups on a task, one path at a time. Main thread. */
void content_auto_state_keep(const char *path);

/* At a content load: held names of @path an earlier session left go to
 * content_auto_state_keep(). Main thread. */
void content_auto_state_sweep(const char *path);

/* Check a ram state write to disk. */
bool content_ram_state_pending(void);

/* Gets the number of bytes required to serialize the state. */
size_t content_get_serialized_size(void);

/* Gets the number of bytes required to serialize the state for rewind. */
size_t content_get_serialized_size_rewind(void);

/* Serializes the current state for rewinding. buffer must be at least content_get_serialized_size bytes */
bool content_serialize_state_rewind(void* buffer, size_t buffer_size);

/* The core's own block in a state content_serialize_state_rewind()
 * wrote into @state, @len bytes; its size in @core_size. NULL when
 * @state holds none. */
const void *content_rewind_state_core(const void *state, size_t len,
      size_t *core_size);

/* Deserializes the current state. */
bool content_deserialize_state(const void* serialized_data, size_t serialized_size);

/* Before the first state a replay loads: the save files are written and
 * owe their state-load copies, as for a user's load, and nothing is put
 * back after it, so the replay plays as recorded. */
void content_flush_saves_before_replay_load(void);

/* True while a save state task is in progress, i.e. while
 * content_wait_for_save_state_task() would block. */
bool content_save_state_in_progress(void* data);

/* At the content load, the temps of @state_path's states and their
 * thumbnails last changed before @before, while their state is there;
 * none while a state task runs. */
void content_sweep_state_temps(const char *state_path, int64_t before);

/* Changes as the main thread writes a save or state file or hands one
 * to the autosave worker, not at the worker's own periodic writes, so a
 * check made across a gap can tell one may have been written meanwhile.
 * Main thread only. */
unsigned content_save_writes(void);
void content_save_written(void);

/* Changes as each state file cloud sync downloads lands. Main thread
 * only. */
unsigned content_state_fetches(void);
void content_state_fetched(void);

/* Waits for any in-progress save state tasks to finish */
void content_wait_for_save_state_task(void);
/* Waits for any in-progress load state tasks to finish */
void content_wait_for_load_state_task(void);

/* True from the moment a load state task is pushed until its
 * main-thread callback has applied the state. */
bool content_load_state_in_progress(void* data);

/* Frame-thread query, including state tasks waiting for their callback. */
bool content_state_file_in_use(const char *path);

/* Copy a save state. */
bool content_rename_state(const char *origin, const char *dest);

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

/* True while a backup read or an undo that frees or replaces the
 * save undo buffer is pending: Undo Save is refused until it is through. */
bool content_undo_save_buf_in_use(void);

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
