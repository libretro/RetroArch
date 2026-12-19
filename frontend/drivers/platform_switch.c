/* RetroArch - A frontend for libretro.
 * Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 * Copyright (C) 2011-2017 - Daniel De Matteis
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <boolean.h>
#include <sys/stat.h>
#include <dirent.h>

#include <formats/image.h>

#include <switch.h>
#include "../../os/libnx/switch_performance_profiles.h"
#if defined(HAVE_MTP) && !defined(IS_SALAMANDER)
#include "../../deps/mtp/mtp_service.h"
#endif
#include "../../configuration.h"
#include <unistd.h>
#include <malloc.h>

#include <file/file_path.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifndef IS_SALAMANDER
#include "../../menu/menu_rows.h"
#endif

#include <string/stdstring.h>

#include "../frontend_driver.h"
#include "../../defaults.h"
#include "../../file_path_special.h"
#include "../../paths.h"
#include "../../command.h"
#include "../../retroarch.h"
#include "../../verbosity.h"

#ifndef IS_SALAMANDER
#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#ifdef HAVE_NETWORKING
#include "../../network/netplay/netplay.h"
#endif
#endif

#define SD_PREFIX
#include "../../gfx/common/switch_defines.h"
#include <compat/strl.h>

#if defined(DEBUG) && defined(__SWITCH2__)
void libnx_crash_handler_init(void);
#endif

static enum frontend_fork switch_fork_mode = FRONTEND_FORK_NONE;
#ifdef HAVE_DYNAMIC
/* The NRO this process runs, from argv[0]: what a restart loads */
static char switch_app_path[PATH_MAX];
#endif
bool platform_switch_has_focus = true;

char *SWITCH_CPU_PROFILES[] = {
    "Maximum Performance",
    "High Performance",
    "Boost Performance",
    "Stock Performance",
    "Powersaving Mode 1",
    "Powersaving Mode 2",
    "Powersaving Mode 3",
    NULL
};

/* Switch 2 fills these in at runtime from the clkrst rate list */
char *SWITCH_CPU_SPEEDS[] = {
    "1785 MHz",
    "1581 MHz",
    "1224 MHz",
    "1020 MHz",
    "918 MHz",
    "816 MHz",
    "714 MHz",
    NULL
};
unsigned SWITCH_CPU_SPEEDS_VALUES[] = {
    1785000000,
    1581000000,
    1224000000,
    1020000000,
    918000000,
    816000000,
    714000000,
    0
};

static bool psmInitialized  = false;

static AppletHookCookie applet_hook_cookie;

#ifdef __SWITCH2__
/* Profiles never go below this rate, even when the service lists lower ones */
#define SWITCH2_MIN_CPU_HZ   599950000
#define SWITCH2_MAX_RATES    128
#define SWITCH2_PROFILES     7
#define SWITCH2_STOCK_PROFILE 3

static char switch2_speed_names[SWITCH2_PROFILES][16];
static u32 switch2_boot_cpu_hz    = 0;
static u32 switch2_boot_gpu_hz    = 0;
static u32 switch2_boot_emc_hz    = 0;
static u32 switch2_applied_cpu_hz = 0;
static u32 switch2_cpu_min_hz     = 0;
static u32 switch2_cpu_max_hz     = 0;
static s32 switch2_cpu_rate_count = 0;
static bool switch2_cpu_is_range  = false;

static bool switch2_get_rate(PcvModuleId module, u32 *hz)
{
   bool ok;
   ClkrstSession session = {0};

   if (R_FAILED(clkrstOpenSession(&session, module, 3)))
      return false;
   ok = R_SUCCEEDED(clkrstGetClockRate(&session, hz));
   clkrstCloseSession(&session);
   return ok;
}

