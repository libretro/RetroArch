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

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <compat/strl.h>
#include <retro_atomic.h>
#include <streams/file_stream.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "core_session.h"
#include "core_session_bus.h"
#ifdef CORE_SESSION_BUS
#include <libco.h>
#endif
#include "autosave.h"
#include "command.h"
#include "content.h"
#include "core.h"
#include "paths.h"
#include "verbosity.h"
#include "audio/audio_driver.h"
#include "gfx/video_driver.h"
#include "gfx/video_session_hw.h"
#ifdef HAVE_THREADS
#include "gfx/video_thread_wrapper.h"
#endif
#include "input/input_driver.h"
#include "input/input_remapping.h"
#include "tasks/task_content.h"
#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#endif

typedef char core_session_video_consoles_checked[
      VIDEO_SESSION_CONSOLES == RUNLOOP_CONSOLES ? 1 : -1];
typedef char core_session_audio_consoles_checked[
      AUDIO_SESSION_CONSOLES == RUNLOOP_CONSOLES ? 1 : -1];

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
#define CORE_SESSION_STARTS
static char core_session_roms[CORE_SESSION_MAX][PATH_MAX_LENGTH];
unsigned core_session_count;
bool core_session_in_run = false;
static bool core_session_hw_render;
static bool core_session_landed[CORE_SESSION_MAX];
static bool core_session_failed;
static bool core_session_closing;
static bool core_session_is_up;
/* the console the message names, and why */
static unsigned core_session_failed_console;
static enum msg_hash_enums core_session_failed_msg;
static unsigned core_session_ports_needed;
static char core_session_core_name[256];
/* a console's max outgrew the cell */
static bool core_session_repack;
/* a console's AV info changed since the rates were checked */
static bool core_session_rates_moved;
/* By console, the main thread's calls into it under way, for the link */
static retro_atomic_int_t core_session_inside_count[RUNLOOP_CONSOLES];
/* The consoles whose left-out sound has been told */
static unsigned core_session_sound_told;
/* The iteration's buffer status, for consoles 1+ */
static bool core_session_status_given;
static bool core_session_status_active;
static unsigned core_session_status_occupancy;
static bool core_session_status_underrun;
#ifdef CORE_SESSION_BUS
/* The frames a console may run past the iteration's own, for a peer
 * that waits on it */
#define CORE_SESSION_NPCO_MAX_LEAD 1

enum core_session_npco_state_t
{
   CORE_SESSION_NPCO_DONE = 0,
   CORE_SESSION_NPCO_RUNNING,
   CORE_SESSION_NPCO_PARKED
};

static bool core_session_in_retro_run[RUNLOOP_CONSOLES];
static cothread_t core_session_npco_main;
static cothread_t core_session_npco_threads[RUNLOOP_CONSOLES];
static void *core_session_npco_stacks[RUNLOOP_CONSOLES];
static size_t core_session_npco_stack_lens[RUNLOOP_CONSOLES];
static unsigned core_session_npco_count;
static enum core_session_npco_state_t
   core_session_npco_state[RUNLOOP_CONSOLES];
static unsigned core_session_npco_park_q[RUNLOOP_CONSOLES];
/* A parked console handed a packet in place, to be resumed first */
static bool core_session_npco_fed[RUNLOOP_CONSOLES];
static unsigned core_session_npco_park_n;
static int core_session_npco_running = -1;
static uint64_t core_session_npco_iter;
static uint64_t core_session_npco_started[RUNLOOP_CONSOLES];
static bool core_session_npco_active;
static bool core_session_npco_promote;
static bool core_session_npco_failed;
#ifdef CORE_SESSION_SAF
static bool core_session_saf_told;
#endif
#endif

/* For the message: the core's system info is freed before it unloads */
static void core_session_keep_name(void)
{
   const char *name = runloop_state_get_ptr()->system.info.library_name;
   strlcpy(core_session_core_name, name ? name : "",
         sizeof(core_session_core_name));
}

bool core_session_uses_cothreads(void)
{
#ifdef CORE_SESSION_BUS
   return core_session_bus_get() != NULL
      || core_session_npco_active
      || (core_session_npco_promote && !core_session_npco_failed);
#else
   return false;
#endif
}

#ifdef CORE_SESSION_SAF
/* ===== BEGIN session SAF refusal ===== */
bool core_session_saf_refused(void)
{
   /* A thread of a core's own has a stack that Java takes, and must not
    * read the main thread's flag */
   return task_is_on_main_thread() && core_session_in_run;
}

bool core_session_saf_refuse(void)
{
   if (!core_session_saf_refused())
      return false;
   if (!core_session_saf_told)
      RARCH_WARN("[Session] A saf:// path was refused: "
            "linked consoles cannot call Java while they run.\n");
   core_session_saf_told = true;
   return true;
}
/* ===== END session SAF refusal ===== */
#endif
#endif

bool core_session_can_start(const char *const *roms, unsigned count,
      bool subsystem, enum msg_hash_enums *refusal)
{
#ifdef CORE_SESSION_STARTS
   unsigned i;
   if (subsystem)
   {
      if (refusal)
         *refusal = MSG_SESSION_SUBSYSTEM;
      return false;
   }
   if (!roms || count < 2 || count > CORE_SESSION_MAX)
   {
      if (refusal)
         *refusal = MSG_SESSION_ROM_COUNT;
      return false;
   }
   for (i = 0; i < count; i++)
   {
      if (!roms[i] || !*roms[i] || strlen(roms[i]) >= PATH_MAX_LENGTH)
      {
         if (refusal)
            *refusal = MSG_SESSION_INVALID_CONTENT;
         return false;
      }
   }
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
   {
      if (refusal)
         *refusal = MSG_SESSION_NETPLAY;
      return false;
   }
#endif
   return true;
#else
   (void)roms;
   (void)count;
   (void)subsystem;
   if (refusal)
      *refusal = MSG_SESSION_UNSUPPORTED;
   return false;
#endif
}

bool core_session_request(const char *const *roms, unsigned count,
      bool subsystem, enum msg_hash_enums *refusal)
{
#ifdef CORE_SESSION_STARTS
   unsigned i;
   if (!core_session_can_start(roms, count, subsystem, refusal))
      return false;
   for (i = 0; i < count; i++)
      strlcpy(core_session_roms[i], roms[i],
            sizeof(core_session_roms[i]));
   core_session_count     = count;
   core_session_hw_render = false;
   runloop_state_get_ptr()->consoles_wrapped |= RUNLOOP_CONSOLES_SESSION;
   return true;
#else
   return core_session_can_start(roms, count, subsystem, refusal);
#endif
}

void core_session_names(void)
{
#ifdef CORE_SESSION_STARTS
   const char *roms[CORE_SESSION_MAX];
   unsigned k;
   for (k = 0; k < core_session_count; k++)
      roms[k] = core_session_roms[k];
   if (k)
      runloop_path_set_session_names(roms, k);
#endif
}

const char *core_session_rom(unsigned console)
{
#ifdef CORE_SESSION_STARTS
   if (console < core_session_count)
      return core_session_roms[console];
#else
   (void)console;
#endif
   return NULL;
}

void core_session_refuse_hw_render(void)
{
#ifdef CORE_SESSION_STARTS
   core_session_hw_render = true;
   core_session_keep_name();
#endif
}

void core_session_grant_hw_render(void)
{
#ifdef CORE_SESSION_STARTS
   core_session_hw_render = false;
   video_session_hw_begin();
#endif
}

