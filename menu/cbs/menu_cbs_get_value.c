/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include <file/file_path.h>
#include <compat/strl.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../menu_driver.h"
#include "../../gfx/gfx_animation.h"
#include "../menu_cbs.h"
#include "../menu_displaylist.h"
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "../menu_shader.h"
#endif

#include "../../tasks/tasks_internal.h"

#include "../../core.h"
#include "../../core_info.h"
#include "../../configuration.h"
#include "../../file_path_special.h"
#include "../../core_option_manager.h"
#ifdef HAVE_CHEATS
#include "../../cheat_manager.h"
#endif
#ifdef HAVE_CORE_SIGNATURES
#include "../../core_trust_runtime.h"
#endif
#include "../../performance_counters.h"
#include "../../paths.h"
#include "../../verbosity.h"
#ifdef HAVE_BLUETOOTH
#include "../../bluetooth/bluetooth_driver.h"
#endif
#include "../../playlist.h"
#include "../../manual_content_scan.h"
#include "../../os/lakka/cpufreq/cpufreq.h"
#ifdef HAVE_LAKKA
#include "../../os/lakka/lakka.h"
#endif
#ifdef HAVE_LAKKA_SWITCH
#include "../../os/lakka/reboot2payload/reboot2payload.h"
#endif
#include "../../audio/audio_driver.h"
#include "../../input/input_remapping.h"

#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay.h"
#include "../../network/wifi_driver.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../../cheevos/cheevos_menu.h"
#endif

#ifdef HAVE_MIST
#include "../../steam/steam.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif
#endif

#ifndef BIND_ACTION_GET_VALUE
#define BIND_ACTION_GET_VALUE(cbs, name) (cbs)->action_get_value = (name)
#endif

extern struct key_desc key_descriptors[RARCH_MAX_KEYS];

#ifdef HAVE_AUDIOMIXER
static size_t menu_action_setting_audio_mixer_stream_name(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned offset      = (type - MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN);
   *w                   = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (offset >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return 0;
   return strlcpy(s, audio_driver_mixer_get_stream_name(offset), len);
}

static size_t menu_action_setting_audio_mixer_stream_volume(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len;
   unsigned offset = (type - MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN);
   *w              = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (offset >= AUDIO_MIXER_MAX_SYSTEM_STREAMS)
      return 0;
   _len  = snprintf(s, len, "%.2f", audio_driver_mixer_get_stream_volume(offset));
   _len += strlcpy_lit(s + _len, " dB", len - _len);
   return _len;
}
#endif

#ifdef HAVE_CHEEVOS
static size_t menu_action_setting_disp_set_label_cheevos_entry(
   file_list_t* list,
   unsigned *w, unsigned type, unsigned i,
   const char *label,
   char *s, size_t len,
   const char *path,
   char *s2, size_t len2)
{
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return rcheevos_menu_get_state(type - MENU_SETTINGS_CHEEVOS_START, s, len);
}
#endif

static size_t menu_action_setting_disp_set_label_remap_file_info(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   const char *remap_path      = runloop_st->name.remapfile;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (remap_path && *remap_path)
      return strlcpy(s, path_basename_nocompression(remap_path), len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
}

static size_t menu_action_setting_disp_set_label_override_file_info(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *override_path   = path_get(RARCH_PATH_CONFIG_OVERRIDE);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (override_path && *override_path)
      return strlcpy(s, path_basename_nocompression(override_path), len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
}

static size_t menu_action_setting_disp_set_label_shader_preset_file_info(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   const char *current_path = video_shader_get_current_shader_preset();
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (current_path && *current_path)
      return strlcpy(s, path_basename_nocompression(current_path), len);
#endif
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
}

static size_t menu_action_setting_disp_set_label_configurations(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (!path_is_empty(RARCH_PATH_CONFIG))
      return fill_pathname_base(s, path_get(RARCH_PATH_CONFIG),
            len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DIRECTORY_DEFAULT), len);
}

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
static size_t menu_action_setting_disp_set_label_shader_filter_pass(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct video_shader *shader           = menu_shader_get();
   struct video_shader_pass *shader_pass = shader
      ? &shader->pass[type - MENU_SETTINGS_SHADER_PASS_FILTER_0] : NULL;
   *s = '\0';
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (shader_pass)
   {
      switch (shader_pass->filter)
      {
         case 0:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE),
                  len);
         case 1:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LINEAR),
                  len);
         case 2:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NEAREST),
                  len);
      }
   }
   return 0;
}

static size_t menu_action_setting_disp_set_label_shader_num_passes(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct video_shader *shader = menu_shader_get();
   unsigned pass_count         = shader ? shader->passes : 0;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return snprintf(s, len, "%u", pass_count);
}

static size_t menu_action_setting_disp_set_label_shader_pass(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct video_shader *shader           = menu_shader_get();
   struct video_shader_pass *shader_pass = shader
      ? &shader->pass[type - MENU_SETTINGS_SHADER_PASS_0] : NULL;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (shader_pass && *shader_pass->source.path)
      return fill_pathname_base(s, shader_pass->source.path, len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
}

static size_t menu_action_setting_disp_set_label_shader_default_filter(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   *w = 19;
   if (cbs && cbs->setting && *cbs->setting->value.target.boolean)
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LINEAR), len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NEAREST), len);
}

static size_t menu_action_setting_disp_set_label_shader_parameter_internal(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2,
      unsigned offset)
{
   video_shader_ctx_t shader_info;
   const struct video_shader_parameter *param = NULL;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   video_shader_driver_get_current_shader(&shader_info);
   if (shader_info.data && (param = &shader_info.data->parameters[type - offset]))
      return snprintf(s, len, "%.2f [%.2f %.2f]",
            video_shader_param_get(param), param->minimum, param->maximum);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_shader_parameter(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   return menu_action_setting_disp_set_label_shader_parameter_internal(
         list, w, type, i,
         label, s, len, path, s2, len2,
         MENU_SETTINGS_SHADER_PARAMETER_0);
}

static size_t menu_action_setting_disp_set_label_shader_preset_parameter(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   return menu_action_setting_disp_set_label_shader_parameter_internal(
         list, w, type, i,
         label, s, len, path, s2, len2,
         MENU_SETTINGS_SHADER_PRESET_PARAMETER_0);
}

static size_t menu_action_setting_disp_set_label_shader_scale_pass(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned scale_value                  = 0;
   struct video_shader *shader           = menu_shader_get();
   struct video_shader_pass *shader_pass = shader ? &shader->pass[type - MENU_SETTINGS_SHADER_PASS_SCALE_0] : NULL;
   *s = '\0';
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (!shader_pass)
      return 0;
   if (!(scale_value = shader_pass->fbo.scale_x))
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE), len);
   return snprintf(s, len, "%ux", scale_value);
}

#ifdef HAVE_SLANG
static size_t menu_action_setting_disp_set_label_shader_simulated_res_pass(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct video_shader *shader           = menu_shader_get();
   struct video_shader_pass *shader_pass = shader
      ? &shader->pass[type - MENU_SETTINGS_SHADER_PASS_SIMULATED_RES_0] : NULL;
   *s = '\0';
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (!shader_pass)
      return 0;
   return strlcpy(s, msg_hash_to_str(shader_pass->use_simulated_res
            ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF), len);
}
#endif
#endif


#ifdef HAVE_NETWORKING
static size_t menu_action_setting_disp_set_label_netplay_mitm_server(
      file_list_t *list, unsigned *w, unsigned type, unsigned i,
      const char *label, char *s, size_t len,
      const char *path, char *s2, size_t len2)
{
   size_t j;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)list->list[i].actiondata;
   *w = 19;
   *s = '\0';
   if (path && *path)
      strlcpy(s2, path, len2);
   if (cbs && cbs->setting)
   {
      const char *netplay_mitm_server = cbs->setting->value.target.string;
      if (netplay_mitm_server && *netplay_mitm_server)
      {
         for (j = 0; j < ARRAY_SIZE(netplay_mitm_server_list); j++)
         {
            const mitm_server_t *server = &netplay_mitm_server_list[j];
            if (string_is_equal(server->name, netplay_mitm_server))
               return strlcpy(s, msg_hash_to_str(server->description), len);
         }
      }
   }
   return 0;
}
#endif

static size_t menu_action_setting_disp_set_label_menu_file_core(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *alt = list->list[i].alt
      ? list->list[i].alt
      : list->list[i].path;
   *w = 0;
   if (alt)
      strlcpy(s2, alt, len2);
   return 0;
}