static u32 switch2_snap_rate(const u32 *rates, s32 count, u32 hz,
      u32 floor_hz)
{
   s32 i;
   u32 best = hz;
   u32 d_best = 0xFFFFFFFFu;

   for (i = 0; i < count; i++)
   {
      u32 d;
      if (rates[i] < floor_hz)
         continue;
      d = rates[i] > hz ? rates[i] - hz : hz - rates[i];
      if (d < d_best)
      {
         d_best = d;
         best   = rates[i];
      }
   }
   return best;
}

/* Profile 3 (stock) is the boot rate; 0-2 climb to the maximum
 * and 4-6 fall to the minimum the clkrst service reports. */
static void switch2_build_cpu_profiles(void)
{
   u32 rates[SWITCH2_MAX_RATES];
   s32 count                    = 0;
   s32 i;
   u32 min_hz, max_hz, boot_hz;
   PcvClockRatesListType type   = PcvClockRatesListType_Invalid;
   ClkrstSession session        = {0};
   bool is_range;
   Result rc;

   for (i = 0; i < SWITCH2_PROFILES; i++)
   {
      SWITCH_CPU_SPEEDS_VALUES[i] = 0;
      strlcpy(switch2_speed_names[i], "N/A", sizeof(switch2_speed_names[i]));
      SWITCH_CPU_SPEEDS[i]        = switch2_speed_names[i];
   }

   if (R_FAILED(clkrstOpenSession(&session, PcvModuleId_CpuBus, 3)))
   {
      RARCH_WARN("[Switch 2] Could not open CPU clock session\n");
      return;
   }
   rc = clkrstGetPossibleClockRates(&session, rates,
         SWITCH2_MAX_RATES, &type, &count);
   clkrstCloseSession(&session);

   if (R_FAILED(rc) || count <= 0 || !switch2_boot_cpu_hz)
   {
      RARCH_WARN("[Switch 2] Could not query CPU clock rates: 0x%08X\n", rc);
      return;
   }

   if (count > SWITCH2_MAX_RATES)
      count = SWITCH2_MAX_RATES;

   is_range = (type == PcvClockRatesListType_Range && count == 2
         && rates[1] > rates[0]);
   min_hz   = rates[0];
   max_hz   = rates[0];
   for (i = 1; i < count; i++)
   {
      if (rates[i] < min_hz)
         min_hz = rates[i];
      if (rates[i] > max_hz)
         max_hz = rates[i];
   }

   switch2_cpu_min_hz     = min_hz;
   switch2_cpu_max_hz     = max_hz;
   switch2_cpu_rate_count = count;
   switch2_cpu_is_range   = is_range;

   if (min_hz < SWITCH2_MIN_CPU_HZ && max_hz > SWITCH2_MIN_CPU_HZ)
      min_hz = SWITCH2_MIN_CPU_HZ;

   boot_hz = switch2_boot_cpu_hz;
   if (boot_hz < min_hz)
      boot_hz = min_hz;
   if (boot_hz > max_hz)
      boot_hz = max_hz;

   for (i = 0; i < SWITCH2_PROFILES; i++)
   {
      u32 hz;
      int step = i - SWITCH2_STOCK_PROFILE;

      if (step < 0)
         hz = boot_hz + (u32)(((u64)(max_hz - boot_hz) * (u64)(-step)) / 3);
      else
         hz = boot_hz - (u32)(((u64)(boot_hz - min_hz) * (u64)step) / 3);

      if (!is_range && step != 0)
         hz = switch2_snap_rate(rates, count, hz, min_hz);

      SWITCH_CPU_SPEEDS_VALUES[i] = hz;
      snprintf(switch2_speed_names[i], sizeof(switch2_speed_names[i]),
            "%u MHz", hz / 1000000);
   }
}

