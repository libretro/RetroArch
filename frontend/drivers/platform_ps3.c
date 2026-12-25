/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#include <stdio.h>

#include <sys/process.h>
#if !defined(__PSL1GHT__)
#include <sysutil/sysutil_common.h>
#include <sysutil/sysutil_userinfo.h>
#endif
#if defined (IS_SALAMANDER) && !defined(__PSL1GHT__)
#include <netex/net.h>
#include <np.h>
#include <np/drm.h>
#include <cell/sysmodule.h>
#endif

#if defined(__PSL1GHT__)
#include <lv2/process.h>
#include <sys/thread.h>
#include <sys/systime.h>
#ifndef IS_SALAMANDER
#include <retro_atomic.h>
#include "platform_ps3.h"
#endif
#endif
#include <sys/process.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include <compat/strl.h>
#include <string/stdstring.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#ifndef IS_SALAMANDER
#include <lists/file_list.h>
#endif
#include <defines/ps3_defines.h>

#include "../frontend_driver.h"
#include "../../defaults.h"
#include "../../file_path_special.h"
#include "../../paths.h"
#include "../../verbosity.h"
#include "platform_ps3_paths.h"
#ifndef IS_SALAMANDER
#include "../../retrorsx/playlists.h"
#endif
#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
#include <ps3_usb_drives.h>
#endif

#if !defined(IS_SALAMANDER) && defined(HAVE_NETWORKING)
#include "../../network/netplay/netplay.h"
#endif

#ifndef EMULATOR_CONTENT_DIR
#ifdef __PSL1GHT__
#define EMULATOR_CONTENT_DIR "SSNE10001"
#else
#define EMULATOR_CONTENT_DIR "SSNE10000"
#endif
#endif

#ifdef __PSL1GHT__
struct ps3_user_info
{
   uint32_t id;
   char name[64];
};

extern int ps3_user_info_get_stat(uint32_t id, struct ps3_user_info *info);
#endif

#ifndef __PSL1GHT__
#define NP_POOL_SIZE (128*1024)
static uint8_t np_pool[NP_POOL_SIZE];
#endif

#ifdef IS_SALAMANDER
SYS_PROCESS_PARAM(1001, 0x100000)
#else
SYS_PROCESS_PARAM(1001, 0x200000)
#endif

#ifdef HAVE_MULTIMAN
#define MULTIMAN_SELF_FILE "/dev_hdd0/game/BLES80608/USRDIR/RELOAD.SELF"
#ifndef __PSL1GHT__
static bool multiman_detected  = false;
#elif !defined(IS_SALAMANDER)
static bool multiman_detected  = false;
/* Put after the content when this frontend restarts into another core on
 * its own (a playlist, history), so that core can tell the restart from
 * a launcher's start. When multiMAN started the session, the restart
 * passes MULTIMAN_SELF_FILE there instead, and the return carries over. */
#define PS3_RELAUNCH_ARG "--ps3-relaunch"

/* multiMAN's Retro column starts a core with the ROM as its only argument
 * and expects to be started again (its RELOAD.SELF) when the core quits.
 * A launcher may also name RELOAD.SELF after the content. */
static bool ps3_started_by_multiman(int argc, char *argv[])
{
   int i;
   int args              = 0;
   const char *content   = NULL;

   if (!path_is_valid(MULTIMAN_SELF_FILE))
      return false;

   for (i = 1; i < argc; i++)
   {
      if (!argv[i] || !*argv[i])
         continue;
      if (string_is_equal(argv[i], MULTIMAN_SELF_FILE))
         return true;
      if (string_is_equal(argv[i], PS3_RELAUNCH_ARG))
         return false;
      if (!content)
         content = argv[i];
      args++;
   }

   return args == 1 && path_is_valid(content);
}
#endif
#endif