#ifdef HAVE_NETWORKING
static size_t menu_action_setting_disp_set_label_core_updater_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   core_updater_list_t *core_list         = core_updater_list_get_cached();
   const core_updater_list_entry_t *entry = NULL;
   const char *alt                        = list->list[i].alt
      ? list->list[i].alt : list->list[i].path;
   *s                                     = '\0';
   *w                                     = 0;

   if (alt)
      strlcpy(s2, alt, len2);

   /* Search for specified core */
   if (   core_list
       && core_updater_list_get_filename(core_list, path, &entry)
       && (entry->local_core_path && *entry->local_core_path))
   {
      core_info_t *core_info = NULL;

      /* Check whether core is installed
       * > Note: We search core_info here instead
       *   of calling path_is_valid() since we don't
       *   want to perform disk access every frame */
      if (core_info_find(entry->local_core_path, &core_info))
      {
         /* Highlight locked cores */
         if ((core_info->flags & CORE_INFO_FLAG_IS_LOCKED))
         {
            *w   = (unsigned)STRLEN_CONST("[#!]");
            return strlcpy_lit(s, "[#!]", len);
         }
         *w   = (unsigned)STRLEN_CONST("[#]");
         return strlcpy_lit(s, "[#]", len);
      }
   }
   return 0;
}
#endif

static size_t menu_action_setting_disp_set_label_core_manager_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   core_info_t *core_info = NULL;
   const char *alt        = list->list[i].alt
         ? list->list[i].alt
         : list->list[i].path;

   if (alt)
      strlcpy(s2, alt, len2);

   /* Check whether core is locked
    * > Note: We search core_info here instead of
    *   calling core_info_get_core_lock() since we
    *   don't want to perform disk access every frame */
   if (   core_info_find(path, &core_info)
       && (core_info->flags & CORE_INFO_FLAG_IS_LOCKED))
   {
      *w   = (unsigned)STRLEN_CONST("[!]");
      return strlcpy_lit(s, "[!]", len);
   }
   *s   = '\0';
   *w   = 0;
   return 0;
}

#ifdef HAVE_MIST
static size_t menu_action_setting_disp_set_label_core_manager_steam_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   steam_core_dlc_list_t *core_dlc_list = NULL;

   *s = '\0';
   *w = 0;

   if (!MIST_IS_ERROR(steam_get_core_dlcs(&core_dlc_list, true)))
   {
      steam_core_dlc_t *core_dlc = NULL;
      if (path && *path)
         strlcpy(s2, path, len2);

      if ((core_dlc = steam_get_core_dlc_by_name(core_dlc_list, path)))
      {
         bool dlc_installed = false;
         MistResult result  = mist_steam_apps_is_dlc_installed(
               core_dlc->app_id, &dlc_installed);

         if (MIST_IS_ERROR(result))
         {
            RARCH_ERR("[Steam] Failed to get DLC install status (%d-%d).\n",
                  MIST_UNPACK_RESULT(result));
            return 0;
         }

         if (dlc_installed)
         {
            *w = (unsigned)STRLEN_CONST("[#]");
            return strlcpy_lit(s, "[#]", len);
         }
      }
   }
   return 0;
}
#endif

static size_t menu_action_setting_disp_set_label_contentless_core(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *alt = list->list[i].alt
      ? list->list[i].alt
      : list->list[i].path;

   *s = '\0';
   *w = 0;
   if (alt)
      strlcpy(s2, alt, len2);
   return 0;
}

#ifdef HAVE_LAKKA
static size_t menu_action_setting_disp_cpu_gov_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *alt        = list->list[i].alt
         ? list->list[i].alt
         : list->list[i].path;
   enum cpu_scaling_mode mode = get_cpu_scaling_mode(NULL);
   if (alt)
      strlcpy(s2, alt, len2);
   return strlcpy(s, msg_hash_to_str(
      MENU_ENUM_LABEL_VALUE_CPU_PERF_MODE_MANAGED_PERF + (int)mode), len);
}

static size_t menu_action_setting_disp_cpu_gov_choose(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   cpu_scaling_opts_t opts;
   const char *alt            = list->list[i].alt
         ? list->list[i].alt
         : list->list[i].path;
   int fnum                   = atoi(list->list[i].label);
   enum cpu_scaling_mode mode = get_cpu_scaling_mode(&opts);

   if (alt)
      strlcpy(s2, alt, len2);

   if (!fnum)
      return strlcpy(s, opts.main_policy, len);
   return strlcpy(s, opts.menu_policy, len);
}

static size_t menu_action_setting_disp_set_label_cpu_policy(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned policyid              = atoi(path);
   cpu_scaling_driver_t **drivers = get_cpu_scaling_drivers(false);
   cpu_scaling_driver_t *d        = drivers[policyid];
   size_t _len                    = snprintf(s2, len2, "%s %d",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CPU_POLICY_ENTRY),
         policyid);

   *s   = '\0';
   *w   = 0;

   if (d->affected_cpus)
   {
      _len += strlcpy_lit(s2 + _len, " [CPU(s) ",      len2 - _len);
      _len += strlcpy(s2 + _len, d->affected_cpus, len2 - _len);
      s2[  _len] = ']' ;
      s2[++_len] = '\0';
   }
   return 0;
}

static size_t menu_action_cpu_managed_freq_label(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   cpu_scaling_opts_t opts;
   uint32_t freq              = 0;
   enum cpu_scaling_mode mode = get_cpu_scaling_mode(&opts);

   switch (type)
   {
      case MENU_SETTINGS_CPU_MANAGED_SET_MINFREQ:
         strlcpy(s2, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CPU_MANAGED_MIN_FREQ), len2);
         freq = opts.min_freq;
         break;
      case MENU_SETTINGS_CPU_MANAGED_SET_MAXFREQ:
         strlcpy(s2, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CPU_MANAGED_MAX_FREQ), len2);
         freq = opts.max_freq;
         break;
   }

   if (freq == 1)
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MIN_ABBREV), len);
   else if (freq == ~0U)
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MAX_ABBREV), len);
   return snprintf(s, len, "%u MHz", freq / 1000);
}

static size_t menu_action_cpu_freq_label(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned              policyid = atoi(path);
   cpu_scaling_driver_t **drivers = get_cpu_scaling_drivers(false);
   cpu_scaling_driver_t        *d = drivers[policyid];

   switch (type)
   {
      case MENU_SETTINGS_CPU_POLICY_SET_MINFREQ:
         strlcpy(s2, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CPU_POLICY_MIN_FREQ), len2);
         return snprintf(s, len, "%u MHz", d->min_policy_freq / 1000);
      case MENU_SETTINGS_CPU_POLICY_SET_MAXFREQ:
         strlcpy(s2, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CPU_POLICY_MAX_FREQ), len2);
         return snprintf(s, len, "%u MHz", d->max_policy_freq / 1000);
      case MENU_SETTINGS_CPU_POLICY_SET_GOVERNOR:
         strlcpy(s2, msg_hash_to_str(
                  MENU_ENUM_LABEL_VALUE_CPU_POLICY_GOVERNOR), len2);
         return strlcpy(s, d->scaling_governor, len);
   }
   return 0;
}

static size_t menu_action_cpu_governor_label(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned policyid = atoi(path);
   cpu_scaling_driver_t **drivers = get_cpu_scaling_drivers(false);
   cpu_scaling_driver_t *d = drivers[policyid];

   strlcpy(s2, msg_hash_to_str(
      MENU_ENUM_LABEL_VALUE_CPU_POLICY_GOVERNOR), len2);
   return strlcpy(s, d->scaling_governor, len);
}

/* Value column of the main menu "Reboot" entry: shows
 * "Install Update" while an update image is staged, so the user
 * knows the next reboot will install it. On Switch with pmc_r2p it
 * otherwise shows the selected reboot payload (and an update only
 * wins when reboot_force_self_on_update is set). Empty otherwise. */
static size_t menu_action_setting_disp_reboot(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *s = '\0';
   *w = 19;
   if (path)
      strlcpy(s2, path, len2);
#ifdef HAVE_LAKKA_SWITCH
   if (r2p_is_supported())
   {
      settings_t *settings = config_get_ptr();
      if (     settings->bools.reboot_force_self_on_update
            && lakka_update_pending())
         return strlcpy(s, msg_hash_to_str(MSG_VALUE_INSTALL_UPDATE), len);
      return strlcpy(s, r2p_get_destination_name(), len);
   }
#endif
   if (lakka_update_pending())
      return strlcpy(s, msg_hash_to_str(MSG_VALUE_INSTALL_UPDATE), len);
   return 0;
}
#endif

#ifdef HAVE_LAKKA_SWITCH
static size_t menu_action_setting_disp_reboot_payload(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *w = 19;
   if (path)
      strlcpy(s2, path, len2);
   return strlcpy(s, r2p_get_destination_name(), len);
}
#endif

static size_t menu_action_setting_disp_set_label_core_lock(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len;
   core_info_t *core_info = NULL;
   const char *alt        = list->list[i].alt
         ? list->list[i].alt
         : list->list[i].path;

   if (alt)
      strlcpy(s2, alt, len2);

   /* Check whether core is locked
    * > Note: We search core_info here instead of
    *   calling core_info_get_core_lock() since we
    *   don't want to perform disk access every frame */
   if (   core_info_find(path, &core_info)
       && (core_info->flags & CORE_INFO_FLAG_IS_LOCKED))
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON), len);
   else
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), len);
   *w  = (unsigned)_len;
   return _len;
}

