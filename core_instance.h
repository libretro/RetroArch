/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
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

#ifndef __CORE_INSTANCE_H
#define __CORE_INSTANCE_H

#include <stddef.h>
#include <stdint.h>

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

#include "runloop.h"

/* Run-ahead's second instance, secondary_core, shadows current_core. */
#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
#define CORE_INSTANCE_HAVE_SHADOW
#endif

/* Each instance has a slot. A callback the core can be handed comes as
 * one function per slot with the slot fixed in it, so a call is the
 * instance's whichever thread makes it, and costs no lookup. Slot 0's
 * function keeps the callback's own name. */
#define CORE_INSTANCE_MAIN_SLOT   0
#ifdef CORE_INSTANCE_HAVE_SHADOW
/* Session consoles: console 0 is instance 0, console k (1..7) slot 1+k. */
#define CORE_INSTANCE_HAVE_CONSOLES
#define CORE_INSTANCE_SHADOW_SLOT 1
#define CORE_INSTANCE_SLOTS       (1 + RUNLOOP_CONSOLES)
#define CORE_INSTANCE_CONSOLE_SLOT(k) \
   ((k) ? (k) + 1 : CORE_INSTANCE_MAIN_SLOT)
/* The shadow's is console 0. */
#define CORE_INSTANCE_SLOT_CONSOLE(slot) \
   ((slot) > CORE_INSTANCE_SHADOW_SLOT ? (slot) - 1 : 0)
/* C89 has no variadic macros: m(k) is applied to each console 1..7. */
#define CORE_INSTANCE_FOR_CONSOLES(m) m(1) m(2) m(3) m(4) m(5) m(6) m(7)
typedef char core_instance_consoles_checked[RUNLOOP_CONSOLES == 8 ? 1 : -1];
#define CORE_INSTANCE_CONSOLE_FNS(fn) \
   fn##_console1, fn##_console2, fn##_console3, fn##_console4, \
   fn##_console5, fn##_console6, fn##_console7
#define CORE_INSTANCE_SLOT_TABLE(main_fn, shadow_fn) \
   { main_fn, shadow_fn, CORE_INSTANCE_CONSOLE_FNS(main_fn) }
#else
/* No shadow can be made: run-ahead's code that names one gets slot 0. */
#define CORE_INSTANCE_SHADOW_SLOT 0
#define CORE_INSTANCE_SLOTS       1
#define CORE_INSTANCE_SLOT_TABLE(main_fn, shadow_fn) { main_fn }
#endif

RETRO_BEGIN_DECLS

struct retro_core_t *core_instance_of_slot(unsigned slot);
/* k for console k's record, 0 for any other address. */
unsigned core_instance_console(const struct retro_core_t *inst);

/* The instance a shadow follows; NULL for a full instance. */
struct retro_core_t *core_instance_parent(const struct retro_core_t *inst);

/* A console's record has its own; any other address but the shadow's
 * is instance 0. */
#ifdef HAVE_DYNAMIC
dylib_t *core_instance_lib_handle(struct retro_core_t *inst);
#endif
retro_keyboard_event_t *core_instance_key_event(struct retro_core_t *inst);
struct retro_callbacks *core_instance_callbacks(struct retro_core_t *inst);

/* A console's record has its own; the shadow's environment answers in
 * instance 0's. */
rarch_system_info_t *core_instance_system(const struct retro_core_t *inst);
core_option_manager_t **core_instance_options(
      const struct retro_core_t *inst);
core_options_callbacks_t *core_instance_options_update_display(
      const struct retro_core_t *inst);
struct retro_frame_time_callback *core_instance_frame_time(
      const struct retro_core_t *inst);
struct retro_audio_buffer_status_callback *core_instance_audio_buffer_status(
      const struct retro_core_t *inst);

#ifdef DEBUG
/* Told the slot of each callback the core makes, as the instance it
 * belongs to; a session's re-pack is told as instance 0's. */
typedef void (*core_instance_probe_t)(const char *body, const void *detail,
      const struct retro_core_t *given);
void core_instance_set_probe(core_instance_probe_t probe);
void core_instance_probe(const char *body, const void *detail,
      unsigned slot);
#define CORE_INSTANCE_PROBE(body, detail, slot) \
   core_instance_probe(body, detail, slot)
#else
#define CORE_INSTANCE_PROBE(body, detail, slot) ((void)0)
#endif

RETRO_END_DECLS

#endif