#ifndef IS_SALAMANDER
#ifdef HAVE_CRT_TOOLSET
#include "../../retrorsx/crt_toolset.h"
#endif
static enum frontend_fork ps3_fork_mode = FRONTEND_FORK_NONE;
/* This SELF's own path, from the argv the system started it with. When
 * content is passed, task_content swaps argv for its own list, whose
 * argv[0] is not a path, before process_args runs; RARCH_PATH_CORE then
 * kept the salamander config's core, and a netplay fork restarted into
 * that core instead of this one. */
static char ps3_self_path[PATH_MAX_LENGTH];
#ifndef IS_SALAMANDER
static bool ps3_content_start = false;

const char *frontend_ps3_self_path(void)
{
   return ps3_self_path;
}

bool frontend_ps3_started_with_content(void)
{
   return ps3_content_start;
}
#endif

static void frontend_ps3_shutdown(bool unused)
{
   sysProcessExit(0);
}
#endif

#ifdef HAVE_SYSUTILS
#if defined(__PSL1GHT__) && !defined(IS_SALAMANDER)
/* Who is running the system callbacks right now. Only one thread may,
 * and the callback must know which, since only the frame thread may
 * touch the runloop. */
#define PS3_SYSUTIL_PUMP_NONE         0
#define PS3_SYSUTIL_PUMP_FRAME        1
#define PS3_SYSUTIL_PUMP_WATCHDOG     2

/* The PS button's exit request */
#define PS3_SYSUTIL_EXIT_NONE         0
#define PS3_SYSUTIL_EXIT_PENDING      1 /* taken by the watchdog's pump */
#define PS3_SYSUTIL_EXIT_TAKEN        2 /* acted on by the frame thread */

/* A hang cannot be seen by an event that never comes, so this is the
 * one timed wait: 4 polls a second, 2 s without a frame counts as a
 * hang, and a pending exit gets 5 s more before the process ends. */
#define PS3_WATCHDOG_POLL_USEC        250000
#define PS3_WATCHDOG_STALE_POLLS      8
#define PS3_WATCHDOG_EXIT_POLLS       20

static retro_atomic_int_t ps3_sysutil_frame_beat;
static retro_atomic_int_t ps3_sysutil_pump_owner;
static retro_atomic_int_t ps3_sysutil_exit_state;

static void frontend_ps3_request_shutdown(void)
{
   frontend_ctx_driver_t *frontend = frontend_get_ptr();
   if (frontend)
      frontend->shutdown = frontend_ps3_shutdown;
   retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);
}

/* Called by the video driver once per presented frame, on the thread
 * that owns the runloop. Never waits: if the watchdog is in the middle
 * of a pump, this frame skips its own and the next one serves. */
void frontend_ps3_sysutil_pump(void)
{
   static int ps3_sysutil_frame_count = 0;

   /* Only this thread writes the beat, so a plain store will do */
   ps3_sysutil_frame_count = (ps3_sysutil_frame_count + 1) & 0x7fffffff;
   retro_atomic_store_relaxed_int(&ps3_sysutil_frame_beat,
         ps3_sysutil_frame_count);

   if (retro_atomic_cas_int(&ps3_sysutil_pump_owner,
            PS3_SYSUTIL_PUMP_NONE, PS3_SYSUTIL_PUMP_FRAME))
   {
      cellSysutilCheckCallback();
      retro_atomic_store_release_int(&ps3_sysutil_pump_owner,
            PS3_SYSUTIL_PUMP_NONE);
   }

   /* An exit the watchdog took while this thread was away */
   if (     retro_atomic_load_acquire_int(&ps3_sysutil_exit_state)
         == PS3_SYSUTIL_EXIT_PENDING
         && retro_atomic_cas_int(&ps3_sysutil_exit_state,
            PS3_SYSUTIL_EXIT_PENDING, PS3_SYSUTIL_EXIT_TAKEN))
      frontend_ps3_request_shutdown();
}

/* If the frame thread hangs (a stuck file operation, a deadlock),
 * nothing serves the system callbacks and the PS button is dead. This
 * thread serves them while no frame is presented, and ends the process
 * if an exit request is still not followed by a frame or an exit. */