static size_t menu_action_setting_disp_set_label_core_set_standalone_exempt(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len;
   core_info_t *core_info = NULL;
   const char *alt        = list->list[i].alt
         ? list->list[i].alt : list->list[i].path;
   if (alt)
      strlcpy(s2, alt, len2);
   /* Check whether core is excluded from the
    * contentless cores menu
    * > Note: We search core_info here instead of
    *   calling core_info_get_core_standalone_exempt()
    *   since we don't want to perform disk access
    *   every frame */
   if (    core_info_find(path, &core_info)
       && (core_info->flags & CORE_INFO_FLAG_SUPPORTS_NO_GAME)
       && (core_info->flags & CORE_INFO_FLAG_IS_STANDALONE_EXEMPT))
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON), len);
   else
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), len);
   *w  = (unsigned)_len;
   return _len;
}

#ifdef HAVE_CORE_SIGNATURES
static size_t menu_action_setting_disp_set_label_core_signature_check(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = strlcpy(s, msg_hash_to_str(core_trust_runtime_checks_on()
            ? MENU_ENUM_LABEL_VALUE_ON : MENU_ENUM_LABEL_VALUE_OFF), len);
   if (path)
      strlcpy(s2, path, len2);
   *w = (unsigned)_len;
   return _len;
}

static size_t menu_action_setting_disp_set_label_core_trust(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len;
   enum msg_hash_enums value = MENU_ENUM_LABEL_VALUE_CORE_TRUST_UNCHECKED;
   const char *alt           = list->list[i].alt
         ? list->list[i].alt
         : list->list[i].path;

   if (alt)
      strlcpy(s2, alt, len2);

   switch (list->list[i].entry_idx)
   {
      case CORE_TRUST_STATE_TRUSTED:
         value = MENU_ENUM_LABEL_VALUE_CORE_TRUST_TRUSTED;
         break;
      case CORE_TRUST_STATE_SIGNED:
         value = MENU_ENUM_LABEL_VALUE_CORE_TRUST_SIGNED;
         break;
      default:
         break;
   }
   _len = strlcpy(s, msg_hash_to_str(value), len);
   *w   = (unsigned)_len;
   return _len;
}
#endif

static size_t menu_action_setting_disp_set_label_input_desc(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned remap_idx;
   settings_t *settings   = config_get_ptr();
   unsigned user_idx      = (type - MENU_SETTINGS_INPUT_DESC_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
   unsigned btn_idx       = (type - MENU_SETTINGS_INPUT_DESC_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;

   *w = 19;

   if (!settings)
      return 0;

   if (path && *path)
      strlcpy(s2, path, len2);

   if ((remap_idx   = settings->uints.input_remap_ids[user_idx][btn_idx]) !=
         RARCH_UNMAPPED)
   {
      unsigned mapped_port   = input_remapping_user_port(user_idx);
      const char *descriptor = (mapped_port < MAX_USERS)
         ? runloop_state_get_ptr()->system.input_desc_btn[mapped_port][remap_idx]
         : NULL;
      if (descriptor && *descriptor)
      {
         size_t _len = strlcpy(s, descriptor, len);
         if (remap_idx < RARCH_FIRST_CUSTOM_BIND)
            return _len;
         else if (remap_idx % 2 == 0)
            return strlcpy_lit(s + _len, "+", len - _len);
         else
            return strlcpy_lit(s + _len, "-", len - _len);
      }
   }
   /* If descriptor was not found, set this instead */
   return strlcpy(s, RARCH_NO_BIND, len);
}

/* Settings > Input > Controllers: a controller's player, or the one
 * Auto gave it. */
static size_t menu_action_setting_disp_set_label_input_plays_as(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned player, port;
   unsigned row = type - MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN;

   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   player = (row < MAX_INPUT_DEVICES)
      ? input_config_plays_as_player(row)
      : input_config_plays_as_entry_player(row - MAX_INPUT_DEVICES);
   if (player)
      return snprintf(s, len, "%u", player);
   switch (input_config_plays_as_where(row, &player, &port))
   {
      case INPUT_PLAYS_AS_SHARING:
      case INPUT_PLAYS_AS_OWN_PORT:
         return snprintf(s, len,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_PLAYS_AS_AUTO_PLAYER),
               player);
      default:
         break;
   }
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_AUTO), len);
}

/* As menu_action_setting_disp_set_label_input_plays_as(), and "Pressed"
 * while a press marks the controller */
static size_t menu_action_setting_disp_set_label_input_plays_as_marked(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   if (MENU_PAD_MARKED(menu_state_get_ptr(),
            type - MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN))
   {
      *w = 19;
      if (path && *path)
         strlcpy(s2, path, len2);
      return strlcpy(s,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_PAD_PRESSED), len);
   }
   return menu_action_setting_disp_set_label_input_plays_as(list, w, type,
         i, label, s, len, path, s2, len2);
}

static size_t menu_action_setting_disp_set_label_input_desc_kbd(
   file_list_t* list,
   unsigned *w, unsigned type, unsigned i,
   const char *label,
   char *s, size_t len,
   const char *path,
   char *s2, size_t len2)
{
   size_t _len;
   unsigned btn_idx;
   unsigned remap_id;
   unsigned user_idx;
   unsigned key_id;
   settings_t *settings = config_get_ptr();

   if (!settings)
      return 0;

   user_idx = (type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) / RARCH_ANALOG_BIND_LIST_END;
   btn_idx  = (type - MENU_SETTINGS_INPUT_DESC_KBD_BEGIN) - RARCH_ANALOG_BIND_LIST_END * user_idx;
   remap_id = settings->uints.input_keymapper_ids[user_idx][btn_idx];

   /* Find the key descriptor index matching this remap_id.
    * Linear scan over key_descriptors; the array is small
    * and sorted by definition order, so this is adequate. */
   for (key_id = 0; key_id < RARCH_MAX_KEYS - 1; key_id++)
   {
      if (remap_id == key_descriptors[key_id].key)
         break;
   }

   if (key_descriptors[key_id].key != RETROK_FIRST)
   {
      _len  = snprintf(s, len, /* Format string below */
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_KEYBOARD_KEY),
            key_descriptors[key_id].desc);
   }
   else
      _len  = strlcpy(s, RARCH_NO_BIND, len);

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

#ifdef HAVE_CHEATS
static size_t menu_action_setting_disp_set_label_cheat(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len          = 0;
   unsigned cheat_index = type - MENU_SETTINGS_CHEAT_BEGIN;

   if (cheat_index < cheat_manager_get_buf_size())
      _len = strlcpy(s,
            cheat_manager_get_code_state(cheat_index)
               ? msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON)
               : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF),
            len);

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_cheat_match(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len;
   unsigned int address      = 0;
   unsigned int address_mask = 0;
   unsigned int prev_val     = 0;
   unsigned int curr_val     = 0;
   cheat_manager_match_action(CHEAT_MATCH_ACTION_TYPE_VIEW,
         cheat_manager_state.match_idx,
         &address, &address_mask, &prev_val, &curr_val);
   _len = snprintf(s, len, "Prev: %u Curr: %u", prev_val, curr_val);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}
#endif

static size_t menu_action_setting_disp_set_label_perf_counters_common(
      struct retro_perf_counter **counters,
      unsigned offset, char *s, size_t len)
{
   if (!counters[offset])
      return 0;
   if (!counters[offset]->call_cnt)
      return 0;
   /* TODO/FIXME - localize */
   return snprintf(s, len,
         "%" PRIu64 " ticks, %" PRIu64 " runs.",
         ((uint64_t)counters[offset]->total /
          (uint64_t)counters[offset]->call_cnt),
         (uint64_t)counters[offset]->call_cnt);
}

static size_t general_disp_set_label_perf_counters(
      struct retro_perf_counter **counters,
      unsigned offset,
      char *s, size_t len,
      char *s2, size_t len2,
      const char *path, unsigned *w)
{
   size_t _len;
   gfx_animation_t *p_anim     = anim_get_ptr();
   *s = '\0';
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   _len = menu_action_setting_disp_set_label_perf_counters_common(
         counters, offset, s, len);
   GFX_ANIMATION_CLEAR_ACTIVE(p_anim);
   return _len;
}

static size_t menu_action_setting_disp_set_label_perf_counters(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct retro_perf_counter **counters = retro_get_perf_counter_rarch();
   unsigned offset = type - MENU_SETTINGS_PERF_COUNTERS_BEGIN;
   return general_disp_set_label_perf_counters(counters, offset, s, len,
         s2, len2, path, w);
}