static void switch2_set_cpu_clock(u32 hz, bool force)
{
   ClkrstSession session = {0};

   if (!hz || (!force && hz == switch2_applied_cpu_hz))
      return;

   /* Recorded before the attempt: libnx_apply_overclock runs every frame,
    * and a refused rate must not be retried (and logged) on each call. */
   switch2_applied_cpu_hz = hz;

   if (R_FAILED(clkrstOpenSession(&session, PcvModuleId_CpuBus, 3)))
   {
      RARCH_WARN("[Switch 2] Could not open CPU clock session\n");
      return;
   }
   if (R_SUCCEEDED(clkrstSetClockRate(&session, hz)))
   {
      u32 now = 0;
      RARCH_LOG("[Switch 2] CPU clock set to %u Hz\n", hz);
      if (R_SUCCEEDED(clkrstGetClockRate(&session, &now)) && now != hz)
         RARCH_WARN("[Switch 2] CPU clock reads back %u Hz\n", now);
   }
   else
      RARCH_WARN("[Switch 2] Failed to set CPU clock to %u Hz\n", hz);
   clkrstCloseSession(&session);
}
#endif

#ifdef NXLINK
extern bool nxlink_connected;
#endif

/* Display metrics for the Switch's video contexts */
bool switch_ctx_get_metrics(void *data,
   enum display_metric_types type, float *value)
{
   switch (type)
   {
      case DISPLAY_METRIC_DPI:
         /* FIXME: DPI values should be obtained by querying
          * the hardware - these hard-coded values are a kludge */
         switch (appletGetOperationMode())
         {
            case AppletOperationMode_Console:
               /* Docked mode
                * > Resolution:  1920x1080
                * > Screen Size: 39 inch
                *   - Have to make an assumption here. We select
                *     a 'default' screen size of 39 inches which
                *     corresponds to the optimal diagonal screen
                *     size for HD television as reported in:
                *       "HDTV displays: subjective effects of scanning
                *       standards and domestic picture sizes,"
                *       N. E. Tanton and M. A. Stone,
                *       BBC Research Department Report 1989/09,
                *       January 1989
                *     This agrees with the median recorded TV
                *     size in:
                *       "A Survey of UK Television Viewing Conditions,"
                *       Katy C. Noland and Louise H. Truong,
                *       BBC R&D White Paper WHP 287 January 2015
                * > DPI:         sqrt((1920 * 1920) + (1080 * 1080)) / 39
                */
               *value = 56.48480f;
               break;
            case AppletOperationMode_Handheld:
            default:
#ifdef __SWITCH2__
               /* Handheld mode
                * > Resolution:  1920x1080
                * > Screen size: 7.9 inch
                * > DPI:         sqrt((1920 * 1920) + (1080 * 1080)) / 7.9
                */
               *value = 278.8495f;
#else
               /* Handheld mode
                * > Resolution:  1280x720
                * > Screen size: 6.2 inch
                * > DPI:         sqrt((1280 * 1280) + (720 * 720)) / 6.2
                */
               *value = 236.8717f;
#endif
               break;
         }
         return true;
      default:
         break;
   }

   return false;
}

/* Called from the build info block: init runs before logging is up */
void libnx_log_boot_clocks(void)
{
#ifdef __SWITCH2__
   RARCH_LOG_OUTPUT("Clocks at boot: CPU %u Hz, GPU %u Hz, memory %u Hz\n",
         switch2_boot_cpu_hz, switch2_boot_gpu_hz, switch2_boot_emc_hz);
   RARCH_LOG_OUTPUT("CPU clock %s: %u - %u Hz (%d entries)\n",
         switch2_cpu_is_range ? "range" : "discrete",
         switch2_cpu_min_hz, switch2_cpu_max_hz, (int)switch2_cpu_rate_count);
   if (switch2_applied_cpu_hz)
      RARCH_LOG_OUTPUT("CPU clock requested: %u Hz\n", switch2_applied_cpu_hz);
#endif
}