static void ps3_sysutil_watchdog(void *arg)
{
   int      last   = retro_atomic_load_relaxed_int(&ps3_sysutil_frame_beat);
   unsigned stale  = 0;
   unsigned waited = 0;

   (void)arg;
   for (;;)
   {
      int beat;

      sysUsleep(PS3_WATCHDOG_POLL_USEC);
      beat = retro_atomic_load_relaxed_int(&ps3_sysutil_frame_beat);
      if (beat != last)
      {
         last   = beat;
         stale  = 0;
         waited = 0;
         continue;
      }
      if (stale < PS3_WATCHDOG_STALE_POLLS)
      {
         stale++;
         continue;
      }
      if (retro_atomic_cas_int(&ps3_sysutil_pump_owner,
               PS3_SYSUTIL_PUMP_NONE, PS3_SYSUTIL_PUMP_WATCHDOG))
      {
         cellSysutilCheckCallback();
         retro_atomic_store_release_int(&ps3_sysutil_pump_owner,
               PS3_SYSUTIL_PUMP_NONE);
      }
      if (     retro_atomic_load_acquire_int(&ps3_sysutil_exit_state)
            != PS3_SYSUTIL_EXIT_NONE
            && ++waited >= PS3_WATCHDOG_EXIT_POLLS)
         sysProcessExit(0);
   }
}
#endif

static void callback_sysutil_exit(uint64_t status,
      uint64_t param, void *userdata)
{
   (void)param;
   (void)userdata;
   (void)status;

#ifndef IS_SALAMANDER

   switch (status)
   {
      case CELL_SYSUTIL_REQUEST_EXITGAME:
#ifdef __PSL1GHT__
         /* On the watchdog's thread the runloop is not ours to touch:
          * record the request, the frame thread acts on it */
         if (     retro_atomic_load_relaxed_int(&ps3_sysutil_pump_owner)
               == PS3_SYSUTIL_PUMP_WATCHDOG)
         {
            retro_atomic_store_release_int(&ps3_sysutil_exit_state,
                  PS3_SYSUTIL_EXIT_PENDING);
            break;
         }
         retro_atomic_store_release_int(&ps3_sysutil_exit_state,
               PS3_SYSUTIL_EXIT_TAKEN);
         frontend_ps3_request_shutdown();
#else
         {
            frontend_ctx_driver_t *frontend = frontend_get_ptr();

            if (frontend)
               frontend->shutdown = frontend_ps3_shutdown;

            retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);
         }
#endif
         break;
   }
#endif
}
#endif

static void fill_derived_paths(void)
{
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "info",
		       sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "system", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SHADER],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "shaders_cg", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OVERLAY],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "overlays", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "overlays/keyboards", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_DATABASE],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "database/rdb", sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "downloads", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS],
		       g_defaults.dirs[DEFAULT_DIR_PORT], "cheats",
		       sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
	fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS],
		       g_defaults.dirs[DEFAULT_DIR_PORT],
		       "thumbnails", sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));
}

static bool frontend_ps3_init_user_paths(void)
{
   char path[DIR_MAX_LENGTH];
   RFILE *file;
   unsigned user_id;
   bool writable;
#ifdef __PSL1GHT__
   struct ps3_user_info info;
   if (   sysModuleIsLoaded(SYSMODULE_USERINFO) != 0
       && sysModuleLoad(SYSMODULE_USERINFO) < 0)
      return false;
   if (ps3_user_info_get_stat(0, &info) < 0)
      return false;
   user_id = info.id;
#else
   CellUserInfoUserStat info;
   if (   cellSysmoduleIsLoaded(CELL_SYSMODULE_SYSUTIL_USERINFO) != 0
       && cellSysmoduleLoadModule(CELL_SYSMODULE_SYSUTIL_USERINFO) < 0)
      return false;
   if (cellUserInfoGetStat(CELL_SYSUTIL_USERID_CURRENT, &info) < 0)
      return false;
   user_id = info.id;
#endif
   if (!ps3_user_paths_init(user_id))
      return false;

   fill_pathname_basedir(path, g_defaults.path_config, sizeof(path));
   if (!path_mkdir(path))
      return false;
   fill_pathname_join(path, path, ".write-test", sizeof(path));
   file = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   if (!file)
      return false;
   writable = filestream_write(file, "", 1) == 1;
   if (filestream_close(file) < 0)
      writable = false;
   if (filestream_delete(path) != 0 || !writable)
      return false;
   if (!ps3_user_data_migrate(g_defaults.dirs[DEFAULT_DIR_PORT]))
      return false;
   ps3_user_defaults_seed(g_defaults.dirs[DEFAULT_DIR_PORT]);
#ifndef IS_SALAMANDER
   /* Not in the launcher: it cannot see NTFS and exFAT drives, and would
    * point the lists at /dev_hdd0/ROMS before the menu mounts them */
   ps3_user_playlists_seed(g_defaults.dirs[DEFAULT_DIR_PORT]);
#endif
   return true;
}