static size_t menu_action_setting_disp_set_label_libretro_perf_counters(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   struct retro_perf_counter **counters = retro_get_perf_counter_libretro();
   unsigned offset = type - MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN;
   return general_disp_set_label_perf_counters(counters, offset, s, len,
         s2, len2, path, w);
}

static size_t menu_action_setting_disp_set_label_menu_more(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE), len);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

#ifdef HAVE_NETWORKING
/* The player slots asked for, as "1, 3", or "None". */
static size_t menu_action_setting_disp_set_label_netplay_request_devices(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned user;
   size_t _len          = 0;
   settings_t *settings = config_get_ptr();

   for (user = 0; user < MAX_USERS; user++)
      if (settings->bools.netplay_request_devices[user] && _len < len)
         _len += snprintf(s + _len, len - _len, _len ? ", %u" : "%u", user + 1);
   if (!_len)
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE), len);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

/* The users with a Network RetroPad, as "1, 2", or "None". */
static size_t menu_action_setting_disp_set_label_network_remote_users(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned user;
   size_t _len          = 0;
   settings_t *settings = config_get_ptr();

   for (user = 0; user < MAX_USERS; user++)
      if (settings->bools.network_remote_enable_user[user] && _len < len)
         _len += snprintf(s + _len, len - _len, _len ? ", %u" : "%u", user + 1);
   if (!_len)
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE), len);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}
#endif

static size_t menu_action_setting_disp_set_label_db_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE), len);
   *w = 10;
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_entry_url(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *representation_label = list->list[i].alt
      ? list->list[i].alt
      : list->list[i].path;
   *s = '\0';
   *w = 8;

   if (representation_label && *representation_label)
      strlcpy(s2, representation_label, len2);
   else if (path && *path)
      strlcpy(s2, path, len2);
   return 0;
}

#ifdef HAVE_NETWORKING
static size_t menu_action_setting_disp_set_label_core_content_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *alt = list->list[i].alt
      ? list->list[i].alt : list->list[i].path;
   /* Content downloader will store a "[#]" in the entry
    * label when the file already exists in the download directory. */
   const char *entry_label = list->list[i].label;
   *s = '\0';
   *w = 0;

   if (alt)
      strlcpy(s2, alt, len2);

   if (entry_label && *entry_label)
   {
      *w = (unsigned)strlen(entry_label);
      return strlcpy(s, entry_label, len);
   }
   return 0;
}
#endif

static size_t menu_action_setting_disp_set_label_entry(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *s = '\0';
   *w = 8;
   if (path && *path)
      strlcpy(s2, path, len2);
   return 0;
}

#ifdef HAVE_BLUETOOTH
static size_t menu_action_setting_disp_set_label_bluetooth_is_connected(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (driver_bluetooth_device_is_connected(i))
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BT_CONNECTED), len);
   return 0;
}
#endif

#if defined(HAVE_NETWORKING) && defined(HAVE_WIFI)
static size_t menu_action_setting_disp_set_label_wifi_is_online(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (driver_wifi_ssid_is_online(i))
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ONLINE), len);
   return 0;
}
#endif

static size_t menu_action_setting_disp_set_label_menu_disk_index(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   int n;
   unsigned images               = 0;
   unsigned current              = 0;
   runloop_state_t *runloop_st   = runloop_state_get_ptr();
   rarch_system_info_t *sys_info = runloop_st ? &runloop_st->system : NULL;

   if (!sys_info)
      return 0;
   if (!disk_control_enabled(&sys_info->disk_control))
      return 0;

   *w = 19;
   *s = '\0';
   if (path && *path)
      strlcpy(s2, path, len2);

   images  = disk_control_get_num_images(&sys_info->disk_control);
   current = disk_control_get_image_index(&sys_info->disk_control);

   if (current >= images)
      return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_DISK), len);

   /* The core writes the label straight into the row value
    * after the "n: " prefix, which is cut back to "n" if the
    * disc has no label */
   n = snprintf(s, len, "%u: ", current + 1);
   if (n <= 2 || (size_t)n >= len)
      return strlen(s);
   disk_control_get_image_label(&sys_info->disk_control, current,
         s + n, len - (size_t)n);
   s[len - 1] = '\0';
   if (!s[n])
   {
      s[n - 2] = '\0';
      return (size_t)n - 2;
   }
   return (size_t)n + strlen(s + n);
}

static size_t menu_action_setting_disp_set_label_menu_video_resolution(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len    = 0;
   unsigned dims  = 0;
   char desc[64]  = {0};
   *w = 19;
   *s = '\0';

   if (path && *path)
      strlcpy(s2, path, len2);

   if (video_driver_get_video_output_size(&dims, desc, sizeof(desc)))
   {
#ifdef GEKKO
      if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
         _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE), len);
      else
#endif
      {
         if (*desc)
            _len = snprintf(s, len, msg_hash_to_str(MSG_SCREEN_RESOLUTION_FORMAT_DESC),
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), desc);
         else
            _len = snprintf(s, len, msg_hash_to_str(MSG_SCREEN_RESOLUTION_FORMAT_NO_DESC),
               VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      }
   }
   else
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
   return _len;
}

#define MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len, path, label, label_size, s2, len2, out_len) \
   strlcpy(s, label, len); \
   *w = label_size; \
   out_len = (label_size < len) ? label_size : (len ? len - 1 : 0); \
   if (path && *path) \
      strlcpy(s2, path, len2)

static size_t menu_action_setting_disp_set_label_menu_file_plain(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(FILE)", STRLEN_CONST("(FILE)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_imageviewer(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(IMAGE)", STRLEN_CONST("(IMAGE)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_movie(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(MOVIE)", STRLEN_CONST("(MOVIE)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_music(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(MUSIC)", STRLEN_CONST("(MUSIC)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_directory(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
#if TARGET_OS_IPHONE
   char tmp[256];
   fill_pathname_abbreviate_special(tmp, path, sizeof(tmp));
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         tmp, "(DIR)", STRLEN_CONST("(DIR)"), s2, len2, _len);
#else
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(DIR)", STRLEN_CONST("(DIR)"), s2, len2, _len);
#endif
   return _len;
}

static size_t menu_action_setting_disp_set_label_generic(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *s = '\0';
   *w = 0;
   if (path && *path)
      strlcpy(s2, path, len2);
   return 0;
}

static size_t menu_action_setting_disp_set_label_menu_file_carchive(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(COMP)", STRLEN_CONST("(COMP)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_shader(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(SHADER)", STRLEN_CONST("(SHADER)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_shader_preset(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(PRESET)", STRLEN_CONST("(PRESET)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_in_carchive(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(CFILE)", STRLEN_CONST("(CFILE)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_overlay(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(OVERLAY)", STRLEN_CONST("(OVERLAY)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_config(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(CONFIG)", STRLEN_CONST("(CONFIG)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_font(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(FONT)", STRLEN_CONST("(FONT)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_filter(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(FILTER)", STRLEN_CONST("(FILTER)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_rdb(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(RDB)", STRLEN_CONST("(RDB)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_menu_file_cheat(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   MENU_ACTION_SETTING_GENERIC_DISP_SET_LABEL_2(w, s, len,
         path, "(CHEAT)", STRLEN_CONST("(CHEAT)"), s2, len2, _len);
   return _len;
}

static size_t menu_action_setting_disp_set_label_core_option_override_info(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   const char *override_path       = path_get(RARCH_PATH_CORE_OPTIONS);
   core_option_manager_t *coreopts = NULL;
   const char *options_file        = NULL;

   *s = '\0';
   *w = 19;

   if (override_path && *override_path)
      options_file = path_basename_nocompression(override_path);
   else if (retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts))
   {
      const char *options_path = coreopts->conf_path;
      if (options_path && *options_path)
         options_file = path_basename_nocompression(options_path);
   }

   if (options_file && *options_file)
      _len = strlcpy(s, options_file, len);
   else
      _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_playlist_associations(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   playlist_t *playlist  = playlist_get_cached();
   const char *core_name = NULL;

   *s = '\0';
   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);
   if (!playlist)
      return 0;

   core_name = playlist_get_default_core_name(playlist);

   if (core_name && memcmp(core_name, "DETECT", 7) != 0)
      return strlcpy(s, core_name, len);
   return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NOT_AVAILABLE), len);
}

static size_t menu_action_setting_disp_set_label_playlist_label_display_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   playlist_t *playlist  = playlist_get_cached();

   if (playlist)
   {
      enum playlist_label_display_mode label_display_mode =
         playlist_get_label_display_mode(playlist);

      *w = 19;

      if (path && *path)
         strlcpy(s2, path, len2);

      switch (label_display_mode)
      {
         case LABEL_DISPLAY_MODE_REMOVE_PARENTHESES :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_REMOVE_PARENS), len);
         case LABEL_DISPLAY_MODE_REMOVE_BRACKETS :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_REMOVE_BRACKETS), len);
         case LABEL_DISPLAY_MODE_REMOVE_PARENTHESES_AND_BRACKETS :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_REMOVE_PARENS_AND_BRACKETS), len);
         case LABEL_DISPLAY_MODE_KEEP_DISC_INDEX :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_KEEP_DISC_INDEX), len);
         case LABEL_DISPLAY_MODE_KEEP_REGION :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_KEEP_REGION), len);
         case LABEL_DISPLAY_MODE_KEEP_REGION_AND_DISC_INDEX :
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_KEEP_REGION_AND_DISC_INDEX), len);
         default:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE_DEFAULT), len);
      }
   }
   return 0;
}