void libnx_apply_overclock(void)
{
#ifdef __SWITCH2__
   settings_t *settings     = config_get_ptr();
   unsigned libnx_overclock = settings->uints.libnx_overclock;

   /* Out of focus the boot rate holds, so HOME and other applets
    * never run at a raised profile */
   if (!platform_switch_has_focus)
      switch2_set_cpu_clock(switch2_boot_cpu_hz, false);
   else if (libnx_overclock < SWITCH2_PROFILES)
      switch2_set_cpu_clock(SWITCH_CPU_SPEEDS_VALUES[libnx_overclock], false);
#else
   const size_t profiles_count = sizeof(SWITCH_CPU_PROFILES)
      / sizeof(SWITCH_CPU_PROFILES[1]) - 1;
   settings_t *settings        = config_get_ptr();
   unsigned libnx_overclock    = settings->uints.libnx_overclock;

   if (libnx_overclock >= 0 && libnx_overclock <= profiles_count)
   {
      if (hosversionBefore(8, 0, 0))
      {
         pcvSetClockRate(PcvModule_CpuBus, SWITCH_CPU_SPEEDS_VALUES[
               libnx_overclock]);
      }
      else
      {
         ClkrstSession session = {0};
         clkrstOpenSession(&session, PcvModuleId_CpuBus, 3);
         clkrstSetClockRate(&session, SWITCH_CPU_SPEEDS_VALUES[libnx_overclock]);
         clkrstCloseSession(&session);
      }
   }
#endif
}

static void on_applet_hook(AppletHookType hook, void *param)
{
   AppletFocusState focus_state;

   /* Exit request */
   switch (hook)
   {
      case AppletHookType_OnExitRequest:
         retroarch_main_quit();
         break;

         /* Focus state*/
      case AppletHookType_OnFocusState:
         focus_state = appletGetFocusState();
         platform_switch_has_focus = focus_state == AppletFocusState_InFocus;

#ifndef __SWITCH2__
         if (!platform_switch_has_focus)
         {
            if (hosversionBefore(8, 0, 0))
            {
               pcvSetClockRate(PcvModule_CpuBus, 1020000000);
            }
            else
            {
               ClkrstSession session = {0};
               clkrstOpenSession(&session, PcvModuleId_CpuBus, 3);
               clkrstSetClockRate(&session, 1020000000);
               clkrstCloseSession(&session);
            }
         }
         else
            libnx_apply_overclock();
#else
         libnx_apply_overclock();
#endif
         break;

         /* Performance mode */
      case AppletHookType_OnPerformanceMode:
#ifdef __SWITCH2__
         switch2_applied_cpu_hz = 0;
#endif
         libnx_apply_overclock();
         break;

      default:
         break;
   }
}

#ifdef IS_SALAMANDER
static void get_first_valid_core(char *path_return, size_t len)
{
   DIR *dir;
   struct dirent *ent;
   const char *extension = ".nro";

   path_return[0] = '\0';

   if ((dir = opendir(SD_PREFIX "/retroarch/cores")))
   {
      size_t ext_len = strlen(extension);
      while ((ent = readdir(dir)))
      {
         size_t name_len;
         if (!ent)
            break;
         name_len = strlen(ent->d_name);
         if (   name_len > ext_len
             && !strcmp(ent->d_name + name_len - ext_len, extension))
         {
            size_t _len = strlcpy(path_return, SD_PREFIX "/retroarch/cores", len);
            _len += strlcpy_lit(path_return + _len,
                  "/",
                  len           - _len);
            strlcpy(path_return + _len, ent->d_name, len - _len);
            break;
         }
      }
      closedir(dir);
   }
}
#endif

static void frontend_switch_get_env(
      int *argc, char *argv[], void *args, void *params_data)
{
   unsigned i;
#ifndef IS_SALAMANDER
#if defined(HAVE_LOGGER)
   logger_init();
#elif defined(HAVE_FILE_LOGGER)
   retro_main_log_file_init(SD_PREFIX "/retroarch-log.txt", false);
#endif
#endif

   fill_pathname_basedir(g_defaults.dirs[DEFAULT_DIR_PORT], SD_PREFIX "/retroarch/retroarch_switch.nro", sizeof(g_defaults.dirs[DEFAULT_DIR_PORT]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "info", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "autoconfig", sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));

#ifdef __SWITCH2__
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "states", sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SRAM], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "saves", sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SYSTEM], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "system", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "cheats", sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
#else
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], g_defaults.dirs[DEFAULT_DIR_CORE],
                      "savestates", sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SRAM], g_defaults.dirs[DEFAULT_DIR_CORE],
                      "savefiles", sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SYSTEM], g_defaults.dirs[DEFAULT_DIR_CORE],
                      "system", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "cheats", sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