#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
static void ps3_usb_drives_say(const char *msg)
{
   RARCH_LOG("[USB] %s.\n", msg);
}

/* Logs the NTFS and exFAT drives mounted so far */
static void ps3_usb_drives_log_list(void)
{
   struct ps3_usb_drive drives[PS3_USB_DRIVES_MAX];
   size_t n = ps3_usb_drives_list(drives, PS3_USB_DRIVES_MAX);
   size_t i;
   for (i = 0; i < n; i++)
      RARCH_LOG("[USB] %s: %s \"%s\" on USB %d, read-only.\n",
            drives[i].root, drives[i].kind, drives[i].label, drives[i].port);
}
#endif

static void use_app_path(char *content_info_path)
{
    fill_pathname_join(content_info_path, "/dev_hdd0/game/",
		       EMULATOR_CONTENT_DIR, PATH_MAX_LENGTH);
    fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_PORT], content_info_path,
		       "USRDIR", sizeof(g_defaults.dirs[DEFAULT_DIR_PORT]));
}

static void frontend_ps3_get_env(int *argc, char *argv[],
      void *args, void *params_data)
{
   char content_info_path[PATH_MAX_LENGTH];
   bool user_paths;
#ifndef __PSL1GHT__
   CellGameContentSize size;
   unsigned int type, attributes;
   char dirname[CELL_GAME_DIRNAME_SIZE];
#endif
#ifndef IS_SALAMANDER
   struct rarch_main_wrap *params = (struct rarch_main_wrap*)params_data;
#endif
#ifndef IS_SALAMANDER
   bool verbosity = verbosity_is_enabled();

   verbosity_enable();

#if defined(HAVE_LOGGER)
   logger_init();
#endif
#endif

#ifndef IS_SALAMANDER
   if (!*ps3_self_path && *argc >= 1 && argv && argv[0] && *argv[0]
         && path_is_valid(argv[0]))
      strlcpy(ps3_self_path, argv[0], sizeof(ps3_self_path));
#if defined(__PSL1GHT__) && defined(HAVE_MULTIMAN)
   multiman_detected = argv && ps3_started_by_multiman(*argc, argv);
#endif
#endif

#ifdef __PSL1GHT__
   use_app_path(content_info_path);
#else
   memset(&size, 0, sizeof(size));
   cellGameBootCheck(&type, &attributes, &size, dirname);
   cellGameContentPermit(content_info_path,
      g_defaults.dirs[DEFAULT_DIR_PORT]);

#ifdef HAVE_MULTIMAN
   /* Not launched from external launcher, set default path.
      Second parameter is multiMAN SELF file. */
   if (*argc > 2 && string_is_equal(argv[2], EMULATOR_CONTENT_DIR) &&
         path_is_valid(argv[2]))
   {
      multiman_detected = true;
      use_app_path(content_info_path);
   }
#ifndef IS_SALAMANDER
   else
#endif
#endif
#endif
#ifndef IS_SALAMANDER
   if (params)
   {
      /* The first argument after the SELF is the content. Skip empty
       * ones: RPCS3 started from its command line puts an empty
       * string before the arguments it passes on. */
      int i;
      const char *content = NULL;

      for (i = 1; i < *argc; i++)
         if (argv[i] && *argv[i])
         {
            content = argv[i];
            break;
         }

      if (content
#ifdef HAVE_NETWORKING
            /* If the process was forked for netplay purposes,
               DO NOT touch the arguments. */
            && !string_is_equal(content, "-H")
            && !string_is_equal(content, "-C")
#endif
         )
      {
         ps3_content_start     = true;
         params->content_path  = content;
         params->sram_path     = NULL;
         params->state_path    = NULL;
         params->config_path   = NULL;
         params->libretro_path = NULL;
         params->flags        &= ~(RARCH_MAIN_WRAP_FLAG_VERBOSE
                                 | RARCH_MAIN_WRAP_FLAG_NO_CONTENT);
         params->flags        |=   RARCH_MAIN_WRAP_FLAG_TOUCHED;
      }
   }
#endif

#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
   /* NTFS and exFAT drives, before the ROMS folders are looked for
    * and the content is loaded. Quiet: the log file starts below. */
   ps3_usb_drives_scan();
#endif
   fill_derived_paths();
   if (!(user_paths = frontend_ps3_init_user_paths()))
      ps3_legacy_paths_init(g_defaults.dirs[DEFAULT_DIR_PORT]);

#ifdef HAVE_FILE_LOGGER
   fill_pathname_resolve_relative(content_info_path, g_defaults.path_config,
#ifdef IS_SALAMANDER
         "retroarch-log-salamander.txt",
#else
         "retroarch-log.txt",
#endif
         sizeof(content_info_path));
   retro_main_log_file_init(content_info_path, false);
#endif
   if (!user_paths)
      RARCH_WARN("[PS3] The current user's directory is unusable, "
            "using the shared one.\n");
#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
   ps3_usb_drives_log_list();
   ps3_usb_drives_log = ps3_usb_drives_say;
#endif
#if defined(__PSL1GHT__) && defined(HAVE_MULTIMAN) && !defined(IS_SALAMANDER)
   if (multiman_detected)
      RARCH_LOG("[PS3] Started by multiMAN: quitting returns to %s.\n",
            MULTIMAN_SELF_FILE);
#endif

#ifndef IS_SALAMANDER
   if (verbosity)
      verbosity_enable();
   else
      verbosity_disable();

   dir_check_defaults(NULL);
#endif
}

