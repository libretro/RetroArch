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
#include <stdint.h>

#include <boolean.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif
#ifdef DEBUG
#include <retro_assert.h>
#endif

#include "core_instance.h"

#ifdef HAVE_THREAD_STORAGE
static sthread_tls_t core_instance_key;
/* An uncreated key 0 can alias another module's key. */
static bool core_instance_key_created         = false;
#endif
#ifdef HAVE_THREADS
static uintptr_t core_instance_main_thread;
static bool core_instance_main_known          = false;
#endif
/* Before init, after deinit and without thread storage: only the main
 * thread's. */
static struct retro_core_t *core_instance_static = NULL;

#ifdef DEBUG
#define CORE_INSTANCE_RECORD_DEPTH 16
/* What each of the main thread's open enters returned. */
static struct retro_core_t *core_instance_record[CORE_INSTANCE_RECORD_DEPTH];
static unsigned core_instance_record_depth    = 0;
static core_instance_probe_t core_instance_probe_cb = NULL;
#endif

/* Before init every thread counts as main. */
static bool core_instance_on_main(void)
{
#ifdef HAVE_THREADS
   return    !core_instance_main_known
          || sthread_get_current_thread_id() == core_instance_main_thread;
#else
   return true;
#endif
}

static struct retro_core_t *core_instance_get(void)
{
#ifdef HAVE_THREAD_STORAGE
   if (core_instance_key_created)
      return (struct retro_core_t*)sthread_tls_get(&core_instance_key);
#endif
   if (core_instance_on_main())
      return core_instance_static;
   return NULL;
}

static void core_instance_set(struct retro_core_t *inst)
{
#ifdef HAVE_THREAD_STORAGE
   if (core_instance_key_created)
   {
      sthread_tls_set(&core_instance_key, inst);
      return;
   }
#endif
   if (core_instance_on_main())
      core_instance_static = inst;
}

void core_instance_init(void)
{
#ifdef HAVE_THREADS
   if (!core_instance_main_known)
   {
      core_instance_main_thread = sthread_get_current_thread_id();
      core_instance_main_known  = true;
   }
#endif
#ifdef HAVE_THREAD_STORAGE
   if (!core_instance_key_created)
      core_instance_key_created = sthread_tls_create(&core_instance_key);
#endif
}

void core_instance_deinit(void)
{
#ifdef HAVE_THREAD_STORAGE
   if (core_instance_key_created)
   {
      core_instance_key_created = false;
      sthread_tls_delete(&core_instance_key);
   }
#endif
#ifdef HAVE_THREADS
   core_instance_main_known = false;
#endif
}

struct retro_core_t *core_instance_enter(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_get();
   core_instance_set(inst);
#ifdef DEBUG
   if (core_instance_on_main())
   {
      retro_assert(core_instance_record_depth < CORE_INSTANCE_RECORD_DEPTH);
      core_instance_record[core_instance_record_depth++] = prev;
   }
#endif
   return prev;
}

void core_instance_leave(struct retro_core_t *prev)
{
#ifdef DEBUG
   /* Leaves undo enters in reverse order. */
   if (core_instance_on_main())
   {
      retro_assert(   core_instance_record_depth > 0
                   && core_instance_record[core_instance_record_depth - 1]
                      == prev);
      core_instance_record_depth--;
   }
#endif
   core_instance_set(prev);
}

struct retro_core_t *core_instance_entered(void)
{
   struct retro_core_t *inst = core_instance_get();
   if (inst)
      return inst;
   return &runloop_state_get_ptr()->current_core;
}

struct retro_core_t *core_instance_checked(void)
{
#if defined(DEBUG) && defined(HAVE_THREADS)
   struct retro_core_t *inst = core_instance_get();
   /* The main thread enters before every call into the core; only with
    * threads can a core's own thread be told from it. A test's probe is
    * told of a miss instead. */
   if (!inst && core_instance_on_main())
   {
      if (core_instance_probe_cb)
         core_instance_probe("check", NULL, core_instance_main());
      else
         retro_assert(inst);
   }
#endif
   return core_instance_entered();
}

struct retro_core_t *core_instance_main(void)
{
   return &runloop_state_get_ptr()->current_core;
}

struct retro_core_t *core_instance_parent(const struct retro_core_t *inst)
{
#ifdef CORE_INSTANCE_HAVE_SHADOW
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->current_core;
#endif
   (void)inst;
   return NULL;
}

#ifdef HAVE_DYNAMIC
dylib_t *core_instance_lib_handle(struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->secondary_lib_handle;
#endif
   (void)inst;
   return &runloop_st->lib_handle;
}
#endif

rarch_system_info_t *core_instance_system(struct retro_core_t *inst)
{
   (void)inst;
   return &runloop_state_get_ptr()->system;
}

core_option_manager_t **core_instance_options(struct retro_core_t *inst)
{
   (void)inst;
   return &runloop_state_get_ptr()->core_options;
}

