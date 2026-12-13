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

#include "core_instance.h"

#ifdef DEBUG
static core_instance_probe_t core_instance_probe_cb = NULL;
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Console k's record (k 1..3); NULL for any other address. */
static runloop_console_t *core_instance_record(runloop_state_t *runloop_st,
      const struct retro_core_t *inst)
{
   unsigned k;
   if (inst == &runloop_st->current_core)
      return NULL;
   for (k = 1; k < RUNLOOP_CONSOLES; k++)
      if (inst == &runloop_st->consoles[k].core)
         return &runloop_st->consoles[k];
   return NULL;
}
#endif

struct retro_core_t *core_instance_of_slot(unsigned slot)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (slot > CORE_INSTANCE_SHADOW_SLOT)
      return &runloop_st->consoles[CORE_INSTANCE_SLOT_CONSOLE(slot)].core;
#endif
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (slot == CORE_INSTANCE_SHADOW_SLOT)
      return &runloop_st->secondary_core;
#endif
   (void)slot;
   return &runloop_st->current_core;
}

unsigned core_instance_console(const struct retro_core_t *inst)
{
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return (unsigned)(rec - runloop_st->consoles);
#endif
   (void)inst;
   return 0;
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
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->lib_handle;
#endif
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->secondary_lib_handle;
#endif
   (void)inst;
   return &runloop_st->lib_handle;
}
#endif

retro_keyboard_event_t *core_instance_key_event(struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->key_event;
#endif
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
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->callbacks;
#endif
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (inst == &runloop_st->secondary_core)
      return &runloop_st->secondary_callbacks;
#endif
   (void)inst;
   return &runloop_st->retro_ctx;
}

rarch_system_info_t *core_instance_system(const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->system;
#endif
   (void)inst;
   return &runloop_st->system;
}

core_option_manager_t **core_instance_options(
      const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->core_options;
#endif
   (void)inst;
   return &runloop_st->core_options;
}

core_options_callbacks_t *core_instance_options_update_display(
      const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->core_options_callback;
#endif
   (void)inst;
   return &runloop_st->core_options_callback;
}

struct retro_frame_time_callback *core_instance_frame_time(
      const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->frame_time;
#endif
   (void)inst;
   return &runloop_st->frame_time;
}

struct retro_audio_buffer_status_callback *core_instance_audio_buffer_status(
      const struct retro_core_t *inst)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   runloop_console_t *rec      = core_instance_record(runloop_st, inst);
   if (rec)
      return &rec->audio_buffer_status;
#endif
   (void)inst;
   return &runloop_st->audio_buffer_status;
}

#ifdef DEBUG
void core_instance_set_probe(core_instance_probe_t probe)
{
   core_instance_probe_cb = probe;
}

void core_instance_probe(const char *body, const void *detail,
      unsigned slot)
{
   if (!core_instance_probe_cb)
      return;
   core_instance_probe_cb(body, detail, core_instance_of_slot(slot));
}
#endif