static const char *get_playlist_thumbnail_mode_value(playlist_t *playlist, enum playlist_thumbnail_id thumbnail_id)
{
   enum playlist_thumbnail_mode thumbnail_mode =
         playlist_get_thumbnail_mode(playlist, thumbnail_id);

   switch (thumbnail_mode)
   {
      case PLAYLIST_THUMBNAIL_MODE_OFF:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF);
      case PLAYLIST_THUMBNAIL_MODE_SCREENSHOTS:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_SCREENSHOTS);
      case PLAYLIST_THUMBNAIL_MODE_TITLE_SCREENS:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_TITLE_SCREENS);
      case PLAYLIST_THUMBNAIL_MODE_BOXARTS:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_BOXARTS);
      case PLAYLIST_THUMBNAIL_MODE_LOGOS:
         return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_THUMBNAIL_MODE_LOGOS);
      default:
         /* PLAYLIST_THUMBNAIL_MODE_DEFAULT */
         break;
   }

   return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_THUMBNAIL_MODE_DEFAULT);
}

static size_t menu_action_setting_disp_set_label_playlist_right_thumbnail_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   playlist_t *playlist  = playlist_get_cached();

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);

   if (playlist)
      return strlcpy(
            s,
            get_playlist_thumbnail_mode_value(playlist, PLAYLIST_THUMBNAIL_RIGHT),
            len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_playlist_left_thumbnail_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   playlist_t *playlist  = playlist_get_cached();

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);

   if (playlist)
      return strlcpy(
            s,
            get_playlist_thumbnail_mode_value(playlist, PLAYLIST_THUMBNAIL_LEFT),
            len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_playlist_sort_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   playlist_t *playlist  = playlist_get_cached();

   if (playlist)
   {
      enum playlist_sort_mode sort_mode = playlist_get_sort_mode(playlist);
      *w        = 19;

      if (path && *path)
         strlcpy(s2, path, len2);

      switch (sort_mode)
      {
         case PLAYLIST_SORT_MODE_ALPHABETICAL:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE_ALPHABETICAL), len);
         case PLAYLIST_SORT_MODE_OFF:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE_OFF), len);
         case PLAYLIST_SORT_MODE_DEFAULT:
         default:
            return strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLIST_MANAGER_SORT_MODE_DEFAULT), len);
      }
   }

   return 0;
}