core_options_callbacks_t *core_instance_options_update_display(
      struct retro_core_t *inst)
{
   (void)inst;
   return &runloop_state_get_ptr()->core_options_callback;
}

retro_keyboard_event_t *core_instance_key_event(struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->secondary_key_event;
#endif
   (void)inst;
   return &runloop_st->key_event;
}

struct retro_callbacks *core_instance_callbacks(struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->secondary_callbacks;
#endif
   (void)inst;
   return &runloop_st->retro_ctx;
}

struct retro_frame_time_callback *core_instance_frame_time(
      struct retro_core_t *inst)
{
   (void)inst;
   return &runloop_state_get_ptr()->frame_time;
}

struct retro_audio_buffer_status_callback *core_instance_audio_buffer_status(
      struct retro_core_t *inst)
{
   (void)inst;
   return &runloop_state_get_ptr()->audio_buffer_status;
}

void core_instance_retro_init(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_init();
   core_instance_leave(prev);
}

void core_instance_retro_deinit(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_deinit();
   core_instance_leave(prev);
}

unsigned core_instance_retro_api_version(struct retro_core_t *inst)
{
   unsigned ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_api_version();
   core_instance_leave(prev);
   return ret;
}

void core_instance_retro_get_system_info(struct retro_core_t *inst,
      struct retro_system_info *info)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_get_system_info(info);
   core_instance_leave(prev);
}

void core_instance_retro_get_system_av_info(struct retro_core_t *inst,
      struct retro_system_av_info *info)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_get_system_av_info(info);
   core_instance_leave(prev);
}

void core_instance_retro_set_environment(struct retro_core_t *inst,
      retro_environment_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_environment(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_video_refresh(struct retro_core_t *inst,
      retro_video_refresh_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_video_refresh(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_audio_sample(struct retro_core_t *inst,
      retro_audio_sample_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_audio_sample(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_audio_sample_batch(struct retro_core_t *inst,
      retro_audio_sample_batch_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_audio_sample_batch(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_input_poll(struct retro_core_t *inst,
      retro_input_poll_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_input_poll(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_input_state(struct retro_core_t *inst,
      retro_input_state_t cb)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_input_state(cb);
   core_instance_leave(prev);
}

void core_instance_retro_set_controller_port_device(
      struct retro_core_t *inst, unsigned port, unsigned device)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_set_controller_port_device(port, device);
   core_instance_leave(prev);
}

void core_instance_retro_reset(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_reset();
   core_instance_leave(prev);
}

void core_instance_retro_run(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_run();
   core_instance_leave(prev);
}

size_t core_instance_retro_serialize_size(struct retro_core_t *inst)
{
   size_t ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_serialize_size();
   core_instance_leave(prev);
   return ret;
}

bool core_instance_retro_serialize(struct retro_core_t *inst,
      void *data, size_t len)
{
   bool ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_serialize(data, len);
   core_instance_leave(prev);
   return ret;
}

bool core_instance_retro_unserialize(struct retro_core_t *inst,
      const void *data, size_t len)
{
   bool ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_unserialize(data, len);
   core_instance_leave(prev);
   return ret;
}

void core_instance_retro_cheat_reset(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_cheat_reset();
   core_instance_leave(prev);
}

void core_instance_retro_cheat_set(struct retro_core_t *inst,
      unsigned idx, bool enabled, const char *code)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_cheat_set(idx, enabled, code);
   core_instance_leave(prev);
}

bool core_instance_retro_load_game(struct retro_core_t *inst,
      const struct retro_game_info *game)
{
   bool ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_load_game(game);
   core_instance_leave(prev);
   return ret;
}

bool core_instance_retro_load_game_special(struct retro_core_t *inst,
      unsigned game_type, const struct retro_game_info *info,
      size_t num_info)
{
   bool ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_load_game_special(game_type, info, num_info);
   core_instance_leave(prev);
   return ret;
}

void core_instance_retro_unload_game(struct retro_core_t *inst)
{
   struct retro_core_t *prev = core_instance_enter(inst);
   inst->retro_unload_game();
   core_instance_leave(prev);
}

void *core_instance_retro_get_memory_data(struct retro_core_t *inst,
      unsigned id)
{
   void *ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_get_memory_data(id);
   core_instance_leave(prev);
   return ret;
}

size_t core_instance_retro_get_memory_size(struct retro_core_t *inst,
      unsigned id)
{
   size_t ret;
   struct retro_core_t *prev = core_instance_enter(inst);
   ret = inst->retro_get_memory_size(id);
   core_instance_leave(prev);
   return ret;
}

#ifdef DEBUG
struct retro_core_t *core_instance_entered_raw(void)
{
   return core_instance_get();
}

void core_instance_set_probe(core_instance_probe_t probe)
{
   core_instance_probe_cb = probe;
}

void core_instance_probe(const char *body, const void *detail,
      const struct retro_core_t *given)
{
   if (core_instance_probe_cb)
      core_instance_probe_cb(body, detail, given, core_instance_get());
}
#endif
