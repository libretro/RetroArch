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

#ifdef DEBUG
void core_instance_set_probe(core_instance_probe_t probe)
{
   core_instance_probe_cb = probe;
}

void core_instance_probe(const char *body, const void *detail,
      unsigned slot)
{
   runloop_state_t *runloop_st;
   const struct retro_core_t *given;
   if (!core_instance_probe_cb)
      return;
   runloop_st = runloop_state_get_ptr();
   given      = &runloop_st->current_core;
#ifdef CORE_INSTANCE_HAVE_SHADOW
   if (slot == CORE_INSTANCE_SHADOW_SLOT)
      given   = &runloop_st->secondary_core;
#endif
   core_instance_probe_cb(body, detail, given);
}
#endif