#endif

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "config", sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_REMAP], g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
                      "remaps", sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_PLAYLIST], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "playlists", sizeof(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "records_config", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "records", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_DATABASE], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "database/rdb", sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "filters", sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SHADER], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "shaders", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OVERLAY], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "overlays", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "overlays/keyboards", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "downloads", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "screenshots", sizeof(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "thumbnails", sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_LOGS], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "logs", sizeof(g_defaults.dirs[DEFAULT_DIR_LOGS]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CACHE], g_defaults.dirs[DEFAULT_DIR_PORT],
                      "temp", sizeof(g_defaults.dirs[DEFAULT_DIR_CACHE]));

   for (i = 0; i < DEFAULT_DIR_LAST; i++)
   {
      const char *dir_path = g_defaults.dirs[i];
      if (dir_path && *dir_path)
         path_mkdir(dir_path);
   }

   fill_pathname_join(g_defaults.path_config,
         g_defaults.dirs[DEFAULT_DIR_PORT],
         FILE_PATH_MAIN_CONFIG,
         sizeof(g_defaults.path_config));

#ifndef IS_SALAMANDER
   dir_check_defaults("custom.ini");
#endif
}

static void frontend_switch_deinit(void *data)
{
   (void)data;

#ifndef __SWITCH2__
   nifmExit();
#endif

   if (hosversionBefore(8, 0, 0))
   {
      pcvSetClockRate(PcvModule_CpuBus, 1020000000);
      pcvExit();
   }
   else
   {
#ifndef __SWITCH2__
      ClkrstSession session = {0};
      clkrstOpenSession(&session, PcvModuleId_CpuBus, 3);
      clkrstSetClockRate(&session, 1020000000);
      clkrstCloseSession(&session);
#else
      switch2_set_cpu_clock(switch2_boot_cpu_hz, true);
#endif
      clkrstExit();
   }

#if defined(SWITCH) && defined(NXLINK)
   socketExit();
#endif

#if defined(HAVE_MTP) && !defined(IS_SALAMANDER)
   mtp_service_deinit();
#endif

   if (psmInitialized)
       psmExit();

   appletUnlockExit();
}

static void frontend_switch_exec(const char *path, bool should_load_game)
{
   if (path && *path)
   {
      char args[PATH_MAX];

      strlcpy(args, path, sizeof(args));

#ifndef IS_SALAMANDER
      if (should_load_game)
      {
         const char *content = path_get(RARCH_PATH_CONTENT);
#if defined(HAVE_NETWORKING) && !defined(HAVE_DYNAMIC)
         char *arg_data[NETPLAY_FORK_MAX_ARGS];
         if (netplay_driver_ctl(RARCH_NETPLAY_CTL_GET_FORK_ARGS,
               (void*)arg_data))
         {
            char buf[PATH_MAX];
            char **arg = arg_data;
            do
            {
               snprintf(buf, sizeof(buf), " \"%s\"", *arg);
               strlcat(args, buf, sizeof(args));
            } while (*(++arg));
         }
         else
#endif
         if (content && *content)
            snprintf(args, sizeof(args), "%s \"%s\"", path, content);
      }
#else
      {
         struct stat sbuff;

         if (stat(path, &sbuff))
         {
            char core_path[PATH_MAX];
            get_first_valid_core(core_path, sizeof(core_path));
            if (!core_path || !*core_path)
               svcExitProcess();
         }
      }
#endif

      envSetNextLoad(path, args);
   }
}

