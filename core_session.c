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

#include "core_session.h"
#include "gfx/video_driver.h"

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
      /* the body's options are console 0's */
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_VARIABLE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VARIABLES):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_VARIABLE):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2):
      case CORE_SESSION_ENV_BASE(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL):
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
#endif