static void frontend_ps3_init(void *data)
{
   (void)data;
#ifdef HAVE_SYSUTILS
   cellSysutilRegisterCallback(0, callback_sysutil_exit, NULL);
#if defined(__PSL1GHT__) && !defined(IS_SALAMANDER)
   {
      sys_ppu_thread_t tid;
      sysThreadCreate(&tid, ps3_sysutil_watchdog, NULL, 1500, 32 * 1024,
            0, "ra_sysutil_watchdog");
   }
#endif
#endif

#ifdef HAVE_SYSMODULES

#ifdef HAVE_FREETYPE
   cellSysmoduleLoadModule(CELL_SYSMODULE_FONT);
   cellSysmoduleLoadModule(CELL_SYSMODULE_FREETYPE);
   cellSysmoduleLoadModule(CELL_SYSMODULE_FONTFT);
#endif

   cellSysmoduleLoadModule(CELL_SYSMODULE_IO);
   cellSysmoduleLoadModule(CELL_SYSMODULE_FS);
#ifndef __PSL1GHT__
   cellSysmoduleLoadModule(CELL_SYSMODULE_SYSUTIL_GAME);
#endif
#ifndef IS_SALAMANDER
#ifndef __PSL1GHT__
   cellSysmoduleLoadModule(CELL_SYSMODULE_AVCONF_EXT);
#endif
   cellSysmoduleLoadModule(CELL_SYSMODULE_PNGDEC);
   cellSysmoduleLoadModule(CELL_SYSMODULE_JPGDEC);
#endif
   cellSysmoduleLoadModule(CELL_SYSMODULE_NET);
   cellSysmoduleLoadModule(CELL_SYSMODULE_SYSUTIL_NP);
#endif

#ifdef HAVE_LIGHTGUN
   cellSysmoduleLoadModule(SYSMODULE_GEM);
   cellSysmoduleLoadModule(SYSMODULE_CAMERA);
#endif

#ifndef __PSL1GHT__
   sys_net_initialize_network();
   sceNpInit(NP_POOL_SIZE, np_pool);
#endif

#ifndef IS_SALAMANDER
#if (CELL_SDK_VERSION > 0x340000) && !defined(__PSL1GHT__)
#ifdef HAVE_SYSMODULES
   cellSysmoduleLoadModule(CELL_SYSMODULE_SYSUTIL_SCREENSHOT);
#endif
#ifdef HAVE_SYSUTILS
   CellScreenShotSetParam screenshot_param = {0, 0, 0, 0};

   screenshot_param.photo_title = "RetroArch PS3";
   screenshot_param.game_title = "RetroArch PS3";
   cellScreenShotSetParameter (&screenshot_param);
   cellScreenShotEnable();
#endif
#endif
#endif
}