#ifndef IS_SALAMANDER
static bool frontend_switch_set_fork(enum frontend_fork fork_mode)
{
#ifdef HAVE_DYNAMIC
   /* Cores are modules of this process: only a restart forks */
   if (fork_mode != FRONTEND_FORK_RESTART || !*switch_app_path)
      return false;
   path_set(RARCH_PATH_CORE, switch_app_path);
   switch_fork_mode = FRONTEND_FORK_CORE;
   command_event(CMD_EVENT_QUIT, NULL);
   return true;
#else
   switch (fork_mode)
   {
   case FRONTEND_FORK_CORE:
      switch_fork_mode = fork_mode;
      break;
   case FRONTEND_FORK_CORE_WITH_ARGS:
      switch_fork_mode = fork_mode;
      break;
   case FRONTEND_FORK_RESTART:
      /*  NOTE: We don't implement Salamander, so just turn
             this into FRONTEND_FORK_CORE. */
      switch_fork_mode = FRONTEND_FORK_CORE;
      break;
   case FRONTEND_FORK_NONE:
   default:
      return false;
   }

   return true;
#endif
}
#endif

static void frontend_switch_exitspawn(char *s, size_t len, char *args)
{
   bool should_load_content = false;
#ifndef IS_SALAMANDER
   if (switch_fork_mode == FRONTEND_FORK_NONE)
      return;

   switch (switch_fork_mode)
   {
   case FRONTEND_FORK_CORE_WITH_ARGS:
      should_load_content = true;
      break;
   default:
      break;
   }
#endif
   frontend_switch_exec(s, should_load_content);
}

int nanosleep(const struct timespec *rqtp, struct timespec *rmtp)
{
   svcSleepThread(rqtp->tv_nsec + (rqtp->tv_sec * 1000000000));
   return 0;
}

long sysconf(int name)
{
   if (name == 8)
      return 0x1000;
   return -1;
}

ssize_t readlink(const char *restrict path, char *restrict buf, size_t bufsize)
{
   return -1;
}

/* Taken from glibc */
char *realpath(const char *name, char *resolved)
{
   char *rpath, *dest = NULL;
   const char *start, *end, *rpath_limit;
   long int path_max;

   /* As per Single Unix Specification V2 we must return an error if
      either parameter is a null pointer.  We extend this to allow
      the RESOLVED parameter to be NULL in case the we are expected to
      allocate the room for the return value.  */
   if (!name)
      return NULL;

   /* As per Single Unix Specification V2 we must return an error if
      the name argument points to an empty string.  */
   if (name[0] == '\0')
      return NULL;

#ifdef PATH_MAX
   path_max = PATH_MAX;
#else
   path_max = pathconf(name, _PC_PATH_MAX);
   if (path_max <= 0)
      path_max = 1024;
#endif

   if (!resolved)
   {
      rpath = (char*)malloc(path_max);
      if (!rpath)
         return NULL;
   }
   else
      rpath = resolved;
   rpath_limit = rpath + path_max;

   if (name[0] != '/')
   {
      if (!getcwd(rpath, path_max))
      {
         rpath[0] = '\0';
         goto error;
      }
      dest = memchr(rpath, '\0', path_max);
   }
   else
   {
      rpath[0] = '/';
      dest = rpath + 1;
   }

   for (start = end = name; *start; start = end)
   {
      /* Skip sequence of multiple path-separators.  */
      while (*start == '/')
         ++start;

      /* Find end of path component.  */
      for (end = start; *end && *end != '/'; ++end)
         /* Nothing.  */;

      if (end - start == 0)
         break;
      else if (end - start == 1 && start[0] == '.')
         /* nothing */;
      else if (end - start == 2 && start[0] == '.' && start[1] == '.')
      {
         /* Back up to previous component, ignore if at root already.  */
         if (dest > rpath + 1)
            while ((--dest)[-1] != '/')
               ;
      }
      else
      {
         size_t new_size;

         if (dest[-1] != '/')
            *dest++ = '/';

         if (dest + (end - start) >= rpath_limit)
         {
            ptrdiff_t dest_offset = dest - rpath;
            char *new_rpath;

            if (resolved)
            {
               if (dest > rpath + 1)
                  dest--;
               *dest = '\0';
               goto error;
            }
            new_size = rpath_limit - rpath;
            if (end - start + 1 > path_max)
               new_size += end - start + 1;
            else
               new_size += path_max;
            new_rpath = (char *)realloc(rpath, new_size);
            if (!new_rpath)
               goto error;
            rpath = new_rpath;
            rpath_limit = rpath + new_size;

            dest = rpath + dest_offset;
         }

         dest = memcpy(dest, start, end - start);
         *dest = '\0';
      }
   }
   if (dest > rpath + 1 && dest[-1] == '/')
      --dest;
   *dest = '\0';

   return rpath;

error:
   if (!resolved)
      free(rpath);
   return NULL;
}