#ifdef CORE_SESSION_STARTS
/* The first failure is the one the message names. */
static void core_session_fail(unsigned k, enum msg_hash_enums msg)
{
   if (core_session_failed)
      return;
   core_session_failed         = true;
   core_session_failed_console = k;
   core_session_failed_msg     = msg;
}

/* Asks for console k's library: false, the failure kept, once it
 * cannot come. */
static bool core_session_load(runloop_state_t *runloop_st, unsigned k)
{
   runloop_console_t *rec = &runloop_st->consoles[k];
   char *path             = NULL;
   dylib_t lib            = NULL;
   bool gnu_unique        = false;

   switch (runahead_console_load(CORE_INSTANCE_CONSOLE_SLOT(k),
            path_get(RARCH_PATH_CORE),
            config_get_ptr()->paths.directory_libretro,
            (function_t)runloop_st->current_core.retro_run,
            &path, &lib, &gnu_unique))
   {
      case RUNAHEAD_COPY_PENDING:
         return true;
      case RUNAHEAD_COPY_READY:
         /* NULL for an instance of the core's own file */
         rec->library_path      = path;
         rec->lib_handle        = lib;
         core_session_landed[k] = true;
         return true;
      default:
         break;
   }
   if (gnu_unique)
      core_session_keep_name();
   core_session_fail(k, gnu_unique
         ? MSG_SESSION_GNU_UNIQUE : MSG_SESSION_CONSOLE_FAILED);
   return false;
}

/* On secondary_core_create's template, with console k's own
 * environment, content and slot. */
static bool core_session_bring_up(runloop_state_t *runloop_st, unsigned k)
{
   runloop_console_t *rec    = &runloop_st->consoles[k];
   struct retro_core_t *core = &rec->core;
   unsigned slot             = CORE_INSTANCE_CONSOLE_SLOT(k);
   unsigned j;
   bool loaded;

   /* no save path: its save folder could not be made */
   if (     rec->failed || !rec->content
         || !rec->savefile || !rec->savefile_dir)
      return false;
   if (!runloop_init_libretro_symbols(CORE_TYPE_PLAIN, core,
            rec->library_path ? rec->library_path
            : path_get(RARCH_PATH_CORE)))
      return false;
   core->flags |= RETRO_CORE_FLAG_SYMBOLS_INITED;

   /* another console's image would share its state */
   if (core->retro_run == runloop_st->current_core.retro_run)
      return false;
   for (j = 1; j < core_session_count; j++)
      if (     j != k
            && (runloop_st->consoles[j].core.flags
               & RETRO_CORE_FLAG_GAME_LOADED)
            && runloop_st->consoles[j].core.retro_run == core->retro_run)
         return false;

   core->retro_set_environment(core_session_environment[k]);
   core_session_console_enter(k);
   core->retro_init();
   core_session_console_leave(k);
   core->flags |= RETRO_CORE_FLAG_INITED;
   core_session_console_enter(k);
   loaded = core->retro_load_game(rec->content->game_info);
   core_session_console_leave(k);
   if (!loaded)
      return false;
   core->flags |= RETRO_CORE_FLAG_GAME_LOADED;
   if (rec->failed)
      return false;
   core_session_console_enter(k);
   core->retro_get_system_av_info(&rec->av_info);
   core_session_console_leave(k);
   core_session_av_changed(k, true);

   core_set_default_callbacks(&rec->callbacks);
   rec->callbacks.frame_cb        = video_driver_frame_slot[slot];
   rec->callbacks.sample_cb       = audio_driver_sample_slot[slot];
   rec->callbacks.sample_batch_cb = audio_driver_sample_batch_slot[slot];
   rec->callbacks.poll_cb         = core_input_poll_console[k];
   rec->callbacks.state_cb        = core_input_state_console[k];
   core->retro_set_video_refresh(rec->callbacks.frame_cb);
   core->retro_set_audio_sample(rec->callbacks.sample_cb);
   core->retro_set_audio_sample_batch(rec->callbacks.sample_batch_cb);
   core->retro_set_input_state(rec->callbacks.state_cb);
   core->retro_set_input_poll(rec->callbacks.poll_cb);
   core->poll_type                = runloop_st->current_core.poll_type;

   /* as content init does console 0's */
   if (!(rec->save = save_console_new()))
      return false;
   path_init_savefile_rtc_console(k, rec->savefile);
   event_load_save_files_console(k,
         runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_LOAD_DISABLED);

   /* The driver is up: what init_video does for console 0 */
   core_session_console_enter(k);
   loaded = video_session_hw_console_up(k);
   core_session_console_leave(k);
   return loaded;
}

/* As command_event_init_controllers: a port no user plays has none */
static unsigned core_session_port_device(unsigned port, unsigned max_users)
{
   unsigned i;
   for (i = 0; i < max_users; i++)
      if (input_remapping_user_port(i) == port)
         return input_config_get_device(port);
   return RETRO_DEVICE_NONE;
}

/* A block of ports per console, bases in console order; false, the
 * session failed, past Max Users. Nothing holds a base before the check,
 * so a core's port count indexes no array. */
static bool core_session_ports(runloop_state_t *runloop_st)
{
   unsigned max_users = config_get_ptr()->uints.input_max_users;
   unsigned count[CORE_SESSION_MAX];
   unsigned total     = 0;
   unsigned base      = 0;
   bool fits          = true;
   unsigned k;
   unsigned p;

   if (max_users > MAX_USERS)
      max_users = MAX_USERS;
   for (k = 0; k < core_session_count; k++)
   {
      unsigned n = k ? runloop_st->consoles[k].port_count
            : runloop_st->system.ports.size;
      count[k]   = n ? n : 1;
      /* one count past it alone could wrap the total */
      if (count[k] > max_users)
         fits = false;
      total     += count[k];
   }
   if (!fits || total > max_users)
   {
      core_session_ports_needed = total;
      core_session_fail(0, MSG_SESSION_PORTS);
      return false;
   }

   for (k = 0; k < core_session_count; k++)
   {
      runloop_st->consoles[k].port_base  = base;
      runloop_st->consoles[k].port_count = count[k];
      base                              += count[k];
   }
   runloop_session_input_state();
   for (k = 1; k < core_session_count; k++)
      for (p = 0; p < count[k]; p++)
      {
         retro_ctx_controller_info_t pad;
         pad.port   = runloop_st->consoles[k].port_base + p;
         pad.device = core_session_port_device(pad.port, max_users);
         core_set_controller_port_device(&pad);
      }
   return true;
}

