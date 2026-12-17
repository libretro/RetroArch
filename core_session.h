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

#ifndef __CORE_SESSION_H
#define __CORE_SESSION_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

#include "core_instance.h"
#include "msg_hash.h"

RETRO_BEGIN_DECLS

#define CORE_SESSION_MAX RUNLOOP_CONSOLES

/* Checks whether a session with @count ROMs in @roms can start without
 * mutating session state; false with the reason in *refusal if non-NULL. */
bool core_session_can_start(const char *const *roms, unsigned count,
      bool subsystem, enum msg_hash_enums *refusal);

/* Keeps one ROM per console for the content load; false with the
 * reason in *refusal. Builds without sessions refuse every request. */
bool core_session_request(const char *const *roms, unsigned count,
      bool subsystem, enum msg_hash_enums *refusal);

/* The ROM count from the request until the session is unloaded: a
 * plain read, as the frame asks it each iteration. */
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
extern unsigned core_session_count;
extern bool core_session_in_run;
#define core_session_pending() (core_session_count + 0u)
#define core_session_in_cothread() (core_session_in_run)
bool core_session_uses_cothreads(void);
#else
#define core_session_pending() 0u
#define core_session_in_cothread() false
#define core_session_uses_cothreads() false
#endif

#if defined(ANDROID) && defined(HAVE_SAF) && defined(HAVE_LINK) \
      && defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
#define CORE_SESSION_SAF
#endif

#ifdef CORE_SESSION_SAF
/* On a cothread, whose stack Java may refuse: a saf:// path is refused
 * there every time. */
bool core_session_saf_refused(void);
/* The same for Android's VFS, about to enter Java for such a path: with
 * one warning a session. */
bool core_session_saf_refuse(void);
#else
#define core_session_saf_refuse() false
#endif

const char *core_session_rom(unsigned console);

/* A pending session's state and replay names again, after a config
 * reload named them after ROM 0. */
void core_session_names(void);

/* Console 0's SET_HW_RENDER asked for a context that the consoles cannot
 * share: the session closes, unless a later one is granted. */
void core_session_refuse_hw_render(void);
void core_session_grant_hw_render(void);

/* Console 0's game loaded: consoles 1+ start loading side by side. */
void core_session_game_loaded(void);

/* Advances the session from core_run, or before menu processing while
 * a staged launch is waiting for bring-up. True when every console is
 * up; false while one is loading or once the session has failed. */
bool core_session_poll(void);

/* After a console's SET_GEOMETRY or SET_SYSTEM_AV_INFO: a max past the
 * cell re-packs the session frame at the next poll; with @timing (its
 * SET_SYSTEM_AV_INFO) the rates are checked there too. */
void core_session_av_changed(unsigned console, bool timing);

bool core_session_up(void);

/* From the first packet any console sends until the session unloads:
 * rewind drops its buffer at the next poll and states are refused. */
bool core_session_linked(void);

/* Netpacket session promoted onto cothreads on an empty poll_receive(). */
bool core_session_netpacket_cothreads_active(void);

/* Each iteration, outside every core call and core_run's autosave lock,
 * with the menu up or not: a failed session shows its one message and
 * closes. */
void core_session_close_failed(void);

/* Before console 0's game unloads: consoles N-1..1 unload, their loads
 * in flight are discarded and their copies deleted. */
void core_session_unload(void);

/* Console 1..N-1's state calls, main thread only: size 0 and false while
 * the console is not up, and unserialize takes only the size's length. */
size_t core_session_serialize_size(unsigned console);
bool core_session_serialize(unsigned console, void *data, size_t len);
bool core_session_unserialize(unsigned console, const void *data,
      size_t len);

/* Run-ahead's state of the whole session, kept in memory between two of
 * its frames: every console's state, then the link bus. Taken and given
 * back between iterations' frames, main thread only. The size is 0 for a
 * console that has none. A session linked by packets has no state: its
 * run-ahead ends at the first one. */
size_t core_session_ahead_size(void);
bool core_session_ahead_save(void *data, size_t len);
bool core_session_ahead_load(const void *data, size_t len);

/* After console 0's retro_reset: consoles 1..N-1's, in order. */
void core_session_reset(void);

/* Around each call into a console but retro_run, the callback setters,
 * retro_get_system_info and retro_api_version, console 0's unload and
 * deinit included: its mark, and its entry on the link. */
void core_session_console_enter(unsigned console);
void core_session_console_leave(unsigned console);
/* After the console's retro_unserialize or retro_reset */
void core_session_console_moved(unsigned console);
/* After the console's retro_unload_game */
void core_session_console_gone(unsigned console);

/* The same, given the runloop state: a normal launch tests it once and
 * calls nothing. */
#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define CORE_SESSION_CONSOLE_ENTER(st, k) do { \
   if ((st)->consoles_wrapped) \
      core_session_console_enter(k); \
} while (0)
#define CORE_SESSION_CONSOLE_LEAVE(st, k) do { \
   if ((st)->consoles_wrapped) \
      core_session_console_leave(k); \
} while (0)
#define CORE_SESSION_CONSOLE_MOVED(st, k) do { \
   if ((st)->consoles_wrapped & RUNLOOP_CONSOLES_LINK) \
      core_session_console_moved(k); \
} while (0)
#define CORE_SESSION_CONSOLE_GONE(st, k) do { \
   if ((st)->consoles_wrapped & RUNLOOP_CONSOLES_LINK) \
      core_session_console_gone(k); \
} while (0)
#else
#define CORE_SESSION_CONSOLE_ENTER(st, k) ((void)0)
#define CORE_SESSION_CONSOLE_LEAVE(st, k) ((void)0)
#define CORE_SESSION_CONSOLE_MOVED(st, k) ((void)0)
#define CORE_SESSION_CONSOLE_GONE(st, k)  ((void)0)
#endif

/* RETRO_ENVIRONMENT_GET_LINK_INTERFACE from a console of a session of
 * 2+, inside its own call. The first ask makes the link, before the
 * session is up; with no link by then, every ask is refused. */
bool core_session_link_interface(unsigned console, void *data);

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* By console; console 0 keeps runloop_environment_cb. */
extern const retro_environment_t core_session_environment[RUNLOOP_CONSOLES];

/* Copies a change to console 0's options into every console's. */
void core_session_options_sync(void);

/* From core_run once every console is up: each console runs once, in
 * console order. */
void core_session_run(void);

/* A console 1+ has a buffer status callback. */
bool core_session_buffer_status_wanted(void);

/* The iteration's buffer status, which consoles 1+ are given as console
 * 0 is: every console sees the session's one buffer. */
void core_session_buffer_status(bool active, unsigned occupancy,
      bool underrun_likely);
#endif

RETRO_END_DECLS

#endif