static void frontend_switch_shutdown(bool unused)
{
   (void)unused;

#ifdef __SWITCH2__
   /* nifm is shut down here: closing it in deinit crashes */
   nifmExit();
#endif
}

/* runloop_get_system_info isnt initialized that early.. */
extern void retro_get_system_info(struct retro_system_info *info);

static void frontend_switch_init(void *data)
{
   Result rc;
   bool recording_supported      = false;

#if defined(DEBUG) && defined(__SWITCH2__)
   libnx_crash_handler_init();
#endif

   nifmInitialize(NifmServiceType_User);

   if (hosversionBefore(8, 0, 0))
      pcvInitialize();
   else
      clkrstInitialize();

#ifdef __SWITCH2__
   switch2_get_rate(PcvModuleId_CpuBus, &switch2_boot_cpu_hz);
   switch2_get_rate(PcvModuleId_GPU,    &switch2_boot_gpu_hz);
   switch2_get_rate(PcvModuleId_EMC,    &switch2_boot_emc_hz);
   switch2_build_cpu_profiles();
#endif

   appletLockExit();
   appletHook(&applet_hook_cookie, on_applet_hook, NULL);
   appletSetFocusHandlingMode(AppletFocusHandlingMode_NoSuspend);

   appletIsGamePlayRecordingSupported(&recording_supported);
   if (recording_supported)
      appletInitializeGamePlayRecording();

#ifdef NXLINK
   socketInitializeDefault();
   nxlink_connected = nxlinkStdio() != -1;
#ifndef IS_SALAMANDER
   verbosity_enable();
#endif /* IS_SALAMANDER */
#endif /* NXLINK */

   rc = psmInitialize();
   if (R_SUCCEEDED(rc))
       psmInitialized = true;
   else
       RARCH_WARN("Error initializing psm.\n");
}

enum frontend_architecture frontend_switch_get_arch(void)
{
   return FRONTEND_ARCH_ARMV8;
}