/* The one message: the console that failed, or the core */
static void core_session_show(void)
{
   char msg[256];

   if (core_session_failed_msg == MSG_SESSION_CONSOLE_FAILED)
      snprintf(msg, sizeof(msg), msg_hash_to_str(core_session_failed_msg),
            core_session_failed_console + 1);
   else if (core_session_failed_msg == MSG_SESSION_PORTS)
      snprintf(msg, sizeof(msg), msg_hash_to_str(core_session_failed_msg),
            core_session_ports_needed,
            config_get_ptr()->uints.input_max_users);
   else
      snprintf(msg, sizeof(msg), msg_hash_to_str(core_session_failed_msg),
            core_session_core_name);
   RARCH_ERR("[Session] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
}

/* As runahead_secondary_core_destroy, for console k */
static void core_session_console_unload(runloop_state_t *runloop_st,
      unsigned k)
{
   runloop_console_t *rec    = &runloop_st->consoles[k];
   struct retro_core_t *core = &rec->core;
   dylib_t lib               = rec->lib_handle;
   char *library_path        = rec->library_path;

#ifdef HAVE_THREADS
   video_thread_core_context_take();
#endif
   core_session_console_enter(k);
   video_session_hw_console_down(k);
   core_session_console_leave(k);
   if (core->flags & RETRO_CORE_FLAG_GAME_LOADED)
   {
      core_session_console_enter(k);
      core->retro_unload_game();
      core_session_console_gone(k);
      core_session_console_leave(k);
   }
   if (core->flags & RETRO_CORE_FLAG_INITED)
   {
      core_session_console_enter(k);
      core->retro_deinit();
      core_session_console_leave(k);
   }
#ifdef HAVE_THREADS
   video_thread_core_context_release();
#endif
   runloop_instance_release(CORE_INSTANCE_CONSOLE_SLOT(k));
   /* console 0's files are written by console 0 alone */
   if (rec->core_options)
      core_option_manager_free(rec->core_options);
   content_console_list_free(rec->content);
   /* the close has written its SRAM */
   path_deinit_savefile_console(k);
   save_console_free(rec->save);
   free(rec->savefile);
   free(rec->savefile_dir);
   /* nothing reaches the image once it is closed */
   memset(rec, 0, sizeof(*rec));
   video_driver_session_drop(k);
   if (lib)
      dylib_close(lib);
   if (library_path)
   {
      filestream_delete(library_path);
      free(library_path);
   }
}

/* The link. A packet for a console inside a call, but for one parked
 * in its poll_receive, waits in its ring, {from, len, bytes} each,
 * until its next run or poll. */
#define CORE_SESSION_ALIGN(n) (((n) + 7) & ~(size_t)7)

typedef struct
{
   size_t len;
   unsigned from;
} core_session_packet_t;

/* an empty ring holds the largest packet, 64 KB */
#define CORE_SESSION_RING_SIZE \
   (64 * 1024 + CORE_SESSION_ALIGN(sizeof(core_session_packet_t)))

typedef struct
{
   unsigned char *data;
   size_t used;
   size_t read;
   bool draining;
} core_session_ring_t;

static core_session_ring_t core_session_rings[RUNLOOP_CONSOLES];
static bool core_session_started[RUNLOOP_CONSOLES];
static bool core_session_is_linked;
/* the first packet's message shown and rewind dropped */
static bool core_session_linked_told;
static bool core_session_drop_logged;
/* the console whose link call broke the contract, plus one */
static retro_atomic_int_t core_session_guard;
#ifdef HAVE_THREADS
static uintptr_t core_session_main_thread;
#endif

static void core_session_enter(unsigned k)
{
   (void)retro_atomic_fetch_add_int(&core_session_inside_count[k], 1);
}

static void core_session_leave(unsigned k)
{
   (void)retro_atomic_fetch_sub_int(&core_session_inside_count[k], 1);
}

/* A link call outside its console's own call, or off the main thread,
 * would run another console's receive there: dropped, and the next
 * poll closes the session. */
static bool core_session_link_guard(unsigned from)
{
   bool inside = retro_atomic_load_acquire_int(
         &core_session_inside_count[from]) != 0;
#ifdef HAVE_THREADS
   inside = inside
      && sthread_get_current_thread_id() == core_session_main_thread;
#endif
   if (!inside)
      retro_atomic_store_release_int(&core_session_guard, (int)from + 1);
   return inside;
}

static void core_session_queue(unsigned r, unsigned from, const void *buf,
      size_t len)
{
   core_session_ring_t *ring  = &core_session_rings[r];
   size_t head                = CORE_SESSION_ALIGN(
         sizeof(core_session_packet_t));
   size_t left;
   core_session_packet_t *pkt;

   /* made at its first packet: a core that never replies from inside
    * its receive never has one */
   if (!ring->data)
      ring->data = (unsigned char*)malloc(CORE_SESSION_RING_SIZE);
   left = ring->data ? CORE_SESSION_RING_SIZE - ring->used : 0;

   /* len alone first: a huge one would wrap the sum */
   if (len > left || head + CORE_SESSION_ALIGN(len) > left)
   {
      if (!core_session_drop_logged)
      {
         core_session_drop_logged = true;
         RARCH_WARN("[Session] Dropped a link packet of %lu bytes for"
               " console %u: it did not fit its queue.\n",
               (unsigned long)len, r + 1);
      }
      return;
   }
   pkt         = (core_session_packet_t*)(ring->data + ring->used);
   pkt->len    = len;
   pkt->from   = from;
   memcpy(ring->data + ring->used + head, buf, len);
   ring->used += head + CORE_SESSION_ALIGN(len);
}

/* What a receive is handed stays put until the drain ends; a packet
 * queued meanwhile is taken in the same drain, so the ring's size
 * bounds it. */
static void core_session_drain(runloop_state_t *runloop_st, unsigned k)
{
   core_session_ring_t *ring         = &core_session_rings[k];
   retro_netpacket_receive_t receive =
      runloop_st->consoles[k].netpacket.receive;
   size_t head                       = CORE_SESSION_ALIGN(
         sizeof(core_session_packet_t));

   if (ring->draining || !core_session_started[k] || !receive)
      return;
   ring->draining = true;
   while (ring->read < ring->used)
   {
      const core_session_packet_t *pkt = (const core_session_packet_t*)
         (ring->data + ring->read);
      const unsigned char *bytes       = ring->data + ring->read + head;
      ring->read += head + CORE_SESSION_ALIGN(pkt->len);
      receive(bytes, pkt->len, (uint16_t)pkt->from);
   }
   ring->read     = 0;
   ring->used     = 0;
   ring->draining = false;
}

/* In place on the sender's buffer, or queued while r is inside a call */
static void core_session_deliver(runloop_state_t *runloop_st, unsigned r,
      unsigned from, const void *buf, size_t len)
{
   retro_netpacket_receive_t receive =
      runloop_st->consoles[r].netpacket.receive;

   if (!core_session_started[r] || !receive)
      return;
#ifdef CORE_SESSION_BUS
   /* A console parked inside its poll_receive takes the packet there,
    * on the sender's buffer; one already inside its receive queues it */
   if (     core_session_npco_state[r] == CORE_SESSION_NPCO_PARKED
         && !core_session_rings[r].draining)
   {
      core_session_ring_t *ring = &core_session_rings[r];
      if (ring->used)
         core_session_drain(runloop_st, r);
      ring->draining = true;
      receive(buf, len, (uint16_t)from);
      ring->draining = false;
      core_session_npco_fed[r] = true;
      return;
   }
#endif
   if (retro_atomic_load_acquire_int(&core_session_inside_count[r]))
      core_session_queue(r, from, buf, len);
   else
   {
      core_session_enter(r);
      /* reliable packets keep their order: what waits goes first */
      if (core_session_rings[r].used)
         core_session_drain(runloop_st, r);
      receive(buf, len, (uint16_t)from);
      core_session_leave(r);
   }
}

/* FLUSH_HINT does nothing: nothing is held back */
static void core_session_send_inst(unsigned from, int flags,
      const void *buf, size_t len, uint16_t to)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned r;

   (void)flags;
   if (!core_session_link_guard(from))
      return;
   /* a flush alone */
   if (!buf || !len)
      return;
   core_session_is_linked = true;
   if (to == RETRO_NETPACKET_BROADCAST)
   {
      for (r = 0; r < core_session_count; r++)
         if (r != from)
            core_session_deliver(runloop_st, r, from, buf, len);
   }
   /* never back to the sender, as netplay */
   else if (to != from && to < core_session_count)
      core_session_deliver(runloop_st, to, from, buf, len);
}

