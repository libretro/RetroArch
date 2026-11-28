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

RETRO_BEGIN_DECLS

void core_instance_init(void);
void core_instance_deinit(void);

/* The calling thread's entered instance. Enter returns the previous
 * value (NULL: nothing entered), which leave puts back. */
struct retro_core_t *core_instance_enter(struct retro_core_t *inst);
void core_instance_leave(struct retro_core_t *prev);
/* The entered instance, or instance 0 when nothing is entered. */
struct retro_core_t *core_instance_entered(void);
/* entered() for a callback from the core; under DEBUG with threads,
 * nothing entered on the main thread is a missed entry. */
struct retro_core_t *core_instance_checked(void);

struct retro_core_t *core_instance_main(void);
/* The instance a shadow follows; NULL for a full instance. */
struct retro_core_t *core_instance_parent(const struct retro_core_t *inst);

/* Any address but the shadow's is instance 0. */
#ifdef HAVE_DYNAMIC
dylib_t *core_instance_lib_handle(struct retro_core_t *inst);
#endif
rarch_system_info_t *core_instance_system(struct retro_core_t *inst);
core_option_manager_t **core_instance_options(struct retro_core_t *inst);
core_options_callbacks_t *core_instance_options_update_display(
      struct retro_core_t *inst);
retro_keyboard_event_t *core_instance_key_event(struct retro_core_t *inst);
struct retro_callbacks *core_instance_callbacks(struct retro_core_t *inst);
/* Instance 0's for both: the shadow's environment answers these
 * itself. */
struct retro_frame_time_callback *core_instance_frame_time(
      struct retro_core_t *inst);
struct retro_audio_buffer_status_callback *core_instance_audio_buffer_status(
      struct retro_core_t *inst);

/* A call through inst's table, inside inst. */
void core_instance_retro_init(struct retro_core_t *inst);
void core_instance_retro_deinit(struct retro_core_t *inst);
unsigned core_instance_retro_api_version(struct retro_core_t *inst);
void core_instance_retro_get_system_info(struct retro_core_t *inst,
      struct retro_system_info *info);
void core_instance_retro_get_system_av_info(struct retro_core_t *inst,
      struct retro_system_av_info *info);
void core_instance_retro_set_environment(struct retro_core_t *inst,
      retro_environment_t cb);
void core_instance_retro_set_video_refresh(struct retro_core_t *inst,
      retro_video_refresh_t cb);
void core_instance_retro_set_audio_sample(struct retro_core_t *inst,
      retro_audio_sample_t cb);
void core_instance_retro_set_audio_sample_batch(struct retro_core_t *inst,
      retro_audio_sample_batch_t cb);
void core_instance_retro_set_input_poll(struct retro_core_t *inst,
      retro_input_poll_t cb);
void core_instance_retro_set_input_state(struct retro_core_t *inst,
      retro_input_state_t cb);
void core_instance_retro_set_controller_port_device(
      struct retro_core_t *inst, unsigned port, unsigned device);
void core_instance_retro_reset(struct retro_core_t *inst);
void core_instance_retro_run(struct retro_core_t *inst);
size_t core_instance_retro_serialize_size(struct retro_core_t *inst);
bool core_instance_retro_serialize(struct retro_core_t *inst,
      void *data, size_t len);
bool core_instance_retro_unserialize(struct retro_core_t *inst,
      const void *data, size_t len);
void core_instance_retro_cheat_reset(struct retro_core_t *inst);
void core_instance_retro_cheat_set(struct retro_core_t *inst,
      unsigned idx, bool enabled, const char *code);
bool core_instance_retro_load_game(struct retro_core_t *inst,
      const struct retro_game_info *game);
bool core_instance_retro_load_game_special(struct retro_core_t *inst,
      unsigned game_type, const struct retro_game_info *info,
      size_t num_info);
void core_instance_retro_unload_game(struct retro_core_t *inst);
void *core_instance_retro_get_memory_data(struct retro_core_t *inst,
      unsigned id);
size_t core_instance_retro_get_memory_size(struct retro_core_t *inst,
      unsigned id);

#ifdef DEBUG
/* NULL when nothing is entered. */
struct retro_core_t *core_instance_entered_raw(void);

typedef void (*core_instance_probe_t)(const char *body, const void *detail,
      const struct retro_core_t *given, const struct retro_core_t *entered);
void core_instance_set_probe(core_instance_probe_t probe);
void core_instance_probe(const char *body, const void *detail,
      const struct retro_core_t *given);
#define CORE_INSTANCE_PROBE(body, detail, given) \
   core_instance_probe(body, detail, given)
#else
#define CORE_INSTANCE_PROBE(body, detail, given) ((void)0)
#endif

RETRO_END_DECLS

#endif