static size_t menu_action_setting_disp_set_label_core_options(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *category = path;
   const char *desc     = NULL;
   /* Add 'more' value text */
   size_t _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MORE), len);
   *w = 19;

   /* If this is an options subcategory, fetch
    * the category description */
   if (category && *category)
   {
      core_option_manager_t *coreopts = NULL;

      if (retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts))
         desc = core_option_manager_get_category_desc(
               coreopts, category);
   }

   /* If this isn't a subcategory (or something
    * went wrong...), use top level core options
    * menu label */
   if (!desc || !*desc)
      desc = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_OPTIONS);
   if (desc && *desc)
      strlcpy(s2, desc, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_core_option(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   core_option_manager_t *coreopts = NULL;
   size_t _len = 0;

   *s          = '\0';
   *w          = 19;

   if (retroarch_ctl(RARCH_CTL_CORE_OPTIONS_LIST_GET, &coreopts))
   {
      const char *coreopt_label    = core_option_manager_get_val_label(coreopts,
            type - MENU_SETTINGS_CORE_OPTION_START);
      if (coreopt_label && *coreopt_label)
         _len = strlcpy(s, coreopt_label, len);
   }
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_achievement_information(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len               = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   rarch_setting_t *setting  = cbs->setting;
   *w                        = 2;

   if (setting && setting->actions->repr)
      _len = setting->actions->repr(setting, s, len);
   else
      *s                     = '\0';

   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_manual_content_scan_dir(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *content_dir = NULL;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (manual_content_scan_get_menu_content_dir(&content_dir))
      return strlcpy(s, content_dir, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_scan_method(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *tmp = NULL;

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);
   if (manual_content_scan_get_menu_scan_method(&tmp))
      return strlcpy(s, tmp, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_scan_use_db(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *tmp = NULL;

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);

   if (manual_content_scan_get_menu_scan_use_db(&tmp))
      return strlcpy(s, tmp, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_scan_db_select(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *tmp = NULL;

   *w = 19;

   if (path && *path)
      strlcpy(s2, path, len2);
   if (manual_content_scan_get_menu_scan_db_select(&tmp))
      return strlcpy(s, tmp, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_manual_content_scan_system_name(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *system_name = NULL;
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (manual_content_scan_get_menu_system_name(&system_name))
      return strlcpy(s, system_name, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_manual_content_scan_core_name(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *core_name = NULL;

   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (manual_content_scan_get_menu_core_name(&core_name))
      return strlcpy(s, core_name, len);
   *s = '\0';
   return 0;
}

static size_t menu_action_setting_disp_set_label_no_items(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   *s = '\0';
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return 0;
}

static size_t menu_action_setting_disp_set_label(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len               = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   rarch_setting_t *setting  = cbs->setting;

   *w                        = 19;

   if (setting && setting->actions->repr)
      _len = setting->actions->repr(setting, s, len);
   else
      *s                     = '\0';
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

/* Device Index: "Pressed" while a press marks the controller it names */
static size_t menu_action_setting_disp_set_label_input_device_index(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   /* a mark stands in for the value, which is then not made */
   if (MENU_PAD_MARKED(menu_state_get_ptr(),
            config_get_ptr()->uints.input_joypad_index[
               cbs->setting->index_offset]))
   {
      *w = 19;
      if (path && *path)
         strlcpy(s2, path, len2);
      return strlcpy(s,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_PAD_PRESSED), len);
   }
   return menu_action_setting_disp_set_label(list,
         w, type, i, label, s, len, path, s2, len2);
}

/* An entry of Device Index's dropdown or Add Controller: "Pressed" while
 * a press marks its controller (entry_idx), else nothing beside its name */
static size_t menu_action_setting_disp_set_label_input_pad_item(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   menu_action_setting_disp_set_label_no_items(list, w, type, i, label,
         s, len, path, s2, len2);
   if (MENU_PAD_MARKED(menu_state_get_ptr(), list->list[i].entry_idx))
      return strlcpy(s,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_PAD_PRESSED), len);
   return 0;
}

static size_t menu_action_setting_disp_set_label_session_core(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   const char *core_name = menu_session_setup_get_core_name();
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (core_name && *core_name)
      return strlcpy(s, core_name, len);
   return strlcpy(s,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_NOT_SELECTED), len);
}

static size_t menu_action_setting_disp_set_label_session_rom(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   unsigned slot   = (type >= MENU_SETTINGS_SESSION_SLOT_BASE
         && type <= MENU_SETTINGS_SESSION_SLOT_LAST)
      ? (type - MENU_SETTINGS_SESSION_SLOT_BASE) : 0;
   const char *rom = menu_session_setup_get_rom(slot);
   *w = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (rom && *rom)
      return strlcpy(s, menu_session_setup_rom_basename(rom), len);
   return strlcpy(s,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SESSION_EMPTY), len);
}

/* A screen's Display, as published: a list can draw on another thread */
static size_t menu_action_setting_disp_set_label_video_screen_settings(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len               = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   *w                        = 19;
   if (cbs->setting)
      _len = menu_setting_video_screen_display_repr(
            cbs->setting->index_offset, s, len);
   else
      *s = '\0';
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

#ifdef HAVE_VIDEO_WINDOWS
/* A Video > HDR display row: the HDR output its display got, the main
 * window's on its own display, else the lowest screen window's made
 * there, or "..." with none; from the row's record, never the display
 * list */
static size_t menu_action_setting_disp_set_label_video_hdr_display(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   video_hdr_values_t values;
   unsigned window;
   unsigned word    = 0;
   bool held        = false;
   size_t row       = list->list[i].entry_idx;
   unsigned ordinal = (unsigned)(row & (MENU_HDR_DISPLAY_ROW_OWN - 1));
   *w               = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   if (row & MENU_HDR_DISPLAY_ROW_OWN)
   {
      word = video_driver_hdr_main_outcome();
      held = video_driver_hdr_main_held();
   }
   else if (ordinal)
   {
      for (window = 1; window < RETRO_VIDEO_VIEWS_MAX; window++)
      {
         unsigned made = video_driver_hdr_window_outcome(window);
         if (VIDEO_HDR_OUTCOME_ORDINAL(made) == ordinal)
         {
            word = made;
            break;
         }
      }
   }
   if (!word)
      return menu_action_setting_disp_set_label_menu_more(list, w, type,
            i, label, s, len, path, s2, len2);
   video_driver_hdr_resolve(config_get_ptr(), list->list[i].alt, &values);
   return menu_setting_video_hdr_outcome(word, values.mode, held, s, len);
}
#endif

/* Video > HDR's Mode, then the main window's output where no display
 * row shows it and it is not what the setting names */
static size_t menu_action_setting_disp_set_label_video_hdr_mode(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   char value[128];
   char outcome[128];
   video_hdr_values_t values;
   bool held;
   unsigned named;
#ifdef HAVE_VIDEO_WINDOWS
   size_t j;
#endif
   settings_t *settings = config_get_ptr();
   unsigned word        = video_driver_hdr_main_outcome();
   size_t _len          = menu_action_setting_disp_set_label(list, w, type,
         i, label, s, len, path, s2, len2);
   if (!word)
      return _len;
#ifdef HAVE_VIDEO_WINDOWS
   for (j = 0; j < list->size; j++)
   {
      const menu_file_list_cbs_t *cbs = (const menu_file_list_cbs_t*)
         list->list[j].actiondata;
      if (     cbs
            && cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS
            && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_LAST
            && (list->list[j].entry_idx & MENU_HDR_DISPLAY_ROW_OWN))
         return _len;
   }
   video_driver_hdr_resolve(settings,
         settings->arrays.video_hdr_main_display, &values);
#else
   video_driver_hdr_resolve(settings, NULL, &values);
#endif
   /* The output the setting names, the usual case, formats nothing */
   held  = video_driver_hdr_main_held();
   named = settings->uints.video_hdr_mode <= 2
      ? settings->uints.video_hdr_mode : 0;
   if (menu_setting_video_hdr_outcome_plain(word, values.mode, held)
         == (int)named)
      return _len;
   menu_setting_video_hdr_outcome(word, values.mode, held, outcome,
         sizeof(outcome));
   strlcpy(value, s, sizeof(value));
   return snprintf(s, len,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_HDR_OUTPUT_AFTER),
         value, outcome);
}

/* A screen's Corner to Integer Scale row, as published */
static size_t menu_action_setting_disp_set_label_video_screen_row(
      file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   *w                        = 19;
   if (path && *path)
      strlcpy(s2, path, len2);
   return menu_setting_video_screen_row_repr(cbs->setting, s, len);
}

static size_t menu_action_setting_disp_set_label_setting_bool(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   rarch_setting_t *setting  = cbs->setting;

   *w = 19;

   if (setting)
   {
      if (*setting->value.target.boolean)
         _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_ON), len);
      else
         _len = strlcpy(s, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_OFF), len);
   }
   else
      *s = '\0';
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_setting_string(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   rarch_setting_t *setting  = cbs->setting;
   *w                        = 19;
   if (setting && setting->value.target.string)
      _len = strlcpy(s, setting->value.target.string, len);
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static size_t menu_action_setting_disp_set_label_setting_path(file_list_t* list,
      unsigned *w, unsigned type, unsigned i,
      const char *label,
      char *s, size_t len,
      const char *path,
      char *s2, size_t len2)
{
   size_t _len               = 0;
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   rarch_setting_t *setting  = cbs->setting;
   const char *basename      = setting ? path_basename(setting->value.target.string) : NULL;
   *w                        = 19;
   if (basename && *basename)
      _len = strlcpy(s, basename, len);
   if (path && *path)
      strlcpy(s2, path, len2);
   return _len;
}

static int menu_cbs_init_bind_get_string_representation_compare_label(
      menu_file_list_cbs_t *cbs)
{
   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_VIDEO_DRIVER:
         case MENU_ENUM_LABEL_AUDIO_DRIVER:
#ifdef HAVE_MICROPHONE
         case MENU_ENUM_LABEL_MICROPHONE_DRIVER:
         case MENU_ENUM_LABEL_MICROPHONE_RESAMPLER_DRIVER:
#endif
         case MENU_ENUM_LABEL_INPUT_DRIVER:
         case MENU_ENUM_LABEL_JOYPAD_DRIVER:
         case MENU_ENUM_LABEL_AUDIO_RESAMPLER_DRIVER:
         case MENU_ENUM_LABEL_RECORD_DRIVER:
         case MENU_ENUM_LABEL_MIDI_DRIVER:
         case MENU_ENUM_LABEL_UI_COMPANION_DRIVER:
         case MENU_ENUM_LABEL_LOCATION_DRIVER:
         case MENU_ENUM_LABEL_CAMERA_DRIVER:
         case MENU_ENUM_LABEL_BLUETOOTH_DRIVER:
         case MENU_ENUM_LABEL_WIFI_DRIVER:
         case MENU_ENUM_LABEL_MENU_DRIVER:
         case MENU_ENUM_LABEL_UPDATE_CORE_INFO_FILES:
         case MENU_ENUM_LABEL_UPDATE_ASSETS:
         case MENU_ENUM_LABEL_UPDATE_AUTOCONFIG_PROFILES:
         case MENU_ENUM_LABEL_UPDATE_CHEATS:
         case MENU_ENUM_LABEL_UPDATE_DATABASES:
         case MENU_ENUM_LABEL_UPDATE_OVERLAYS:
         case MENU_ENUM_LABEL_UPDATE_CG_SHADERS:
         case MENU_ENUM_LABEL_UPDATE_GLSL_SHADERS:
         case MENU_ENUM_LABEL_UPDATE_SLANG_SHADERS:
         case MENU_ENUM_LABEL_QUICK_MENU_START_RECORDING:
         case MENU_ENUM_LABEL_QUICK_MENU_START_STREAMING:
         case MENU_ENUM_LABEL_CHEAT_RELOAD_CHEATS:
         case MENU_ENUM_LABEL_CHEAT_ADD_NEW_TOP:
         case MENU_ENUM_LABEL_CHEAT_ADD_NEW_BOTTOM:
         case MENU_ENUM_LABEL_CHEAT_DELETE_ALL:
         case MENU_ENUM_LABEL_CHEAT_APPLY_CHANGES:
         case MENU_ENUM_LABEL_CHEAT_ADD_MATCHES:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CURRENT:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GLOBAL:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_CORE:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_PARENT:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_GAME:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GLOBAL:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_CORE:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_PARENT:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_REMOVE_GAME:
         case MENU_ENUM_LABEL_SHADER_APPLY_CHANGES:
         case MENU_ENUM_LABEL_OVERRIDE_UNLOAD:
         case MENU_ENUM_LABEL_NETPLAY_REFRESH_ROOMS:
         case MENU_ENUM_LABEL_NETPLAY_REFRESH_LAN:
         case MENU_ENUM_LABEL_NETPLAY_ENABLE_HOST:
         case MENU_ENUM_LABEL_NETPLAY_DISCONNECT:
#ifdef HAVE_LAKKA
         case MENU_ENUM_LABEL_TIMEZONE:
#endif
            BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label);
            break;
         case MENU_ENUM_LABEL_CONNECT_BLUETOOTH:
#ifdef HAVE_BLUETOOTH
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_bluetooth_is_connected);
#endif
            break;
         case MENU_ENUM_LABEL_CONNECT_WIFI:
#if defined(HAVE_NETWORKING) && defined(HAVE_WIFI)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_wifi_is_online);
#endif
            break;
         case MENU_ENUM_LABEL_REMAP_FILE_INFO:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_remap_file_info);
            break;
#ifdef HAVE_NETWORKING
         case MENU_ENUM_LABEL_NETPLAY_REQUEST_DEVICES:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_netplay_request_devices);
            break;
         case MENU_ENUM_LABEL_NETWORK_REMOTE_USERS:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_network_remote_users);
            break;
#endif
         case MENU_ENUM_LABEL_OVERRIDE_FILE_INFO:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_override_file_info);
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_FILE_INFO:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_preset_file_info);
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_FILTER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_filter_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_SCALE_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_scale_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_RES_PASS:
#if defined(HAVE_SLANG)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_simulated_res_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_NUM_PASSES:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_num_passes);
#endif
            break;
         case MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_setting_bool);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_PASS:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_pass);