#ifdef CORE_SESSION_BUS
/* A wait parks only while another console can still move: one parked
 * as well, or one with a frame left to run. Linked, that frame may be
 * the next iteration's. */
static bool core_session_npco_can_park(unsigned console)
{
   unsigned n     = core_session_npco_count;
   uint64_t limit = core_session_npco_iter;
   unsigned j;

   if (core_session_is_linked)
      limit += CORE_SESSION_NPCO_MAX_LEAD;
   for (j = 0; j < n; j++)
      if (     j != console
            && (  core_session_npco_state[j] == CORE_SESSION_NPCO_PARKED
               || core_session_npco_started[j] < limit))
         return true;
   return false;
}
#endif

static void core_session_poll_receive_inst(unsigned console)
{
   core_session_ring_t *ring;

   if (!core_session_link_guard(console))
      return;
   ring = &core_session_rings[console];
   if (ring->draining)
      return;
   if (ring->read < ring->used)
   {
      core_session_drain(runloop_state_get_ptr(), console);
      return;
   }
#ifdef CORE_SESSION_BUS
   if (core_session_in_retro_run[console])
   {
      if (core_session_npco_active)
      {
         if (     core_session_npco_running == (int)console
               && core_session_npco_can_park(console))
         {
            core_session_npco_state[console] = CORE_SESSION_NPCO_PARKED;
            core_session_npco_park_q[core_session_npco_park_n++] = console;
            core_session_npco_running = -1;
            co_switch(core_session_npco_main);
            core_session_npco_fed[console] = false;
            core_session_drain(runloop_state_get_ptr(), console);
         }
      }
      else if (   !core_session_npco_failed
               && core_session_count >= 2
               && !core_session_bus_get())
         core_session_npco_promote = true;
   }
#endif
}

#define CORE_SESSION_LINK_CONSOLE(k) \
static void RETRO_CALLCONV core_session_send_console##k(int flags, \
      const void *buf, size_t len, uint16_t to) \
{ \
   core_session_send_inst(k, flags, buf, len, to); \
} \
static void RETRO_CALLCONV core_session_poll_receive_console##k(void) \
{ \
   core_session_poll_receive_inst(k); \
}
CORE_SESSION_LINK_CONSOLE(0)
CORE_INSTANCE_FOR_CONSOLES(CORE_SESSION_LINK_CONSOLE)

static const retro_netpacket_send_t core_session_send[RUNLOOP_CONSOLES] = {
   core_session_send_console0,
   CORE_INSTANCE_CONSOLE_FNS(core_session_send)
};

static const retro_netpacket_poll_receive_t
core_session_poll_receive[RUNLOOP_CONSOLES] = {
   core_session_poll_receive_console0,
   CORE_INSTANCE_CONSOLE_FNS(core_session_poll_receive)
};

static void core_session_not_linked(unsigned k)
{
   char msg[128];
   snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SESSION_NOT_LINKED), k + 1);
   RARCH_WARN("[Session] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

#ifdef CORE_SESSION_BUS
/* Play goes on unlinked: nothing unloads, rewind keeps its buffer */
static void core_session_link_released(unsigned k)
{
   char msg[384];
   core_session_keep_name();
   snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SESSION_LINK_RELEASED),
         k + 1, core_session_core_name);
   RARCH_WARN("[Session] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}
#endif

/* Told once for each console newly left out of the mix */
static void core_session_sound_check(void)
{
   unsigned left = audio_state_get_ptr()->session_left_out;
   unsigned k;

   if (left == core_session_sound_told)
      return;
   for (k = 0; k < core_session_count; k++)
   {
      char msg[128];
      if (!(left & ~core_session_sound_told & (1u << k)))
         continue;
      snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SESSION_SOUND), k + 1);
      RARCH_WARN("[Session] %s\n", msg);
      runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
   core_session_sound_told = left;
}