static void frontend_ps3_deinit(void *data)
{
   (void)data;
#ifndef IS_SALAMANDER
#ifdef HAVE_PS3_USB_DRIVES
   ps3_usb_drives_unmount();
#endif

#if defined(HAVE_SYSMODULES)
#ifdef HAVE_FREETYPE
   /* Freetype font PRX */
   cellSysmoduleLoadModule(CELL_SYSMODULE_FONTFT);
   cellSysmoduleUnloadModule(CELL_SYSMODULE_FREETYPE);
   cellSysmoduleUnloadModule(CELL_SYSMODULE_FONT);
#endif

#ifndef __PSL1GHT__
   /* screenshot PRX */
   cellSysmoduleUnloadModule(CELL_SYSMODULE_SYSUTIL_SCREENSHOT);
#endif

   cellSysmoduleUnloadModule(CELL_SYSMODULE_JPGDEC);
   cellSysmoduleUnloadModule(CELL_SYSMODULE_PNGDEC);

#ifndef __PSL1GHT__
   /* system game utility PRX */
   cellSysmoduleUnloadModule(CELL_SYSMODULE_AVCONF_EXT);
   cellSysmoduleUnloadModule(CELL_SYSMODULE_SYSUTIL_GAME);
#endif

#endif

#endif
}

#ifndef IS_SALAMANDER
static bool frontend_ps3_set_fork(enum frontend_fork fork_mode)
{
   switch (fork_mode)
   {
      case FRONTEND_FORK_CORE:
         ps3_fork_mode  = fork_mode;
         break;
      case FRONTEND_FORK_CORE_WITH_ARGS:
         ps3_fork_mode  = fork_mode;
         break;
      case FRONTEND_FORK_RESTART:
         /* NOTE: We don't implement Salamander, so just turn
          * this into FRONTEND_FORK_CORE. */
         ps3_fork_mode  = FRONTEND_FORK_CORE;
         break;
      case FRONTEND_FORK_NONE:
      default:
         return false;
   }

   return true;
}
#endif

static int frontend_ps3_exec_exitspawn(const char *path,
      char const *argv[], char const *envp[])
{
   unsigned i;
   char spawn_data[256];
   int ret                   = -1;
#ifndef __PSL1GHT__
   SceNpDrmKey *license_data = NULL;
#endif

   for (i = 0; i < sizeof(spawn_data); ++i)
      spawn_data[i] = i & 0xff;

#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
   /* The next process mounts the drives again */
   ps3_usb_drives_unmount();
#endif

#ifndef __PSL1GHT__
   ret = sceNpDrmProcessExitSpawn(license_data, path,
         (const char** const)argv, envp, (sys_addr_t)spawn_data,
         256, 1000, SYS_PROCESS_SPAWN_STACK_SIZE_1M);
#endif

   if (ret <  0)
   {
      RARCH_WARN("SELF file is not of NPDRM type, trying another approach to boot it...\n");
      sysProcessExitSpawn2(path, (const char** const)argv,
            envp, NULL, 0, 1000, SYS_PROCESS_SPAWN_STACK_SIZE_1M);
   }

#if defined(HAVE_PS3_USB_DRIVES) && !defined(IS_SALAMANDER)
   /* Back only if the spawn failed */
   ps3_usb_drives_scan();
#endif
   return ret;
}

