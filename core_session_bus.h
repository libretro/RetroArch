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

#ifndef __CORE_SESSION_BUS_H
#define __CORE_SESSION_BUS_H

#include <boolean.h>
#include <retro_common_api.h>

#include "core_instance.h"

#if defined(HAVE_LINK) && defined(CORE_INSTANCE_HAVE_CONSOLES) \
      && defined(HAVE_DYNAMIC)
#define CORE_SESSION_BUS

#include <link/link_bus.h>
#include <link/link_sched.h>

/* A sanitizer's frames are larger */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define CORE_SESSION_BUS_STACK 8388608
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define CORE_SESSION_BUS_STACK 8388608
#endif
#endif
/* else a thread's default, guarded: see link_cothread_create */
#ifndef CORE_SESSION_BUS_STACK
#define CORE_SESSION_BUS_STACK 0
#endif

/* The ports kept of a console's port list */
#define CORE_SESSION_BUS_PORTS 8

/* Rewind's room per port: messages of the largest payload */
#define CORE_SESSION_BUS_ALLOWANCE 4
/* A queued message's bytes in link_bus_save's blob beside its payload */
#define CORE_SESSION_BUS_QUEUED 59

RETRO_BEGIN_DECLS

/* The link bus of a session's consoles and its scheduler, console k's
 * cothread calling run with k; false, nothing made. */
bool core_session_bus_create(unsigned consoles, link_sched_run_t run);

/* Env 109 for console, inside its own call: the first ask's call began
 * with no bus, so it is entered here and its wrapper leaves. */
bool core_session_bus_ask(unsigned console, void *data);

/* Inside core_session_console_enter and leave; nothing with no bus. A
 * call inside another's gives the link back to the outer call's console
 * as it leaves. */
void core_session_bus_enter(unsigned console);
void core_session_bus_leave(void);
/* After retro_unserialize or retro_reset */
void core_session_bus_moved(unsigned console);
/* After retro_unload_game */
void core_session_bus_gone(unsigned console);

/* Each console one frame on */
void core_session_bus_run(void);

/* Between iterations: the console a new release names, once per
 * release, else -1. A state load ends the release, told or not, and
 * arms the next. */
int core_session_bus_released_news(void);

/* Between iterations: cables console k's port to console k+1's of the
 * same number, in console order. A bit per console newly left with no
 * partner on an attached port. */
unsigned core_session_bus_cable(void);

/* After console 0's retro_deinit: the link's pointers live until then. */
void core_session_bus_end(void);

/* As the session comes up, nothing in flight: rewind's ceiling on the
 * blob, the empty bus plus an allowance per port that joins a bus and
 * room for what each reply-only one owes, up to its reserve */
void core_session_bus_up(void);
size_t core_session_bus_ceiling(void);
/* Off by default: the sends of this bus and every bus made after are
 * recorded for link_bus_journal while on */
void core_session_bus_set_journal(bool on);
#ifdef DEBUG
void core_session_bus_set_ceiling(size_t bytes);
#endif

/* A state's bus block: the blob's length, 8 bytes little-endian, then
 * link_bus_save's blob, zeros to the block's end. Its size, 0 with no
 * bus; for rewind, the ceiling's. */
size_t core_session_bus_state_size(bool rewind);
/* False when the blob does not fit in len */
bool core_session_bus_state_save(void *data, size_t len);
/* All or nothing; the cables the state lacks are made again */
bool core_session_bus_state_load(const void *data, size_t len);

link_bus_t *core_session_bus_get(void);
link_sched_t *core_session_bus_sched(void);

RETRO_END_DECLS

#endif

#endif