#endif
            break;
         case MENU_ENUM_LABEL_VIDEO_SHADER_DEFAULT_FILTER:
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_shader_default_filter);
#endif
            break;
         case MENU_ENUM_LABEL_CONFIGURATIONS:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_configurations);
            break;
         case MENU_ENUM_LABEL_SCREEN_RESOLUTION:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_menu_video_resolution);
            break;
         case MENU_ENUM_LABEL_CORE_OPTIONS:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_core_options);
            break;
         case MENU_ENUM_LABEL_PLAYLISTS_TAB:
         case MENU_ENUM_LABEL_PLAYLIST_COLLECTION_ENTRY:
         case MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY:
         case MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST:
         case MENU_ENUM_LABEL_FAVORITES:
         case MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_LIST:
         case MENU_ENUM_LABEL_CORE_CHEAT_OPTIONS:
         case MENU_ENUM_LABEL_CHEAT_FILE_SAVE_AS:
         case MENU_ENUM_LABEL_SHADER_OPTIONS:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PARAMETERS:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PARAMETERS:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_PREPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_APPEND:
         case MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_MANAGER:
         case MENU_ENUM_LABEL_FRONTEND_COUNTERS:
         case MENU_ENUM_LABEL_CORE_COUNTERS:
         case MENU_ENUM_LABEL_DATABASE_MANAGER_LIST:
         case MENU_ENUM_LABEL_CORE_INPUT_REMAPPING_OPTIONS:
         case MENU_ENUM_LABEL_CORE_INFORMATION:
         case MENU_ENUM_LABEL_SYSTEM_INFORMATION:
         case MENU_ENUM_LABEL_DISPLAY_INFORMATION:
         case MENU_ENUM_LABEL_DISPLAY_EDID_INFORMATION:
         case MENU_ENUM_LABEL_INPUT_INFORMATION:
         case MENU_ENUM_LABEL_ACHIEVEMENT_LIST:
#ifdef HAVE_GAME_AI
         case MENU_ENUM_LABEL_CORE_GAME_AI_OPTIONS:
#endif
#ifdef HAVE_SMBCLIENT
         case MENU_ENUM_LABEL_SMB_CLIENT_SETTINGS:
#endif
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_menu_more);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_DEFAULT_CORE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_playlist_associations);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LABEL_DISPLAY_MODE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_playlist_label_display_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_RIGHT_THUMBNAIL_MODE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_playlist_right_thumbnail_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_LEFT_THUMBNAIL_MODE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_playlist_left_thumbnail_mode);
            break;
         case MENU_ENUM_LABEL_PLAYLIST_MANAGER_SORT_MODE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_playlist_sort_mode);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_DIR:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_manual_content_scan_dir);
            break;
         case MENU_ENUM_LABEL_SCAN_METHOD:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_scan_method);
            break;
         case MENU_ENUM_LABEL_SCAN_USE_DB:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_scan_use_db);
            break;
         case MENU_ENUM_LABEL_SCAN_DB_SELECT:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_scan_db_select);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_SYSTEM_NAME:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_manual_content_scan_system_name);
            break;
         case MENU_ENUM_LABEL_MANUAL_CONTENT_SCAN_CORE_NAME:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_manual_content_scan_core_name);
            break;
         case MENU_ENUM_LABEL_SESSION_CORE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_session_core);
            break;
         case MENU_ENUM_LABEL_SESSION_ADD_ROM:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_session_rom);
            break;
#ifdef HAVE_NETWORKING
         case MENU_ENUM_LABEL_CORE_UPDATER_ENTRY:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_core_updater_entry);
            break;
#endif
         case MENU_ENUM_LABEL_CORE_MANAGER_ENTRY:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_core_manager_entry);
            break;
#ifdef HAVE_MIST
         case MENU_ENUM_LABEL_CORE_MANAGER_STEAM_ENTRY:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_core_manager_steam_entry);
            break;
#endif
         case MENU_ENUM_LABEL_CONTENTLESS_CORE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_contentless_core);
            break;
         case MENU_ENUM_LABEL_CORE_OPTION_OVERRIDE_INFO:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_core_option_override_info);
            break;
#ifdef HAVE_LAKKA
         case MENU_ENUM_LABEL_CPU_PERF_MODE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_cpu_gov_mode);
            break;
#ifdef HAVE_LAKKA_SWITCH
         case MENU_ENUM_LABEL_REBOOT_PAYLOAD:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_reboot_payload);
            break;
#endif
         case MENU_ENUM_LABEL_CPU_POLICY_CORE_GOVERNOR:
         case MENU_ENUM_LABEL_CPU_POLICY_MENU_GOVERNOR:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_cpu_gov_choose);
            break;
         case MENU_ENUM_LABEL_CPU_POLICY_ENTRY:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_cpu_policy);
            break;
         case MENU_ENUM_LABEL_CPU_POLICY_MIN_FREQ:
         case MENU_ENUM_LABEL_CPU_POLICY_MAX_FREQ:
            BIND_ACTION_GET_VALUE(cbs, menu_action_cpu_freq_label);
            break;
         case MENU_ENUM_LABEL_CPU_MANAGED_MIN_FREQ:
         case MENU_ENUM_LABEL_CPU_MANAGED_MAX_FREQ:
            BIND_ACTION_GET_VALUE(cbs, menu_action_cpu_managed_freq_label);
            break;
         case MENU_ENUM_LABEL_CPU_POLICY_GOVERNOR:
            BIND_ACTION_GET_VALUE(cbs, menu_action_cpu_governor_label);
            break;
#endif
         default:
            return -1;
      }
   }
   else
      return -1;

   return 0;
}

static int menu_cbs_init_bind_get_string_representation_compare_type(
      menu_file_list_cbs_t *cbs, unsigned type)
{
   unsigned i;
   typedef struct info_range_list
   {
      unsigned min;
      unsigned max;
      size_t (*cb)(file_list_t* list,
            unsigned *w, unsigned type, unsigned i,
            const char *label,
            char *s, size_t len,
            const char *path,
            char *s2, size_t len2);
   } info_range_list_t;

   static const info_range_list_t info_list[] = {
#ifdef HAVE_AUDIOMIXER
      {
         MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN,
         MENU_SETTINGS_AUDIO_MIXER_STREAM_END,
         menu_action_setting_audio_mixer_stream_name
      },
      {
         MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_BEGIN,
         MENU_SETTINGS_AUDIO_MIXER_STREAM_ACTIONS_VOLUME_END,
         menu_action_setting_audio_mixer_stream_volume
      },
#endif
      {
         MENU_SETTINGS_INPUT_DESC_BEGIN,
         MENU_SETTINGS_INPUT_DESC_END,
         menu_action_setting_disp_set_label_input_desc
      },
#ifdef HAVE_CHEATS
      {
         MENU_SETTINGS_CHEAT_BEGIN,
         MENU_SETTINGS_CHEAT_END,
         menu_action_setting_disp_set_label_cheat
      },
#endif
      {
         MENU_SETTINGS_PERF_COUNTERS_BEGIN,
         MENU_SETTINGS_PERF_COUNTERS_END,
         menu_action_setting_disp_set_label_perf_counters
      },
      {
         MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_BEGIN,
         MENU_SETTINGS_LIBRETRO_PERF_COUNTERS_END,
         menu_action_setting_disp_set_label_libretro_perf_counters
      },
      {
         MENU_SETTINGS_INPUT_DESC_KBD_BEGIN,
         MENU_SETTINGS_INPUT_DESC_KBD_END,
         menu_action_setting_disp_set_label_input_desc_kbd
      },
      {
         MENU_SETTINGS_REMAPPING_PORT_BEGIN,
         MENU_SETTINGS_REMAPPING_PORT_END,
         menu_action_setting_disp_set_label_menu_more
      },
      {
         MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN,
         MENU_SETTINGS_INPUT_PLAYS_AS_END,
         menu_action_setting_disp_set_label_input_plays_as
      },
      {
         MENU_SETTINGS_SESSION_SLOT_BASE,
         MENU_SETTINGS_SESSION_SLOT_LAST,
         menu_action_setting_disp_set_label_session_rom
      },
   };

   /* Skip the range table for ordinary file and setting types. */
   if (type >= MENU_SETTINGS_AUDIO_MIXER_STREAM_BEGIN)
   {
      for (i = 0; i < ARRAY_SIZE(info_list); i++)
      {
         if (type >= info_list[i].min && type <= info_list[i].max)
         {
            BIND_ACTION_GET_VALUE(cbs, info_list[i].cb);
            return 0;
         }
      }
   }

   switch (type)
   {
      case MENU_SETTINGS_SESSION_CORE:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_session_core);
         break;
      case FILE_TYPE_CORE:
      case FILE_TYPE_DIRECT_LOAD:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_core);
         break;
      case FILE_TYPE_PLAIN:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_plain);
         break;
      case FILE_TYPE_MOVIE:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_movie);
         break;
      case FILE_TYPE_MUSIC:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_music);
         break;
      case FILE_TYPE_IMAGE:
      case FILE_TYPE_IMAGEVIEWER:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_imageviewer);
         break;
      case FILE_TYPE_DIRECTORY:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_directory);
         break;
      case FILE_TYPE_PARENT_DIRECTORY:
      case FILE_TYPE_USE_DIRECTORY:
      case FILE_TYPE_VULKAN_DRIVER_SYSTEM:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_generic);
         break;
      case FILE_TYPE_CARCHIVE:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_carchive);
         break;
      case FILE_TYPE_OVERLAY:
      case FILE_TYPE_OSK_OVERLAY:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_overlay);
         break;
      case FILE_TYPE_FONT:
      case FILE_TYPE_VIDEO_FONT:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_font);
         break;
      case FILE_TYPE_SHADER:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_shader);
         break;
      case FILE_TYPE_SHADER_PRESET:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_shader_preset);
         break;
      case FILE_TYPE_CONFIG:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_config);
         break;
      case FILE_TYPE_IN_CARCHIVE:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_in_carchive);
         break;
      case FILE_TYPE_VIDEOFILTER:
      case FILE_TYPE_AUDIOFILTER:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_filter);
         break;
      case FILE_TYPE_RDB:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_rdb);
         break;
      case FILE_TYPE_CHEAT:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_file_cheat);
         break;
      case MENU_SETTINGS_CHEAT_MATCH:
#ifdef HAVE_CHEATS
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_cheat_match);
#endif
         break;
      case MENU_SETTING_SUBGROUP:
      case MENU_SETTING_ACTION:
      case MENU_SETTING_ACTION_REMAP_FILE_MANAGER_LIST:
      case MENU_SETTING_ACTION_REMAP_FILE_LOAD:
      case MENU_SETTING_ACTION_CORE_DISK_OPTIONS:
      case MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_IMAGE_APPEND:
      case MENU_EXPLORE_TAB:
      case MENU_CONTENTLESS_CORES_TAB:
      case MENU_PLAYLISTS_TAB:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_more);
         break;
      case MENU_SETTINGS_CORE_DISK_OPTIONS_DISK_INDEX:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_menu_disk_index);
         break;
      case 31: /* Database entry */
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label_db_entry);
         break;
      case FILE_TYPE_DOWNLOAD_URL: /* URL directory entries */
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label_entry_url);
         break;
      case FILE_TYPE_DOWNLOAD_CORE_CONTENT: /* URL entries */
#ifdef HAVE_NETWORKING
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_core_content_entry);
#else
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label_entry_url);
#endif
         break;
      case MENU_SETTING_DROPDOWN_SETTING_INT_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM:
      case MENU_SETTING_DROPDOWN_SETTING_FLOAT_ITEM:
      case MENU_SETTING_DROPDOWN_ITEM:
      case MENU_SETTING_NO_ITEM:
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label_no_items);
         break;
      case MENU_SETTING_ACTION_CORE_LOCK:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_core_lock);
         break;
#ifdef HAVE_CORE_SIGNATURES
      case MENU_SETTING_ACTION_CORE_SIGNATURE_CHECK:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_core_signature_check);
         break;
      case MENU_SETTING_ACTION_CORE_TRUST:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_core_trust);
         break;
#endif
      case MENU_SETTING_ACTION_CORE_SET_STANDALONE_EXEMPT:
         BIND_ACTION_GET_VALUE(cbs,
               menu_action_setting_disp_set_label_core_set_standalone_exempt);
         break;
      case 32: /* Recent history entry */
      case 65535: /* System info entry */
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label_entry);
         break;
      default:
         BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_set_label);
         break;
   }

   return 0;
}

/* The rows that name a controller read "Pressed" while a press marks
 * it, which happens only while two connected controllers show one
 * name: these are bound only then, as the list is made, and the list
 * is made again when names come to be shared or part. */
static bool menu_cbs_init_bind_get_value_pad_find(menu_file_list_cbs_t *cbs,
      const char *label, unsigned type)
{
   unsigned e;
   if (     type >= MENU_SETTINGS_INPUT_PLAYS_AS_BEGIN
         && type <= MENU_SETTINGS_INPUT_PLAYS_AS_END)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_input_plays_as_marked);
      return true;
   }
   if (type == MENU_SETTING_DROPDOWN_ITEM_INPUT_PLAYS_AS_ADD)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_input_pad_item);
      return true;
   }
   /* Device Index: its rows have their setting's enum ... */
   if (     cbs->setting
         && cbs->setting->enum_idx >= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX
         && cbs->setting->enum_idx <= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_input_device_index);
      return true;
   }
   /* ... and its dropdown's entries are labelled with it */
   if (     type == MENU_SETTING_DROPDOWN_SETTING_UINT_ITEM
         && label
         && (e = string_to_unsigned(label)) >= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX
         && e <= MENU_ENUM_LABEL_INPUT_DEVICE_INDEX_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_input_pad_item);
      return true;
   }
   return false;
}

int menu_cbs_init_bind_get_string_representation(menu_file_list_cbs_t *cbs,
      const char *path,
      const char *label, size_t lbl_len,
      unsigned type, size_t idx)
{
   if (!cbs)
      return -1;

   if (     INPUT_DEVICES_SHARE_NAME()
         && menu_cbs_init_bind_get_value_pad_find(cbs, label, type))
      return 0;

   if (cbs->enum_idx != MSG_UNKNOWN)
   {
      switch (cbs->enum_idx)
      {
         case MENU_ENUM_LABEL_CHEEVOS_MENU_ENTRY:
         case MENU_ENUM_LABEL_CHEEVOS_MENU_SUBMENU:
#ifdef HAVE_CHEEVOS
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_cheevos_entry);
#endif
            return 0;
         case MENU_ENUM_LABEL_ACHIEVEMENT_LIST:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_achievement_information);
            return 0;
         case MENU_ENUM_LABEL_NETPLAY_MITM_SERVER:
#ifdef HAVE_NETWORKING
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_netplay_mitm_server);
#endif
            return 0;
         case MENU_ENUM_LABEL_REBOOT:
#ifdef HAVE_LAKKA
            BIND_ACTION_GET_VALUE(cbs, menu_action_setting_disp_reboot);
#endif
            return 0;
         case MENU_ENUM_LABEL_VIDEO_HDR_ENABLE:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_video_hdr_mode);
            return 0;
         case MENU_ENUM_LABEL_RESTART_RETROARCH:
         case MENU_ENUM_LABEL_QUIT_RETROARCH:
         case MENU_ENUM_LABEL_SWITCH_GPU_PROFILE:
         case MENU_ENUM_LABEL_SHUTDOWN:
         case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG:
         case MENU_ENUM_LABEL_SAVE_NEW_CONFIG:
         case MENU_ENUM_LABEL_RESET_TO_DEFAULT_CONFIG:
         case MENU_ENUM_LABEL_START_NET_RETROPAD:
         case MENU_ENUM_LABEL_START_VIDEO_PROCESSOR:
         case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_GAME:
         case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CONTENT_DIR:
         case MENU_ENUM_LABEL_SAVE_CURRENT_CONFIG_OVERRIDE_CORE:
            return 0;
         default:
            break;
      }
   }

   if (     cbs->setting
         && cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_CORNER
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_INTEGER_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_video_screen_row);
      return 0;
   }

   if (     (cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY
            && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_DISPLAY_LAST)
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
         || (cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS
            && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_SCREEN_SETTINGS_LAST)
#endif
      )
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_video_screen_settings);
      return 0;
   }
#ifdef HAVE_VIDEO_WINDOWS
   if (     cbs->enum_idx >= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS
         && cbs->enum_idx <= MENU_ENUM_LABEL_VIDEO_HDR_DISPLAY_SETTINGS_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
            menu_action_setting_disp_set_label_video_hdr_display);
      return 0;
   }
#endif

   if (cbs->setting && !cbs->setting->actions->repr)
   {
      switch (cbs->setting->type)
      {
         case ST_BOOL:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_setting_bool);
            return 0;
         case ST_STRING:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_setting_string);
            return 0;
         case ST_PATH:
            BIND_ACTION_GET_VALUE(cbs,
                  menu_action_setting_disp_set_label_setting_path);
            return 0;
         default:
            break;
      }
   }

   if ((type >= MENU_SETTINGS_CORE_OPTION_START) &&
       (type < MENU_SETTINGS_CHEEVOS_START))
   {
      BIND_ACTION_GET_VALUE(cbs,
         menu_action_setting_disp_set_label_core_option);
      return 0;
   }

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   if (type >= MENU_SETTINGS_SHADER_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PARAMETER_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
         menu_action_setting_disp_set_label_shader_parameter);
      return 0;
   }
   else if (type >= MENU_SETTINGS_SHADER_PRESET_PARAMETER_0
         && type <= MENU_SETTINGS_SHADER_PRESET_PARAMETER_LAST)
   {
      BIND_ACTION_GET_VALUE(cbs,
         menu_action_setting_disp_set_label_shader_preset_parameter);
      return 0;
   }
#endif

   if (menu_cbs_init_bind_get_string_representation_compare_label(cbs) == 0)
      return 0;

   if (menu_cbs_init_bind_get_string_representation_compare_type(cbs, type) == 0)
      return 0;

   return -1;
}