static int frontend_switch_parse_drive_list(void *data, bool load_content)
{
#ifndef IS_SALAMANDER
   menu_rows_t *list = (menu_rows_t *)data;
   enum msg_hash_enums enum_idx = load_content
      ? MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR
      : MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;

   if (!list)
      return -1;

   menu_entries_append(list,
         "/", msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
#endif

   return 0;
}

static enum frontend_powerstate
frontend_switch_get_powerstate(int *seconds, int *percent)
{
   uint32_t pct;
   PsmChargerType ct;
   Result rc;
   if (!psmInitialized)
      return FRONTEND_POWERSTATE_NONE;

   rc = psmGetBatteryChargePercentage(&pct);
   if (!R_SUCCEEDED(rc))
      return FRONTEND_POWERSTATE_NONE;

   rc = psmGetChargerType(&ct);
   if (!R_SUCCEEDED(rc))
      return FRONTEND_POWERSTATE_NONE;

   *percent = (int)pct;

   if (*percent >= 100)
      return FRONTEND_POWERSTATE_CHARGED;

   switch (ct)
   {
      case PsmChargerType_EnoughPower:
      case PsmChargerType_LowPower:
         return FRONTEND_POWERSTATE_CHARGING;
      default:
         break;
   }

   return FRONTEND_POWERSTATE_NO_SOURCE;
}

static size_t frontend_switch_get_os(
      char *s, size_t len, int *major, int *minor)
{
   size_t _len;
   u32 hosVersion;

   _len       = strlcpy_lit(s, "Horizon OS", len);

   *major     = 0;
   *minor     = 0;

   hosVersion = hosversionGet();
   *major     = HOSVER_MAJOR(hosVersion);
   *minor     = HOSVER_MINOR(hosVersion);
   return _len;
}

static void frontend_switch_get_name(char *s, size_t len)
{
   /* TODO/FIXME: Add Mariko at some point */
#ifdef __SWITCH2__
   strlcpy_lit(s, "Nintendo Switch 2", len);
#else
   strlcpy_lit(s, "Nintendo Switch", len);
#endif
}

void frontend_switch_process_args(int *argc, char *argv[])
{
#ifndef HAVE_DYNAMIC
   /* When launched through hbloader (hbmenu, a forwarder, or a
    * fork via envSetNextLoad), argv[0] is the path of the NRO
    * this process is running and is the authoritative core
    * identity: RARCH_PATH_CORE may otherwise carry a stale value
    * read from the salamander config at startup, naming a core
    * other than the one statically linked into this binary.
    * Menu-triggered content loads pass a synthesised argv whose
    * argv[0] is the literal "retroarch", so only accept values
    * that actually name an NRO. */
   if (     (*argc >= 1)
         && string_is_equal_noncase(path_get_extension(argv[0]), "nro"))
      path_set(RARCH_PATH_CORE, argv[0]);
#else
   if (     (*argc >= 1)
         && string_is_equal_noncase(path_get_extension(argv[0]), "nro"))
      strlcpy(switch_app_path, argv[0], sizeof(switch_app_path));
#endif
}

static const char *frontend_switch_core_name(bool salamander)
{
#ifdef HAVE_DYNAMIC
#ifdef __SWITCH2__
   return salamander ? NULL : "nro";
#else
   return salamander ? NULL : "so";
#endif
#else
   if (salamander)
#ifdef __SWITCH2__
      return "retroarch_switch2.nro";
#else
      return "retroarch_switch.nro";
#endif
#ifdef HAVE_LIBNX
   return "nro";
#else
   return NULL;
#endif
#endif
}

frontend_ctx_driver_t frontend_ctx_switch =
{
   frontend_switch_get_env,
   frontend_switch_init,
   frontend_switch_deinit,
   frontend_switch_exitspawn,
   frontend_switch_process_args,
   frontend_switch_exec,
#ifdef IS_SALAMANDER
   NULL,
#else
   frontend_switch_set_fork,
#endif
   frontend_switch_shutdown,
   frontend_switch_get_name,
   frontend_switch_get_os,
   NULL,                               /* content_loaded */
   frontend_switch_get_arch,           /* get_architecture       */
   frontend_switch_get_powerstate,     /* get_powerstate         */
   frontend_switch_parse_drive_list,   /* parse_drive_list       */
   NULL,                               /* install_signal_handler */
   NULL,                               /* get_signal_handler_state */
   NULL,                               /* set_signal_handler_state */
   NULL,                               /* destroy_signal_handler_state */
   NULL,                               /* attach_console */
   NULL,                               /* detach_console */
   NULL,                               /* get_lakka_version */
   NULL,                               /* set_screen_brightness */
   NULL,                               /* set_sustained_performance_mode */
   NULL,                               /* get_cpu_model_name */
   NULL,                               /* get_user_language */
   NULL,                               /* is_narrator_running */
   NULL,                               /* accessibility_speak */
   NULL,                               /* set_gamemode */
   NULL, /* get_display_type */
   "switch",                           /* ident */
   NULL,                                /* get_video_driver */
   NULL, /* root_in_drive_list */
   NULL, /* set_power_plan */
   frontend_switch_core_name
};