/* Rewind would move the consoles back without the link's own state */
static void core_session_link_began(void)
{
   const char *_msg         = msg_hash_to_str(MSG_SESSION_LINKED);
   core_session_linked_told = true;
   command_event(CMD_EVENT_REWIND_DEINIT, NULL);
   RARCH_WARN("[Session] %s\n", _msg);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

/* Console 0 hosts, console k joins as client k once console 0 accepts
 * it. Starting does not link: a core may accept every console. */
static void core_session_link_start(runloop_state_t *runloop_st)
{
   const struct retro_netpacket_callback *host =
      &runloop_st->consoles[0].netpacket;
   unsigned k;

#ifdef CORE_SESSION_BUS
   /* the bus links them: no netpacket session beside it */
   if (core_session_bus_get())
      return;
#endif
   if (!runloop_st->consoles[0].has_netpacket || !host->start)
      return;
#ifdef HAVE_THREADS
   core_session_main_thread = sthread_get_current_thread_id();
#endif

   core_session_started[0] = true;
   core_session_enter(0);
   host->start(0, core_session_send[0], core_session_poll_receive[0]);
   core_session_leave(0);
   for (k = 1; k < core_session_count; k++)
   {
      const struct retro_netpacket_callback *client =
         &runloop_st->consoles[k].netpacket;
      bool accepted = runloop_st->consoles[k].has_netpacket
         && client->start;
      if (accepted && host->connected)
      {
         core_session_enter(0);
         accepted = host->connected((uint16_t)k);
         core_session_leave(0);
      }
      if (!accepted)
      {
         core_session_not_linked(k);
         continue;
      }
      core_session_started[k] = true;
      core_session_enter(k);
      client->start((uint16_t)k, core_session_send[k],
            core_session_poll_receive[k]);
      core_session_leave(k);
   }
}

#ifdef CORE_SESSION_BUS
static void core_session_npco_destroy(void)
{
   unsigned k;

   for (k = 0; k < RUNLOOP_CONSOLES; k++)
   {
      if (core_session_npco_threads[k])
      {
         link_cothread_delete(core_session_npco_threads[k],
               core_session_npco_stacks[k],
               core_session_npco_stack_lens[k]);
         core_session_npco_threads[k]     = NULL;
         core_session_npco_stacks[k]      = NULL;
         core_session_npco_stack_lens[k]  = 0;
      }
      core_session_npco_state[k]   = CORE_SESSION_NPCO_DONE;
      core_session_npco_park_q[k]  = 0;
      core_session_npco_started[k] = 0;
      core_session_npco_fed[k]     = false;
      core_session_in_retro_run[k] = false;
   }
   core_session_npco_main      = NULL;
   core_session_npco_count     = 0;
   core_session_npco_park_n    = 0;
   core_session_npco_running   = -1;
   core_session_npco_iter      = 0;
   core_session_npco_active    = false;
   core_session_npco_promote   = false;
   core_session_npco_failed    = false;
}
#endif

/* Highest first, console 0 last; a stopped console is sent nothing */
static void core_session_link_stop(runloop_state_t *runloop_st)
{
   unsigned k = core_session_count;

   while (k-- > 0)
   {
      retro_netpacket_stop_t stop = runloop_st->consoles[k].netpacket.stop;
      if (!core_session_started[k])
         continue;
      core_session_started[k] = false;
      if (stop)
      {
         core_session_enter(k);
         stop();
         core_session_leave(k);
      }
   }
#ifdef CORE_SESSION_BUS
   core_session_npco_destroy();
#endif
   for (k = 0; k < RUNLOOP_CONSOLES; k++)
   {
      free(core_session_rings[k].data);
      memset(&core_session_rings[k], 0, sizeof(core_session_rings[k]));
   }
   memset(&runloop_st->consoles[0].netpacket, 0,
         sizeof(runloop_st->consoles[0].netpacket));
   runloop_st->consoles[0].has_netpacket = false;
   core_session_is_linked                = false;
   core_session_linked_told              = false;
   core_session_drop_logged              = false;
   retro_atomic_store_release_int(&core_session_guard, 0);
}
#endif

void core_session_game_loaded(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;

   memset(core_session_landed, 0, sizeof(core_session_landed));
   core_session_is_up   = false;
   core_session_failed  = false;
   core_session_closing = false;
   if (core_session_hw_render)
      core_session_fail(0, MSG_SESSION_HW_RENDER);
   for (k = 1; k < core_session_count && !core_session_failed; k++)
      core_session_load(runloop_st, k);
#endif
}

#ifdef CORE_SESSION_STARTS
/* The mix has no resampler of its own: a console off console 0's rate
 * is left out, and is heard again once it is back on it */
static void core_session_rates(runloop_state_t *runloop_st)
{
   double rate = runloop_st->consoles[0].av_info.timing.sample_rate;
   unsigned k;

   core_session_rates_moved = false;
   for (k = 1; k < core_session_count; k++)
   {
      if (runloop_st->consoles[k].av_info.timing.sample_rate != rate)
         audio_driver_session_leave_out(k);
      else
         audio_driver_session_take_in(k);
   }
}
#endif

void core_session_av_changed(unsigned console, bool timing)
{
#ifdef CORE_SESSION_STARTS
   const struct retro_game_geometry *geom =
      &runloop_state_get_ptr()->consoles[console].av_info.geometry;
   unsigned cell = video_state_get_ptr()->session_cell_dims;

   video_driver_session_aspect(console, geom);
   if (     geom->max_width  > VIDEO_SCALE_W(cell)
         || geom->max_height > VIDEO_SCALE_H(cell))
      core_session_repack = true;
   /* checked between iterations: a shared core option moves every
    * console's rate in one. SET_GEOMETRY, which a core can send every
    * frame, moves no rate. */
   if (timing)
      core_session_rates_moved = true;
#else
   (void)console;
   (void)timing;
#endif
}

#ifdef CORE_SESSION_STARTS
/* The cell takes the largest max; the driver reinits through
 * SET_SYSTEM_AV_INFO's path, timing unchanged. */
static void core_session_resize(runloop_state_t *runloop_st)
{
   struct retro_system_av_info info = video_state_get_ptr()->av_info;
   unsigned w                       = 0;
   unsigned h                       = 0;
   unsigned k;

   CORE_INSTANCE_PROBE("session_resize", NULL, CORE_INSTANCE_MAIN_SLOT);
   core_session_repack = false;
   for (k = 0; k < core_session_count; k++)
   {
      const struct retro_game_geometry *geom =
         &runloop_st->consoles[k].av_info.geometry;
      if (geom->max_width > w)
         w = geom->max_width;
      if (geom->max_height > h)
         h = geom->max_height;
   }
   video_driver_session_size(core_session_count, VIDEO_SCALE_PACK(w, h));
   video_driver_session_geometry(&info.geometry);
   runloop_set_system_av_info(&info);
}
#endif

bool core_session_poll(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;
   bool up;
#ifdef CORE_SESSION_BUS
   unsigned left;
   int released;
#endif

   if (core_session_hw_render)
      core_session_fail(0, MSG_SESSION_HW_RENDER);
   if (core_session_failed)
      return false;
   if (core_session_is_up)
   {
      int guard = retro_atomic_load_acquire_int(&core_session_guard);
      if (!guard)
      {
         /* between the consoles' calls, never inside one */
         if (core_session_repack)
            core_session_resize(runloop_st);
         if (core_session_rates_moved)
         {
            audio_driver_session_resize();
            core_session_rates(runloop_st);
         }
         if (core_session_is_linked && !core_session_linked_told)
            core_session_link_began();
#ifdef CORE_SESSION_BUS
         /* a session with no bus makes no call */
         if (runloop_st->consoles_wrapped & RUNLOOP_CONSOLES_LINK)
         {
            if ((left = core_session_bus_cable()))
               for (k = 0; k < core_session_count; k++)
                  if (left & (1u << k))
                     core_session_not_linked(k);
            if ((released = core_session_bus_released_news()) >= 0)
               core_session_link_released((unsigned)released);
         }
#endif
         core_session_sound_check();
         return true;
      }
      core_session_keep_name();
      core_session_fail((unsigned)guard - 1, MSG_SESSION_LINK_THREAD);
      return false;
   }

   /* up in console order, so a failure finds every console below it up */
   for (k = 1; k < core_session_count; k++)
   {
      if (runloop_st->consoles[k].core.flags & RETRO_CORE_FLAG_GAME_LOADED)
         continue;
      if (     !core_session_landed[k]
            && (!core_session_load(runloop_st, k) || !core_session_landed[k]))
         return false;
#ifdef HAVE_THREADS
      video_thread_core_context_take();
#endif
      up = core_session_bring_up(runloop_st, k);
#ifdef HAVE_THREADS
      video_thread_core_context_release();
#endif
      if (!up)
      {
         core_session_fail(k, MSG_SESSION_CONSOLE_FAILED);
         return false;
      }
   }

   if (!core_session_ports(runloop_st))
      return false;
   video_driver_session_aspect(0, &runloop_st->consoles[0].av_info.geometry);
   /* a max past the cell, at load: packed before the first frame */
   if (core_session_repack)
      core_session_resize(runloop_st);
   video_driver_session_begin(core_session_count);
   if (!video_driver_session_maps_fit())
   {
      core_session_fail(0, MSG_SESSION_SCREENS);
      return false;
   }
#ifdef CORE_SESSION_BUS
   /* before rewind sizes its buffer, nothing yet in flight */
   if (runloop_st->consoles_wrapped & RUNLOOP_CONSOLES_LINK)
      core_session_bus_up();
#endif
   core_session_is_up = true;
   content_session_cheevos_load();
   /* autosave over every console, as content init starts console 0's */
   if (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
      command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);
   audio_driver_session_begin(core_session_count);
   core_session_rates(runloop_st);
   core_session_sound_check();
   core_session_link_start(runloop_st);
   return true;
#else
   return false;
#endif
}

bool core_session_up(void)
{
#ifdef CORE_SESSION_STARTS
   return core_session_is_up;
#else
   return false;
#endif
}

bool core_session_linked(void)
{
#ifdef CORE_SESSION_STARTS
   return core_session_is_linked;
#else
   return false;
#endif
}

bool core_session_netpacket_cothreads_active(void)
{
#ifdef CORE_SESSION_BUS
   return core_session_npco_active;
#else
   return false;
#endif
}

void core_session_close_failed(void)
{
#ifdef CORE_SESSION_STARTS
   if (!core_session_failed || core_session_closing)
      return;
   core_session_closing = true;
   core_session_show();
   if (!task_content_session_finished(false))
      command_event(CMD_EVENT_UNLOAD_CORE, NULL);
#endif
}

void core_session_unload(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;

   if (!core_session_count)
      return;
   video_driver_session_end();
   audio_driver_session_end();
   runloop_st->consoles[0].port_base  = 0;
   runloop_st->consoles[0].port_count = 0;
   runloop_session_input_state();
   /* a failure no close showed: console 0's game refused to load once
    * its SET_HW_RENDER was */
   if (core_session_hw_render)
      core_session_fail(0, MSG_SESSION_HW_RENDER);
   if (core_session_failed && !core_session_closing)
      core_session_show();
   core_session_link_stop(runloop_st);
   /* a load still in flight lands nowhere; its copy is deleted */
   for (k = 1; k < core_session_count; k++)
      runahead_console_load_cancel(CORE_INSTANCE_CONSOLE_SLOT(k));
   for (k = core_session_count - 1; k >= 1; k--)
      core_session_console_unload(runloop_st, k);
#ifdef HAVE_THREADS
   video_thread_core_context_take();
#endif
   video_session_hw_end();
#ifdef HAVE_THREADS
   video_thread_core_context_release();
#endif

   memset(core_session_landed, 0, sizeof(core_session_landed));
   core_session_count     = 0;
   core_session_in_run    = false;
#ifdef CORE_SESSION_SAF
   core_session_saf_told  = false;
#endif
   runloop_st->consoles_wrapped &= ~RUNLOOP_CONSOLES_SESSION;
   core_session_hw_render = false;
   core_session_failed    = false;
   core_session_closing   = false;
   core_session_is_up     = false;
   content_session_cheevos_clear();
   core_session_repack    = false;
   core_session_rates_moved  = false;
   core_session_sound_told   = 0;
   core_session_status_given = false;
   *core_session_core_name = '\0';
#endif
}

#ifdef CORE_SESSION_STARTS
static struct retro_core_t *core_session_state_core(unsigned console)
{
   if (!core_session_is_up || !console || console >= core_session_count)
      return NULL;
   return &runloop_state_get_ptr()->consoles[console].core;
}
#endif

size_t core_session_serialize_size(unsigned console)
{
#ifdef CORE_SESSION_STARTS
   struct retro_core_t *core = core_session_state_core(console);
   size_t size;

   if (!core)
      return 0;
   core_session_console_enter(console);
   size = core->retro_serialize_size();
   core_session_console_leave(console);
   return size;
#else
   return 0;
#endif
}

bool core_session_serialize(unsigned console, void *data, size_t len)
{
#ifdef CORE_SESSION_STARTS
   struct retro_core_t *core = core_session_state_core(console);
   bool ok;

   if (!core)
      return false;
   core_session_console_enter(console);
   ok = core->retro_serialize(data, len);
   core_session_console_leave(console);
   return ok;
#else
   return false;
#endif
}

bool core_session_unserialize(unsigned console, const void *data,
      size_t len)
{
#ifdef CORE_SESSION_STARTS
   struct retro_core_t *core = core_session_state_core(console);
   bool ok;

   if (!core || len != core_session_serialize_size(console))
      return false;
   core_session_console_enter(console);
   ok = core->retro_unserialize(data, len);
   core_session_console_moved(console);
   core_session_console_leave(console);
   return ok;
#else
   return false;
#endif
}

#ifdef CORE_SESSION_STARTS
/* The sizes the consoles gave when run-ahead's buffer was made */
static size_t core_session_ahead_sizes[RUNLOOP_CONSOLES];

#define CORE_SESSION_AHEAD_ALIGN(n) (((n) + 15) & ~(size_t)15)

/* The bytes run-ahead's state keeps for the link bus */
static size_t core_session_ahead_bus(void)
{
#ifdef CORE_SESSION_BUS
   if (core_session_bus_get())
      return core_session_bus_state_size(true);
#endif
   return 0;
}
#endif

size_t core_session_ahead_size(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   size_t total                = 0;
   unsigned k;

   if (!core_session_is_up || core_session_is_linked)
      return 0;
   for (k = 0; k < core_session_count && k < RUNLOOP_CONSOLES; k++)
   {
      if (!k)
         core_session_ahead_sizes[k] = core_serialize_size_special();
      else
      {
         runloop_st->flags          |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
         core_session_ahead_sizes[k] = core_session_serialize_size(k);
         runloop_st->flags          &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
      }
      if (!core_session_ahead_sizes[k])
         return 0;
      total += CORE_SESSION_AHEAD_ALIGN(core_session_ahead_sizes[k]);
   }
   return total + core_session_ahead_bus();
#else
   return 0;
#endif
}

bool core_session_ahead_save(void *data, size_t len)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned char *out          = (unsigned char*)data;
   unsigned k;

   if (!core_session_is_up || core_session_is_linked)
      return false;
   for (k = 0; k < core_session_count && k < RUNLOOP_CONSOLES; k++)
   {
      size_t size = core_session_ahead_sizes[k];
      bool ok;
      if (!size || CORE_SESSION_AHEAD_ALIGN(size) > len)
         return false;
      if (!k)
      {
         retro_ctx_serialize_info_t info;
         info.data       = out;
         info.data_const = out;
         info.size       = size;
         ok              = core_serialize_special(&info);
      }
      else
      {
         runloop_st->flags |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
         ok                 = core_session_serialize(k, out, size);
         runloop_st->flags &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
      }
      if (!ok)
         return false;
      out += CORE_SESSION_AHEAD_ALIGN(size);
      len -= CORE_SESSION_AHEAD_ALIGN(size);
   }
#ifdef CORE_SESSION_BUS
   if (core_session_bus_get())
      return core_session_bus_state_save(out, len);
#endif
   return true;
#else
   return false;
#endif
}