static void frontend_ps3_exec(const char *path, bool should_load_game)
{
#ifndef IS_SALAMANDER
#ifdef HAVE_NETWORKING
   const char *arg_data[NETPLAY_FORK_MAX_ARGS];
#else
   const char *arg_data[3];
#endif
   char game_path[PATH_MAX_LENGTH];
   bool verbosity = verbosity_is_enabled();

   verbosity_enable();
#else
   const char *arg_data[1];
#endif

   arg_data[0] = NULL;

#ifndef IS_SALAMANDER
   if (should_load_game)
   {
      const char *content = path_get(RARCH_PATH_CONTENT);

#ifdef HAVE_NETWORKING
      if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_GET_FORK_ARGS,
            (void*)arg_data))
#endif
      if (content && *content)
      {
         strlcpy(game_path, content, sizeof(game_path));
         arg_data[0] = game_path;
#if defined(__PSL1GHT__) && defined(HAVE_MULTIMAN)
         /* Tell the next core who started the session */
         arg_data[1] = multiman_detected
               ? MULTIMAN_SELF_FILE : PS3_RELAUNCH_ARG;
         arg_data[2] = NULL;
#else
         arg_data[1] = NULL;
#endif
      }
   }
#endif

   frontend_ps3_exec_exitspawn(path, arg_data[0] ? arg_data : NULL, NULL);

#ifndef __PSL1GHT__
   sceNpTerm();
#endif
   sys_net_finalize_network();
   cellSysmoduleUnloadModule(CELL_SYSMODULE_SYSUTIL_NP);
   cellSysmoduleUnloadModule(CELL_SYSMODULE_NET);

#ifndef IS_SALAMANDER
   if (verbosity)
      verbosity_enable();
   else
      verbosity_disable();
#endif
}

static void frontend_ps3_exitspawn(char *s, size_t len, char *args)
{
#ifdef HAVE_RARCH_EXEC
   bool should_load_game = false;

#ifndef IS_SALAMANDER
   bool original_verbose = verbosity_is_enabled();

   verbosity_enable();

   if (ps3_fork_mode == FRONTEND_FORK_NONE)
   {
      frontend_ctx_driver_t *frontend = frontend_get_ptr();

#if defined(__PSL1GHT__) && defined(HAVE_MULTIMAN)
#ifdef HAVE_CRT_TOOLSET
      if (retrorsx_crt_requested
            && retro_atomic_load_acquire_int(&ps3_sysutil_exit_state)
               == PS3_SYSUTIL_EXIT_NONE)
         frontend_ps3_exec(CRT_TOOLSET_SELF, false);
#endif
      /* Quit back to multiMAN when it started us. Not when the PS
       * button's Quit asked for the XMB. Returns only if the spawn
       * failed; then quit as usual. */
      if (     multiman_detected
#ifdef HAVE_SYSUTILS
            && retro_atomic_load_acquire_int(&ps3_sysutil_exit_state)
               == PS3_SYSUTIL_EXIT_NONE
#endif
            && path_is_valid(MULTIMAN_SELF_FILE))
      {
         RARCH_LOG("[PS3] Returning to multiMAN.\n");
         frontend_ps3_exec(MULTIMAN_SELF_FILE, false);
      }
#endif

      if (frontend)
         frontend->shutdown = frontend_ps3_shutdown;
      return;
   }

   switch (ps3_fork_mode)
   {
      case FRONTEND_FORK_CORE_WITH_ARGS:
         should_load_game = true;
         break;
      case FRONTEND_FORK_NONE:
      default:
         break;
   }
#endif

   frontend_ps3_exec(s, should_load_game);

#ifdef IS_SALAMANDER
#ifndef __PSL1GHT__
   cellSysmoduleUnloadModule(CELL_SYSMODULE_SYSUTIL_GAME);
#endif
   cellSysmoduleLoadModule(CELL_SYSMODULE_FS);
   cellSysmoduleLoadModule(CELL_SYSMODULE_IO);
#endif

#ifndef IS_SALAMANDER
   if (original_verbose)
      verbosity_enable();
   else
      verbosity_disable();
#endif
#endif
}

