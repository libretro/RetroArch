/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2016 - Daniel De Matteis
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

#ifndef __RARCH_AUTOSAVE_H
#define __RARCH_AUTOSAVE_H

#include <stddef.h>

#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* Main-thread SRAM scopes may nest; the outermost unlock publishes
 * a requested snapshot after core execution and post-frame updates. */
void autosave_lock(void);
void autosave_unlock(void);

/* Service requests on the main thread even when no core frames run. */
void autosave_check(void);

bool autosave_init(bool compress_files, unsigned autosave_interval);

void autosave_deinit(void);

/* While no game runs, what is kept on this device for a share that did
 * not answer - saves, states and play time - goes there in the
 * background as soon as it does. Main thread. */
void kept_sender_start(void);

/* Returns once nothing more is written. What a game that starts is going
 * to read or write is its own from then on. */
void kept_sender_stop(void);

/* Tells of a save file and a save state of the content in the default
 * folders that are newer than those in the folders in use, which are left
 * as they are: they were made while the drive with those was away. */
void content_saves_elsewhere_check(void);

/* A session's consoles 1+; console 0's saves are the functions without
 * _console. */
struct save_console;

struct save_console *save_console_new(void);
void save_console_free(struct save_console *save);
bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled);
void path_init_savefile_new_console(unsigned console);
void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path);
void path_deinit_savefile_console(unsigned console);
void savefile_add(const char *path, unsigned type);
size_t savefile_count_console(unsigned console);
/* index must be below savefile_count_console(console). */
unsigned savefile_memory_type(unsigned console, size_t index);

RETRO_END_DECLS

#endif