bool core_session_ahead_load(const void *data, size_t len)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const unsigned char *in     = (const unsigned char*)data;
   bool ret                    = true;
   unsigned k;

   if (!core_session_is_up)
      return false;
#ifdef CORE_SESSION_BUS
   /* the bus before any core, as a state's load */
   if (core_session_bus_get())
   {
      size_t bus = core_session_ahead_bus();
      if (bus > len || !core_session_bus_state_load(in + len - bus, bus))
         return false;
   }
#endif
   for (k = 0; k < core_session_count && k < RUNLOOP_CONSOLES; k++)
   {
      size_t size = core_session_ahead_sizes[k];
      if (!size || CORE_SESSION_AHEAD_ALIGN(size) > len)
         return false;
      if (!k)
      {
         retro_ctx_serialize_info_t info;
         info.data       = NULL;
         info.data_const = in;
         info.size       = size;
         ret             = core_unserialize_special(&info) && ret;
      }
      else
      {
         runloop_st->flags |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
         ret                = core_session_unserialize(k, in, size) && ret;
         runloop_st->flags &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
      }
      in  += CORE_SESSION_AHEAD_ALIGN(size);
      len -= CORE_SESSION_AHEAD_ALIGN(size);
   }
   /* The first packet was sent in a frame that is taken back: the save
    * had none waiting and no console ahead. It is sent again, for good,
    * in the next iteration's own frame. */
   if (core_session_is_linked)
   {
      for (k = 0; k < RUNLOOP_CONSOLES; k++)
      {
         core_session_rings[k].read = 0;
         core_session_rings[k].used = 0;
#ifdef CORE_SESSION_BUS
         if (core_session_npco_started[k] > core_session_npco_iter)
            core_session_npco_started[k] = core_session_npco_iter;
#endif
      }
      core_session_is_linked = false;
   }
   return ret;
#else
   return false;
#endif
}

void core_session_reset(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;

   if (!core_session_is_up)
      return;
   /* core_session_count never passes RUNLOOP_CONSOLES (it is checked
    * against CORE_SESSION_MAX when set), but it is a global the
    * compiler cannot follow: the second bound lets GCC 14+ see that
    * core_session_inside_count[k] stays in range (-Wstringop-overflow) */
   for (k = 1; k < core_session_count && k < RUNLOOP_CONSOLES; k++)
   {
      core_session_console_enter(k);
      video_driver_session_retire(k);
      runloop_st->consoles[k].core.retro_reset();
      core_session_console_moved(k);
      core_session_console_leave(k);
   }
#endif
}