enum frontend_architecture frontend_ps3_get_arch(void)
{
   return FRONTEND_ARCH_PPC;
}

static int frontend_ps3_parse_drive_list(void *data, bool load_content)
{
#ifndef IS_SALAMANDER
   file_list_t *list = (file_list_t*)data;
   enum msg_hash_enums enum_idx = load_content ?
      MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR :
      MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;

   menu_entries_append(list,
         "/app_home/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_hdd0/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_hdd1/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_bdvd/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/host_root/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb000/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb001/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb002/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb003/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb004/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb005/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
   menu_entries_append(list,
         "/dev_usb006/",
         msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);
#ifdef HAVE_PS3_USB_DRIVES
   {
      /* NTFS and exFAT drives, with the ones plugged in since the last
       * look */
      struct ps3_usb_drive drives[PS3_USB_DRIVES_MAX];
      size_t i, n;
      ps3_usb_drives_scan();
      n = ps3_usb_drives_list(drives, PS3_USB_DRIVES_MAX);
      for (i = 0; i < n; i++)
         menu_entries_append(list,
               drives[i].root,
               msg_hash_to_str(MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR),
               enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
#endif
#endif

   return 0;
}

static void frontend_ps3_process_args(int *argc, char *argv[])
{
#ifndef IS_SALAMANDER
   /* A big hack: sometimes Salamander doesn't save the new core
    * it loads on first boot, so we make sure
    * active core path is set here. */

   if (*ps3_self_path)
      path_set(RARCH_PATH_CORE, ps3_self_path);
   else if (*argc >= 1 && argv && argv[0])
   {
      char path[PATH_MAX_LENGTH] = {0};
      strlcpy(path, argv[0], sizeof(path));
      if (path_is_valid(path))
         path_set(RARCH_PATH_CORE, path);
   }
#endif
}

frontend_ctx_driver_t frontend_ctx_ps3 = {
   frontend_ps3_get_env,
   frontend_ps3_init,
   frontend_ps3_deinit,
   frontend_ps3_exitspawn,
   frontend_ps3_process_args,
   frontend_ps3_exec,
#ifdef IS_SALAMANDER
   NULL,
#else
   frontend_ps3_set_fork,
#endif
   NULL,                         /* shutdown */
   NULL,                         /* get_name */
   NULL,                         /* get_os */
   NULL,                         /* load_content */
   frontend_ps3_get_arch,        /* get_architecture */
   NULL,                         /* get_powerstate */
   frontend_ps3_parse_drive_list,/* parse_drive_list */
   NULL,                         /* install_signal_handler */
   NULL,                         /* get_sighandler_state */
   NULL,                         /* set_sighandler_state */
   NULL,                         /* destroy_sighandler_state */
   NULL,                         /* attach_console */
   NULL,                         /* detach_console */
   NULL,                         /* get_lakka_version */
   NULL,                         /* set_screen_brightness */
   NULL,                         /* set_sustained_performance_mode */
   NULL,                         /* get_cpu_model_name */
   NULL,                         /* get_user_language */
   NULL,                         /* is_narrator_running */
   NULL,                         /* accessibility_speak */
   NULL,                         /* set_gamemode */
   NULL, /* get_display_type */
   "ps3",                        /* ident */
   NULL                          /* get_video_driver */
};
