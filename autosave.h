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
#include <string.h>

#include <file/file_path.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <string/stdstring.h>

RETRO_BEGIN_DECLS

/* The autosave worker's own temporary: a SAVE_FILES on the main thread
 * uses "<path>.tmp" and may run while the worker writes. The short one
 * is no longer than that. */
#define AUTOSAVE_TMP_SUFFIX ".auto.tmp"
#define AUTOSAVE_TMP_SHORT  ".atm"

/* The one @path has room for: 255 bytes a name and, on Windows,
 * MAX_PATH. Bytes, as no fewer than the UTF-16 units a file system may
 * count. */
static INLINE const char *autosave_tmp_suffix(const char *path)
{
#if defined(_WIN32) && !defined(_XBOX)
   if (strlen(path) + STRLEN_CONST(AUTOSAVE_TMP_SUFFIX) > 259)
      return AUTOSAVE_TMP_SHORT;
#endif
   if (     strlen(path_basename_nocompression(path))
         + STRLEN_CONST(AUTOSAVE_TMP_SUFFIX) > 255)
      return AUTOSAVE_TMP_SHORT;
   return AUTOSAVE_TMP_SUFFIX;
}

/* Main-thread SRAM scopes may nest; the outermost unlock publishes
 * a requested snapshot after core execution and post-frame updates. */
void autosave_lock(void);
void autosave_unlock(void);

/* Service requests on the main thread even when no core frames run. */
void autosave_check(void);

/* A change of the compression mode (enum retro_save_compression) or
 * the interval (0 ends autosave): autosave starts again with them once
 * no writer is busy. */
void autosave_restart(unsigned compression, unsigned autosave_interval);

/* Main thread: no writer of @path or of an image of the last kept flush,
 * item writer or copy job writes or has an image to write; true without
 * threads */
bool autosave_quiet(const char *path);

/* CMD_EVENT_AUTOSAVE_INIT's: restarts a running autosave, else starts
 * it; a start from off after the load's own writes each file at its
 * first check. True while it runs. */
bool autosave_apply(unsigned compression, unsigned autosave_interval);

void autosave_deinit(void);

/* A session's console 1+, once its game is loaded: its files join the
 * save list, after console 0's, until the list is torn down. Autosave
 * takes them in at the next autosave_apply(). */
void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path);
/* Loads that console's files alone */
bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled);

/* autosave_deinit() before autosave_apply(): that starts unwritten each
 * slot whose worker's last write was not memory and, from off after the
 * load's own start, every slot. */
void autosave_deinit_carry(void);
void savefile_add(const char *path, unsigned type);
size_t savefile_count_console(unsigned console);
/* index must be below savefile_count_console(console); the slot's
 * memory id, its console in the top bits (RUNLOOP_CONSOLE_MEMORY) */
unsigned savefile_memory_type(unsigned console, size_t index);

RETRO_END_DECLS

#endif