#ifdef CORE_SESSION_STARTS
/* Console 0 unloads after the count is zeroed, while the link lives */
static bool core_session_console_wrapped(void)
{
#ifdef CORE_SESSION_BUS
   if (core_session_bus_get())
      return true;
#endif
   return core_session_count != 0;
}
#endif

void core_session_console_enter(unsigned console)
{
#ifdef CORE_SESSION_STARTS
   if (!core_session_console_wrapped())
      return;
   core_session_enter(console);
#ifdef CORE_SESSION_BUS
   core_session_bus_enter(console);
#endif
#else
   (void)console;
#endif
}

/* The link's first ask entered its console inside a call begun with no
 * link: left here all the same. */
void core_session_console_leave(unsigned console)
{
#ifdef CORE_SESSION_STARTS
   if (!core_session_console_wrapped())
      return;
#ifdef CORE_SESSION_BUS
   core_session_bus_leave();
#endif
   core_session_leave(console);
#else
   (void)console;
#endif
}

void core_session_console_moved(unsigned console)
{
#ifdef CORE_SESSION_BUS
   core_session_bus_moved(console);
#else
   (void)console;
#endif
}

void core_session_console_gone(unsigned console)
{
#ifdef CORE_SESSION_BUS
   core_session_bus_gone(console);
#else
   (void)console;
#endif
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define CORE_SESSION_ENV_BASE(cmd) ((cmd) & ~RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Console k's own answers come from its record; the rest go to the env
 * body with its slot, so the callbacks handed out are its own. */
static bool core_session_environment_inst(unsigned console, unsigned cmd,
      void *data)
{
   runloop_console_t *rec = &runloop_state_get_ptr()->consoles[console];

   switch (CORE_SESSION_ENV_BASE(cmd))
   {
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY):
         /* never console 0's folder */
         *(const char**)data = rec->savefile_dir;
         return rec->savefile_dir != NULL;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_GAME_INFO_EXT):
         if (!data)
            return false;
         *(const struct retro_game_info_ext**)data = rec->content
            ? rec->content->game_info_ext : NULL;
         return *(const struct retro_game_info_ext**)data != NULL;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS):
         *(unsigned*)data = rec->port_count ? rec->port_count : 1;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK):
         /* kept, never called: the keyboard is console 0's */
         rec->key_event =
            ((const struct retro_keyboard_callback*)data)->callback;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK):
         rec->frame_time = *(const struct retro_frame_time_callback*)data;
         return true;
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK):
         rec->audio_buffer_status.callback = data
            ? ((const struct retro_audio_buffer_status_callback*)
                  data)->callback
            : NULL;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE):
         if (data)
            rec->netpacket = *(const struct retro_netpacket_callback*)data;
         else
            memset(&rec->netpacket, 0, sizeof(rec->netpacket));
         rec->has_netpacket = data != NULL;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_LINK_INTERFACE):
         return core_session_link_interface(console, data);
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_GEOMETRY):
      {
         const struct retro_game_geometry *geom =
            (const struct retro_game_geometry*)data;
         /* the max is SET_SYSTEM_AV_INFO's alone */
         if (!geom)
            return false;
         rec->av_info.geometry.base_width   = geom->base_width;
         rec->av_info.geometry.base_height  = geom->base_height;
         rec->av_info.geometry.aspect_ratio = geom->aspect_ratio;
         core_session_av_changed(console, false);
         return true;
      }
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO):
         rec->av_info = *(const struct retro_system_av_info*)data;
         core_session_av_changed(console, true);
         return true;
      /* SET_HW_SHARED_CONTEXT is 44 too, with the experimental bit */
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS_2):
         if (cmd == RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT)
            return false;
         rec->serialization_quirks = *(const uint64_t*)data;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT):
         if (*(const enum retro_pixel_format*)data
               == video_state_get_ptr()->pix_fmt)
            return true;
         rec->failed = true;
         return false;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CONTROLLER_INFO):
      {
         const struct retro_controller_info *info =
            (const struct retro_controller_info*)data;
         unsigned i = 0;
         if (info)
            while (info[i].types)
               i++;
         rec->port_count = i;
         return true;
      }
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_MEMORY_MAPS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK):
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE):
         *(bool*)data = rec->core_options && rec->core_options->updated;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_VARIABLE):
      {
         struct retro_variable *var = (struct retro_variable*)data;
         size_t opt_idx;
         if (!var)
            return true;
         var->value = NULL;
         if (!rec->core_options)
            return true;
         rec->core_options->updated = false;
         if (core_option_manager_get_idx(rec->core_options, var->key,
                  &opt_idx))
            var->value = core_option_manager_get_val(rec->core_options,
                  opt_idx);
         return true;
      }
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VARIABLE):
      {
         const struct retro_variable *var =
            (const struct retro_variable*)data;
         size_t opt_idx;
         size_t val_idx;
         if (!var)
            return true;
         if (     !core_option_manager_get_idx(rec->core_options, var->key,
                  &opt_idx)
               || !core_option_manager_get_val_idx(rec->core_options,
                  opt_idx, var->value, &val_idx))
            return false;
         /* not set_val: its display and menu updates are console 0's */
         if (val_idx != rec->core_options->opts[opt_idx].index)
         {
            rec->core_options->opts[opt_idx].index = val_idx;
            rec->core_options->updated             = true;
         }
         return true;
      }
      /* read from console 0's option files, never written */
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VARIABLES):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL):
         rec->core_options = runloop_core_options_new(rec->core_options,
               data, CORE_SESSION_ENV_BASE(cmd));
         /* V2's answer is whether categories are on, as console 0's */
         if (     CORE_SESSION_ENV_BASE(cmd)
                  == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
               || CORE_SESSION_ENV_BASE(cmd)
                  == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL)
            return config_get_ptr()->bools.core_option_category_enable;
         return true;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_HW_RENDER):
         return video_session_hw_request(console,
               (struct retro_hw_render_callback*)data);
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE):
         return video_session_hw_negotiation(console,
               (const struct retro_hw_render_context_negotiation_interface*)
               data);
      /* what a console may not have */
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_MIDI_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_LED_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_EXEC_MEM_ALLOC):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_EXEC_MEM_FREE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER):
         return false;
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS):
         return video_driver_session_set_views(console,
               (const struct retro_video_views*)data);
      default:
         break;
   }

   return runloop_environment_inst(CORE_INSTANCE_CONSOLE_SLOT(console),
         cmd, data);
}
#undef CORE_SESSION_ENV_BASE

#define CORE_SESSION_ENVIRONMENT_CONSOLE(k) \
static bool core_session_environment_console##k(unsigned cmd, void *data) \
{ \
   return core_session_environment_inst(k, cmd, data); \
}
CORE_INSTANCE_FOR_CONSOLES(CORE_SESSION_ENVIRONMENT_CONSOLE)

const retro_environment_t core_session_environment[RUNLOOP_CONSOLES] = {
   NULL,
   CORE_INSTANCE_CONSOLE_FNS(core_session_environment)
};

/* Console 0's updated flag stays for console 0 to take, so a console is
 * flagged only for a value that changed. */
void core_session_options_sync(void)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   core_option_manager_t *src  = runloop_st->core_options;
   core_option_manager_t *dst;
   unsigned k;
   size_t i;
   size_t j;

   if (!src || !src->updated)
      return;

   for (k = 1; k < RUNLOOP_CONSOLES; k++)
   {
      if (!(dst = runloop_st->consoles[k].core_options))
         continue;
      for (i = 0; i < src->size; i++)
         if (     core_option_manager_get_idx(dst, src->opts[i].key, &j)
               && src->opts[i].index < dst->opts[j].num_values
               && src->opts[i].index != dst->opts[j].index)
         {
            dst->opts[j].index = src->opts[i].index;
            dst->updated       = true;
         }
   }
}

