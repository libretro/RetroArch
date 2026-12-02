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
#include <string.h>

#include <compat/strl.h>

#include "core_session.h"
#include "gfx/video_driver.h"
#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#endif

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
#define CORE_SESSION_STARTS
static char core_session_roms[CORE_SESSION_MAX][PATH_MAX_LENGTH];
static unsigned core_session_count;
static bool core_session_hw_render;
#endif

bool core_session_request(const char *const *roms, unsigned count,
      bool subsystem, enum msg_hash_enums *refusal)
{
#ifdef CORE_SESSION_STARTS
   unsigned i;
   if (subsystem)
      *refusal = MSG_SESSION_SUBSYSTEM;
   else if (count < 2 || count > CORE_SESSION_MAX)
      *refusal = MSG_SESSION_ROM_COUNT;
#ifdef HAVE_NETWORKING
   else if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      *refusal = MSG_SESSION_NETPLAY;
#endif
   else
   {
      for (i = 0; i < count; i++)
         strlcpy(core_session_roms[i], roms[i],
               sizeof(core_session_roms[i]));
      core_session_count     = count;
      core_session_hw_render = false;
      return true;
   }
#else
   (void)roms;
   (void)count;
   (void)subsystem;
   *refusal = MSG_SESSION_UNSUPPORTED;
#endif
   return false;
}

unsigned core_session_pending(void)
{
#ifdef CORE_SESSION_STARTS
   return core_session_count;
#else
   return 0;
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
         return true;
      }
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO):
         rec->av_info = *(const struct retro_system_av_info*)data;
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
         if (rec->core_options)
            core_option_manager_free(rec->core_options);
         rec->core_options = runloop_core_options_new(data,
               CORE_SESSION_ENV_BASE(cmd));
         /* V2's answer is whether categories are on, as console 0's */
         if (     CORE_SESSION_ENV_BASE(cmd)
                  == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
               || CORE_SESSION_ENV_BASE(cmd)
                  == RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL)
            return config_get_ptr()->bools.core_option_category_enable;
         return true;
      /* what a console may not have */
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_HW_RENDER):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_MIDI_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_LED_INTERFACE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_EXEC_MEM_ALLOC):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_EXEC_MEM_FREE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME):
      case CORE_SESSION_ENV_BASE(
            RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VIDEO_VIEWS):
         return false;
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

/* Console 0's updated flag stays for console 0 to take. */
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
               && src->opts[i].index < dst->opts[j].vals->size)
            dst->opts[j].index = src->opts[i].index;
      dst->updated = true;
   }
}
#endif