#ifdef CORE_SESSION_STARTS
/* The iteration's frame time and buffer status, given to consoles 1+ */
static bool core_session_console_timed;
static bool core_session_console_status;

static void core_session_run_console(unsigned k)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   runloop_console_t *rec      = &runloop_st->consoles[k];

   core_session_enter(k);
   if (core_session_started[k])
   {
      core_session_drain(runloop_st, k);
      if (rec->netpacket.poll)
         rec->netpacket.poll();
   }
   if (k && core_session_console_status && rec->audio_buffer_status.callback)
      rec->audio_buffer_status.callback(core_session_status_active,
            core_session_status_occupancy, core_session_status_underrun);
   if (k && core_session_console_timed && rec->frame_time.callback)
      rec->frame_time.callback(runloop_st->consoles_frame_time);
#ifdef CORE_SESSION_BUS
   core_session_in_retro_run[k] = true;
#endif
   if (k)
   {
      rec->core.flags &= ~RETRO_CORE_FLAG_INPUT_POLLED;
      rec->core.retro_run();
   }
   else
      runloop_st->current_core.retro_run();
#ifdef CORE_SESSION_BUS
   core_session_in_retro_run[k] = false;
#endif
   core_session_leave(k);
}

#ifdef CORE_SESSION_BUS
static void core_session_cothread(void *user)
{
   core_session_run_console((unsigned)(uintptr_t)user);
}

static void core_session_npco_entry(void)
{
   unsigned k = (unsigned)core_session_npco_running;

   for (;;)
   {
      core_session_npco_started[k]++;
      core_session_run_console(k);
      core_session_npco_state[k] = CORE_SESSION_NPCO_DONE;
      core_session_npco_running  = -1;
      co_switch(core_session_npco_main);
   }
}

static void core_session_npco_create(void)
{
   unsigned k;
   unsigned n = core_session_count;

   core_session_npco_promote = false;
   if (n < 2 || n > RUNLOOP_CONSOLES)
      return;
   core_session_npco_main = co_active();
   for (k = 0; k < n; k++)
   {
      core_session_npco_threads[k] = link_cothread_create(
            CORE_SESSION_BUS_STACK, core_session_npco_entry,
            &core_session_npco_stacks[k], &core_session_npco_stack_lens[k]);
      if (!core_session_npco_threads[k])
      {
         core_session_npco_destroy();
         core_session_npco_failed = true;
         RARCH_WARN("[Session] Failed to allocate netpacket cothreads.\n");
         return;
      }
      core_session_npco_state[k]   = CORE_SESSION_NPCO_DONE;
      core_session_npco_started[k] = 0;
   }
   core_session_npco_iter    = 0;
   core_session_npco_park_n  = 0;
   core_session_npco_running = -1;
   core_session_npco_count   = n;
   core_session_npco_active  = true;
}

/* The parked console at i of the queue, taken off it */
static unsigned core_session_npco_unpark(unsigned i)
{
   unsigned c = core_session_npco_park_q[i];

   core_session_npco_park_n--;
   for (; i < core_session_npco_park_n; i++)
      core_session_npco_park_q[i] = core_session_npco_park_q[i + 1];
   return c;
}

/* Every console is at a frame's edge on return, none parked: what the
 * frontend does between iterations finds no retro_run under way. A wait
 * nothing answers has a peer at its frame's edge run a frame ahead,
 * which that peer then sits out; with none left to run, the wait
 * resumes on its empty ring, where it no longer parks. */
static void core_session_npco_run(void)
{
   unsigned n    = core_session_npco_count;
   uint64_t iter = ++core_session_npco_iter;

   for (;;)
   {
      unsigned next = n;
      unsigned i;
      unsigned k;

      /* a wait whose packets came */
      for (i = 0; i < core_session_npco_park_n; i++)
      {
         unsigned c = core_session_npco_park_q[i];
         if (     core_session_npco_fed[c]
               || core_session_rings[c].read < core_session_rings[c].used)
         {
            next = core_session_npco_unpark(i);
            break;
         }
      }
      /* the iteration's own frame */
      if (next == n)
         for (k = 0; k < n; k++)
            if (     core_session_npco_state[k] == CORE_SESSION_NPCO_DONE
                  && core_session_npco_started[k] < iter)
            {
               next = k;
               break;
            }
      if (next == n && core_session_npco_park_n > 0)
      {
         if (core_session_is_linked)
            for (k = 0; k < n; k++)
               if (     core_session_npco_state[k]
                           == CORE_SESSION_NPCO_DONE
                     && core_session_npco_started[k]
                           < iter + CORE_SESSION_NPCO_MAX_LEAD)
               {
                  next = k;
                  break;
               }
         if (next == n)
            next = core_session_npco_unpark(0);
      }
      if (next == n)
         break;
      core_session_npco_state[next] = CORE_SESSION_NPCO_RUNNING;
      core_session_npco_running     = (int)next;
      co_switch(core_session_npco_threads[next]);
   }
   core_session_npco_running = -1;
}
#endif
#endif

/* Console 0 first: it is the session's clock, its input read nearest
 * the iteration's start. */
void core_session_run(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;

   core_session_options_sync();
   core_session_console_timed       = runloop_st->consoles_frame_timed;
   core_session_console_status      = core_session_status_given;
   runloop_st->consoles_frame_timed = false;
   core_session_status_given        = false;
#ifdef CORE_SESSION_BUS
   if (core_session_bus_get())
   {
      core_session_in_run = true;
      core_session_bus_run();
      core_session_in_run = false;
      return;
   }
   if (     core_session_npco_promote
         && !core_session_npco_active
         && !core_session_npco_failed)
      core_session_npco_create();
   if (core_session_npco_active)
   {
      core_session_in_run = true;
      core_session_npco_run();
      core_session_in_run = false;
      return;
   }
#endif
   for (k = 0; k < core_session_count; k++)
      core_session_run_console(k);
#endif
}

bool core_session_buffer_status_wanted(void)
{
#ifdef CORE_SESSION_STARTS
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   unsigned k;

   if (!core_session_is_up)
      return false;
   for (k = 1; k < core_session_count; k++)
      if (runloop_st->consoles[k].audio_buffer_status.callback)
         return true;
#endif
   return false;
}

void core_session_buffer_status(bool active, unsigned occupancy,
      bool underrun_likely)
{
#ifdef CORE_SESSION_STARTS
   core_session_status_given     = core_session_is_up;
   core_session_status_active    = active;
   core_session_status_occupancy = occupancy;
   core_session_status_underrun  = underrun_likely;
#endif
}
#endif

/* Running consoles cannot move onto cothreads: no link made once up */
bool core_session_link_interface(unsigned console, void *data)
{
#ifdef CORE_SESSION_BUS
   /* outside its own call, an ask has no console to credit; one with
    * no interface or of version 0 makes no bus */
   if (     !data
         || !((const struct retro_link_interface*)data)->interface_version
         || core_session_count < 2 || console >= core_session_count
         || !retro_atomic_load_acquire_int(&core_session_inside_count[console]))
      return false;
   if (     !core_session_bus_get()
         && (   core_session_is_up
             || !core_session_bus_create(core_session_count,
                  core_session_cothread)))
      return false;
   return core_session_bus_ask(console, data);
#else
   (void)console;
   (void)data;
   return false;
#endif
}
