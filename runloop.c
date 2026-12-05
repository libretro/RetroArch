/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2021 - Daniel De Matteis
 *  Copyright (C) 2012-2015 - Michael Lelli
 *  Copyright (C) 2014-2017 - Jean-Andr� Santoni
 *  Copyright (C) 2016-2019 - Brad Parker
 *  Copyright (C) 2016-2019 - Andr�s Su�rez (input mapper code)
 *  Copyright (C) 2016-2017 - Gregor Richards (network code)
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

#include <memory/mem_stats.h>
#include <memory/memdesc.h>
#include "input/input_driver.h"
#ifdef HAVE_OPENXR
#include "input/common/input_openxr.h"
#endif
#ifdef _WIN32
#ifdef _XBOX
#include <xtl.h>
#else
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#if defined(DEBUG) && defined(HAVE_DRMINGW)
#include "exchndl.h"
#endif
#endif

#if defined(DINGUX)
#include <sys/types.h>
#include <unistd.h>
#endif

#if (defined(__linux__) || defined(__unix__) || defined(DINGUX)) && !defined(__EMSCRIPTEN__)
#include <signal.h>
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include <objbase.h>
#include <process.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <locale.h>

#include <boolean.h>
#include <clamping.h>
#include <string/stdstring.h>
#include <dynamic/dylib.h>
#include <file/config_file.h>
#include <memalign.h>
#include <retro_math.h>
#include <retro_timers.h>
#include <encodings/crc32.h>
#include <encodings/utf.h>

#include <libretro.h>
#ifdef HAVE_RMP4
#include <formats/rh264.h>
#endif
#ifdef HAVE_VULKAN
#include <libretro_vulkan.h>
#endif

#define VFS_FRONTEND
#include <vfs/vfs_implementation.h>

#include <features/features_cpu.h>

#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <compat/getopt.h>
#include <compat/posix_string.h>
#include <streams/file_stream.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <retro_assert.h>
#include <queues/message_queue.h>
#include <lists/dir_list.h>
#include <time/rtime.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#ifdef __EMSCRIPTEN__
#include "frontend/drivers/platform_emscripten.h"
#endif

#ifdef HAVE_LIBNX
#include <switch.h>
#include "os/libnx/switch_performance_profiles.h"
#endif

#if defined(ANDROID)
#include "os/android/play_feature_delivery.h"
#include "frontend/drivers/platform_unix.h"
#include "input/drivers/android_input.h"
#endif

/* Android publishes the device's GLES level as a system property;
 * SET_HW_RENDER grants GLES versions against it. */
#if defined(ANDROID) && !defined(RUNLOOP_GLES_VERSION_PROPERTY)
#define RUNLOOP_GLES_VERSION_PROPERTY
#endif
#ifdef RUNLOOP_GLES_VERSION_PROPERTY
#include <sys/system_properties.h>
#endif

#if defined(ANDROID) && defined(HAVE_SAF)
bool android_get_vfs_authorized_locations(
      struct retro_vfs_authorized_locations *locations);
#endif

#ifdef HAVE_PRESENCE
#include "network/presence.h"
#endif
#ifdef HAVE_DISCORD
#include "network/discord.h"
#endif

#include "config.def.h"

#include "runtime_file.h"
#include "runloop.h"
#include "core_instance.h"
#include "core_session.h"
#include "gfx/video_session_hw.h"
#include "core_session_bus.h"
#include "calendar_time.h"
#include "nfc/nfc_reader.h"
#include "camera/camera_driver.h"
#include "location_driver.h"
#include "record/record_driver.h"
#ifdef HAVE_PYROWAVE
#include "record/record_pyrowave_receiver.h"
#include "record/drivers/record_pyrowave.h"
#endif
#include "msg_hash_lbl_str.h"

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#ifdef HAVE_NETWORKING
#include <net/net_compat.h>
#include <net/net_socket.h>
#endif

#include <audio/audio_resampler.h>

#include "audio/audio_driver.h"
#include "gfx/gfx_animation.h"
#include "gfx/gfx_display.h"
#include "gfx/gfx_thumbnail.h"
#include "gfx/video_filter.h"
#include "gfx/video_screen_images.h"

#include "input/input_osk.h"

#ifdef HAVE_RUNAHEAD
#include "runahead.h"
#endif

#ifdef HAVE_MENU
#include "menu/menu_cbs.h"
#include "menu/menu_driver.h"
#include "menu/menu_input.h"
#include "menu/menu_setting.h"
#include "menu/menu_timedate.h"
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
#include "menu/menu_shader.h"
#endif

#ifdef HAVE_GFX_WIDGETS
#include "gfx/gfx_widgets.h"
#endif

#include "input/input_keymaps.h"
#include "input/input_remapping.h"

#ifdef HAVE_MICROPHONE
#include "audio/microphone_driver.h"
#endif

#ifdef HAVE_CHEEVOS
#include "cheevos/cheevos.h"
#include "cheevos/cheevos_menu.h"
#endif

#ifdef HAVE_NETWORKING
#include "network/netplay/netplay.h"
#include "network/netplay/netplay_private.h"
#ifdef HAVE_WIFI
#include "network/wifi_driver.h"
#endif
#endif

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "autosave.h"
#include "command.h"
#include "config.features.h"
#include "cores/internal_cores.h"
#include "content.h"
#include "core_info.h"
#include "dynamic.h"
#include "defaults.h"
#include "playlist.h"
#include "msg_hash.h"
#include "paths.h"
#include "save_items.h"
#include "file_path_special.h"
#include "save_backups.h"
#include "save_find.h"
#include "ui/ui_companion_driver.h"
#include "verbosity.h"

#include "frontend/frontend_driver.h"
#ifdef HAVE_THREADS
#include "gfx/video_thread_wrapper.h"
#endif
#include "gfx/video_display_server.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include "gfx/video_upscaler.h"
#endif
#ifdef HAVE_MODELINE
#include "gfx/video_crt_switch.h"
#endif
#ifdef HAVE_BLUETOOTH
#include "bluetooth/bluetooth_driver.h"
#endif
#include "os/lakka/cpufreq/cpufreq.h"
#include "led/led_driver.h"
#include "midi_driver.h"
#include "location_driver.h"
#include "core.h"
#include "configuration.h"
#include "list_special.h"
#include "core_option_manager.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "core_load_check.h"
#include "core_trust_runtime.h"
#endif
#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#endif
#ifdef HAVE_REWIND
#include "state_manager.h"
#endif
#include "tasks/task_content.h"
#include "tasks/task_file_transfer.h"
#include "tasks/task_powerstate.h"
#include "tasks/tasks_internal.h"
#include "performance_counters.h"

#include "version.h"
#include "version_git.h"

#include "retroarch.h"

#include "accessibility.h"

#if defined(HAVE_SDL) || defined(HAVE_SDL2) || defined(HAVE_SDL_DINGUX)
#include "SDL.h"
#endif

#ifdef HAVE_LAKKA
#include "os/lakka/lakka.h"
#endif

#if TARGET_OS_IPHONE
#include "JITSupport.h"
#define EXEC_MEM_MAX_ALLOCS 64
static struct
{
   void    *rx;
   void    *rw;
   size_t   size;
   unsigned mode;
   unsigned slot;
} exec_mem_ledger[EXEC_MEM_MAX_ALLOCS];
static unsigned exec_mem_ledger_count = 0;

static void exec_mem_ledger_add(unsigned slot, void *rx, void *rw,
      size_t size, unsigned mode)
{
   if (exec_mem_ledger_count < EXEC_MEM_MAX_ALLOCS)
   {
      exec_mem_ledger[exec_mem_ledger_count].rx   = rx;
      exec_mem_ledger[exec_mem_ledger_count].rw   = rw;
      exec_mem_ledger[exec_mem_ledger_count].size = size;
      exec_mem_ledger[exec_mem_ledger_count].mode = mode;
      exec_mem_ledger[exec_mem_ledger_count].slot = slot;
      exec_mem_ledger_count++;
   }
}

/* Either mapping identifies the block: a core juggling both does not always
 * know which one it is holding, and we are the side with the table. */
static bool exec_mem_ledger_remove(void *ptr)
{
   for (unsigned i = 0; i < exec_mem_ledger_count; i++)
   {
      if (exec_mem_ledger[i].rx == ptr || exec_mem_ledger[i].rw == ptr)
      {
         exec_mem_free(exec_mem_ledger[i].rx, exec_mem_ledger[i].rw,
                       exec_mem_ledger[i].size,
                       exec_mem_ledger[i].mode == RETRO_EXEC_MEM_MODE_DUAL_MAP);
         exec_mem_ledger[i] = exec_mem_ledger[--exec_mem_ledger_count];
         return true;
      }
   }
   return false;
}

static void exec_mem_ledger_free_slot(unsigned slot)
{
   unsigned i = 0;
   while (i < exec_mem_ledger_count)
   {
      if (exec_mem_ledger[i].slot != slot)
      {
         i++;
         continue;
      }
      exec_mem_free(exec_mem_ledger[i].rx, exec_mem_ledger[i].rw,
                    exec_mem_ledger[i].size,
                    exec_mem_ledger[i].mode == RETRO_EXEC_MEM_MODE_DUAL_MAP);
      exec_mem_ledger[i] = exec_mem_ledger[--exec_mem_ledger_count];
   }
}

static void exec_mem_ledger_free_all(void)
{
   for (unsigned i = 0; i < exec_mem_ledger_count; i++)
      exec_mem_free(exec_mem_ledger[i].rx, exec_mem_ledger[i].rw,
                    exec_mem_ledger[i].size,
                    exec_mem_ledger[i].mode == RETRO_EXEC_MEM_MODE_DUAL_MAP);
   exec_mem_ledger_count = 0;
   exec_mem_pool_reset();
}
#endif

#if HAVE_GAME_AI
#include "ai/game_ai.h"

/* Context for the cached_frame_read callback that dispatches into
 * game_ai_think.  Lets the per-frame GameAI processing pull from
 * the cached frame through the lifetime-safe API instead of
 * touching frame_cache_data directly. */
struct game_ai_think_ctx
{
   bool                    override_p1;
   bool                    override_p2;
   bool                    show_debug;
   enum retro_pixel_format pix_fmt;
};

static void runloop_game_ai_think_cb(void *userdata,
      const void *data,
      unsigned dims, size_t pitch)
{
   struct game_ai_think_ctx *ctx = (struct game_ai_think_ctx*)userdata;
   if (!ctx)
      return;
   game_ai_think(
         ctx->override_p1,
         ctx->override_p2,
         ctx->show_debug,
         data,
         VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), pitch,
         ctx->pix_fmt);
}
#endif

#define SHADER_FILE_WATCH_DELAY_MSEC 500

#define QUIT_DELAY_USEC 3 * 1000000 /* 3 seconds */

#ifdef HAVE_COMPRESSION
#define DEFAULT_EXT "zip"
#else
#define DEFAULT_EXT ""
#endif

#ifdef HAVE_DYNAMIC
#define SYMBOL(x) do { \
   function_t func = dylib_proc(lib_handle_local, #x); \
   memcpy(&inst->x, &func, sizeof(func)); \
   if (!inst->x) { RARCH_ERR("Failed to load symbol: \"%s\"\n", #x); retroarch_fail(1, "runloop_init_libretro_symbols()"); } \
} while (0)
#else
#define SYMBOL(x) inst->x = x
#endif

#define SYMBOL_DUMMY(x) inst->x = libretro_dummy_##x

#ifdef HAVE_FFMPEG_CORE
#define SYMBOL_FFMPEG(x) inst->x = libretro_ffmpeg_##x
#endif

#ifdef HAVE_MPV
#define SYMBOL_MPV(x) inst->x = libretro_mpv_##x
#endif

#ifdef HAVE_WEBMPLAYER
#define SYMBOL_MEDIA(x) inst->x = libretro_media_##x
#endif

#ifdef HAVE_IMAGEVIEWER
#define SYMBOL_IMAGEVIEWER(x) inst->x = libretro_imageviewer_##x
#endif

#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
#define SYMBOL_NETRETROPAD(x) inst->x = libretro_netretropad_##x
#endif

#if defined(HAVE_VIDEOPROCESSOR)
#define SYMBOL_VIDEOPROCESSOR(x) inst->x = libretro_videoprocessor_##x
#endif

#define CORE_SYMBOLS(x) \
            x(retro_init); \
            x(retro_deinit); \
            x(retro_api_version); \
            x(retro_get_system_info); \
            x(retro_get_system_av_info); \
            x(retro_set_environment); \
            x(retro_set_video_refresh); \
            x(retro_set_audio_sample); \
            x(retro_set_audio_sample_batch); \
            x(retro_set_input_poll); \
            x(retro_set_input_state); \
            x(retro_set_controller_port_device); \
            x(retro_reset); \
            x(retro_run); \
            x(retro_serialize_size); \
            x(retro_serialize); \
            x(retro_unserialize); \
            x(retro_cheat_reset); \
            x(retro_cheat_set); \
            x(retro_load_game); \
            x(retro_load_game_special); \
            x(retro_unload_game); \
            x(retro_get_region); \
            x(retro_get_memory_data); \
            x(retro_get_memory_size);

#ifdef _WIN32
#define PERF_LOG_FMT "[PERF] Avg (%s): %I64u ticks, %I64u runs.\n"
#else
#define PERF_LOG_FMT "[PERF] Avg (%s): %llu ticks, %llu runs.\n"
#endif

static runloop_state_t runloop_state;
/* What the memory map's generation is set from: counts on across every
 * map and every core, so no two maps ever share a generation */
static unsigned runloop_mmap_generation;
#ifdef HAVE_NETWORKING
/* RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED is set for this content by the
 * netplay block of runloop_path_set_redirect(), not by --sram-mode. */
static bool runloop_netplay_saves_off = false;
#endif
/* This content's saves go to .netplay, also once the link is lost */
static bool runloop_netplay_dir = false;
/* How this content's save and state roots were found
 * (runloop_path_set_redirect), and whether that turned saves off. */
static enum runloop_save_root runloop_save_roots[2];
static bool runloop_save_folder_off = false;
/* Seed the recovery CRC at the next frame */
static bool runloop_save_folder_seed = false;
/* The main config file's folder, as last loaded */
static char runloop_save_config_dir[PATH_MAX_LENGTH];
/* The content's folders inside its archive ("" if none), which its
 * kept name and the old-folder lookup use: never out of the archive's
 * folder (runloop_content_archive_dir()) */
static char runloop_archive_dir[DIR_MAX_LENGTH];
/* As they are in the archive when they climb out, else "" */
static char runloop_archive_outside[DIR_MAX_LENGTH];
/* Kept in its name instead: its saves would be another game's
 * without them */
static bool runloop_archive_kept = false;
/* Whether they would was not known: a listing failed */
static bool runloop_archive_unlisted = false;
#ifdef HAVE_THREADS
/* The worker inside core_get_memory(), 0 for none */
static retro_atomic_size_t runloop_asking_worker;
#endif

/* What a content's saves are named after: the running content's are the
 * ones above, a session's consoles 1+ have their own. */
struct runloop_save_name
{
   const char *content;
   /* Without its extension */
   const char *basename;
   const char *archive_dir;
   const char *archive_outside;
   bool archive_kept;
   bool archive_unlisted;
};

/* Defined here, before its first user: the SET_MESSAGE_EXT STATUS
 * path in the environment callback defers through this machinery,
 * and it sits far above the message-queue code where the rest of
 * the deferral lives. */
struct runloop_deferred_msg
{
   mpsc_stack_node_t link; /* first: the stack's, from push to drain */
   char *title;
   size_t len;
   unsigned prio;
   unsigned duration;
   enum message_queue_icon icon;
   enum message_queue_category category;
   bool flush;
   /* A deferred RETRO_MESSAGE_TYPE_STATUS: drained into
    * core_status_msg under its priority-overwrite rule rather than
    * pushed onto the message queue. Raised only by a core calling
    * SET_MESSAGE_EXT off the main thread, which the libretro API
    * does not allow but rogue cores do. */
   bool core_status;
};

static void runloop_core_status_copy(runloop_core_status_msg_t *status,
      const char *text)
{
   size_t len = strlcpy(status->str, text, sizeof(status->str));
   status->len = (uint8_t)(len < sizeof(status->str)
         ? len : sizeof(status->str) - 1);
}

#ifdef HAVE_THREADS
/* Worker buffers may be gone by the next frame. Keep both strings
 * with the node so draining or discarding it takes one free. */
static void runloop_defer_msg(runloop_state_t *runloop_st,
      const char *msg, size_t len, unsigned prio, unsigned duration,
      bool flush, const char *title, enum message_queue_icon icon,
      enum message_queue_category category, bool core_status)
{
   struct runloop_deferred_msg *node;
   size_t msg_size   = strlen(msg) + 1;
   size_t title_size = title ? strlen(title) + 1 : 0;

   if (msg_size > SIZE_MAX - sizeof(*node) ||
       title_size > SIZE_MAX - sizeof(*node) - msg_size)
      return;

   node = (struct runloop_deferred_msg*)
         malloc(sizeof(*node) + msg_size + title_size);
   if (!node)
      return;

   memcpy(node + 1, msg, msg_size);
   node->title = title ? (char*)(node + 1) + msg_size : NULL;
   if (title)
      memcpy(node->title, title, title_size);

   node->core_status = core_status;
   node->len         = len;
   node->prio        = prio;
   node->duration    = duration;
   node->icon        = icon;
   node->category    = category;
   node->flush       = flush;
   mpsc_stack_push(&runloop_st->msg_queue_deferred, &node->link);
}

/* True when the caller is not the thread the message queue belongs
 * to; such a caller hands its message to the deferral stack and the
 * main thread replays it at the top of the next iterate. */
static bool runloop_msg_queue_off_main(runloop_state_t *runloop_st)
{
   return    runloop_st->msg_queue_main_id
          && sthread_get_current_thread_id()
                != runloop_st->msg_queue_main_id;
}

/* The caller is that worker, in the core's own retro_get_memory_*() */
static bool runloop_in_worker_ask(runloop_state_t *runloop_st)
{
   return   runloop_msg_queue_off_main(runloop_st)
         && retro_atomic_load_acquire_size(&runloop_asking_worker)
               == (size_t)sthread_get_current_thread_id();
}
#endif


/* GLOBAL POINTER GETTERS */
runloop_state_t *runloop_state_get_ptr(void)
{
   return &runloop_state;
}

void runloop_frame_work_set(unsigned bit, bool on)
{
   if (on)
      runloop_state.frame_work |=  bit;
   else
      runloop_state.frame_work &= ~bit;
}

bool runloop_is_content_closing(void)
{
   return runloop_state.content_closing;
}

bool runloop_is_content_switching(void)
{
   return runloop_state.content_switching;
}

bool state_manager_frame_is_reversed(void)
{
#ifdef HAVE_REWIND
   /* Acquire on the atomic mirror, not the flags word: callers
    * include the video thread's FrameDirection reads and the task
    * worker, while check_rewind writes on main. */
   return retro_atomic_load_acquire_int(
         &runloop_state.rewind_st.frame_reversed_atomic) != 0;
#else
   return false;
#endif
}

content_state_t *content_state_get_ptr(void)
{
   return &runloop_state.content_st;
}

/* Get the current subsystem rom id */
unsigned content_get_subsystem_rom_id(void)
{
   return runloop_state.content_st.pending_subsystem_rom_id;
}

/* Get the current subsystem */
int content_get_subsystem(void)
{
   return runloop_state.content_st.pending_subsystem_id;
}

struct retro_perf_counter **retro_get_perf_counter_libretro(void)
{
   return runloop_state.perf_counters_libretro;
}

unsigned retro_get_perf_count_libretro(void)
{
   return runloop_state.perf_ptr_libretro;
}

static void runloop_perf_register_inst(unsigned slot,
      struct retro_perf_counter *perf)
{
   unsigned ptr = runloop_state.perf_ptr_libretro;

   CORE_INSTANCE_PROBE("perf_register", perf, slot);

   if (perf->registered || ptr >= MAX_COUNTERS)
      return;
   runloop_state.perf_counters_libretro[ptr] = perf;
   runloop_state.perf_slot_libretro[ptr]     = (uint8_t)slot;
   runloop_state.perf_ptr_libretro           = ptr + 1;
   perf->registered                          = true;
}

void runloop_performance_counter_register(struct retro_perf_counter *perf)
{
   runloop_perf_register_inst(CORE_INSTANCE_MAIN_SLOT, perf);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static void runloop_performance_counter_register_shadow(
      struct retro_perf_counter *perf)
{
   runloop_perf_register_inst(CORE_INSTANCE_SHADOW_SLOT, perf);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define RUNLOOP_PERFORMANCE_COUNTER_REGISTER_CONSOLE(k) \
static void runloop_performance_counter_register_console##k( \
      struct retro_perf_counter *perf) \
{ \
   runloop_perf_register_inst(CORE_INSTANCE_CONSOLE_SLOT(k), perf); \
}
CORE_INSTANCE_FOR_CONSOLES(RUNLOOP_PERFORMANCE_COUNTER_REGISTER_CONSOLE)
#endif

static const retro_perf_register_t
   runloop_perf_register_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(runloop_performance_counter_register,
         runloop_performance_counter_register_shadow);

void runloop_log_counters(
      struct retro_perf_counter **counters, unsigned num)
{
   unsigned i;
   for (i = 0; i < num; i++)
   {
      const struct retro_perf_counter *c = counters[i];
      if (c->call_cnt)
         RARCH_LOG(PERF_LOG_FMT,
               c->ident,
               (uint64_t)c->total / (uint64_t)c->call_cnt,
               (uint64_t)c->call_cnt);
   }
}

static void runloop_perf_log(void)
{
   if (!runloop_state.perfcnt_enable)
      return;

   RARCH_LOG("[PERF] Performance counters (libretro):\n");
   runloop_log_counters(runloop_state.perf_counters_libretro,
         runloop_state.perf_ptr_libretro);
}

void runloop_instance_release(unsigned slot)
{
   runloop_state_t *runloop_st = &runloop_state;
   unsigned num                = runloop_st->perf_ptr_libretro;
   unsigned kept               = 0;
   unsigned i;

   for (i = 0; i < num; i++)
   {
      if (runloop_st->perf_slot_libretro[i] == slot)
         continue;
      runloop_st->perf_counters_libretro[kept] =
         runloop_st->perf_counters_libretro[i];
      runloop_st->perf_slot_libretro[kept]     =
         runloop_st->perf_slot_libretro[i];
      kept++;
   }
   /* a menu list made before still indexes these */
   for (i = kept; i < num; i++)
      runloop_st->perf_counters_libretro[i] = NULL;
   runloop_st->perf_ptr_libretro = kept;
#ifdef HAVE_MENU
   /* Performance Counters entries carry their index: rebuild them */
   if (kept != num)
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                     |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif
#if TARGET_OS_IPHONE
   exec_mem_ledger_free_slot(slot);
#endif
}

/* ---- what a core reports of itself before it is loaded ----
 *
 * libretro_get_system_info() answers for a core that is not running
 * - its name, extensions, whether it takes a path, whether it runs
 * without content, which extensions it overrides - by opening the
 * library, asking, and closing it again: the system loader's whole
 * work, for a handful of values.  The answers are the binary's own,
 * so they are kept, keyed by the core file's size and modification
 * time, and a core is opened only when its file is new or has
 * changed.  The record persists next to the core info cache.
 *
 * A core that declares subsystems is always opened: its declaration
 * is a table of its own, which the probe copies out in full. */

/* Extension lists sized like the system info strings */
#define CORE_PROBE_EXTS_SIZE 256

enum core_probe_flags
{
   CORE_PROBE_FLAG_NEED_FULLPATH  = (1 << 0),
   CORE_PROBE_FLAG_BLOCK_EXTRACT  = (1 << 1),
   CORE_PROBE_FLAG_NO_GAME        = (1 << 2),
   /* Declared subsystems: never answered from the record */
   CORE_PROBE_FLAG_SUBSYSTEMS     = (1 << 3),
   /* The override lists overflowed, so they are not known */
   CORE_PROBE_FLAG_OVERRIDES_CUT  = (1 << 4),
   /* size and mtime were read: the record may be served and kept */
   CORE_PROBE_FLAG_STAMPED        = (1 << 5)
};

typedef struct core_probe
{
   int64_t size;
   int64_t mtime;
   char   *path;
   char    library_name[NAME_MAX_LENGTH];
   char    library_version[64];
   char    valid_extensions[CORE_PROBE_EXTS_SIZE];
   /* Extensions the core's content info overrides declare to take a
    * path, and those declared to be read into memory, '|' separated;
    * an extension in neither follows need_fullpath */
   char    fullpath_exts[CORE_PROBE_EXTS_SIZE];
   char    memory_exts[CORE_PROBE_EXTS_SIZE];
   uint8_t flags;
} core_probe_t;

/* Filled by runloop_environ_cb_get_system_info() while a probe runs */
static core_probe_t *core_probe_capture = NULL;

static bool core_probe_ext_listed(const char *list, const char *ext,
      size_t ext_len)
{
   const char *p = list;
   while (*p)
   {
      const char *end = p;
      while (*end && *end != '|')
         end++;
      if ((size_t)(end - p) == ext_len)
      {
         size_t i;
         for (i = 0; i < ext_len; i++)
            if (tolower((unsigned char)p[i]) != tolower((unsigned char)ext[i]))
               break;
         if (i == ext_len)
            return true;
      }
      p = *end ? end + 1 : end;
   }
   return false;
}

/* Records a content info override declaration the way
 * content_file_override_set() reads it: an extension's first
 * declaration is the one that counts. */
static void core_probe_capture_overrides(core_probe_t *probe,
      const struct retro_system_content_info_override *overrides)
{
   size_t i;
   for (i = 0; overrides[i].extensions; i++)
   {
      const char *ptr = overrides[i].extensions;
      char *dst       = overrides[i].need_fullpath
         ? probe->fullpath_exts : probe->memory_exts;
      while (*ptr)
      {
         const char *delim = ptr;
         size_t _len, dst_len;
         while (*delim && *delim != '|')
            delim++;
         _len = (size_t)(delim - ptr);
         if (     _len
               && !core_probe_ext_listed(probe->fullpath_exts, ptr, _len)
               && !core_probe_ext_listed(probe->memory_exts, ptr, _len))
         {
            dst_len = strlen(dst);
            if (dst_len + (dst_len ? 1 : 0) + _len >= CORE_PROBE_EXTS_SIZE)
               probe->flags |= CORE_PROBE_FLAG_OVERRIDES_CUT;
            else
            {
               if (dst_len)
                  dst[dst_len++] = '|';
               memcpy(dst + dst_len, ptr, _len);
               dst[dst_len + _len] = '\0';
            }
         }
         ptr = *delim ? delim + 1 : delim;
      }
   }
}

static bool runloop_environ_cb_get_system_info(unsigned cmd, void *data)
{
   runloop_state_t *runloop_st    = &runloop_state;
   rarch_system_info_t *sys_info  = &runloop_st->system;

   switch (cmd)
   {
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
         *runloop_st->load_no_content_hook = *(const bool*)data;
         break;
      case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
      {
         size_t i, j, size;
         const struct retro_subsystem_info *info =
            (const struct retro_subsystem_info*)data;
         unsigned log_level      = config_get_ptr()->uints.libretro_log_level;
         bool do_debug_log       = (log_level == RETRO_LOG_DEBUG);

         runloop_st->subsystem_current_count = 0;
         if (core_probe_capture)
            core_probe_capture->flags |= CORE_PROBE_FLAG_SUBSYSTEMS;

         RARCH_LOG("[Environ] SET_SUBSYSTEM_INFO.\n");

         for (i = 0; info[i].ident; i++)
         {
            if (!do_debug_log)
               continue;

            RARCH_DBG("Subsystem #%u \"%s\", Ident: \"%s\".\n",
                  info[i].id,
                  info[i].desc,
                  info[i].ident);

            for (j = 0; j < info[i].num_roms; j++)
            {
               RARCH_DBG("   \"%s\" (%s)\n",
                     info[i].roms[j].desc,
                     info[i].roms[j].required ? "required" : "optional");
            }
         }

         size = i;

         if (do_debug_log)
         {
            RARCH_DBG("Subsystems: %u.\n", size);
            if (size > SUBSYSTEM_MAX_SUBSYSTEMS)
               RARCH_WARN("Subsystems exceed subsystem max, clamping to %d.\n", SUBSYSTEM_MAX_SUBSYSTEMS);
         }

         if (sys_info)
         {
            for (i = 0; i < size && i < SUBSYSTEM_MAX_SUBSYSTEMS; i++)
            {
               struct retro_subsystem_info *subsys_info         = &runloop_st->subsystem_data[i];
               struct retro_subsystem_rom_info *subsys_rom_info = runloop_st->subsystem_data_roms[i];
               /* Nasty, but have to do it like this since
                * the pointers are const char *
                * (if we don't free them, we get a memory leak) */
               if ((subsys_info->desc && *subsys_info->desc))
                  free((char*)subsys_info->desc);
               if ((subsys_info->ident && *subsys_info->ident))
                  free((char*)subsys_info->ident);
               subsys_info->desc     = strdup(info[i].desc);
               subsys_info->ident    = strdup(info[i].ident);
               subsys_info->id       = info[i].id;
               subsys_info->num_roms = info[i].num_roms;

               if (do_debug_log)
                  if (subsys_info->num_roms > SUBSYSTEM_MAX_SUBSYSTEM_ROMS)
                     RARCH_WARN("Subsystems exceed subsystem max roms, clamping to %d\n", SUBSYSTEM_MAX_SUBSYSTEM_ROMS);

               for (j = 0; j < subsys_info->num_roms && j < SUBSYSTEM_MAX_SUBSYSTEM_ROMS; j++)
               {
                  /* Nasty, but have to do it like this since
                   * the pointers are const char *
                   * (if we don't free them, we get a memory leak) */
                  if ((subsys_rom_info[j].desc && *subsys_rom_info[j].desc))
                     free((char*)
                           subsys_rom_info[j].desc);
                  if ((
                           subsys_rom_info[j].valid_extensions && *subsys_rom_info[j].valid_extensions))
                     free((char*)
                           subsys_rom_info[j].valid_extensions);
                  subsys_rom_info[j].desc             =
                     strdup(info[i].roms[j].desc);
                  subsys_rom_info[j].valid_extensions =
                     strdup(info[i].roms[j].valid_extensions);
                  subsys_rom_info[j].required         =
                     info[i].roms[j].required;
                  subsys_rom_info[j].block_extract    =
                     info[i].roms[j].block_extract;
                  subsys_rom_info[j].need_fullpath    =
                     info[i].roms[j].need_fullpath;
               }

               subsys_info->roms = subsys_rom_info;
            }

            runloop_st->subsystem_current_count =
               size <= SUBSYSTEM_MAX_SUBSYSTEMS
               ? (unsigned)size
               : SUBSYSTEM_MAX_SUBSYSTEMS;
         }
         break;
      }
      case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
         if (core_probe_capture && data)
            core_probe_capture_overrides(core_probe_capture,
                  (const struct retro_system_content_info_override*)data);
         break;
      default:
         return false;
   }

   return true;
}


#ifdef HAVE_DYNAMIC
/**
 * libretro_get_environment_info:
 * @func                         : Function pointer for get_environment_info.
 * @load_no_content              : If true, core should be able to auto-start
 *                                 without any content loaded.
 *
 * Sets environment callback in order to get statically known
 * information from it.
 *
 * Fetched via environment callbacks instead of
 * retro_get_system_info(), as this info is part of extensions.
 *
 * Should only be called once right after core load to
 * avoid overwriting the "real" environ callback.
 *
 * For statically linked cores, pass retro_set_environment as argument.
 */
void libretro_get_environment_info(
      void (*func)(retro_environment_t),
      bool *load_no_content)
{
   runloop_state_t *runloop_st      = &runloop_state;

   runloop_st->load_no_content_hook = load_no_content;

   /* load_no_content gets set in this callback. */
   func(runloop_environ_cb_get_system_info);

   /* It's possible that we just set get_system_info callback
    * to the currently running core.
    *
    * Make sure we reset it to the actual environment callback.
    * Ignore any environment callbacks here in case we're running
    * on the non-current core. */
   runloop_st->flags |=  RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB;
   func(runloop_environment_cb);
   runloop_st->flags &= ~RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB;
}

/* No check: where there is no trust store or checks are off, or on a
 * worker whose core the main thread found none for. Any thread. */
dylib_t runloop_core_dylib_open(const char *path, bool quiet)
{
#if defined(ANDROID)
   /* Another app's intent can name the core.  The resolved path that
    * passed the check is the one opened, so no symlink on the way can
    * be swapped between the check and the open. */
   char real_path[PATH_MAX_LENGTH];
   if (!android_core_path_resolve(path, real_path, sizeof(real_path)))
   {
      if (!quiet)
         RARCH_ERR("[Core] Not loading \"%s\": not found in the app's own folders.\n",
               path);
      /* Leave no stale loader error for the failure path to print */
      dylib_error();
      return NULL;
   }
   return dylib_load(real_path);
#else
   return dylib_load(path);
#endif
}

/* Main thread: every core is opened here, once it is checked */
dylib_t runloop_core_dylib_load(const char *path, bool quiet)
{
#ifdef HAVE_CORE_LOAD_CHECK
   dylib_t lib = NULL;
#if defined(ANDROID)
   /* The check reads the real path the open uses */
   char real_path[PATH_MAX_LENGTH];
   if (!android_core_path_resolve(path, real_path, sizeof(real_path)))
      return runloop_core_dylib_open(path, quiet);
   path = real_path;
#endif
   switch (core_load_check_open(path, &lib))
   {
      case CORE_LOAD_GATE_OPENED:
         return lib;
      case CORE_LOAD_GATE_REFUSED:
         dylib_error();
         return NULL;
      case CORE_LOAD_GATE_OFF:
         break;
   }
#endif
   return runloop_core_dylib_open(path, quiet);
}

/* Whether the core path is resolved through symlinks before it is
 * opened (and saved to history) */
static bool load_dynamic_core_resolves_symlinks(void)
{
#if defined(ANDROID)
   /* Can't resolve symlinks when dealing with cores
    * installed via play feature delivery, because the
    * source files have non-standard file names (which
    * will not be recognised by regular core handling
    * routines) */
   return !play_feature_delivery_enabled();
#else
   return true;
#endif
}

#ifdef HAVE_CORE_LOAD_CHECK
/* With a trust store the preload stage is the core's check, with or
 * without a worker, and the open moves to a worker only from the file
 * the check passed. Any core path but a built-in core's: a playlist
 * Run sets no explicit core type, and only a refused open parks. */
static bool runloop_core_check_begin(void)
{
   const char *path = path_get(RARCH_PATH_CORE);
#if defined(ANDROID)
   char real_path[PATH_MAX_LENGTH];
#endif
   if (     !path || !*path
         || (     (runloop_state.flags & RUNLOOP_FLAG_HAS_SET_CORE)
               &&  runloop_state.explicit_current_core_type
                  != CORE_TYPE_PLAIN))
      return false;
   /* The path load_dynamic_core() opens, resolved the same way */
#ifdef _WIN32
   if (!core_load_verbatim_dot(path))
#endif
   {
      path_resolve_realpath(path_get_ptr(RARCH_PATH_CORE),
            path_get_realsize(RARCH_PATH_CORE),
            load_dynamic_core_resolves_symlinks());
   }
   path = path_get(RARCH_PATH_CORE);
#if defined(ANDROID)
   /* The check reads the real path, as the open does */
   if (!android_core_path_resolve(path, real_path, sizeof(real_path)))
      return false;
   path = real_path;
#endif
   return core_load_check_stage_begin(path);
}

static dylib_t runloop_core_check_take(const char *path)
{
#if defined(ANDROID)
   char real_path[PATH_MAX_LENGTH];
   if (android_core_path_resolve(path, real_path, sizeof(real_path)))
      return core_load_check_stage_take(real_path);
   core_load_check_stage_cancel();
   return NULL;
#else
   return core_load_check_stage_take(path);
#endif
}
#endif

/* ---- the core's library, opened ahead of the load ----
 *
 * Mapping a core and running its constructors is the system loader's
 * work, sized by the core (MAME and friends are hundreds of
 * megabytes), so a staged load opens it on the task worker while the
 * frame loop goes on, and the core stage takes the handle.  Only the
 * open moves: retro_init, the content read and retro_load_game stay on
 * the thread that will call retro_run.
 *
 * The open starts only once the previous core's handle is closed (the
 * load's close stage): dlopen of a path already loaded returns the
 * instance already there, so opening the new core before the old one
 * is released would hand back the old core's statics on a same-core
 * reload.  The slot is touched on the main thread (begin, take, the
 * callback); the worker touches only its own task state.  A generation
 * counter discards a result whose load was superseded by teardown. */
#if defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
typedef struct core_preload_handle
{
   char   *path;
   dylib_t lib;
   unsigned generation;
} core_preload_handle_t;

static char    *core_preload_slot_path = NULL;  /* what the slot holds */
static dylib_t  core_preload_slot_lib  = NULL;  /* NULL if it would not open */
static bool     core_preload_slot_done = false;
static bool     core_preload_pending   = false;
static unsigned core_preload_generation = 0;

static void core_preload_task_handler(retro_task_t *task)
{
   core_preload_handle_t *h = task ? (core_preload_handle_t*)task->state : NULL;
   /* The open: the one thing off the main thread */
   if (h && h->path)
      h->lib = runloop_core_dylib_open(h->path, true);
   if (task)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void core_preload_task_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *err)
{
   core_preload_handle_t *h = task ? (core_preload_handle_t*)task->state : NULL;
   (void)task_data; (void)user_data; (void)err;
   if (!h)
      return;
   core_preload_pending = false;
   /* Superseded while it was opening: the handle is nobody's now */
   if (h->generation != core_preload_generation)
   {
      if (h->lib)
         dylib_close(h->lib);
      h->lib = NULL;
      return;
   }
   core_preload_slot_lib  = h->lib;
   h->lib                 = NULL;
   core_preload_slot_done = true;   /* lib NULL here means it would not open */
}

static void core_preload_task_free(retro_task_t *task)
{
   core_preload_handle_t *h = task ? (core_preload_handle_t*)task->state : NULL;
   if (!h)
      return;
   if (h->lib)
      dylib_close(h->lib);
   if (h->path)
      free(h->path);
   free(h);
   task->state = NULL;
}

/* Main thread.  Drops an unconsumed handle and tells an in-flight open
 * to discard its result. */
static void core_preload_reset(void)
{
   if (core_preload_slot_lib)
   {
      dylib_close(core_preload_slot_lib);
      core_preload_slot_lib = NULL;
   }
   if (core_preload_slot_path)
   {
      free(core_preload_slot_path);
      core_preload_slot_path = NULL;
   }
   core_preload_slot_done = false;
   core_preload_generation++;   /* invalidate any open still running */
}

/* Main thread.  Hands over the opened handle when the slot holds one
 * for @path, else NULL - the caller opens it itself. */
static dylib_t core_preload_take(const char *path)
{
   dylib_t lib;
   if (     !core_preload_slot_done
         || !core_preload_slot_path
         || !string_is_equal(core_preload_slot_path, path ? path : ""))
      return NULL;
   lib                    = core_preload_slot_lib;
   core_preload_slot_lib  = NULL;
   core_preload_reset();
   return lib;
}

bool runloop_core_preload_begin(void)
{
   retro_task_t          *task = NULL;
   core_preload_handle_t *h    = NULL;
   const char            *path = path_get(RARCH_PATH_CORE);

#ifdef HAVE_CORE_LOAD_CHECK
   if (core_trust_runtime_active())
      return runloop_core_check_begin();
#endif

   /* Only a plain core named by the push, and only with a worker to
    * open it on: inline, the open would run on this thread at the next
    * check, which is the synchronous path. */
   if (     !path || !*path
         || !(runloop_state.flags & RUNLOOP_FLAG_HAS_SET_CORE)
         ||  runloop_state.explicit_current_core_type != CORE_TYPE_PLAIN
         || !task_queue_is_threaded()
         || core_preload_pending)
      return false;

   core_preload_reset();

   /* The path load_dynamic_core() will open: resolved the same way,
    * in place, so the core stage finds the handle under it */
   path_resolve_realpath(path_get_ptr(RARCH_PATH_CORE),
         path_get_realsize(RARCH_PATH_CORE),
         load_dynamic_core_resolves_symlinks());
   path = path_get(RARCH_PATH_CORE);

   if (     !(task = task_init())
         || !(h    = (core_preload_handle_t*)calloc(1, sizeof(*h))))
   {
      if (task)
         free(task);
      return false;
   }

   h->path                = strdup(path);
   h->generation          = core_preload_generation;
   core_preload_slot_path = strdup(path);
   task->handler          = core_preload_task_handler;
   task->state            = h;
   task->callback         = core_preload_task_cb;
   task->cleanup          = core_preload_task_free;
   task->flags           |= RETRO_TASK_FLG_MUTE;

   core_preload_pending   = true;
   task_queue_push(task);
   return true;
}

bool runloop_core_preload_ready(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   if (core_trust_runtime_active())
      return core_load_check_stage_ready();
#endif
   return !core_preload_pending;
}

void runloop_core_preload_cancel(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_stage_cancel();
#endif
   core_preload_reset();
}
#endif

static dylib_t load_dynamic_core(const char *path, char *s,
      size_t len)
{
   bool resolve_symlinks = load_dynamic_core_resolves_symlinks();

   /* Can't lookup symbols in itself on UWP */
#if !(defined(__WINRT__) || defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP)
   if (dylib_proc(NULL, "retro_init"))
   {
      /* Try to verify that -lretro was not linked in from other modules
       * since loading it dynamically and with -l will fail hard. */
      RARCH_ERR("Serious problem. RetroArch wants to load libretro cores"
            " dynamically, but it is already linked.\n");
      RARCH_ERR("This could happen if other modules RetroArch depends on "
            "link against libretro directly.\n");
      RARCH_ERR("Proceeding could cause a crash. Aborting ...\n");
      retroarch_fail(1, "load_dynamic_core()");
   }
#endif

   /* Need to use absolute path for this setting. It can be
    * saved to content history, and a relative path would
    * break in that scenario. */
#if defined(HAVE_CORE_LOAD_CHECK) && defined(_WIN32)
   /* As given: _wfullpath drops the '.' the check refuses */
   if (!core_trust_runtime_active() || !core_load_verbatim_dot(s))
#endif
      path_resolve_realpath(s, len, resolve_symlinks);
   {
      dylib_t lib = NULL;
#if defined(HAVE_DYNAMIC) && defined(HAVE_THREADS)
      lib = core_preload_take(path);
#endif
#ifdef HAVE_CORE_LOAD_CHECK
      if (!lib && core_trust_runtime_active())
         lib = runloop_core_check_take(path);
#endif
      if (!lib)
         lib = runloop_core_dylib_load(path, false);
#ifdef HAVE_CORE_LOAD_CHECK
      if (lib)
         core_load_check_loaded();
#endif
      return lib;
   }
}

/* @live is set when @path opened the library already loaded as the
 * current core: its retro_set_environment has been called and is not
 * called again mid-session, so what it declared is taken from the
 * running state instead. */
static dylib_t libretro_get_system_info_lib(const char *path,
      struct retro_system_info *sysinfo, bool *load_no_content,
      bool *live)
{
   dylib_t lib = runloop_core_dylib_load(path, false);
   void (*proc)(struct retro_system_info*);

   *live = false;
   if (!lib)
      return NULL;

   proc = (void (*)(struct retro_system_info*))
      dylib_proc(lib, "retro_get_system_info");

   if (!proc)
   {
      dylib_close(lib);
      return NULL;
   }

   proc(sysinfo);

   if (lib == runloop_state.lib_handle)
   {
      *live = true;
      if (load_no_content)
         *load_no_content = runloop_state.system.load_no_content;
   }
   else if (load_no_content)
   {
      void (*set_environ)(retro_environment_t);
      *load_no_content = false;
      set_environ = (void (*)(retro_environment_t))
         dylib_proc(lib, "retro_set_environment");

      if (set_environ)
         libretro_get_environment_info(set_environ, load_no_content);
   }

   return lib;
}
#endif

#if !(defined(HAVE_DYNAMIC) && defined(HAVE_THREADS))
/* No worker to open the library on: the core stage loads it (or links
 * it statically), so the preload stage has nothing to do but the
 * core's check */
bool runloop_core_preload_begin(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   if (core_trust_runtime_active())
      return runloop_core_check_begin();
#endif
   return false;
}

bool runloop_core_preload_ready(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   if (core_trust_runtime_active())
      return core_load_check_stage_ready();
#endif
   return true;
}

void runloop_core_preload_cancel(void)
{
#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_stage_cancel();
#endif
}
#endif

static void runloop_update_runtime_log(
      runloop_state_t *runloop_st,
      const char *dir_runtime_log,
      const char *dir_playlist,
      bool log_per_core)
{
   /* Initialise runtime log file */
   runtime_log_t *runtime_log   = runtime_log_init(
         runloop_st->runtime_content_path,
         runloop_st->runtime_core_path,
         dir_runtime_log,
         dir_playlist,
         log_per_core);

   if (!runtime_log)
      return;

   /* Add additional runtime */
   runtime_log_add_runtime_usec(runtime_log,
         runloop_st->core_runtime_usec);

   /* Update 'last played' entry */
   runtime_log_set_last_played_now(runtime_log);

   /* Update play count */
   runtime_log->play_count++;

   /* Update state slot, once the saves' load has set it */
   if (!(runloop_st->save_load_hold & SAVE_LOAD_HOLD_PENDING))
      runtime_log->state_slot = config_get_ptr()->ints.state_slot;

   /* Save runtime log file */
   runtime_log_save(runtime_log);

   /* Clean up */
   free(runtime_log);
}

/* Persist selection at suspend without counting the still-running
 * session: into each enabled log, as the exit writes them. */
void runloop_runtime_log_save_state_slot(runloop_state_t *runloop_st,
      settings_t *settings)
{
   unsigned i;
   /* None is set before the saves load */
   if (runloop_st->save_load_hold & SAVE_LOAD_HOLD_PENDING)
      return;
   for (i = 0; i < 2; i++)
   {
      runtime_log_t *runtime_log;
      if (!(i == 0
            ? settings->bools.content_runtime_log
            : settings->bools.content_runtime_log_aggregate))
         continue;
      if (!(runtime_log = runtime_log_init(runloop_st->runtime_content_path,
            runloop_st->runtime_core_path,
            settings->paths.directory_runtime_log,
            settings->paths.directory_playlist, i == 0)))
         continue;
      runtime_log->state_slot = settings->ints.state_slot;
      runtime_log_save(runtime_log);
      free(runtime_log);
   }
}

/* @slot, or -1 when, with auto-index, its file under @name_savestate
 * is gone */
static int runloop_state_slot_on_disk(settings_t *settings,
      const char *name_savestate, int slot)
{
   if (     slot >= 0
         && settings->bools.savestate_auto_index
         && !runloop_savestate_name_exists(name_savestate, slot))
      return -1;
   return slot;
}

/* The remembered slot from the log the exit writes first (per-core,
 * else aggregate); -1 when there is none. */
static int runloop_runtime_log_read_state_slot(settings_t *settings,
      const char *content_path, const char *core_path)
{
   int slot = -1;
   runtime_log_t *runtime_log;
   if (     !settings->bools.content_runtime_log
         && !settings->bools.content_runtime_log_aggregate)
      return -1;
   if (!(runtime_log = runtime_log_init(content_path, core_path,
         settings->paths.directory_runtime_log,
         settings->paths.directory_playlist,
         settings->bools.content_runtime_log)))
      return -1;
   if (     runtime_log->state_slot < 1000
         && path_is_valid(runtime_log->path))
      slot = (int)runtime_log->state_slot;
   free(runtime_log);
   return slot;
}

/* The remembered slot; -1 when there is none or, with auto-index, its
 * file under @name_savestate is gone. */
int runloop_runtime_log_state_slot(settings_t *settings,
      const char *content_path, const char *core_path,
      const char *name_savestate)
{
   return runloop_state_slot_on_disk(settings, name_savestate,
         runloop_runtime_log_read_state_slot(settings, content_path,
            core_path));
}

/* A checked remembered @slot, unless an entry slot was asked for */
static void runloop_runtime_log_slot_set(runloop_state_t *runloop_st,
      settings_t *settings, int slot)
{
   if (runloop_st->entry_state_slot < 0 && slot >= 0)
      configuration_set_int(settings, settings->ints.state_slot, slot);
}

void runloop_runtime_log_deinit(
      runloop_state_t *runloop_st,
      bool content_runtime_log,
      bool content_runtime_log_aggregate,
      const char *dir_runtime_log,
      const char *dir_playlist)
{
   if (     verbosity_is_enabled()
         && runloop_st->core_runtime_usec > 0)
   {
      char log[256]             = {0};
      unsigned hours            = 0;
      unsigned minutes          = 0;
      unsigned seconds          = 0;

      runtime_log_convert_usec2hms(
            runloop_st->core_runtime_usec,
            &hours, &minutes, &seconds);

      /* TODO/FIXME - localize */
      snprintf(log, sizeof(log),
            "[Runtime] Content ran for a total of:"
            " %02u hours, %02u minutes, %02u seconds.",
            hours, minutes, seconds);
      RARCH_LOG("%s\n", log);
   }

   /* Only write to file if content has run for a non-zero length of time */
   if (runloop_st->core_runtime_usec > 0)
   {
      /* Per core logging */
      if (content_runtime_log)
         runloop_update_runtime_log(runloop_st, dir_runtime_log, dir_playlist, true);

      /* Aggregate logging */
      if (content_runtime_log_aggregate)
         runloop_update_runtime_log(runloop_st, dir_runtime_log, dir_playlist, false);
   }

   /* Reset runtime + content/core paths, to prevent any
    * possibility of duplicate logging */
   runloop_st->core_runtime_usec = 0;
   memset(runloop_st->runtime_content_path, 0,
         sizeof(runloop_st->runtime_content_path));
   memset(runloop_st->runtime_core_path, 0,
         sizeof(runloop_st->runtime_core_path));

   /* Reset entry state slot, to prevent any possibility
    * of a stale slot leaking into subsequently loaded
    * content */
   runloop_st->entry_state_slot = -1;
}

static bool runloop_clear_all_thread_waits(
      unsigned clear_threads, void *data)
{
   /* Does this need to treat the microphone driver the same way? */
   if (clear_threads > 0)
      audio_driver_start(false);
   else
      audio_driver_stop();

   return true;
}

static bool dynamic_verify_hw_context(
      const char *video_ident,
      bool driver_switch_enable,
      enum retro_hw_context_type type,
      unsigned minor, unsigned major)
{
   if (!driver_switch_enable)
   {
      size_t len = strlen(video_ident);
      switch (type)
      {
#ifdef HAVE_GCM
         case RETRO_HW_CONTEXT_RSX:
            if (!(len == 3 && memcmp(video_ident, "rsx", 3) == 0))
               return false;
            break;
#endif
#ifdef HAVE_DEKO3D
         case RETRO_HW_CONTEXT_DEKO3D:
            if (!(len == 6 && memcmp(video_ident, "deko3d", 6) == 0))
               return false;
            break;
#endif
#ifdef HAVE_METAL
         case RETRO_HW_CONTEXT_METAL:
            if (!(len == 5 && memcmp(video_ident, "metal", 5) == 0))
               return false;
            break;
#endif
         case RETRO_HW_CONTEXT_VULKAN:
            if (!(len == 6 && memcmp(video_ident, "vulkan", 6) == 0))
               return false;
            break;
#if defined(HAVE_OPENGL_CORE)
         case RETRO_HW_CONTEXT_OPENGL_CORE:
            if (!(len == 6 && memcmp(video_ident, "glcore", 6) == 0))
               return false;
            break;
#else
         case RETRO_HW_CONTEXT_OPENGL_CORE:
#endif
         case RETRO_HW_CONTEXT_OPENGLES2:
         case RETRO_HW_CONTEXT_OPENGLES3:
         case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         case RETRO_HW_CONTEXT_OPENGL:
            if (  !(len == 2 && memcmp(video_ident, "gl", 2) == 0)
                && !(len == 6 && memcmp(video_ident, "glcore", 6) == 0))
               return false;
            break;
         case RETRO_HW_CONTEXT_D3D10:
            if (!(len == 5 && memcmp(video_ident, "d3d10", 5) == 0))
               return false;
            break;
         case RETRO_HW_CONTEXT_D3D11:
            if (!(len == 5 && memcmp(video_ident, "d3d11", 5) == 0))
               return false;
            break;
         case RETRO_HW_CONTEXT_D3D12:
            if (!(len == 5 && memcmp(video_ident, "d3d12", 5) == 0))
               return false;
            break;
         case RETRO_HW_CONTEXT_D3D9:
            if (!(len == 9 && memcmp(video_ident, "d3d9_hlsl", 9) == 0))
               return false;
            break;
         default:
            break;
      }
   }
   return true;
}

#if defined(HAVE_OPENGLES) && (defined(HAVE_OPENGLES2) || defined(HAVE_OPENGLES3))
/* The highest GLES version a core may be granted, as major * 100 +
 * minor. A device that publishes its GLES level is taken at its word,
 * so a core walking down a version list stops at one the context can
 * really give; otherwise the build decides. A GLES2 build already
 * grants OPENGLES3, so 3.0 is its ceiling as well. */
static unsigned runloop_gles_version_ceiling(void)
{
#if defined(HAVE_OPENGLES3_2)
   unsigned ceiling = 302;
#elif defined(HAVE_OPENGLES3_1)
   unsigned ceiling = 301;
#else
   unsigned ceiling = 300;
#endif
#ifdef RUNLOOP_GLES_VERSION_PROPERTY
   char value[PROP_VALUE_MAX];
   /* ro.opengles.version is major << 16 | minor */
   if (__system_property_get("ro.opengles.version", value) > 0)
   {
      unsigned long v = strtoul(value, NULL, 10);
      if (v >> 16)
         ceiling = (unsigned)((v >> 16) * 100 + (v & 0xFFFF));
   }
#endif
   return ceiling;
}
#endif

static bool dynamic_request_hw_context(enum retro_hw_context_type type,
      unsigned minor, unsigned major)
{
   switch (type)
   {
      case RETRO_HW_CONTEXT_NONE:
         RARCH_LOG("[HW] Requesting no HW context.\n");
         break;

#ifdef HAVE_GCM
      case RETRO_HW_CONTEXT_RSX:
         RARCH_LOG("[HW] Requesting RSX context.\n");
         break;
#endif

#ifdef HAVE_DEKO3D
      case RETRO_HW_CONTEXT_DEKO3D:
         RARCH_LOG("[HW] Requesting deko3d context.\n");
         break;
#endif

#ifdef HAVE_METAL
      case RETRO_HW_CONTEXT_METAL:
         RARCH_LOG("[HW] Requesting Metal context.\n");
         break;
#endif

      case RETRO_HW_CONTEXT_VULKAN:
#ifdef HAVE_VULKAN
         RARCH_LOG("[HW] Requesting Vulkan context.\n");
         break;
#else
         RARCH_WARN("[HW] Requesting Vulkan context, but RetroArch is not compiled against Vulkan. Cannot use HW context.\n");
         return false;
#endif

#if defined(HAVE_OPENGLES)

#if (defined(HAVE_OPENGLES2) || defined(HAVE_OPENGLES3))
      case RETRO_HW_CONTEXT_OPENGLES2:
      case RETRO_HW_CONTEXT_OPENGLES3:
      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         {
            unsigned ceiling = runloop_gles_version_ceiling();

            if (type == RETRO_HW_CONTEXT_OPENGLES2)
            {
               major = 2;
               minor = 0;
            }
            else if (type == RETRO_HW_CONTEXT_OPENGLES3)
            {
               major = 3;
               minor = 0;
            }

            if (major * 100 + minor > ceiling)
            {
               RARCH_WARN("[HW] Requesting OpenGLES%u.%u context, but "
                     "only OpenGLES%u.%u is available. Cannot use HW "
                     "context.\n", major, minor,
                     ceiling / 100, ceiling % 100);
               return false;
            }
         }
         RARCH_LOG("[HW] Requesting OpenGLES%u.%u context.\n",
               major, minor);
         break;
#endif
      case RETRO_HW_CONTEXT_OPENGL:
      case RETRO_HW_CONTEXT_OPENGL_CORE:
         RARCH_WARN("[HW] Requesting OpenGL context, but RetroArch "
               "is compiled against OpenGLES. Cannot use HW context.\n");
         return false;

#elif defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE)
      case RETRO_HW_CONTEXT_OPENGLES2:
      case RETRO_HW_CONTEXT_OPENGLES3:
         RARCH_WARN("[HW] Requesting OpenGLES%u context, but RetroArch "
               "is compiled against OpenGL. Cannot use HW context.\n",
               type == RETRO_HW_CONTEXT_OPENGLES2 ? 2 : 3);
         return false;

      case RETRO_HW_CONTEXT_OPENGLES_VERSION:
         RARCH_WARN("[HW] Requesting OpenGLES%u.%u context, but RetroArch "
               "is compiled against OpenGL. Cannot use HW context.\n",
               major, minor);
         return false;

      case RETRO_HW_CONTEXT_OPENGL:
         RARCH_LOG("[HW] Requesting OpenGL context.\n");
         break;

      case RETRO_HW_CONTEXT_OPENGL_CORE:
         /* TODO/FIXME - we should do a check here to see if
          * the requested core GL version is supported */
         RARCH_LOG("[HW] Requesting core OpenGL context (%u.%u).\n",
               major, minor);
         break;
#endif

#if defined(HAVE_D3D11)
      case RETRO_HW_CONTEXT_D3D11:
         RARCH_LOG("[HW] Requesting D3D11 context.\n");
         break;
#endif
#ifdef HAVE_D3D10
      case RETRO_HW_CONTEXT_D3D10:
         RARCH_LOG("[HW] Requesting D3D10 context.\n");
         break;
#endif
#ifdef HAVE_D3D12
      case RETRO_HW_CONTEXT_D3D12:
         RARCH_LOG("[HW] Requesting D3D12 context.\n");
         break;
#endif
#if defined(HAVE_D3D9) && defined(HAVE_HLSL)
      case RETRO_HW_CONTEXT_D3D9:
         RARCH_LOG("[HW] Requesting D3D9 context.\n");
         break;
#endif
      default:
         RARCH_WARN("[HW] Requesting context type %d, which this build "
               "does not support. Cannot use HW context.\n", (int)type);
         return false;
   }

   return true;
}

/* "[libretro INFO] (P2)" for console 1: consoles 1+ carry their player */
static const char *libretro_log_tag(char *s, size_t len, unsigned slot,
      const char *tag)
{
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (slot > CORE_INSTANCE_SHADOW_SLOT)
   {
      snprintf(s, len, "%s (P%u)", tag, CORE_INSTANCE_SLOT_CONSOLE(slot) + 1);
      return s;
   }
#endif
   return tag;
}

static void libretro_log_inst(unsigned slot,
      enum retro_log_level level, const char *fmt, va_list ap)
{
   unsigned libretro_log_level = config_get_ptr()->uints.libretro_log_level;
   char tag[32];

   CORE_INSTANCE_PROBE("log", fmt, slot);

   if ((unsigned)level < libretro_log_level)
      return;

   if (!verbosity_is_enabled())
      return;

   switch (level)
   {
      case RETRO_LOG_DEBUG:
         RARCH_LOG_V(libretro_log_tag(tag, sizeof(tag), slot,
                  "[libretro DEBUG]"), fmt, ap);
         break;

      case RETRO_LOG_INFO:
         RARCH_LOG_OUTPUT_V(libretro_log_tag(tag, sizeof(tag), slot,
                  "[libretro INFO]"), fmt, ap);
         break;

      case RETRO_LOG_WARN:
         RARCH_WARN_V(libretro_log_tag(tag, sizeof(tag), slot,
                  "[libretro WARN]"), fmt, ap);
         break;

      case RETRO_LOG_ERROR:
         RARCH_ERR_V(libretro_log_tag(tag, sizeof(tag), slot,
                  "[libretro ERROR]"), fmt, ap);
         break;

      default:
         break;
   }
}

static void libretro_log_cb(
      enum retro_log_level level,
      const char *fmt, ...)
{
   va_list vp;
   va_start(vp, fmt);
   libretro_log_inst(CORE_INSTANCE_MAIN_SLOT, level, fmt, vp);
   va_end(vp);
}

#ifdef CORE_INSTANCE_HAVE_SHADOW
static void libretro_log_shadow(
      enum retro_log_level level,
      const char *fmt, ...)
{
   va_list vp;
   va_start(vp, fmt);
   libretro_log_inst(CORE_INSTANCE_SHADOW_SLOT, level, fmt, vp);
   va_end(vp);
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define LIBRETRO_LOG_CB_CONSOLE(k) \
static void libretro_log_cb_console##k( \
      enum retro_log_level level, \
      const char *fmt, ...) \
{ \
   va_list vp; \
   va_start(vp, fmt); \
   libretro_log_inst(CORE_INSTANCE_CONSOLE_SLOT(k), level, fmt, vp); \
   va_end(vp); \
}
CORE_INSTANCE_FOR_CONSOLES(LIBRETRO_LOG_CB_CONSOLE)
#endif

static const retro_log_printf_t libretro_log_slot[CORE_INSTANCE_SLOTS] =
   CORE_INSTANCE_SLOT_TABLE(libretro_log_cb, libretro_log_shadow);

static void runloop_deinit_core_options(
      bool game_options_active,
      const char *path_core_options,
      core_option_manager_t *core_options)
{
   /* Check whether game-specific options file is being used */
   if (path_core_options && *path_core_options)
   {
      config_file_t *conf_tmp = NULL;

      /* We only need to save configuration settings
       * for the current core
       * > If game-specific options file exists, have
       *   to read it (to ensure file only gets written
       *   if config values change)
       * > Otherwise, create a new, empty config_file_t
       *   object */
      /* config_file_new_from_path_to_string() returns NULL for a
       * missing or unreadable file, and the empty-config fallback
       * below already handles NULL, so a path_is_valid() stat first
       * would only repeat the open's own lookup. */
      conf_tmp = config_file_new_from_path_to_string(path_core_options);

      if (!conf_tmp)
         conf_tmp = config_file_new_alloc();

      if (conf_tmp)
      {
         core_option_manager_flush(
               core_options,
               conf_tmp);
         /* Log what happened, not what was attempted: this claimed
          * a successful save before the write and then discarded
          * its result, so a failed one told the user their options
          * were saved. */
         if (config_file_write(conf_tmp, path_core_options, true))
            RARCH_LOG("[Core] Saved %s-specific core options to \"%s\".\n",
                  game_options_active ? "game" : "folder", path_core_options);
         else
            RARCH_ERR("[Core] Failed to save %s-specific core options to \"%s\".\n",
                  game_options_active ? "game" : "folder", path_core_options);
         config_file_free(conf_tmp);
         conf_tmp = NULL;
      }
      path_clear(RARCH_PATH_CORE_OPTIONS);
   }
   else
   {
      const char *path = core_options->conf_path;
      core_option_manager_flush(
            core_options,
            core_options->conf);
      if (config_file_write(core_options->conf, path, true))
         RARCH_LOG("[Core] Saved core options file to \"%s\".\n", path);
      else
         RARCH_ERR("[Core] Failed to save core options file to \"%s\".\n",
               path);
   }

   if (core_options)
      core_option_manager_free(core_options);
   ui_companion_driver_notify_core_options();
}

static bool validate_per_core_options(char *s,
      size_t len, bool mkdir,
      const char *core_name, const char *game_name)
{
   char config_directory[DIR_MAX_LENGTH];
   config_directory[0] = '\0';

   if (   !s
       || (len < 1)
       || (!core_name || !*core_name)
       || (!game_name || !*game_name))
      return false;

   fill_pathname_application_special(config_directory,
         sizeof(config_directory), APPLICATION_SPECIAL_DIRECTORY_CONFIG);

   fill_pathname_join_special_ext(s,
         config_directory, core_name, game_name,
         ".opt", len);

   /* No need to make a directory if file already exists... */
   if (mkdir && !path_is_valid(s))
   {
      char new_path[PATH_MAX_LENGTH];
      fill_pathname_join_special(new_path,
            config_directory, core_name, sizeof(new_path));
      if (!path_is_directory(new_path))
         path_mkdir(new_path);
   }

   return true;
}

static bool validate_folder_options(char *s, size_t len, bool mkdir)
{
   const char *game_path       = path_get(RARCH_PATH_BASENAME);

   if (game_path && *game_path)
   {
      char folder_name[DIR_MAX_LENGTH];
      runloop_state_t *runloop_st = &runloop_state;
      const char *core_name       = runloop_st->system.info.library_name;
      fill_pathname_parent_dir_name(folder_name,
            game_path, sizeof(folder_name));
      return validate_per_core_options(s, len, mkdir,
            core_name, folder_name);
   }
   return false;
}

/**
 * runloop_init_core_options_path:
 *
 * Fetches core options path for current core/content
 * - path: path from which options should be read
 *   from/saved to
 * - src_path: in the event that 'path' file does not
 *   yet exist, provides source path from which initial
 *   options should be extracted
 *
 *   NOTE: caller must ensure
 *   path and src_path are NULL-terminated
 *
 **/
static void runloop_init_core_options_path(
      bool game_specific_options,
      bool per_core_options,
      const char *path_core_options,
      char *s,  size_t len,
      char *s2, size_t len2)
{
   runloop_state_t *runloop_st    = &runloop_state;

   /* Check whether game-specific options exist */
   if (   game_specific_options
       && validate_per_core_options(s, len, false,
         runloop_st->system.info.library_name,
         path_basename_nocompression(path_get(RARCH_PATH_BASENAME)))
       && path_is_valid(s))
   {
      RARCH_LOG("[Core] %s \"%s\".\n",
            msg_hash_to_str(MSG_GAME_SPECIFIC_CORE_OPTIONS_FOUND_AT),
            s);
      /* Notify system that we have a valid core options
       * override */
      path_set(RARCH_PATH_CORE_OPTIONS, s);
      runloop_st->flags &= ~RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;
      runloop_st->flags |=  RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
   }
   /* Check whether folder-specific options exist */
   else if (   game_specific_options
            && validate_folder_options(s, len, false)
            && path_is_valid(s))
   {
      RARCH_LOG("[Core] %s \"%s\".\n",
            msg_hash_to_str(MSG_FOLDER_SPECIFIC_CORE_OPTIONS_FOUND_AT),
            s);
      /* Notify system that we have a valid core options
       * override */
      path_set(RARCH_PATH_CORE_OPTIONS, s);
      runloop_st->flags &= ~RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
      runloop_st->flags |=  RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;
   }
   else
   {
      char global_options_path[PATH_MAX_LENGTH];
      char per_core_options_path[PATH_MAX_LENGTH];
      bool per_core_options_exist   = false;

      per_core_options_path[0]      = '\0';

      if (per_core_options)
      {
         const char *core_name      = runloop_st->system.info.library_name;
         /* Get core-specific options path
          * > if validate_per_core_options() returns
          *   false, then per-core options are disabled (due to
          *   unknown system errors...) */
         per_core_options = validate_per_core_options(
               per_core_options_path, sizeof(per_core_options_path), true,
               core_name, core_name);

         /* If we can use per-core options, check whether an options
          * file already exists */
         if (per_core_options)
            per_core_options_exist = path_is_valid(per_core_options_path);
      }

      /* If not using per-core options, or if a per-core options
       * file does not yet exist, must fetch 'global' options path */
      if (     !per_core_options
            || !per_core_options_exist)
      {
         if (path_core_options && *path_core_options)
            strlcpy(global_options_path,
                  path_core_options, sizeof(global_options_path));
         else if (!path_is_empty(RARCH_PATH_CONFIG))
            fill_pathname_resolve_relative(
                  global_options_path, path_get(RARCH_PATH_CONFIG),
                  FILE_PATH_CORE_OPTIONS_CONFIG, sizeof(global_options_path));
      }

      /* Allocate correct path/src_path strings */
      if (per_core_options)
      {
         strlcpy(s, per_core_options_path, len);
         if (!per_core_options_exist)
            strlcpy(s2, global_options_path, len2);
      }
      else
         strlcpy(s, global_options_path, len);

      /* Notify system that we *do not* have a valid core options
       * options override */
      runloop_st->flags &= ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                           | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
   }
}

static core_option_manager_t *runloop_init_core_options(
      bool categories_enabled,
      bool game_specific_options,
      bool global_core_options,
      const char *path_core_options,
      const struct retro_core_options_v2 *options_v2)
{
   char options_path[PATH_MAX_LENGTH];
   char src_options_path[PATH_MAX_LENGTH];
   core_option_manager_t *opt = NULL;
   /* Ensure these are NULL-terminated */
   options_path[0]     = '\0';
   src_options_path[0] = '\0';
   /* Get core options file path */
   runloop_init_core_options_path(
         game_specific_options,
         global_core_options,
         path_core_options,
         options_path, sizeof(options_path),
         src_options_path, sizeof(src_options_path));
   if (*options_path && (opt = core_option_manager_new(options_path,
               src_options_path, options_v2,
               categories_enabled)))
      ui_companion_driver_notify_core_options();
   return opt;
}

static core_option_manager_t *runloop_init_core_variables(
      bool game_specific_options,
      bool global_core_options,
      const char *path_core_options,
      const struct retro_variable *vars)
{
   char options_path[PATH_MAX_LENGTH];
   char src_options_path[PATH_MAX_LENGTH];
   core_option_manager_t *opt = NULL;

   /* Ensure these are NULL-terminated */
   options_path[0]     = '\0';
   src_options_path[0] = '\0';

   /* Get core options file path */
   runloop_init_core_options_path(
         game_specific_options,
         global_core_options,
         path_core_options,
         options_path, sizeof(options_path),
         src_options_path, sizeof(src_options_path));

   if (*options_path && (opt = core_option_manager_new_vars(options_path,
               src_options_path, vars)))
      ui_companion_driver_notify_core_options();
   return opt;
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
core_option_manager_t *runloop_core_options_new(const void *defs,
      unsigned kind)
{
   char *path0;
   settings_t *settings                    = config_get_ptr();
   runloop_state_t *runloop_st             = &runloop_state;
   struct retro_core_options_v2 *converted = NULL;
   const struct retro_core_options_v2 *v2  = NULL;
   core_option_manager_t *opt              = NULL;
   const char *path                        = path_get(RARCH_PATH_CORE_OPTIONS);
   uint32_t flags0                         = runloop_st->flags
      & (RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);

   /* on the heap: PATH_MAX_LENGTH would pass the frame limit */
   if (!(path0 = strdup(path ? path : "")))
      return NULL;

   switch (kind)
   {
      case RETRO_ENVIRONMENT_SET_VARIABLES:
         opt = runloop_init_core_variables(
               settings->bools.game_specific_options,
               !settings->bools.global_core_options,
               settings->paths.path_core_options,
               (const struct retro_variable*)defs);
         break;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
         v2 = converted = core_option_manager_convert_v1(
               (const struct retro_core_option_definition*)defs);
         break;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
         v2 = converted = core_option_manager_convert_v1_intl(
               (const struct retro_core_options_intl*)defs);
         break;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
         v2 = (const struct retro_core_options_v2*)defs;
         break;
      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
         v2 = converted = core_option_manager_convert_v2_intl(
               (const struct retro_core_options_v2_intl*)defs);
         break;
      default:
         break;
   }

   if (v2)
      opt = runloop_init_core_options(
            settings->bools.core_option_category_enable,
            settings->bools.game_specific_options,
            !settings->bools.global_core_options,
            settings->paths.path_core_options,
            v2);
   if (converted)
      core_option_manager_free_converted(converted);

   /* the path search publishes what it finds as instance 0's */
   path_set(RARCH_PATH_CORE_OPTIONS, path0);
   free(path0);
   runloop_st->flags = (runloop_st->flags
         & ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
            | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE))
      | flags0;
   return opt;
}
#endif

static void runloop_core_msg_queue_push(
      struct retro_system_av_info *av_info,
      const struct retro_message_ext *msg)
{
   enum message_queue_category category;
   /* Get duration in frames */
   double fps               = (av_info && (av_info->timing.fps > 0)) ? av_info->timing.fps : 60.0;
   unsigned duration_frames = (unsigned)((fps * (float)msg->duration / 1000.0f) + 0.5f);

   /* Assign category */
   switch (msg->level)
   {
      case RETRO_LOG_WARN:
         category  = MESSAGE_QUEUE_CATEGORY_WARNING;
         break;
      case RETRO_LOG_ERROR:
         category  = MESSAGE_QUEUE_CATEGORY_ERROR;
         break;
      case RETRO_LOG_INFO:
      case RETRO_LOG_DEBUG:
      default:
         category  = MESSAGE_QUEUE_CATEGORY_INFO;
         break;
   }

   /* Note: Do not flush the message queue here - a core
    * may need to send multiple notifications simultaneously */
   runloop_msg_queue_push(msg->msg, strlen(msg->msg),
         msg->priority, duration_frames,
         false, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
         category);
}

static void core_performance_counter_start(
      struct retro_perf_counter *perf)
{
   if (runloop_state.perfcnt_enable)
   {
      perf->call_cnt++;
      perf->start = cpu_features_get_perf_counter();
   }
}

static void core_performance_counter_stop(struct retro_perf_counter *perf)
{
   if (runloop_state.perfcnt_enable)
      perf->total += cpu_features_get_perf_counter() - perf->start;
}


#ifdef HAVE_OPENXR
/* The pose calls answer while the headset tracks. A core asking before
 * a sampled frame is sampled now, and before each run from then on. */
static bool runloop_vr_poses(runloop_state_t *runloop_st)
{
   if (!(video_driver_xr_headset() & VIDEO_XR_HEADSET_TRACKING))
      return false;
   if (!runloop_st->core_vr_content)
   {
      runloop_st->core_vr_content = true;
      video_driver_vr_sample_tracking();
   }
   return true;
}
#endif

#ifdef HAVE_RMP4
static void *runloop_video_decode_open(void)
{
   rh264_video *v = rh264_video_open();
   rh264_video_set_hw_readback(v, 1);
   return v;
}

static int runloop_video_decode_frame(rh264_video *v,
      struct retro_video_decode_frame *frame)
{
   int i, stride, w, h;
   if (!frame || rh264_video_bit_depth(v) != 8)
      return -1;
   memset(frame, 0, sizeof(*frame));
   for (i = 0; i < 3; i++)
   {
      frame->planes[i] = rh264_video_plane(v, i, &stride, &w, &h);
      if (!frame->planes[i] || stride <= 0 || w <= 0 || h <= 0)
         return -1;
      frame->strides[i] = (unsigned)stride;
      if (!i)
      {
         frame->width = (unsigned)w;
         frame->height = (unsigned)h;
      }
      else if ((unsigned)w != (frame->width + 1) / 2
            || (unsigned)h != (frame->height + 1) / 2)
         return -1;
   }
   frame->hardware = rh264_video_is_hw(v) != 0;
   return 1;
}

static int runloop_video_decode(void *decoder, const uint8_t *data,
      size_t size, struct retro_video_decode_frame *frame)
{
   rh264_video *v = (rh264_video*)decoder;
   int result;
   rh264_video_set_deferred_readback(v, 0);
   result = rh264_video_decode(v, data, size);
   return result == 1 ? runloop_video_decode_frame(v, frame) : result;
}

static int runloop_video_decode_drain(void *decoder,
      struct retro_video_decode_frame *frame)
{
   rh264_video *v = (rh264_video*)decoder;
   rh264_video_set_deferred_readback(v, 0);
   return rh264_video_drain(v) == 0 ? runloop_video_decode_frame(v, frame) : 0;
}

static int runloop_video_decode_metadata(rh264_video *v,
      struct retro_video_decode_frame *frame)
{
   int width, height;
   if (!frame || rh264_video_bit_depth(v) != 8
         || rh264_video_frame_size(v, &width, &height) != 0)
      return -1;
   memset(frame, 0, sizeof(*frame));
   frame->width    = (unsigned)width;
   frame->height   = (unsigned)height;
   frame->hardware = rh264_video_is_hw(v) != 0;
   return 1;
}

static int runloop_video_decode_ex(void *decoder, const uint8_t *data,
      size_t size, struct retro_video_decode_frame *frame, unsigned flags)
{
   rh264_video *v = (rh264_video*)decoder;
   int result;
   if (!v || !frame || (flags & ~RETRO_VIDEO_DECODE_DEFER_PLANES))
      return -1;
   rh264_video_set_deferred_readback(v, flags & RETRO_VIDEO_DECODE_DEFER_PLANES);
   result = rh264_video_decode(v, data, size);
   if (result != 1)
      return result;
   return flags ? runloop_video_decode_metadata(v, frame)
      : runloop_video_decode_frame(v, frame);
}

static int runloop_video_decode_drain_ex(void *decoder,
      struct retro_video_decode_frame *frame, unsigned flags)
{
   rh264_video *v = (rh264_video*)decoder;
   int result;
   if (!v || !frame || (flags & ~RETRO_VIDEO_DECODE_DEFER_PLANES))
      return -1;
   rh264_video_set_deferred_readback(v, flags & RETRO_VIDEO_DECODE_DEFER_PLANES);
   result = rh264_video_drain(v);
   if (result != 0)
      return result == 2 ? 2 : 0;
   return flags ? runloop_video_decode_metadata(v, frame)
      : runloop_video_decode_frame(v, frame);
}

static int runloop_video_decode_get_frame(void *decoder,
      struct retro_video_decode_frame *frame)
{
   rh264_video *v = (rh264_video*)decoder;
   return rh264_video_readback(v) == 0
      ? runloop_video_decode_frame(v, frame) : -1;
}

static int runloop_video_decode_get_gpu_frame(void *decoder,
      struct retro_video_decode_gpu_frame *frame)
{
   video_hw_frame_t source;
   int result;
   if (!frame)
      return -1;
   result = rh264_video_export_frame((rh264_video*)decoder, &source);
   if (result != 0)
      return result == 2 ? 2 : -1;
   memset(frame, 0, sizeof(*frame));
   frame->image = source.image;
   frame->plane_views[0] = source.plane_views[0];
   frame->plane_views[1] = source.plane_views[1];
   frame->wait = source.wait;
   frame->wait_value = source.wait_value;
   frame->done = source.done;
   frame->done_value = source.done_value;
   frame->abandon = source.abandon;
   frame->owner = source.owner;
   frame->width = source.width;
   frame->height = source.height;
   frame->layout = source.layout;
   frame->yuv = source.yuv;
   frame->pixfmt = source.pixfmt;
   frame->array_slice = source.array_slice;
   frame->crop_x = source.crop_x;
   frame->crop_y = source.crop_y;
   frame->api = source.api;
   return 1;
}

static void runloop_video_decode_set_tag(void *decoder, uint64_t tag)
{
   rh264_video_set_tag((rh264_video*)decoder, tag);
}

static uint64_t runloop_video_decode_get_tag(void *decoder)
{
   return rh264_video_tag((rh264_video*)decoder);
}

static void runloop_video_decode_close(void *decoder)
{
   rh264_video_close((rh264_video*)decoder);
}
#endif

/* Whether the core's aspect hint affects the displayed viewport. */
static bool runloop_uses_core_aspect_hint(const settings_t *settings)
{
   return settings->uints.video_aspect_ratio_idx == ASPECT_RATIO_CORE
      || (     settings->uints.video_aspect_ratio_idx == ASPECT_RATIO_CONFIG
            && settings->floats.video_aspect_ratio < 0.0f
            && settings->bools.video_aspect_ratio_auto);
}

/* The caller handles base-size changes separately. */
static bool runloop_aspect_hint_changes_viewport(const settings_t *settings,
      const struct retro_game_geometry *geom,
      const struct retro_game_geometry *next)
{
   bool old_provided = geom->aspect_ratio > 0.0f;
   bool new_provided = next->aspect_ratio > 0.0f;
   float provided;

   if (!runloop_uses_core_aspect_hint(settings))
      return false;
   if (old_provided == new_provided)
      return old_provided && geom->aspect_ratio != next->aspect_ratio;
   if (!geom->base_width || !geom->base_height)
      return true;
   provided = old_provided ? geom->aspect_ratio : next->aspect_ratio;
   return provided != (float)geom->base_width / geom->base_height;
}

/**
 * Update the system Audio/Video information.
 * Will reinitialize audio/video drivers if needed.
 * Used by RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO.
 **/
bool runloop_set_system_av_info(const struct retro_system_av_info *info)
{
   video_driver_state_t *video_st           = video_state_get_ptr();
   struct retro_system_av_info *av_info     = &video_st->av_info;

   if (info)
   {
      int reinit_flags                      = DRIVERS_CMD_ALL
            & ~(DRIVER_CAMERA_MASK | DRIVER_MICROPHONE_MASK);
      settings_t *settings                  = config_get_ptr();
      recording_state_t *rec_st             = recording_state_get_ptr();
      float refresh_rate                    = info->timing.fps;
      unsigned crt_switch_resolution        = settings->uints.crt_switch_resolution;
      bool video_fullscreen                 = settings->bools.video_fullscreen;
      bool video_frame_delay_auto           = settings->bools.video_frame_delay_auto;
      bool video_switch_refresh_rate        = false;
      bool no_video_reinit;
      bool fps_changed                      = info->timing.fps != av_info->timing.fps;
      bool sample_rate_changed              = info->timing.sample_rate != av_info->timing.sample_rate;
      bool timing_changed                   = fps_changed || sample_rate_changed;
      bool base_size_changed                =
               info->geometry.base_width  != av_info->geometry.base_width
            || info->geometry.base_height != av_info->geometry.base_height;
      bool max_size_changed                 =
               info->geometry.max_width  != av_info->geometry.max_width
            || info->geometry.max_height != av_info->geometry.max_height;
      bool aspect_changed                   = info->geometry.aspect_ratio != av_info->geometry.aspect_ratio;
      bool viewport_changed                 = base_size_changed
            || (aspect_changed && runloop_aspect_hint_changes_viewport(
                     settings, &av_info->geometry, &info->geometry));
      bool geometry_changed                 = base_size_changed || aspect_changed || max_size_changed;
      bool max_size_fits                     = !max_size_changed;

      if (     verbosity_get_log_level() == RETRO_LOG_DEBUG
            && verbosity_is_enabled())
         RARCH_DBG("[Environ] SET_SYSTEM_AV_INFO: %ux%u, Aspect: %.4f, FPS: %.4f, Sample rate: %.0f Hz.\n",
               info->geometry.base_width, info->geometry.base_height,
               info->geometry.aspect_ratio, info->timing.fps,
               info->timing.sample_rate);

      if (!geometry_changed && !timing_changed)
         return true;

      if (     max_size_changed
            && info->geometry.max_width && info->geometry.max_height
            && info->geometry.max_width  <= video_st->max_geometry_capacity
            && info->geometry.max_height <= video_st->max_geometry_capacity
            && !video_driver_is_hw_context()
#ifdef HAVE_VIDEO_FILTER
            && !video_st->state_filter
#endif
            && video_st->pix_fmt == video_st->max_geometry_format)
         max_size_fits = true;
      /* A Vulkan core draws into images of its own; the driver sizes
       * nothing after its maximum. */
      else if (max_size_changed
            && info->geometry.max_width && info->geometry.max_height
            && retro_atomic_load_acquire_int(&video_st->hw_context_type)
               == RETRO_HW_CONTEXT_VULKAN)
         max_size_fits = true;

      /* Refresh rate switch for regular displays */
      if (fps_changed && video_display_server_has_resolution_list())
         video_switch_refresh_rate_maybe(&refresh_rate, &video_switch_refresh_rate);

      /* CRT switchres depends on the base size and field rate. */
      no_video_reinit                       = (
               !video_switch_refresh_rate
            && max_size_fits
            && (!crt_switch_resolution || (!fps_changed && !base_size_changed)));

      /* Recalibrate only when the video workload changes. */
      if (video_frame_delay_auto && (!no_video_reinit || viewport_changed || fps_changed))
      {
         if (no_video_reinit)
            video_st->frame_delay_pause  = true;
         else
            video_st->frame_delay_target = 0;
      }

      /* First set new refresh rate and display rate, then after REINIT do
       * another display rate change to make sure the change stays */
      if (     video_switch_refresh_rate
            && video_display_server_set_refresh_rate(refresh_rate))
         video_monitor_set_refresh_rate(refresh_rate);

      if (base_size_changed)
      {
         av_info->geometry.base_width  = info->geometry.base_width;
         av_info->geometry.base_height = info->geometry.base_height;
      }
      if (max_size_changed)
      {
         av_info->geometry.max_width  = info->geometry.max_width;
         av_info->geometry.max_height = info->geometry.max_height;
      }
      if (aspect_changed)
         av_info->geometry.aspect_ratio = info->geometry.aspect_ratio;
      if (fps_changed)
         av_info->timing.fps = info->timing.fps;
      if (sample_rate_changed)
         av_info->timing.sample_rate = info->timing.sample_rate;

      /* The running audio driver takes timing changes in place. */
      if (!no_video_reinit)
         command_event(CMD_EVENT_REINIT, &reinit_flags);
      else if (     timing_changed
               && !driver_set_audio_input_rate(fps_changed)
               && video_st->data
               && !runloop_is_content_switching())
         command_event(CMD_EVENT_AUDIO_REINIT, NULL);

      /* The frame limit is the frame rate times the fast-forward
       * ratio; nothing else recomputes it while the core runs. */
      if (fps_changed)
         command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);

      if (no_video_reinit && viewport_changed)
         command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);

      if (video_switch_refresh_rate)
         video_display_server_set_refresh_rate(refresh_rate);

      /* Restart when recording parameters or the video driver change. */
      if (     rec_st->data
#ifdef HAVE_PYROWAVE
            && !record_pyrowave_frontend_active()
#endif
            && (!no_video_reinit || viewport_changed
               || max_size_changed || timing_changed))
      {
         const char *_msg = msg_hash_to_str(MSG_RESTARTING_RECORDING_DUE_TO_DRIVER_REINIT);
         runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         if (rec_st->streaming_enable)
         {
            command_event(CMD_EVENT_STREAMING_TOGGLE, NULL);
            command_event(CMD_EVENT_STREAMING_TOGGLE, NULL);
         }
         else
         {
            command_event(CMD_EVENT_RECORD_DEINIT, NULL);
            command_event(CMD_EVENT_RECORD_INIT, NULL);
         }
      }

      /* Hide mouse cursor in fullscreen after
       * a RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO call. */
      if (video_fullscreen && !no_video_reinit)
      {
         if (     video_st->poke
               && video_st->poke->show_mouse)
            video_st->poke->show_mouse(video_st->data, false);
      }

      return true;
   }
   return false;
}

/* GET_SYSTEM_DIRECTORY's answer; logs nothing. */
static const char *runloop_system_dir(settings_t *settings)
{
   size_t _len;
   char *tmp_path;
   const char *fullpath;
   const char *dir_system = settings->paths.directory_system;

   if (     (dir_system && *dir_system)
         && !settings->bools.systemfiles_in_content_dir)
      return dir_system;

   fullpath = path_get(RARCH_PATH_CONTENT);
   /* If content path is empty, fall back to global system dir path */
   if (     !fullpath || !*fullpath
         || !(tmp_path = (char*)malloc(PATH_MAX_LENGTH)))
      return dir_system;

   _len = fill_pathname_basedir(tmp_path, fullpath, PATH_MAX_LENGTH);
   /* Removes trailing slash (unless root dir) */
   if (string_count_occurrences_single_character(tmp_path, PATH_DEFAULT_SLASH_C()) > 1
         && tmp_path[_len - 1] == PATH_DEFAULT_SLASH_C())
      tmp_path[_len - 1] = '\0';

   dir_set(RARCH_DIR_SYSTEM, tmp_path);
   free(tmp_path);
   return dir_get_ptr(RARCH_DIR_SYSTEM);
}

/* What a save item's root names, as the core was told it. */
static void runloop_save_items_paths(runloop_state_t *runloop_st,
      struct save_items_paths *paths)
{
   unsigned i;
   paths->core                = runloop_st->system.info.library_name;
   paths->subsystem           = path_is_empty(RARCH_PATH_SUBSYSTEM)
      ? NULL : runloop_st->subsystem_fullpaths;
   paths->savefile            = runloop_st->name.savefile;
   paths->savefile_dir        = runloop_st->savefile_dir;
   paths->save_root           = dir_get_ptr(RARCH_DIR_SAVEFILE);
   paths->state_root          = dir_get_ptr(RARCH_DIR_SAVESTATE);
   paths->system_dir          = runloop_system_dir(config_get_ptr());
   paths->content             = path_get(RARCH_PATH_CONTENT);
   paths->savestate           = runloop_st->name.savestate;
   paths->replay              = runloop_st->name.replay;
   paths->disk_index          = runloop_st->system.disk_control.record_enabled
      ? runloop_st->system.disk_control.index_record.file_path : NULL;
   paths->savefile_dir_is_dir = paths->subsystem
      && path_is_directory(runloop_st->savefile_dir);
   paths->session             = runloop_netplay_dir;
   for (i = 0; i < 2; i++)
   {
      retro_ctx_memory_info_t mem;
      mem.id                = i;
      mem.data              = NULL;
      mem.size              = 0;
      paths->legacy_live[i] = core_get_memory(&mem) && mem.data && mem.size;
   }
}

/* A refused registration, or the left-out item @name; the log has
 * the details while logging is on. */
void runloop_save_items_notice(const char *name)
{
   char msg[512];
   if (name)
      snprintf(msg, sizeof(msg), msg_hash_to_str(MSG_SAVE_ITEM_LEFT_OUT),
            name);
   else
      strlcpy(msg, msg_hash_to_str(MSG_SAVE_ITEMS_REFUSED), sizeof(msg));
   if (verbosity_is_enabled())
   {
      strlcat(msg, " ", sizeof(msg));
      strlcat(msg, msg_hash_to_str(MSG_SAVE_ITEMS_DETAILS_IN_LOG),
            sizeof(msg));
   }
   RARCH_WARN("[SRAM] %s\n", msg);
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

#ifndef HAVE_MICROPHONE
/* The microphone interface's version 2 get_mic_status, in a build
 * without microphone support */
static enum retro_capture_status RETRO_CALLCONV runloop_mic_status_none(
      const retro_microphone_t *microphone)
{
   (void)microphone;
   return RETRO_CAPTURE_STATUS_NO_DEVICE;
}
#endif

static bool runloop_calendar_held(void);

bool runloop_environment_inst(unsigned slot, unsigned cmd, void *data)
{
   unsigned p;
   runloop_state_t *runloop_st            = &runloop_state;
   /* Every slot answers in instance 0: the shadow follows it. The
    * callbacks handed out are the asking slot's; the camera and
    * location interfaces go to the main slot only. */
   struct retro_core_t *inst              = &runloop_st->current_core;
   core_option_manager_t **core_options   = core_instance_options(inst);
   settings_t         *settings;
   rarch_system_info_t *sys_info;

   CORE_INSTANCE_PROBE("env", NULL, slot);

   if (runloop_st->flags & RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB)
      return false;

   settings  = config_get_ptr();
   sys_info  = core_instance_system(inst);

   /* RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE gets called
    * by every core on every frame. Handle it first,
    * to avoid the overhead of traversing the subsequent
    * (enormous) case statement */
   if (cmd == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE)
   {
      if (*core_options)
         *(bool*)data = (*core_options)->updated;
      else
         *(bool*)data = false;

      return true;
   }

   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_OVERSCAN:
         {
            bool video_crop_overscan = settings->bools.video_crop_overscan;
            *(bool*)data             = !video_crop_overscan;
            RARCH_LOG("[Environ] GET_OVERSCAN: %u.\n",
                  (unsigned)!video_crop_overscan);
         }
         break;

      case RETRO_ENVIRONMENT_GET_CAN_DUPE:
         *(bool*)data = true;
         RARCH_LOG("[Environ] GET_CAN_DUPE: true.\n");
         break;

      case RETRO_ENVIRONMENT_GET_VARIABLE:
         {
            struct retro_variable *var = (struct retro_variable*)data;
            size_t opt_idx;

            if (!var)
               return true;

            var->value = NULL;

            if (!*core_options)
            {
               RARCH_ERR("[Environ] GET_VARIABLE: %s - %s.\n",
                     var->key, "Not implemented");
               return true;
            }

#ifdef HAVE_RUNAHEAD
            if ((*core_options)->updated)
               runloop_st->flags |= RUNLOOP_FLAG_HAS_VARIABLE_UPDATE;
#endif
            (*core_options)->updated = false;

            if (core_option_manager_get_idx(*core_options,
                  var->key, &opt_idx))
               var->value = core_option_manager_get_val(
                     *core_options, opt_idx);

            if (!var->value)
            {
               RARCH_ERR("[Environ] GET_VARIABLE: %s - %s.\n",
                     var->key, "Invalid value");
               return true;
            }

            /* Log initial environment gets here and handle
             * runtime logging in 'core_option_manager.c' */
            if ((*core_options)->log)
               RARCH_DBG("[Environ] GET_VARIABLE: %s = \"%s\"\n",
                     var->key, var->value);
         }
         break;

      case RETRO_ENVIRONMENT_SET_VARIABLE:
         {
            size_t opt_idx, val_idx;
            const struct retro_variable *var = (const struct retro_variable*)data;

            /* If core passes NULL to the callback, return
             * value indicates whether callback is supported */
            if (!var)
               return true;

            if (     (!var->key || !*var->key)
                  || (!var->value || !*var->value))
               return false;

            if (!*core_options)
            {
               RARCH_ERR("[Environ] SET_VARIABLE: %s - %s.\n",
                     var->key, "Not implemented");
               return false;
            }

            /* Check whether key is valid */
            if (!core_option_manager_get_idx(*core_options,
                  var->key, &opt_idx))
            {
               RARCH_ERR("[Environ] SET_VARIABLE: %s - %s.\n",
                     var->key, "Invalid key");
               return false;
            }

            /* Check whether value is valid */
            if (!core_option_manager_get_val_idx(*core_options,
                  opt_idx, var->value, &val_idx))
            {
               RARCH_ERR("[Environ] SET_VARIABLE: %s - %s: %s\n",
                     var->key, "Invalid value", var->value);
               return false;
            }

            /* Update option value if core-requested value
             * is not currently set */
            if (val_idx != (*core_options)->opts[opt_idx].index)
               core_option_manager_set_val(*core_options,
                     opt_idx, val_idx, true);

            RARCH_DBG("[Environ] SET_VARIABLE: %s = \"%s\"\n",
                  var->key, var->value);
         }
         break;

      /* SET_VARIABLES: Legacy path */
      case RETRO_ENVIRONMENT_SET_VARIABLES:
         RARCH_LOG("[Environ] SET_VARIABLES.\n");

         {
            core_option_manager_t *new_vars = NULL;

            if (*core_options)
            {
               runloop_deinit_core_options(
                     (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE) ? true : false,
                     path_get(RARCH_PATH_CORE_OPTIONS),
                     *core_options);
               runloop_st->flags           &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
               *core_options                = NULL;
            }

            if ((new_vars = runloop_init_core_variables(
                        settings->bools.game_specific_options,
                        !settings->bools.global_core_options,
                        settings->paths.path_core_options,
                        (const struct retro_variable *)data)))
               *core_options                = new_vars;
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS:
         RARCH_LOG("[Environ] SET_CORE_OPTIONS.\n");

         {
            /* Parse core_option_definition array to
             * create retro_core_options_v2 struct */
            struct retro_core_options_v2 *options_v2 =
                  core_option_manager_convert_v1(
                        (const struct retro_core_option_definition*)data);

            if (*core_options)
            {
               runloop_deinit_core_options(
                     (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE) ? true : false,
                     path_get(RARCH_PATH_CORE_OPTIONS),
                     *core_options);
               runloop_st->flags                &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
               *core_options                     = NULL;
            }

            if (options_v2)
            {
               /* Initialise core options */
               core_option_manager_t *new_vars = runloop_init_core_options(
                     settings->bools.core_option_category_enable,
                     settings->bools.game_specific_options,
                     !settings->bools.global_core_options,
                     settings->paths.path_core_options,
                     options_v2);

               if (new_vars)
                  *core_options = new_vars;

               /* Clean up */
               core_option_manager_free_converted(options_v2);
            }
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL:
         RARCH_LOG("[Environ] SET_CORE_OPTIONS_INTL.\n");

         {
            /* Parse core_options_intl to create
             * retro_core_options_v2 struct */
            struct retro_core_options_v2 *options_v2 =
                  core_option_manager_convert_v1_intl(
                        (const struct retro_core_options_intl*)data);

            if (*core_options)
            {
               runloop_deinit_core_options(
                     (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE) ? true : false,
                     path_get(RARCH_PATH_CORE_OPTIONS),
                     *core_options);
               runloop_st->flags                &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
               *core_options                     = NULL;
            }

            if (options_v2)
            {
               /* Initialise core options */
               core_option_manager_t *new_vars = runloop_init_core_options(
                     settings->bools.core_option_category_enable,
                     settings->bools.game_specific_options,
                     !settings->bools.global_core_options,
                     settings->paths.path_core_options,
                     options_v2);

               if (new_vars)
                  *core_options = new_vars;

               /* Clean up */
               core_option_manager_free_converted(options_v2);
            }
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
         RARCH_LOG("[Environ] SET_CORE_OPTIONS_V2.\n");

         {
            core_option_manager_t *new_vars                = NULL;
            const struct retro_core_options_v2 *options_v2 =
                  (const struct retro_core_options_v2 *)data;
            bool categories_enabled                        =
                  settings->bools.core_option_category_enable;

            if (*core_options)
            {
               runloop_deinit_core_options(
                     (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE) ? true : false,
                     path_get(RARCH_PATH_CORE_OPTIONS),
                     *core_options);
               runloop_st->flags                &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
               *core_options                     = NULL;
            }

            if (options_v2)
            {
               new_vars = runloop_init_core_options(
                     settings->bools.core_option_category_enable,
                     settings->bools.game_specific_options,
                     !settings->bools.global_core_options,
                     settings->paths.path_core_options,
                     options_v2);

               if (new_vars)
                  *core_options = new_vars;
            }

            /* Return value does not indicate success.
             * Callback returns 'true' if core option
             * categories are supported/enabled,
             * otherwise 'false'. */
            return categories_enabled;
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL:
         RARCH_LOG("[Environ] SET_CORE_OPTIONS_V2_INTL.\n");

         {
            /* Parse retro_core_options_v2_intl to create
             * retro_core_options_v2 struct */
            core_option_manager_t *new_vars          = NULL;
            struct retro_core_options_v2 *options_v2 =
                  core_option_manager_convert_v2_intl(
                        (const struct retro_core_options_v2_intl*)data);
            bool categories_enabled                  =
                  settings->bools.core_option_category_enable;

            if (*core_options)
            {
               runloop_deinit_core_options(
                     (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE)
                     ? true : false,
                     path_get(RARCH_PATH_CORE_OPTIONS),
                     *core_options);
               runloop_st->flags                &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
               *core_options                     = NULL;
            }

            if (options_v2)
            {
               /* Initialise core options */
               new_vars = runloop_init_core_options(
                     categories_enabled,
                     settings->bools.game_specific_options,
                     !settings->bools.global_core_options,
                     settings->paths.path_core_options,
                     options_v2);

               if (new_vars)
                  *core_options = new_vars;

               /* Clean up */
               core_option_manager_free_converted(options_v2);
            }

            /* Return value does not indicate success.
             * Callback returns 'true' if core option
             * categories are supported/enabled,
             * otherwise 'false'. */
            return categories_enabled;
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY:
         {
            const struct retro_core_option_display *core_options_display =
                  (const struct retro_core_option_display *)data;

            if (*core_options && core_options_display)
            {
               if ((*core_options)->log)
                  RARCH_DBG("[Environ] SET_CORE_OPTIONS_DISPLAY: %s = %s\n",
                        core_options_display->key,
                        core_options_display->visible ? "visible" : "hidden");
               core_option_manager_set_display(
                     *core_options,
                     core_options_display->key,
                     core_options_display->visible);
            }
         }
         break;

      case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
#ifdef DEBUG
         RARCH_DBG("[Environ] SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK.\n");
#endif

         {
            const struct retro_core_options_update_display_callback
                  *update_display_callback =
                        (const struct retro_core_options_update_display_callback*)data;

            if (   update_display_callback
                && update_display_callback->callback)
               core_instance_options_update_display(inst)->update_display =
                     update_display_callback->callback;
            else
               core_instance_options_update_display(inst)->update_display = NULL;
         }
         break;

      case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:
         RARCH_DBG("[Environ] GET_MESSAGE_INTERFACE_VERSION.\n");
         /* Current API version is 1 */
         *(unsigned *)data = 1;
         break;

      case RETRO_ENVIRONMENT_SET_MESSAGE:
      {
         const struct retro_message *msg = (const struct retro_message*)data;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         struct retro_message tagged;
         char tagged_msg[256];
#endif
#if defined(HAVE_GFX_WIDGETS)
         dispgfx_widget_t *p_dispwidget  = dispwidget_get_ptr();
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (slot > CORE_INSTANCE_SHADOW_SLOT && msg->msg)
         {
            snprintf(tagged_msg, sizeof(tagged_msg), "(P%u) %s",
                  CORE_INSTANCE_SLOT_CONSOLE(slot) + 1, msg->msg);
            tagged     = *msg;
            tagged.msg = tagged_msg;
            msg        = &tagged;
         }
#endif
#if defined(HAVE_GFX_WIDGETS)
         if (p_dispwidget->active)
         {
            /* msg->frames counts the core's frames, not 60 Hz ones */
            double fps = video_state_get_ptr()->av_info.timing.fps;
            if (fps <= 0.0)
               fps = 60.0;
            gfx_widget_set_libretro_message(
                  msg->msg,
                  (unsigned)((double)msg->frames * 1000.0 / fps + 0.5));
         }
         else
#endif
            runloop_msg_queue_push(msg->msg, strlen(msg->msg), 3, msg->frames,
                  true, NULL, MESSAGE_QUEUE_ICON_DEFAULT,
                  MESSAGE_QUEUE_CATEGORY_INFO);
         RARCH_LOG("[Environ] SET_MESSAGE: %s\n", msg->msg);
         break;
      }

      case RETRO_ENVIRONMENT_SET_MESSAGE_EXT:
      {
         const struct retro_message_ext *msg =
            (const struct retro_message_ext*)data;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         struct retro_message_ext tagged;
         char tagged_msg[256];

         /* an empty status message clears it, untagged */
         if (slot > CORE_INSTANCE_SHADOW_SLOT && msg->msg && *msg->msg)
         {
            snprintf(tagged_msg, sizeof(tagged_msg), "(P%u) %s",
                  CORE_INSTANCE_SLOT_CONSOLE(slot) + 1, msg->msg);
            tagged     = *msg;
            tagged.msg = tagged_msg;
            msg        = &tagged;
         }
#endif

         /* Log message, if required */
         if (msg->target != RETRO_MESSAGE_TARGET_OSD)
         {
            switch (msg->level)
            {
               case RETRO_LOG_DEBUG:
                  RARCH_DBG("[Environ] SET_MESSAGE_EXT: %s\n", msg->msg);
                  break;
               case RETRO_LOG_WARN:
                  RARCH_WARN("[Environ] SET_MESSAGE_EXT: %s\n", msg->msg);
                  break;
               case RETRO_LOG_ERROR:
                  RARCH_ERR("[Environ] SET_MESSAGE_EXT: %s\n", msg->msg);
                  break;
               case RETRO_LOG_INFO:
               default:
                  RARCH_LOG("[Environ] SET_MESSAGE_EXT: %s\n", msg->msg);
                  break;
            }
         }

         /* Display message via OSD, if required */
         if (msg->target != RETRO_MESSAGE_TARGET_LOG)
         {
            switch (msg->type)
            {
               /* Handle 'status' messages */
               case RETRO_MESSAGE_TYPE_STATUS:

                  /* core_status_msg belongs to the main thread, like
                   * the message queue: every writer and reader runs
                   * there. The libretro API has environment calls
                   * come from retro_run's thread, but a rogue core
                   * calling from its own worker is a thing that
                   * happens, so that case rides the same deferral as
                   * off-main message pushes and is applied by the
                   * drain at the top of the next iterate. */
#ifdef HAVE_THREADS
                  if (runloop_msg_queue_off_main(runloop_st))
                  {
                     runloop_defer_msg(runloop_st, msg->msg ? msg->msg : "",
                           0, msg->priority, msg->duration, false, NULL,
                           MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO,
                           true);
                     break;
                  }
#endif

                  /* If a message is already set, only overwrite
                   * it if the new message has the same or higher
                   * priority */
                  if (   !runloop_st->core_status_msg.len
                      || (runloop_st->core_status_msg.priority <= msg->priority))
                  {
                     if (msg->msg && *msg->msg)
                     {
                        runloop_core_status_copy(&runloop_st->core_status_msg, msg->msg);

                        /* Stored so the guard above bites: a status
                         * holds its priority for its lifetime, and
                         * lower-priority updates - clears included -
                         * bounce until it expires or a same-or-higher
                         * write lands. Every clear path zeroes this
                         * again. */
                        runloop_st->core_status_msg.priority = msg->priority;
                        runloop_st->core_status_msg.duration = (float)msg->duration;
                     }
                     else
                     {
                        /* Ensure sane behaviour if core sends an
                         * empty message */
                        runloop_st->core_status_msg.str[0] = '\0';
                        runloop_st->core_status_msg.priority = 0;
                        runloop_st->core_status_msg.duration = 0.0f;
                        runloop_st->core_status_msg.len      = 0;
                     }
                  }
                  break;

#if defined(HAVE_GFX_WIDGETS)
               /* Handle 'alternate' non-queued notifications */
               case RETRO_MESSAGE_TYPE_NOTIFICATION_ALT:
                  {
                     video_driver_state_t *video_st =
                        video_state_get_ptr();
                     dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();

                     if (p_dispwidget->active)
                        gfx_widget_set_libretro_message(
                              msg->msg, msg->duration);
                     else
                        runloop_core_msg_queue_push(
                              &video_st->av_info, msg);

                  }
                  break;

               /* Handle 'progress' messages */
               case RETRO_MESSAGE_TYPE_PROGRESS:
                  {
                     video_driver_state_t *video_st =
                        video_state_get_ptr();
                     dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();

                     if (p_dispwidget->active)
                        gfx_widget_set_progress_message(
                              msg->msg, msg->duration,
                              msg->priority, msg->progress);
                     else
                        runloop_core_msg_queue_push(
                              &video_st->av_info, msg);

                  }
                  break;
#endif
               /* Handle standard (queued) notifications */
               case RETRO_MESSAGE_TYPE_NOTIFICATION:
               default:
                  {
                     video_driver_state_t *video_st =
                        video_state_get_ptr();
                     runloop_core_msg_queue_push(
                           &video_st->av_info, msg);
                  }
                  break;
            }
         }
         break;
      }

      case RETRO_ENVIRONMENT_SET_ROTATION:
      {
         unsigned rotation       = *(const unsigned*)data;
         unsigned rotation_v[4]  = {0, 90, 180, 270};
         bool video_allow_rotate = settings->bools.video_allow_rotate;

         RARCH_LOG("[Environ] SET_ROTATION: \"%u\" (%u deg).\n", rotation, rotation_v[rotation % 4]);

         if (sys_info)
            sys_info->core_requested_rotation = rotation;

         if (!video_allow_rotate)
            return false;

         if (sys_info)
            sys_info->rotation = rotation;

         /* Compose with the user's configured rotation, as the menu
          * path and retroarch_get_rotation() do - passing the core's
          * raw value dropped the config offset until the user next
          * touched the rotation setting, and left the driver's
          * stored rotation out of step with retroarch_get_rotation. */
         if (!video_driver_set_rotation(
                  (rotation + settings->uints.video_rotation) % 4))
            return false;

         break;
      }

      case RETRO_ENVIRONMENT_SHUTDOWN:
      {
#ifdef HAVE_MENU
         struct menu_state *menu_st = menu_state_get_ptr();
#endif
         /* This case occurs when a core (internally)
          * requests a shutdown event */
         RARCH_LOG("[Environ] SHUTDOWN.\n");

         runloop_st->flags |= RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED
                            | RUNLOOP_FLAG_SHUTDOWN_INITIATED;
#ifdef HAVE_MENU
         /* Ensure that menu stack is flushed appropriately
          * after the core has stopped running */
         if (menu_st)
            menu_st->flags |= MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH;
#endif
         break;
      }

      case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
         RARCH_DBG("[Environ] SET_PERFORMANCE_LEVEL: %u (Deprecated).\n",
               *(const unsigned*)data);
         break;

      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         {
            const char *dir_system = settings->paths.directory_system;
            const char *fullpath   = path_get(RARCH_PATH_CONTENT);

            if (     (!dir_system || !*dir_system)
                  && (fullpath && *fullpath))
               RARCH_WARN("[Environ] SYSTEM DIR is empty, assume CONTENT DIR \"%s\".\n",
                          fullpath);

            *(const char**)data = runloop_system_dir(settings);
            RARCH_LOG("[Environ] GET_SYSTEM_DIRECTORY: \"%s\".\n",
                  *(const char**)data);
         }
         break;

      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = runloop_st->savefile_dir;
         RARCH_LOG("[Environ] GET_SAVE_DIRECTORY: \"%s\".\n",
               runloop_st->savefile_dir);
         break;

      case RETRO_ENVIRONMENT_GET_USERNAME:
         *(const char**)data = *settings->paths.username
            ? settings->paths.username : NULL;
         RARCH_LOG("[Environ] GET_USERNAME: \"%s\".\n",
               settings->paths.username);
         break;

      case RETRO_ENVIRONMENT_GET_LANGUAGE:
         /* Builds without HAVE_LANGEXTRA have no language setting and
          * hold English here, which is what their menus show. */
         {
            unsigned user_lang = *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE);
            *(unsigned *)data  = user_lang;
            RARCH_LOG("[Environ] GET_LANGUAGE: \"%u\".\n", user_lang);
         }
         break;

      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      {
         video_driver_state_t *video_st  =
            video_state_get_ptr();
         enum retro_pixel_format pix_fmt =
            *(const enum retro_pixel_format*)data;

#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* as the console env: the session frame was sized in it */
         if (     video_st->session_consoles >= 2
               && pix_fmt != video_st->pix_fmt)
            return false;
#endif
         switch (pix_fmt)
         {
            case RETRO_PIXEL_FORMAT_0RGB1555:
               RARCH_LOG("[Environ] SET_PIXEL_FORMAT: 0RGB1555.\n");
               break;

            case RETRO_PIXEL_FORMAT_RGB565:
               RARCH_LOG("[Environ] SET_PIXEL_FORMAT: RGB565.\n");
               break;
            case RETRO_PIXEL_FORMAT_XRGB8888:
               RARCH_LOG("[Environ] SET_PIXEL_FORMAT: XRGB8888.\n");
               break;
            case RETRO_PIXEL_FORMAT_SCRGB_RGBA16F:
               if (!video_driver_supports_fp16_source())
                  return false;
               RARCH_LOG("[Environ] SET_PIXEL_FORMAT: SCRGB_RGBA16F.\n");
               break;
            case RETRO_PIXEL_FORMAT_XRGB2101010:
               /* Always accepted: if the active video driver cannot present a
                * 10-bit source surface, the frame path transparently
                * down-converts to XRGB8888 (see video_driver_frame). */
               RARCH_LOG("[Environ] SET_PIXEL_FORMAT: XRGB2101010.\n");
               break;
            case RETRO_PIXEL_FORMAT_HDR10_2101010:
               /* Unlike the SDR formats this one is conditional.  The samples
                * are PQ-encoded Rec.2020 absolute luminance, which is only
                * meaningful on a 10-bit HDR presentation path: narrowed to 8
                * bits, or shown through the SDR path, PQ code values read as
                * ordinary gamma and the image comes out badly wrong rather
                * than merely coarse.  There is no safe silent fallback, so
                * refuse and let the core pick an SDR format instead.
                *
                * What can be tested here is limited by when this runs.
                * SET_PIXEL_FORMAT is issued from retro_load_game, i.e. during
                * CMD_EVENT_CORE_INIT, which precedes drivers_init: the video
                * driver has not yet created its swapchain for this session.
                * VIDEO_FLAG_HDR_SUPPORT is cleared at driver init and only
                * re-set once an HDR swapchain exists, so testing it here
                * always fails and would refuse the format on every machine.
                * The main window's HDR mode is the signal instead, unless
                * the D3D, WGL or Metal driver found its display SDR. */
               {
                  if (!video_driver_hdr10_source_allowed())
                  {
                     RARCH_LOG("[Environ] SET_PIXEL_FORMAT: HDR10_2101010 "
                           "refused (HDR output is off or the display "
                           "shows none).\n");
                     return false;
                  }
                  if (!video_driver_supports_10bit_source())
                  {
                     RARCH_LOG("[Environ] SET_PIXEL_FORMAT: HDR10_2101010 "
                           "refused (video driver has no 10-bit source "
                           "path).\n");
                     return false;
                  }
                  RARCH_LOG("[Environ] SET_PIXEL_FORMAT: HDR10_2101010.\n");
               }
               break;
            default:
               return false;
         }

         /* A cached frame in the old format cannot be drawn again
          * in the new one: its rows are the old format's size. */
         if (video_st->pix_fmt != pix_fmt)
            video_driver_cached_frame_invalidate();
         video_st->pix_fmt = pix_fmt;
         break;
      }

      case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
      {
         if (sys_info)
         {
            unsigned retro_id;
            const struct retro_input_descriptor *desc = NULL;
            memset((void*)&sys_info->input_desc_btn, 0,
                  sizeof(sys_info->input_desc_btn));

            desc = (const struct retro_input_descriptor*)data;

            for (; desc->description; desc++)
            {
               unsigned retro_port = desc->port;

               retro_id            = desc->id;

               if (desc->port >= MAX_USERS)
                  continue;

               if (desc->id >= RARCH_FIRST_CUSTOM_BIND)
                  continue;

               switch (desc->device)
               {
                  case RETRO_DEVICE_JOYPAD:
                     sys_info->input_desc_btn[retro_port]
                        [retro_id] = desc->description;
                     break;
                  case RETRO_DEVICE_ANALOG:
                     switch (retro_id)
                     {
                        case RETRO_DEVICE_ID_ANALOG_X:
                           switch (desc->index)
                           {
                              case RETRO_DEVICE_INDEX_ANALOG_LEFT:
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_LEFT_X_PLUS]  = desc->description;
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_LEFT_X_MINUS] = desc->description;
                                 break;
                              case RETRO_DEVICE_INDEX_ANALOG_RIGHT:
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_RIGHT_X_PLUS] = desc->description;
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_RIGHT_X_MINUS] = desc->description;
                                 break;
                           }
                           break;
                        case RETRO_DEVICE_ID_ANALOG_Y:
                           switch (desc->index)
                           {
                              case RETRO_DEVICE_INDEX_ANALOG_LEFT:
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_LEFT_Y_PLUS] = desc->description;
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_LEFT_Y_MINUS] = desc->description;
                                 break;
                              case RETRO_DEVICE_INDEX_ANALOG_RIGHT:
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_RIGHT_Y_PLUS] = desc->description;
                                 sys_info->input_desc_btn[retro_port]
                                    [RARCH_ANALOG_RIGHT_Y_MINUS] = desc->description;
                                 break;
                           }
                           break;
                        case RETRO_DEVICE_ID_JOYPAD_R2:
                           switch (desc->index)
                           {
                              case RETRO_DEVICE_INDEX_ANALOG_BUTTON:
                                 sys_info->input_desc_btn[retro_port]
                                    [retro_id] = desc->description;
                                 break;
                           }
                           break;
                        case RETRO_DEVICE_ID_JOYPAD_L2:
                           switch (desc->index)
                           {
                              case RETRO_DEVICE_INDEX_ANALOG_BUTTON:
                                 sys_info->input_desc_btn[retro_port]
                                    [retro_id] = desc->description;
                                 break;
                           }
                           break;
                     }
                     break;
               }
            }

            RARCH_LOG("[Environ] SET_INPUT_DESCRIPTORS.\n");

            {
               unsigned log_level = settings->uints.libretro_log_level;

               if (log_level == RETRO_LOG_DEBUG)
               {
                  unsigned input_driver_max_users = settings->uints.input_max_users;

                  for (p = 0; p < input_driver_max_users; p++)
                  {
                     unsigned mapped_port = input_remapping_user_port(p);

                     RARCH_DBG("%s %u:\n", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PORT), p + 1);

                     if (mapped_port >= MAX_USERS)
                        continue;

                     for (retro_id = 0; retro_id < RARCH_FIRST_CUSTOM_BIND; retro_id++)
                     {
                        enum msg_hash_enums _enum;
                        unsigned bind_index     = input_config_bind_order[retro_id];
                        const char *description = sys_info->input_desc_btn[mapped_port][bind_index];

                        if (!description)
                           continue;

                        _enum = (enum msg_hash_enums)(MENU_ENUM_LABEL_VALUE_INPUT_JOYPAD_B + bind_index);
                        RARCH_DBG("   \"%s\" => \"%s\"\n",
                              msg_hash_to_str(_enum), description);
                     }

                     for (retro_id = RARCH_FIRST_CUSTOM_BIND; retro_id < RARCH_ANALOG_BIND_LIST_END; retro_id++)
                     {
                        enum msg_hash_enums _enum;
                        unsigned bind_index     = input_config_bind_order[retro_id];
                        const char *description = sys_info->input_desc_btn[mapped_port][bind_index];

                        if (!description)
                           continue;

                        _enum = (enum msg_hash_enums)(MENU_ENUM_LABEL_VALUE_INPUT_ANALOG_LEFT_X_PLUS
                              + bind_index - RARCH_FIRST_CUSTOM_BIND);
                        RARCH_DBG("   \"%s\" => \"%s\"\n",
                              msg_hash_to_str(_enum), description);
                     }
                  }
               }
            }

            inst->flags |=
               RETRO_CORE_FLAG_HAS_SET_INPUT_DESCRIPTORS;
         }
         break;
      }

      case RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK:
      {
         input_driver_state_t
            *input_st                               = input_state_get_ptr();
         const struct retro_keyboard_callback *info =
            (const struct retro_keyboard_callback*)data;
         retro_keyboard_event_t *frontend_key_event = &runloop_st->frontend_key_event;
         retro_keyboard_event_t *key_event          = core_instance_key_event(inst);

         RARCH_LOG("[Environ] SET_KEYBOARD_CALLBACK.\n");

         if (key_event)
            *key_event                  = info->callback;

         if (frontend_key_event && key_event)
            *frontend_key_event         = *key_event;

         /* If a core calls RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK,
          * then it is assumed that Game Focus mode is desired */
         input_st->game_focus_state.core_requested = true;

         break;
      }

      case RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION:
         RARCH_LOG("[Environ] GET_DISK_CONTROL_INTERFACE_VERSION.\n");
         /* Current API version is 1 */
         *(unsigned *)data = 1;
         break;

      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE:
         {
            const struct retro_disk_control_callback *control_cb =
                  (const struct retro_disk_control_callback*)data;

            if (sys_info)
            {
               RARCH_LOG("[Environ] SET_DISK_CONTROL_INTERFACE.\n");
               disk_control_set_callback(&sys_info->disk_control, control_cb);
            }
         }
         break;

      case RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE:
         {
            const struct retro_disk_control_ext_callback *control_cb =
                  (const struct retro_disk_control_ext_callback*)data;

            if (sys_info)
            {
               RARCH_LOG("[Environ] SET_DISK_CONTROL_EXT_INTERFACE.\n");
               disk_control_set_ext_callback(&sys_info->disk_control, control_cb);
            }
         }
         break;

      case RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER:
         {
            unsigned *cb = (unsigned*)data;
            settings_t *settings          = config_get_ptr();
            const char *video_driver_name = settings->arrays.video_driver;
            bool driver_switch_enable     = settings->bools.driver_switch_enable;
            RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER, video driver: \"%s\"...\n", video_driver_name);
            if (memcmp(video_driver_name, "glcore", sizeof("glcore")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_OPENGL_CORE;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_OPENGL_CORE.\n");
            }
            else if (memcmp(video_driver_name, "gl", sizeof("gl")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_OPENGL;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_OPENGL.\n");
            }
            else if (memcmp(video_driver_name, "vulkan", sizeof("vulkan")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_VULKAN;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_VULKAN.\n");
            }
            else if (memcmp(video_driver_name, "d3d11", sizeof("d3d11")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_D3D11;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_D3D11.\n");
            }
            else if (memcmp(video_driver_name, "d3d12", sizeof("d3d12")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_D3D12;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_D3D12.\n");
            }
            else if (memcmp(video_driver_name, "d3d9_hlsl", sizeof("d3d9_hlsl")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_D3D9;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_D3D9.\n");
            }
            else if (memcmp(video_driver_name, "deko3d", sizeof("deko3d")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_DEKO3D;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_DEKO3D.\n");
            }
            else if (memcmp(video_driver_name, "metal", sizeof("metal")) == 0)
            {
               *cb = RETRO_HW_CONTEXT_METAL;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_METAL.\n");
            }
            else
            {
               *cb = RETRO_HW_CONTEXT_NONE;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_NONE.\n");
            }
#ifdef CORE_INSTANCE_HAVE_CONSOLES
            /* what a session's consoles can share, a driver switch away */
            if (     core_session_pending()
                  && *cb != RETRO_HW_CONTEXT_NONE
                  && !video_session_hw_supported(
                     (enum retro_hw_context_type)*cb))
            {
#ifdef HAVE_VULKAN
               *cb = RETRO_HW_CONTEXT_VULKAN;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_VULKAN for the session.\n");
#else
               *cb = RETRO_HW_CONTEXT_OPENGL_CORE;
               RARCH_LOG("[Environ] GET_PREFERRED_HW_RENDER: RETRO_HW_CONTEXT_OPENGL_CORE for the session.\n");
#endif
            }
#endif
            if (!driver_switch_enable)
            {
               RARCH_LOG("[Environ] Driver switching disabled, GET_PREFERRED_HW_RENDER will be ignored.\n");
               return false;
            }
            break;
         }

      case RETRO_ENVIRONMENT_SET_HW_RENDER:
      case RETRO_ENVIRONMENT_SET_HW_RENDER | RETRO_ENVIRONMENT_EXPERIMENTAL:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* the session closes outside the core's call, unless the core
          * goes on to ask for a context that its consoles can share */
         if (     core_session_pending()
               && (    !data
                    || !video_session_hw_supported(
                        ((const struct retro_hw_render_callback*)data)
                           ->context_type)))
         {
            core_session_refuse_hw_render();
            return false;
         }
#endif
      {
         settings_t *settings                 = config_get_ptr();
         struct retro_hw_render_callback *cb  =
            (struct retro_hw_render_callback*)data;
         video_driver_state_t *video_st       =
            video_state_get_ptr();
         struct retro_hw_render_callback *hwr =
            VIDEO_DRIVER_GET_HW_CONTEXT_INTERNAL(video_st);

         if (!cb)
         {
            RARCH_ERR("[Environ] SET_HW_RENDER: No valid callback passed, returning...\n");
            return false;
         }

         /* A refusal is the answer to one probe: cores walk a list
          * of context types until one is accepted, so it is a warning
          * here and the core decides whether it was fatal. */
         if (!dynamic_request_hw_context(
                  cb->context_type, cb->version_minor, cb->version_major))
         {
            RARCH_WARN("[Environ] SET_HW_RENDER: Context refused, the core may request another.\n");
            return false;
         }

         if (!dynamic_verify_hw_context(
                  settings->arrays.video_driver,
                  settings->bools.driver_switch_enable,
                  cb->context_type, cb->version_minor, cb->version_major))
         {
            RARCH_ERR("[Environ] SET_HW_RENDER: Dynamic verify HW context failed.\n");
            return false;
         }

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE)
         /* TODO/FIXME - should check first if an OpenGL
          * driver is running */
         if (cb->context_type == RETRO_HW_CONTEXT_OPENGL_CORE)
         {
            /* Ensure that the rest of the frontend knows
             * we have a core context */
            gfx_ctx_flags_t flags;
            flags.flags = 0;
            BIT32_SET(flags.flags, GFX_CTX_FLAGS_GL_CORE_CONTEXT);

            video_context_driver_set_flags(&flags);
         }
#endif

         cb->get_current_framebuffer = video_driver_get_current_framebuffer_slot[slot];
         cb->get_proc_address        = video_driver_get_proc_address;

         /* Old ABI. Don't copy garbage. */
         if (cmd & RETRO_ENVIRONMENT_EXPERIMENTAL)
         {
            memcpy(hwr,
                  cb, offsetof(struct retro_hw_render_callback, stencil));
            memset((uint8_t*)hwr + offsetof(struct retro_hw_render_callback, stencil),
               0, sizeof(*cb) - offsetof(struct retro_hw_render_callback, stencil));
         }
         else
            memcpy(hwr, cb, sizeof(*cb));

         /* Publish the type for cross-thread
          * video_driver_is_hw_context() readers, after the copy has
          * landed; see hw_context_type in video_driver.h. */
         retro_atomic_store_release_int(
               &video_st->hw_context_type, (int)cb->context_type);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            core_session_grant_hw_render();
#endif
#ifdef DEBUG
         RARCH_DBG("[Environ] Reached end of SET_HW_RENDER.\n");
#endif
         break;
      }

      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      {
         bool state = *(const bool*)data;
         RARCH_LOG("[Environ] SET_SUPPORT_NO_GAME: %s.\n", state ? "yes" : "no");

         sys_info->load_no_content = state;
         if (state)
            content_set_does_not_need_content();
         else
            content_unset_does_not_need_content();
         break;
      }

      case RETRO_ENVIRONMENT_GET_LIBRETRO_PATH:
      {
         const char **path = (const char**)data;
         RARCH_LOG("[Environ] GET_LIBRETRO_PATH.\n");
#ifdef HAVE_DYNAMIC
         *path = path_get(RARCH_PATH_CORE);
#else
         *path = NULL;
#endif
         break;
      }

      case RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            return false;
#endif
#ifdef HAVE_THREADS
      {
         recording_state_t *rec_st   = recording_state_get_ptr();
         audio_driver_state_t
            *audio_st                = audio_state_get_ptr();
         const struct
            retro_audio_callback *cb = (const struct retro_audio_callback*)data;
         RARCH_LOG("[Environ] SET_AUDIO_CALLBACK.\n");
#ifdef HAVE_NETWORKING
         if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
            return false;
#endif
         if (rec_st->data) /* A/V sync is a must. */
            return false;
         if (cb)
            audio_st->callback = *cb;
      }
      break;
#else
      return false;
#endif

      case RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK:
      {
         const struct retro_frame_time_callback *info =
            (const struct retro_frame_time_callback*)data;

         RARCH_LOG("[Environ] SET_FRAME_TIME_CALLBACK.\n");
#ifdef HAVE_NETWORKING
         /* retro_run() will be called in very strange and
          * mysterious ways, have to disable it. */
         if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
            return false;
#endif
         *core_instance_frame_time(inst) = *info;
         break;
      }

      case RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK:
      {
         const struct retro_audio_buffer_status_callback *info =
            (const struct retro_audio_buffer_status_callback*)data;

         RARCH_LOG("[Environ] SET_AUDIO_BUFFER_STATUS_CALLBACK.\n");

         if (info)
            core_instance_audio_buffer_status(inst)->callback = info->callback;
         else
            core_instance_audio_buffer_status(inst)->callback = NULL;

         break;
      }

      case RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY:
      {
         unsigned audio_latency_default = settings->uints.audio_latency;
         unsigned audio_latency_current =
                      (runloop_st->audio_latency > audio_latency_default)
                     ? runloop_st->audio_latency : audio_latency_default;
         unsigned audio_latency_new;
#ifdef HAVE_MICROPHONE
         unsigned microphone_latency_current = MAX(
               runloop_st->audio_latency, settings->uints.microphone_latency);
#endif

         RARCH_LOG("[Environ] SET_MINIMUM_AUDIO_LATENCY.\n");

         /* Sanitise input latency value */
         runloop_st->audio_latency    = 0;
         if (data)
            runloop_st->audio_latency = *(const unsigned*)data;
         if (runloop_st->audio_latency > 512)
         {
            RARCH_WARN("[Environ] Requested audio latency of %u ms - limiting to maximum of 512 ms.\n",
                  runloop_st->audio_latency);
            runloop_st->audio_latency = 512;
         }

         /* Determine new set-point latency value */
         if (runloop_st->audio_latency >= audio_latency_default)
            audio_latency_new = runloop_st->audio_latency;
         else
         {
            if (runloop_st->audio_latency != 0)
               RARCH_WARN("[Environ] Requested audio latency of %u ms is less than frontend default of %u ms."
                     " Using frontend default.\n",
                     runloop_st->audio_latency, audio_latency_default);

            audio_latency_new = audio_latency_default;
         }

         /* A staged load applies the request when its drivers start. */
         if (video_state_get_ptr()->data && !runloop_is_content_switching())
         {
            if (MAX(audio_latency_new, settings->uints.audio_latency_floor)
                  != MAX(audio_latency_current, settings->uints.audio_latency_floor))
            {
               RARCH_LOG("[Environ] Setting audio latency to %u ms.\n", audio_latency_new);
               command_event(CMD_EVENT_AUDIO_REINIT, NULL);
            }
#ifdef HAVE_MICROPHONE
            if (     settings->bools.microphone_enable
                  && microphone_latency_current != MAX(
                        runloop_st->audio_latency, settings->uints.microphone_latency))
               command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
#endif
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
      {
         struct retro_rumble_interface *iface =
            (struct retro_rumble_interface*)data;

         RARCH_LOG("[Environ] GET_RUMBLE_INTERFACE.\n");
         iface->set_rumble_state = input_set_rumble_state_slot[slot];
         break;
      }

      case RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES:
      {
         uint64_t *mask       = (uint64_t*)data;
         input_driver_state_t
            *input_st         = input_state_get_ptr();

         RARCH_LOG("[Environ] GET_INPUT_DEVICE_CAPABILITIES.\n");

         if (     !input_st->current_driver->get_capabilities
               || !input_st->current_data)
            return false;

         *mask = input_driver_get_capabilities();
         break;
      }

      case RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE:
      {
         settings_t *settings                 = config_get_ptr();
         bool input_sensors_enable            = settings->bools.input_sensors_enable;
         struct retro_sensor_interface *iface = (struct retro_sensor_interface*)data;

         RARCH_LOG("[Environ] GET_SENSOR_INTERFACE.\n");

         if (!input_sensors_enable)
            return false;

         iface->set_sensor_state = input_core_set_sensor_state_slot[slot];
         iface->get_sensor_input = input_core_get_sensor_state_slot[slot];
         break;
      }
      case RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE:
      {
         struct retro_camera_callback *cb =
            (struct retro_camera_callback*)data;
         camera_driver_state_t *camera_st = camera_state_get_ptr();

         /* Frames go to instance 0's callbacks */
         if (slot != CORE_INSTANCE_MAIN_SLOT)
            return false;

         RARCH_LOG("[Environ] GET_CAMERA_INTERFACE.\n");
         cb->start                        = driver_camera_start;
         cb->stop                         = driver_camera_stop;
         camera_st->v2                    = false;

         /* The planar callback sits past the end of the struct an
          * older core allocated; its caps bit says the field exists */
         memcpy(&camera_st->cb, cb,
               offsetof(struct retro_camera_callback, frame_planar));
         camera_st->cb.frame_planar       =
            (cb->caps & (UINT64_C(1) << RETRO_CAMERA_BUFFER_PLANAR))
            ? cb->frame_planar : NULL;
         camera_st->active                = (cb->caps != 0);
         break;
      }

      case RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2:
      {
         struct retro_camera_callback_v2 *cb =
            (struct retro_camera_callback_v2*)data;
         camera_driver_state_t *camera_st = camera_state_get_ptr();

         /* Frames go to instance 0's callbacks */
         if (slot != CORE_INSTANCE_MAIN_SLOT || !cb
               || cb->interface_version < 2)
            return false;

         RARCH_LOG("[Environ] GET_CAMERA_INTERFACE_V2.\n");
         cb->interface_version            = 2;
         cb->start                        = driver_camera_start;
         cb->stop                         = driver_camera_stop;
         cb->get_status                   = camera_driver_get_status;
         cb->get_frame_info               = camera_driver_get_frame_info;

         memset(&camera_st->cb, 0, sizeof(camera_st->cb));
         camera_st->cb.caps                  = cb->caps;
         camera_st->cb.width                 = cb->width;
         camera_st->cb.height                = cb->height;
         camera_st->cb.start                 = driver_camera_start;
         camera_st->cb.stop                  = driver_camera_stop;
         camera_st->cb.frame_raw_framebuffer = cb->frame_raw_framebuffer;
         camera_st->cb.frame_opengl_texture  = cb->frame_opengl_texture;
         camera_st->cb.frame_planar          = cb->frame_planar;
         camera_st->cb.initialized           = cb->initialized;
         camera_st->cb.deinitialized         = cb->deinitialized;
         camera_st->v2                       = true;
         camera_st->active                   = (cb->caps != 0);
         break;
      }

      case RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE:
      {
         struct retro_location_callback *cb =
            (struct retro_location_callback*)data;
         location_driver_state_t *loc_st = location_state_get_ptr();

         /* Instance 0 keeps the location callbacks */
         if (slot != CORE_INSTANCE_MAIN_SLOT)
            return false;

         RARCH_LOG("[Environ] GET_LOCATION_INTERFACE.\n");
         cb->start                       = driver_location_start;
         cb->stop                        = driver_location_stop;
         cb->get_position                = driver_location_get_position;
         cb->set_interval                = driver_location_set_interval;

         if (sys_info)
            sys_info->location_cb        = *cb;

         loc_st->active                  = true;
         break;
      }

      case RETRO_ENVIRONMENT_GET_VIDEO_DECODE_INTERFACE:
#ifdef HAVE_RMP4
         {
            struct retro_video_decode_interface *iface =
               (struct retro_video_decode_interface*)data;
            if (!iface || (iface->interface_version < 1
                  || iface->interface_version > RETRO_VIDEO_DECODE_INTERFACE_VERSION))
               return false;
            RARCH_LOG("[Environ] GET_VIDEO_DECODE_INTERFACE: H.264 with CPU planes.\n");
            iface->open = runloop_video_decode_open;
            iface->decode = runloop_video_decode;
            iface->drain = runloop_video_decode_drain;
            iface->close = runloop_video_decode_close;
            if (iface->interface_version >= 2)
            {
               iface->decode_ex = runloop_video_decode_ex;
               iface->drain_ex  = runloop_video_decode_drain_ex;
               iface->get_frame = runloop_video_decode_get_frame;
            }
            if (iface->interface_version >= 3)
               iface->get_gpu_frame = runloop_video_decode_get_gpu_frame;
            if (iface->interface_version >= 4)
            {
               iface->set_tag = runloop_video_decode_set_tag;
               iface->get_tag = runloop_video_decode_get_tag;
            }
            return true;
         }
#else
         return false;
#endif
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
      {
         struct retro_log_callback *cb = (struct retro_log_callback*)data;

         RARCH_LOG("[Environ] GET_LOG_INTERFACE.\n");
         cb->log = libretro_log_slot[slot];
         break;
      }

      case RETRO_ENVIRONMENT_GET_PERF_INTERFACE:
      {
         struct retro_perf_callback *cb = (struct retro_perf_callback*)data;

         RARCH_LOG("[Environ] GET_PERF_INTERFACE.\n");
         cb->get_time_usec    = cpu_features_get_time_usec;
         cb->get_cpu_features = cpu_features_get;
         cb->get_perf_counter = cpu_features_get_perf_counter;

         cb->perf_register    = runloop_perf_register_slot[slot];
         cb->perf_start       = core_performance_counter_start;
         cb->perf_stop        = core_performance_counter_stop;
         cb->perf_log         = runloop_perf_log;
         break;
      }

      case RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY:
      {
         const char **dir            = (const char**)data;
         const char *dir_core_assets = settings->paths.directory_core_assets;

         *dir = *dir_core_assets ? dir_core_assets : NULL;
         RARCH_LOG("[Environ] GET_CORE_ASSETS_DIRECTORY: \"%s\".\n",
               dir_core_assets);
         break;
      }

      case RETRO_ENVIRONMENT_GET_PLAYLIST_DIRECTORY:
      {
         const char **dir            = (const char**)data;
         const char *dir_playlist    = settings->paths.directory_playlist;

         *dir = *dir_playlist ? dir_playlist : NULL;
         RARCH_LOG("[Environ] GET_PLAYLIST_DIRECTORY: \"%s\".\n",
               dir_playlist);
         break;
      }

      case RETRO_ENVIRONMENT_GET_FILE_BROWSER_START_DIRECTORY:
      {
         const char **dir            = (const char**)data;
         const char *dir_content     = settings->paths.directory_menu_content;

         *dir = *dir_content ? dir_content : NULL;
         RARCH_LOG("[Environ] GET_FILE_BROWSER_START_DIRECTORY: \"%s\".\n",
               dir_content);
         break;
      }

      case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* console 0's own; the driver keeps the session frame */
         if (core_session_pending() && data)
         {
            struct retro_system_av_info session_info;
            runloop_st->consoles[0].av_info =
               *(const struct retro_system_av_info*)data;
            session_info        = video_state_get_ptr()->av_info;
            session_info.timing = runloop_st->consoles[0].av_info.timing;
            core_session_av_changed(0, true);
            return runloop_set_system_av_info(&session_info);
         }
#endif
         return runloop_set_system_av_info(
               (const struct retro_system_av_info*)data);

      case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
      {
         size_t i;
         const struct retro_subsystem_info *info =
               (const struct retro_subsystem_info*)data;

         for (i = 0; info[i].ident; i++) {}

         if (sys_info)
         {
            struct retro_subsystem_info *info_ptr = NULL;
            free(sys_info->subsystem.data);
            sys_info->subsystem.data = NULL;
            sys_info->subsystem.size = 0;

            info_ptr = (struct retro_subsystem_info*)
                  malloc(i * sizeof(*info_ptr));

            if (!info_ptr)
               return false;

            sys_info->subsystem.data = info_ptr;

            memcpy(sys_info->subsystem.data, info,
                  i * sizeof(*sys_info->subsystem.data));
            sys_info->subsystem.size                 = (unsigned)i;
            /* The menu lists these, the running core's own, whether or
             * not a probe read them first (a checked load's doesn't) */
            runloop_st->subsystem_current_count      =
                  i <= SUBSYSTEM_MAX_SUBSYSTEMS
                  ? (unsigned)i
                  : SUBSYSTEM_MAX_SUBSYSTEMS;
            inst->flags                             |=
                  RETRO_CORE_FLAG_HAS_SET_SUBSYSTEMS;
         }
         break;
      }

      case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
      {
         size_t i, j;
         const struct retro_controller_info *info
                                 = (const struct retro_controller_info*)data;
         unsigned log_level      = settings->uints.libretro_log_level;

         RARCH_LOG("[Environ] SET_CONTROLLER_INFO.\n");

         for (i = 0; info[i].types; i++)
         {
            if (log_level != RETRO_LOG_DEBUG)
               continue;

            RARCH_DBG("%s %u:\n", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PORT), i + 1);

            for (j = 0; j < info[i].num_types; j++)
               if (info[i].types[j].desc)
                  RARCH_DBG("   \"%s\" (%u)\n",
                        info[i].types[j].desc,
                     info[i].types[j].id);
         }

         if (sys_info)
         {
            struct retro_controller_info *info_ptr = NULL;

            free(sys_info->ports.data);
            sys_info->ports.data = NULL;
            sys_info->ports.size = 0;

            if (!(info_ptr = (struct retro_controller_info*)
                     calloc(i, sizeof(*info_ptr))))
               return false;

            sys_info->ports.data = info_ptr;
            memcpy(sys_info->ports.data, info,
                  i * sizeof(*sys_info->ports.data));
            sys_info->ports.size = (unsigned)i;
         }
         break;
      }

      case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
      {
         if (sys_info)
         {
            size_t i;
            const struct retro_memory_map *mmaps        =
                  (const struct retro_memory_map*)data;
            struct retro_memory_descriptor *descriptors =
                  sys_info->mmaps.descriptors;
            unsigned count                              = mmaps->num_descriptors;
            unsigned int log_level                      = settings->uints.libretro_log_level;

            RARCH_LOG("[Environ] SET_MEMORY_MAPS.\n");

            sys_info->mmaps.generation = ++runloop_mmap_generation;

            /* A map of the same size is completed in the array the last
             * one used; preprocessing rewrites descriptors, so the core's
             * own array cannot be lent */
            if (count != sys_info->mmaps.num_descriptors)
            {
               free(descriptors);
               descriptors                     = NULL;
               sys_info->mmaps.descriptors     = NULL;
               sys_info->mmaps.num_descriptors = 0;
               if (count)
               {
                  if ((size_t)count > (size_t)-1 / sizeof(*descriptors))
                     return false;
                  if (!(descriptors = (struct retro_memory_descriptor*)
                           malloc(count * sizeof(*descriptors))))
                     return false;
               }
            }

            if (count)
               memcpy(descriptors, mmaps->descriptors,
                     count * sizeof(*descriptors));

            sys_info->mmaps.descriptors     = descriptors;
            sys_info->mmaps.num_descriptors = count;

            memdesc_preprocess(descriptors, count);

#ifdef HAVE_CHEEVOS
            rcheevos_refresh_memory();
#endif
#ifdef HAVE_CHEATS
            if (cheat_manager_state.memory_initialized)
            {
               cheat_manager_initialize_memory(NULL, 0, true);
               cheat_manager_apply_retro_cheats();
            }
#endif

            if (log_level != RETRO_LOG_DEBUG)
               break;

            if (sizeof(void *) == 8)
               RARCH_DBG("ndx flags  ptr              offset   start    select   disconn  len      addrspace\n");
            else
               RARCH_DBG("ndx flags  ptr          offset   start    select   disconn  len      addrspace\n");

            for (i = 0; i < sys_info->mmaps.num_descriptors; i++)
            {
               char flags[7];
               const struct retro_memory_descriptor *desc =
                  &sys_info->mmaps.descriptors[i];

               flags[0]    = 'M';
               if (     (desc->flags & RETRO_MEMDESC_MINSIZE_8) == RETRO_MEMDESC_MINSIZE_8)
                  flags[1] = '8';
               else if ((desc->flags & RETRO_MEMDESC_MINSIZE_4) == RETRO_MEMDESC_MINSIZE_4)
                  flags[1] = '4';
               else if ((desc->flags & RETRO_MEMDESC_MINSIZE_2) == RETRO_MEMDESC_MINSIZE_2)
                  flags[1] = '2';
               else
                  flags[1] = '1';

               flags[2] = 'A';
               if (     (desc->flags & RETRO_MEMDESC_ALIGN_8) == RETRO_MEMDESC_ALIGN_8)
                  flags[3] = '8';
               else if ((desc->flags & RETRO_MEMDESC_ALIGN_4) == RETRO_MEMDESC_ALIGN_4)
                  flags[3] = '4';
               else if ((desc->flags & RETRO_MEMDESC_ALIGN_2) == RETRO_MEMDESC_ALIGN_2)
                  flags[3] = '2';
               else
                  flags[3] = '1';

               flags[4] = (desc->flags & RETRO_MEMDESC_BIGENDIAN) ? 'B' : 'b';
               flags[5] = (desc->flags & RETRO_MEMDESC_CONST)     ? 'C' : 'c';
               flags[6] = 0;

               RARCH_DBG("%03u %s %p %08X %08X %08X %08X %08X %s\n",
                     i + 1, flags, desc->ptr, desc->offset, desc->start,
                     desc->select, desc->disconnect, desc->len,
                     desc->addrspace ? desc->addrspace : "");
            }
         }
         else
         {
            RARCH_WARN("[Environ] SET_MEMORY_MAPS, but system pointer not initialized.\n");
         }
         break;
      }

      case RETRO_ENVIRONMENT_SET_GEOMETRY:
      {
         video_driver_state_t *video_st           = video_state_get_ptr();
         struct retro_game_geometry  *geom        = &video_st->av_info.geometry;
         const struct retro_game_geometry *in_geom= (const struct retro_game_geometry*)data;
         bool base_size_changed;
         bool aspect_changed;
         bool viewport_changed;

         if (!in_geom)
            return false;

#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* console 0's own: its cell shows it from the next present */
         if (core_session_pending())
         {
            struct retro_game_geometry *own =
               &runloop_st->consoles[0].av_info.geometry;
            own->base_width   = in_geom->base_width;
            own->base_height  = in_geom->base_height;
            own->aspect_ratio = in_geom->aspect_ratio;
            core_session_av_changed(0, false);
            break;
         }
#endif

         base_size_changed = geom->base_width != in_geom->base_width
                          || geom->base_height != in_geom->base_height;
         aspect_changed = geom->aspect_ratio != in_geom->aspect_ratio;
         viewport_changed = base_size_changed
               || (aspect_changed && runloop_aspect_hint_changes_viewport(
                        settings, geom, in_geom));

         if (     verbosity_get_log_level() == RETRO_LOG_DEBUG
               && verbosity_is_enabled())
         {
            if (base_size_changed || aspect_changed)
               RARCH_DBG("[Environ] SET_GEOMETRY: %ux%u, Aspect: %.3f.\n",
                     in_geom->base_width, in_geom->base_height, in_geom->aspect_ratio);
            else
               RARCH_DBG("[Environ] SET_GEOMETRY.\n");
         }

         /* Can potentially be called every frame,
          * don't do anything unless required. */
         if (base_size_changed || aspect_changed)
         {
            if (base_size_changed)
            {
               geom->base_width  = in_geom->base_width;
               geom->base_height = in_geom->base_height;
            }
            if (aspect_changed)
               geom->aspect_ratio = in_geom->aspect_ratio;

            if (viewport_changed)
            {
               command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);

               if (settings->bools.video_frame_delay_auto)
                  video_st->frame_delay_pause = true;
            }

            /* TODO: Figure out what to do, if anything, with
               recording. */
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            return false;
#endif
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         struct retro_framebuffer *fb   = (struct retro_framebuffer*)data;

         if (
                  video_st->poke
               && video_st->poke->get_current_software_framebuffer
               && video_st->poke->get_current_software_framebuffer(
                  video_st->data, fb))
            return true;

         return false;
      }

      case RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE:
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         const struct retro_hw_render_interface **iface = (const struct retro_hw_render_interface **)data;

         if (
                  video_st->poke
               && video_st->poke->get_hw_render_interface
               && video_st->poke->get_hw_render_interface(
                  video_st->data, iface))
         {
            /* what the core holds from here on */
            video_driver_hw_render_interface_note(*iface);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
            if (video_session_hw_active())
            {
               *iface = video_session_hw_interface(
                     CORE_INSTANCE_SLOT_CONSOLE(slot), *iface);
               return *iface != NULL;
            }
#endif
            return true;
         }

         return false;
      }

      case RETRO_ENVIRONMENT_GET_HW_SHARED_CONTEXT_INTERFACE:
      {
         const struct retro_hw_shared_context_interface **iface =
            (const struct retro_hw_shared_context_interface **)data;
         const struct retro_hw_shared_context_interface *got =
            video_driver_hw_shared_context_interface();
         if (!got)
            return false;
         if (iface)
            *iface = got;
         return true;
      }

      case RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE:
      {
#ifdef HAVE_TEMPORAL_UPSCALER
         const struct retro_hw_render_upscaler_interface **iface =
            (const struct retro_hw_render_upscaler_interface **)data;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* one frame's inputs, not several consoles' */
         if (core_session_pending())
            return false;
#endif
         video_upscaler_note_wanted();
         if (iface && (*iface = video_upscaler_get_interface()))
            return true;
#endif
         return false;
      }

      case RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* the registry is one content's: every console keeps its .srm */
         if (core_session_pending())
            return false;
#endif
         return save_items_get_frontend_interface(
               (struct retro_save_frontend_interface*)data,
               RETRO_SAVE_INSTANCE_PRIMARY,
#if defined(HAVE_COMPRESSION)
               config_get_ptr()->uints.save_file_compression
#else
               RETRO_SAVE_COMPRESSION_OFF
#endif
               );

      case RETRO_ENVIRONMENT_SET_SAVE_INTERFACE:
      {
         struct save_items_paths paths;
         const char *left_out;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            return false;
#endif
#ifdef HAVE_THREADS
         /* As save_items_can_register(), but the issues are the main
          * thread's */
         if (runloop_in_worker_ask(runloop_st))
         {
            RARCH_ERR("[Core] SET_SAVE_INTERFACE refused: made from inside "
                  "the core's retro_get_memory_size() or "
                  "retro_get_memory_data(), on another thread; a core makes "
                  "it from retro_run().\n");
            return false;
         }
#endif
         if (!save_items_can_register())
            return false;
#ifdef HAVE_THREADS
         save_items_check_caller(runloop_st->system.info.library_name,
               runloop_msg_queue_off_main(runloop_st));
#else
         save_items_check_caller(runloop_st->system.info.library_name,
               false);
#endif
         /* Inside retro_unload_game() (libretro.h) or retro_deinit():
          * changes nothing */
         if (save_items_state_get_ptr()->unloading)
            return true;
         runloop_save_items_paths(runloop_st, &paths);
         if (!save_items_register(
                  (const struct retro_save_interface*)data, &paths))
         {
            if (save_items_take_refusal())
               runloop_save_items_notice(NULL);
            /* A refused set ended the one before. */
            if (save_items_state_get_ptr()->dropped)
               event_save_items_registered();
            save_items_drop_previous();
            return false;
         }
         while ((left_out = save_items_take_left_out()))
            runloop_save_items_notice(left_out);
         event_save_items_registered();
         save_items_drop_previous();
         break;
      }

      case RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS:
#ifdef HAVE_CHEEVOS
         {
            bool state = *(const bool*)data;

            RARCH_LOG("[Environ] SET_SUPPORT_ACHIEVEMENTS: %s.\n", state ? "yes" : "no");
            rcheevos_set_support_cheevos(state);
         }
#endif
         break;

      case RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE:
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         const struct retro_hw_render_context_negotiation_interface *iface =
               (const struct retro_hw_render_context_negotiation_interface*)data;

         RARCH_LOG("[Environ] SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE.\n");
         video_st->hw_render_context_negotiation = iface;
         break;
      }

      case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS:
      case RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS_2:
      {
         uint64_t *quirks = (uint64_t *) data;

         RARCH_LOG("[Environ] SET_SERIALIZATION_QUIRKS.\n");
         inst->serialization_quirks_v = *quirks;
         break;
      }

      case RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* The consoles draw in one context: none can expect to find its
          * state as it left it. */
         if (core_session_pending())
            return false;
#endif
#if defined(HAVE_LIBNX) && !defined(__SWITCH2__)
         RARCH_LOG("[Environ] SET_HW_SHARED_CONTEXT: Ignored for now.\n");
         /* TODO/FIXME - Force this off for now for Switch
          * until shared HW context can work there */
         return false;
#else
         RARCH_LOG("[Environ] SET_HW_SHARED_CONTEXT.\n");
         runloop_st->flags |= RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT;
#endif
         break;

      case RETRO_ENVIRONMENT_GET_VFS_INTERFACE:
      {
         const uint32_t supported_vfs_version = 7;
         static struct retro_vfs_interface vfs_iface =
         {
            /* VFS API v1 */
            retro_vfs_file_get_path_impl,
            retro_vfs_file_open_impl,
            retro_vfs_file_close_impl,
            retro_vfs_file_size_impl,
            retro_vfs_file_tell_impl,
            retro_vfs_file_seek_impl,
            retro_vfs_file_read_impl,
            retro_vfs_file_write_impl,
            retro_vfs_file_flush_impl,
            retro_vfs_file_remove_impl,
            retro_vfs_file_rename_impl,
            /* VFS API v2 */
            retro_vfs_file_truncate_impl,
            /* VFS API v3 */
            retro_vfs_stat_impl,
            retro_vfs_mkdir_impl,
            retro_vfs_opendir_impl,
            retro_vfs_readdir_impl,
            retro_vfs_dirent_get_name_impl,
            retro_vfs_dirent_is_dir_impl,
            retro_vfs_closedir_impl,
             /* VFS API v4 */
            retro_vfs_stat_64_impl,
             /* VFS API v5 */
            retro_vfs_set_readonly_impl,
            retro_vfs_get_mtime_impl,
            retro_vfs_set_mtime_impl,
            retro_vfs_copy_begin_impl,
            retro_vfs_copy_step_impl,
            retro_vfs_copy_close_impl,
            retro_vfs_dirent_stat_impl,
             /* VFS API v6 */
            retro_vfs_file_read_at_impl,
            retro_vfs_file_write_at_impl,
             /* VFS API v7 */
            retro_vfs_file_view_impl,
            retro_vfs_file_map_impl,
            retro_vfs_file_identity_impl,
            retro_vfs_stat_identity_impl,
            retro_vfs_file_volume_impl,
            retro_vfs_stat_volume_impl,
            retro_vfs_file_verity_measure_impl,
            retro_vfs_file_verity_enable_impl
         };

         struct retro_vfs_interface_info *vfs_iface_info = (struct retro_vfs_interface_info *) data;
         if (vfs_iface_info->required_interface_version <= supported_vfs_version)
         {
            RARCH_LOG("[Environ] GET_VFS_INTERFACE. Core requested version >= V%d, providing V%d.\n",
                  vfs_iface_info->required_interface_version, supported_vfs_version);

            vfs_iface_info->required_interface_version = supported_vfs_version;
            vfs_iface_info->iface                      = &vfs_iface;
            sys_info->supports_vfs                     = true;
         }
         else
         {
            RARCH_WARN("[Environ] GET_VFS_INTERFACE. Core requested version V%d which is higher than what we support (V%d).\n",
                  vfs_iface_info->required_interface_version, supported_vfs_version);

            return false;
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_VFS_AUTHORIZED_LOCATIONS:
      {
#if defined(ANDROID) && defined(HAVE_SAF)
         return android_get_vfs_authorized_locations(
               (struct retro_vfs_authorized_locations*)data);
#else
         return false;
#endif
      }

      case RETRO_ENVIRONMENT_GET_LED_INTERFACE:
      {
         struct retro_led_interface *ledintf = (struct retro_led_interface *)data;

         if (ledintf)
            ledintf->set_led_state = led_driver_set_led_slot[slot];

         RARCH_LOG("[Environ] GET_LED_INTERFACE.\n");
         break;
      }

      case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      {
         int result = 0;
         video_driver_state_t *video_st    = video_state_get_ptr();
         audio_driver_state_t *audio_st    = audio_state_get_ptr();

         if (    !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
               && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE))
            result |= RETRO_AV_ENABLE_AUDIO;

         /* A frame the fast-forward frameskip drops is not worth
          * rendering (video_driver_ff_frameskip_decide) */
         if (      (video_st->main_flags & VIDEO_FLAG_ACTIVE)
               && !runloop_ff_skips_render(
                  (video_st->main_flags & VIDEO_FLAG_FF_SKIP_FRAME) != 0,
                  (video_st->main_flags & VIDEO_FLAG_FF_FRAME_OWED) != 0)
               && !(video_st->main_flags & VIDEO_FLAG_STUB_FRAME)
               && !(video_st->current_video->frame == video_null.frame))
            result |= RETRO_AV_ENABLE_VIDEO;

#ifdef HAVE_RUNAHEAD
         if (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_HARD_DISABLE)
            result |= RETRO_AV_ENABLE_HARD_DISABLE_AUDIO;
#endif

#ifdef HAVE_NETWORKING
         if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_REPLAYING, NULL))
            result &= ~(RETRO_AV_ENABLE_VIDEO|RETRO_AV_ENABLE_AUDIO);
#endif

#if defined(HAVE_RUNAHEAD) || defined(HAVE_NETWORKING)
         /* Deprecated.
            Use RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT instead. */
         /* TODO/FIXME: Get rid of this ugly hack. */
         if (runloop_st->flags & RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE)
            result |= RETRO_AV_ENABLE_FAST_SAVESTATES;
#endif
         if (data)
         {
            enum retro_av_enable_flags* result_p = (enum retro_av_enable_flags*)data;
            *result_p = (enum retro_av_enable_flags)result;
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_EXECUTION_PHASE:
         if (data)
         {
            enum retro_execution_phase phase = RETRO_EXECUTION_PHASE_RETAINED;
#ifdef HAVE_RUNAHEAD
            phase = runahead_get_execution_phase();
#endif
#ifdef HAVE_NETWORKING
            /* Netplay never runs ahead: its replays are the only ones. */
            if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_REPLAYING, NULL))
               phase = RETRO_EXECUTION_PHASE_REPLAY;
#endif
            *(enum retro_execution_phase*)data = phase;
         }
         return true;

#ifdef HAVE_RUNAHEAD
      case RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME:
         return serialization_register((const struct retro_savestate_lifetime*)data);
#endif
      case RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT:
      {
         int result = RETRO_SAVESTATE_CONTEXT_NORMAL;
#ifdef HAVE_RUNAHEAD
         if (serialization_owned_context())
         {
            if (data)
               *(int*)data = RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED;
            break;
         }
#endif

#if defined(HAVE_RUNAHEAD) || defined(HAVE_NETWORKING)
         if (runloop_st->flags & RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE)
         {
#ifdef HAVE_NETWORKING
            if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
               result = RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY;
            else
#endif
            {
#ifdef HAVE_RUNAHEAD
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
               settings_t *settings = config_get_ptr();
               if (      settings->bools.run_ahead_secondary_instance
                     && !core_session_pending()
                     && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_SECONDARY_CORE_AVAILABLE)
                     && (secondary_core_ensure_exists(runloop_st, settings)
                         == RUNAHEAD_COPY_READY))
                  result = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY;
               else
#endif
                  result = RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE;
#endif
            }
         }
#endif

         if (data)
            *(int*)data = result;

         break;
      }

      case RETRO_ENVIRONMENT_GET_NETPLAY_CLIENT_INDEX:
      {
#ifdef HAVE_NETWORKING
         if (data)
         {
            uint32_t self_client_num = 0;
            if (netplay_driver_ctl(RARCH_NETPLAY_CTL_GET_SELF_CLIENT_NUM, &self_client_num))
            {
               *(unsigned*)data = self_client_num;
               break;
            }
         }
#endif
         return false;
      }

      case RETRO_ENVIRONMENT_GET_MIDI_INTERFACE:
      {
         struct retro_midi_interface *midi_interface =
               (struct retro_midi_interface *)data;

         RARCH_LOG("[Environ] GET_MIDI_INTERFACE.\n");

         if (midi_interface)
         {
            midi_driver_request(true);
            midi_interface->input_enabled  = midi_driver_input_enabled;
            midi_interface->output_enabled = midi_driver_output_enabled;
            midi_interface->read           = midi_driver_read;
            midi_interface->write          = midi_driver_write;
            midi_interface->flush          = midi_driver_flush;
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
         *(bool *)data = ((runloop_st->flags & RUNLOOP_FLAG_FASTMOTION) > 0);
         break;

      case RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            return false;
#endif
      {
         struct retro_fastforwarding_override *fastforwarding_override =
               (struct retro_fastforwarding_override *)data;

         /* Record new retro_fastforwarding_override parameters
          * and schedule application on the the next call of
          * runloop_check_state() */
         if (fastforwarding_override)
         {
            memcpy(&runloop_st->fastmotion_override.next,
                  fastforwarding_override,
                  sizeof(runloop_st->fastmotion_override.next));
            runloop_st->fastmotion_override.pending = true;
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_THROTTLE_STATE:
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         audio_driver_state_t *audio_st = audio_state_get_ptr();
         struct retro_throttle_state *throttle_state
                          = (struct retro_throttle_state *)data;

         bool menu_opened = false;
         bool core_paused = !!(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
         bool no_audio    = !!(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_SUSPENDED)
                         || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE);
         float core_fps   = (float)video_st->av_info.timing.fps;

#ifdef HAVE_REWIND
         if (runloop_st->rewind_st.flags
               & STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED)
         {
            throttle_state->mode = RETRO_THROTTLE_REWINDING;
            throttle_state->rate = 0.0f;
            break; /* ignore vsync */
         }
#endif

#ifdef HAVE_MENU
         menu_opened = (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) ? true : false;
         if (menu_opened)
         {
            bool menu_pause_libretro = settings->bools.menu_pause_libretro;
#ifdef HAVE_NETWORKING
            core_paused = menu_pause_libretro
               && netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL);
#else
            core_paused = menu_pause_libretro;
#endif
         }
#endif

         if (core_paused)
         {
            throttle_state->mode = RETRO_THROTTLE_FRAME_STEPPING;
            throttle_state->rate = 0.0f;
            break; /* ignore vsync */
         }

         /* Base mode and rate. */
         throttle_state->mode = RETRO_THROTTLE_NONE;
         throttle_state->rate = core_fps;

         if (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
         {
            throttle_state->mode  = RETRO_THROTTLE_FAST_FORWARD;
            throttle_state->rate *= runloop_get_fastforward_ratio(
                  settings, &runloop_st->fastmotion_override.current);
         }
         else if ((runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
               && !no_audio)
         {
            float slowmotion_ratio = settings->floats.slowmotion_ratio;
            throttle_state->mode   = RETRO_THROTTLE_SLOW_MOTION;
            throttle_state->rate  /= (slowmotion_ratio > 0.0f
                  ? slowmotion_ratio : 1.0f);
         }

         /* VSync overrides the mode if the rate is limited by the display. */
         if (      menu_opened /* Menu currently always runs with vsync on. */
               || ((settings->bools.video_vsync || settings->bools.video_scanline_sync)
               && (!(runloop_st->flags & RUNLOOP_FLAG_FORCE_NONBLOCK))
               && !(input_state_get_ptr()->flags & INP_FLAG_NONBLOCKING)))
         {
            float refresh_rate = video_driver_get_refresh_rate();
            if (refresh_rate == 0.0f)
               refresh_rate = settings->floats.video_refresh_rate;
            if (    (refresh_rate < throttle_state->rate)
                  || !throttle_state->rate)
            {
               /* Keep the mode as fast forward even if vsync limits it. */
               if (refresh_rate < core_fps)
                  throttle_state->mode = RETRO_THROTTLE_VSYNC;
               throttle_state->rate = refresh_rate;
            }
         }

         /* Special behavior while audio output is not available. */
         if (no_audio && throttle_state->mode != RETRO_THROTTLE_FAST_FORWARD
                      && throttle_state->mode != RETRO_THROTTLE_VSYNC)
         {
            /* Keep base if frame limiter matching the core is active. */
            retro_time_t core_limit     = (core_fps
                  ? (retro_time_t)(1000000.0f / core_fps)
                  : (retro_time_t)0);
            retro_time_t frame_limit    = runloop_st->frame_limit_minimum_time;
            if (abs((int)(core_limit - frame_limit)) > 10)
            {
               throttle_state->mode     = RETRO_THROTTLE_UNBLOCKED;
               throttle_state->rate     = 0.0f;
            }
         }
         break;
      }

      case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
         /* Just falldown, the function will return true */
         break;

      case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
         RARCH_LOG("[Environ] GET_CORE_OPTIONS_VERSION.\n");
         /* Current API version is 2 */
         *(unsigned *)data = 2;
         break;

      case RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE:
      {
         if (!settings)
            return false;

         *(unsigned *)data = settings->uints.audio_output_sample_rate;
         break;
      }

      case RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE:
      {
         /* "The refresh rate the frontend is targeting."  That is
          * settings->floats.video_refresh_rate: every part of the sync
          * stack paces to it - driver_adjust_system_rates(),
          * audio_driver_monitor_adjust_system_rates() and
          * video_driver_monitor_adjust_system_rates() all derive from
          * that setting and never from the polled value.
          *
          * video_driver_get_refresh_rate() answers a different
          * question: what the display reports it is capable of.  On a
          * fixed-mode desktop display the two coincide, so asking
          * the display happens to give the right answer.  They
          * diverge on an
          * adaptive panel: an iOS ProMotion device reports 120 Hz from
          * [UIScreen maximumFramesPerSecond] while the CADisplayLink -
          * and therefore the runloop - is deliberately being driven at
          * the configured 60 Hz.
          *
          * Answering 120 there makes the dummy core advertise
          * timing.fps 120 while the runloop iterates 60 times a second,
          * so audio_driver_menu_sample() emits half the frames per
          * second it should and menu BGM crackles from startup.
          *
          * Keep the polled rate only as the fallback for a config that
          * has no usable value yet. */
         float target_refresh_rate = 0.0f;

         if (settings)
            target_refresh_rate    = settings->floats.video_refresh_rate;

         /* If the config has nothing sane, fall back to asking the
          * display [possibly 0 if unimplemented, which is a valid
          * answer for this envcall]. */
         if (target_refresh_rate <= 0.0f)
            target_refresh_rate    = video_driver_get_refresh_rate();

#ifdef HAVE_OPENXR
         /* The headset's rate only while the runloop iterates at it:
          * a headset that paces the core at its own rate, or a window
          * that does, targets the configured one. */
         {
            video_driver_state_t *video_st = video_state_get_ptr();
            if (     (video_driver_xr_headset() & VIDEO_XR_HEADSET_PRESENTING)
                  && video_st->headset_runloop_hz > 0.0f)
               target_refresh_rate = video_st->headset_runloop_hz;
         }
#endif

         *(float *)data = target_refresh_rate;
         break;
      }

      case RETRO_ENVIRONMENT_GET_MEMORY_STATUS:
      {
         struct retro_memory_status *memstat = (struct retro_memory_status *)data;
         memstat->free  = mem_stats_free();
         memstat->total = mem_stats_total();
         /* A core sizing a pool against these will do total - free at
          * some point; never hand it a pair that makes that negative. */
         if (memstat->total && memstat->free > memstat->total)
            memstat->free = memstat->total;
         /* If the active frontend driver cannot report memory, tell the core
          * the call is unsupported so it falls back to its own defaults. */
         if (memstat->free == 0 && memstat->total == 0)
            return false;
         break;
      }

      case RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* in a session, console 0's block of ports */
         if (core_session_pending())
            *(unsigned *)data = runloop_st->system.ports.size
               ? runloop_st->system.ports.size : 1;
         else
#endif
            *(unsigned *)data = settings->uints.input_max_users;
         break;

      /* Private environment callbacks.
       *
       * Should all be properly addressed in version 2.
       * */

      case RETRO_ENVIRONMENT_POLL_TYPE_OVERRIDE:
         {
            const unsigned *poll_type_data = (const unsigned*)data;

            if (poll_type_data)
               runloop_st->core_poll_type_override = (enum poll_type_override_t)*poll_type_data;
         }
         break;

      case RETRO_ENVIRONMENT_GET_CLEAR_ALL_THREAD_WAITS_CB:
         *(retro_environment_t *)data = runloop_clear_all_thread_waits;
         break;

      case RETRO_ENVIRONMENT_SET_SAVE_STATE_IN_BACKGROUND:
         {
            bool state = *(const bool*)data;

            RARCH_LOG("[Environ] SET_SAVE_STATE_IN_BACKGROUND: %s.\n", state ? "yes" : "no");

            set_save_state_in_background(state);
         }
         break;

      case RETRO_ENVIRONMENT_SET_SAVE_STATE_DISABLE_UNDO:
         {
            bool state = *(const bool*)data;

            RARCH_LOG("[Environ] RETRO_ENVIRONMENT_SET_SAVE_STATE_DISABLE_UNDO: %s.\n", state ? "yes" : "no");

            set_save_state_disable_undo(state);
         }
         break;

      case RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE:
         {
            const struct retro_system_content_info_override *overrides =
                  (const struct retro_system_content_info_override *)data;

            RARCH_LOG("[Environ] SET_CONTENT_INFO_OVERRIDE.\n");

            /* Passing NULL always results in 'success' - this
             * allows cores to test for frontend support of
             * the RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE and
             * RETRO_ENVIRONMENT_GET_GAME_INFO_EXT callbacks */
            if (!overrides)
               return true;

            return content_file_override_set(overrides);
         }
         break;

      case RETRO_ENVIRONMENT_GET_GAME_INFO_EXT:
         {
            content_state_t *p_content                       =
                  content_state_get_ptr();
            const struct retro_game_info_ext **game_info_ext =
                  (const struct retro_game_info_ext **)data;

            RARCH_LOG("[Environ] GET_GAME_INFO_EXT.\n");

            if (!game_info_ext)
               return false;

            if (     p_content
                  && p_content->content_list
                  && p_content->content_list->game_info_ext)
               *game_info_ext = p_content->content_list->game_info_ext;
            else
            {
               RARCH_ERR("[Environ] Failed to retrieve extended game info.\n");
               *game_info_ext = NULL;
               return false;
            }
         }
         break;
      case RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE:
#ifdef HAVE_MICROPHONE
         {
            struct retro_microphone_interface* microphone = (struct retro_microphone_interface *)data;
            microphone_driver_state_t *mic_st             = microphone_state_get_ptr();
            const microphone_driver_t *driver             = mic_st->driver;
            unsigned version;

            RARCH_LOG("[Environ] GET_MICROPHONE_INTERFACE.\n");

            if (!microphone)
               return false;
            /* User didn't provide a pointer for a response, what can we do? */

            version = microphone->interface_version;
            if (     version != RETRO_MICROPHONE_INTERFACE_VERSION
                  && version != RETRO_MICROPHONE_INTERFACE_VERSION_2)
            {
               RARCH_ERR("[Environ] Core requested unexpected microphone interface version %u, only %u and %u are available.\n",
                  version,
                  RETRO_MICROPHONE_INTERFACE_VERSION,
                  RETRO_MICROPHONE_INTERFACE_VERSION_2);

               return false;
            }

            /* Initialize the interface... no further than the version
             * asked for reaches: a version 1 core's struct ends at
             * read_mic. */
            memset(microphone, 0,
                  (version >= RETRO_MICROPHONE_INTERFACE_VERSION_2)
                  ? sizeof(*microphone)
                  : offsetof(struct retro_microphone_interface, get_mic_status));

            /* Version 2 answers even when it will not capture, with the
             * reason in get_mic_status and the rest left NULL. */
            if (version >= RETRO_MICROPHONE_INTERFACE_VERSION_2)
            {
               microphone->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION_2;
               microphone->get_mic_status    = microphone_driver_get_mic_status;
               if (microphone_driver_get_mic_status(NULL) != RETRO_CAPTURE_STATUS_STOPPED)
                  break;
            }

            /* If the null driver is active... */
            if (driver == &microphone_null)
            {
               RARCH_DBG("[Environ] Cannot initialize microphone interface, active driver is null.\n");
               return false;
            }

            /* If microphone support is off... */
            if (!settings->bools.microphone_enable)
            {
               RARCH_DBG("[Environ] Will not initialize microphone interface, support is turned off.\n");
               return false;
            }

            /* The core might request a mic before the mic driver 
             * is initialized, so we still have to see if the 
             * frontend intends to init a mic driver. */
            if (!driver && memcmp(settings->arrays.microphone_driver,
                     "null", sizeof("null")) == 0)
            {
               RARCH_DBG("[Environ] Cannot initialize microphone interface, configured driver is null.\n");
               return false;
            }

            if (version < RETRO_MICROPHONE_INTERFACE_VERSION_2)
               microphone->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION;
            microphone->open_mic          = microphone_driver_open_mic;
            microphone->close_mic         = microphone_driver_close_mic;
            microphone->get_params        = microphone_driver_get_effective_params;
            microphone->set_mic_state     = microphone_driver_set_mic_state;
            microphone->get_mic_state     = microphone_driver_get_mic_state;
            microphone->read_mic          = microphone_driver_read;
         }
#else
         {
            struct retro_microphone_interface* microphone = (struct retro_microphone_interface *)data;
            RARCH_LOG("[Environ] GET_MICROPHONE_INTERFACE.\n");

            /* Version 2 says why: this build has no microphone support */
            if (microphone && microphone->interface_version == RETRO_MICROPHONE_INTERFACE_VERSION_2)
            {
               memset(microphone, 0, sizeof(*microphone));
               microphone->interface_version = RETRO_MICROPHONE_INTERFACE_VERSION_2;
               microphone->get_mic_status    = runloop_mic_status_none;
               break;
            }

            if (microphone)
               microphone->interface_version = 0;

            RARCH_ERR("[Environ] Core requested microphone interface, but this build does not include support.\n");

            return false;
         }
#endif
         break;
      case RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE:
         RARCH_LOG("[Environ] GET_CALENDAR_TIME_INTERFACE.\n");
         if (!calendar_time_get_interface(
                  (struct retro_calendar_time_interface*)data))
            return false;
         break;
      case RETRO_ENVIRONMENT_GET_NFC_INTERFACE:
         RARCH_LOG("[Environ] GET_NFC_INTERFACE.\n");
         if (!nfc_reader_get_interface(
                  (struct retro_nfc_interface*)data, runloop_calendar_held))
            return false;
         command_event(CMD_EVENT_NFC_HARDWARE, NULL);
         break;
      case RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT:
         {
            struct retro_hw_render_context_negotiation_interface *iface =
                  (struct retro_hw_render_context_negotiation_interface*)data;

#ifdef HAVE_VULKAN
            if (iface->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN)
               iface->interface_version = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN_VERSION;
            else
#endif
#ifdef HAVE_D3D12
            /* Version 1 of the D3D12 negotiation: the core names the
             * highest hardware render interface version it can use
             * (libretro_d3d12.h). The literal, not the header's macro:
             * that header is Windows' d3d12.h and this file is not. */
            if (iface->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12)
               iface->interface_version = 1;
            else
#endif
#ifdef HAVE_D3D11
            /* Version 1 of the D3D11 negotiation, as for D3D12 above
             * (libretro_d3d11.h). */
            if (iface->interface_type == RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11)
               iface->interface_version = 1;
            else
#endif
            {
               iface->interface_version = 0;
            }
         }
         break;

      case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT:
      {
         struct retro_audio_sample_float_callback *cb =
               (struct retro_audio_sample_float_callback*)data;
         if (!cb)
            return false;
         /* The 'Resample to Fixed Integer' hint (audio_fastpath_s16) asks for
          * a deterministic integer audio pipeline. Advertising float here
          * would defeat it: a float-native core forces the float resampler
          * path regardless of the hint. So when the hint is set we decline,
          * and the core keeps using its int16 batch callback - leaving the
          * whole chain in the integer domain. The hint takes precedence over
          * float advertisement. This is queried once at core init, so
          * toggling the hint takes effect on the next core load. */
         if (config_get_ptr()->bools.audio_fastpath_s16)
            return false;
         /* Only advertise float when the audio driver actually runs a float
          * output format. If it negotiated s16 (the device rejected float, or
          * the format-negotiation hint asked for s16), a float core would just
          * be converted straight back to s16 for the device - so decline and
          * let the core keep its int16 batch callback. When the driver is not
          * yet initialised (queried before drivers_init, e.g. a direct CLI
          * load) we cannot read its real format, so fall back to the
          * format-negotiation hint, which is what it will request. */
         if (audio_state_get_ptr()->context_audio_data
               && (AUDIO_FLAGS_GET(audio_state_get_ptr()) & AUDIO_FLAG_ACTIVE))
         {
            if (!(AUDIO_FLAGS_GET(audio_state_get_ptr()) & AUDIO_FLAG_USE_FLOAT))
               return false;
         }
         else if (config_get_ptr()->uints.audio_format_negotiation
               != AUDIO_FORMAT_NEGOTIATION_FLOAT)
            return false;
         /* RetroArch's resampler and DSP chain are float-native, so we
          * advertise float audio output and hand the core our float
          * batch entry point. The core then bypasses int16 entirely.
          *
          * Note: the float entry funnels into the same audio_driver_flush()
          * as int16 and internally bridges recording and reverse-audio
          * (rewind). The one subsystem it does not cover is netplay's
          * core-packet audio interception (audio_sample_batch_net), which
          * swaps the int16 batch callback the float core no longer uses;
          * that path remains int16-only. */
         cb->batch = audio_driver_sample_batch_float_slot[slot];
         audio_driver_set_core_float(true);
         break;
      }

      case RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI:
      {
         struct retro_audio_sample_multi_callback *cb =
               (struct retro_audio_sample_multi_callback*)data;
         if (!cb)
            return false;
         /* The int16 entry always; the float one under the same terms
          * as RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT - a core
          * wanting float queries that first, and gets the float entry
          * here when it was granted. Both fold to the stereo pipeline;
          * the device's layout is the upmix's affair, as for a stereo
          * core. */
         cb->batch_int16 = audio_driver_sample_batch_multi_int16_slot[slot];
         cb->batch_float = audio_state_get_ptr()->core_float
               ? audio_driver_sample_batch_multi_float_slot[slot] : NULL;
         audio_driver_set_core_multi(true);
         break;
      }

      case RETRO_ENVIRONMENT_SET_VIDEO_VIEWS:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* merged with the other consoles' maps at the present */
         if (core_session_pending() >= 2)
            return video_driver_session_set_views(0,
                  (const struct retro_video_views*)data);
#endif
         if (!video_driver_set_views((struct retro_video_views*)data))
            return false;
#ifdef HAVE_OPENXR
         if (     video_driver_vr_content_active()
               && !runloop_st->core_vr_content)
         {
            runloop_st->core_vr_content = true;
            /* A core reading poses later in this run needs a sample */
            video_driver_vr_sample_tracking();
         }
#endif
         break;

      case RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS:
         if (!data)
            return false;
         *(unsigned*)data = video_driver_views_status();
         /* A session takes each console's views alone */
         if (core_session_pending() >= 2)
            *(unsigned*)data &= RETRO_VIDEO_VIEWS_STATUS_PRESENTS
                  | RETRO_VIDEO_VIEWS_STATUS_STEREO
                  | RETRO_VIDEO_VIEWS_STATUS_HMD;
         break;

      case RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER:
         /* A session's consoles would share one store */
         if (!data || core_session_pending() >= 2)
            return false;
         return video_screen_images_lend(
               (struct retro_video_screen_buffer*)data,
               video_driver_views_status());

      case RETRO_ENVIRONMENT_GET_JIT_CAPABLE:
         {
#if TARGET_OS_IPHONE
            /* iOS 26 changed how w/x memory can be acquired, and this API isn't helpful anymore */
            if (__builtin_available(iOS 26, tvOS 26, *))
               *(bool*)data          = false;
            else
               *(bool*)data          = jit_available();
#else
            *(bool*)data             = true;
#endif
         }
         break;

      case RETRO_ENVIRONMENT_EXEC_MEM_ALLOC:
         {
            struct retro_exec_mem_alloc *alloc =
               (struct retro_exec_mem_alloc *)data;
            if (!alloc || alloc->version < 1)
               return false;
#if TARGET_OS_IPHONE
            if (!exec_mem_alloc(&alloc->size, &alloc->mode,
                                &alloc->rx, &alloc->rw))
            {
               alloc->mode = RETRO_EXEC_MEM_MODE_UNAVAILABLE;
               alloc->rx   = NULL;
               alloc->rw   = NULL;
               return true;
            }
            if (alloc->size > 0)
               exec_mem_ledger_add(slot, alloc->rx, alloc->rw,
                                   alloc->size, alloc->mode);
#else
            if (alloc->size > 0)
               return false;
            alloc->mode = RETRO_EXEC_MEM_MODE_UNRESTRICTED;
            alloc->rx   = NULL;
            alloc->rw   = NULL;
#endif
            return true;
         }

      case RETRO_ENVIRONMENT_EXEC_MEM_FREE:
         {
#if TARGET_OS_IPHONE
            struct retro_exec_mem_free *f =
               (struct retro_exec_mem_free *)data;
            if (!f)
               return false;
            return exec_mem_ledger_remove(f->rx);
#else
            return false;
#endif
         }

      case RETRO_ENVIRONMENT_GET_HDR_METADATA:
      case RETRO_ENVIRONMENT_GET_DISPLAY_METADATA:
         return video_driver_get_display_metadata(cmd, data);

      case RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE:
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* the session's link; netplay's copy and redirect untouched */
         if (core_session_pending())
         {
            runloop_console_t *rec = &runloop_st->consoles[0];
            if (data)
               rec->netpacket = *(const struct retro_netpacket_callback*)data;
            else
               memset(&rec->netpacket, 0, sizeof(rec->netpacket));
            rec->has_netpacket = data != NULL;
            return true;
         }
#endif
#ifdef HAVE_NETWORKING
         RARCH_LOG("[Environ] SET_NETPACKET_INTERFACE.\n");
         if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_SET_CORE_PACKET_INTERFACE, data))
         {
            RARCH_ERR("[Environ] SET_NETPACKET_INTERFACE set too late.\n");
            return false;
         }
         break;
#else
         return false;
#endif

      case RETRO_ENVIRONMENT_GET_DEVICE_POWER:
         {
            struct retro_device_power *status = (struct retro_device_power *)data;
            frontend_ctx_driver_t *frontend = frontend_get_ptr();
            int seconds = 0;
            int percent = 0;

            /* If the frontend driver is unavailable... */
            if (!frontend)
               return false;

            /* If the core just wants to query support for this environment call... */
            if (!status)
               return frontend->get_powerstate != NULL;

            /* If the frontend driver doesn't support reporting the powerstate... */
            if (frontend->get_powerstate == NULL)
               return false;

            switch (frontend->get_powerstate(&seconds, &percent))
            {
               case FRONTEND_POWERSTATE_ON_POWER_SOURCE: /* on battery power */
                  status->state = RETRO_POWERSTATE_DISCHARGING;
                  status->percent = (int8_t)percent;
                  status->seconds = seconds == 0 ? RETRO_POWERSTATE_NO_ESTIMATE : seconds;
                  break;
               case FRONTEND_POWERSTATE_CHARGING /* battery available, charging */:
                  status->state = RETRO_POWERSTATE_CHARGING;
                  status->percent = (int8_t)percent;
                  status->seconds = seconds == 0 ? RETRO_POWERSTATE_NO_ESTIMATE : seconds;
                  break;
               case FRONTEND_POWERSTATE_CHARGED: /* on AC, battery is full */
                  status->state = RETRO_POWERSTATE_CHARGED;
                  status->percent = (int8_t)percent;
                  status->seconds = RETRO_POWERSTATE_NO_ESTIMATE;
                  break;
               case FRONTEND_POWERSTATE_NO_SOURCE: /* on AC, no battery available */
                  status->state = RETRO_POWERSTATE_PLUGGED_IN;
                  status->percent = RETRO_POWERSTATE_NO_ESTIMATE;
                  status->seconds = RETRO_POWERSTATE_NO_ESTIMATE;
                  break;
               default:
                  /* The frontend driver supports power status queries,
                   * but it still gave us bad information for whatever reason. */
                  return false;
            }
         }
         break;
#ifdef HAVE_OPENXR
      case RETRO_ENVIRONMENT_GET_VR_HEAD_POSE:
         if (!data || !runloop_vr_poses(runloop_st))
            return false;
         return video_driver_get_vr_head_pose((struct retro_vr_head_pose*)data);

      case RETRO_ENVIRONMENT_GET_VR_FRAME_STATE:
         if (!data || !runloop_vr_poses(runloop_st))
            return false;
         return video_driver_get_vr_frame_state(
               (struct retro_vr_frame_state*)data);

      case RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES:
         {
            struct retro_vr_controller_poses *poses =
               (struct retro_vr_controller_poses*)data;
            if (     !poses
                  || !runloop_vr_poses(runloop_st)
                  || !video_driver_get_vr_controller_poses(poses))
               return false;
            input_openxr_controller_poses(poses);
         }
         break;
#endif
      case RETRO_ENVIRONMENT_GET_LINK_INTERFACE:
         /* run-ahead's shadow gets none */
         if (slot == CORE_INSTANCE_MAIN_SLOT && core_session_pending())
            return core_session_link_interface(0, data);
         /* fall through */
      default:
         RARCH_LOG("[Environ] UNSUPPORTED (#%u).\n", cmd);
         return false;
   }

   return true;
}

bool runloop_environment_cb(unsigned cmd, void *data)
{
   return runloop_environment_inst(CORE_INSTANCE_MAIN_SLOT, cmd, data);
}

#ifdef HAVE_DYNAMIC
/* The records, one per core file probed; touched only on the main
 * thread (libretro_get_system_info and the load's own lookups). */
static core_probe_t *core_probes       = NULL;
static size_t        core_probes_count = 0;
static size_t        core_probes_cap   = 0;
static bool          core_probes_read  = false;
static bool          core_probe_live   = false;

#define CORE_PROBE_FILE_HEADER "core_probe 1\n"

static bool core_probe_file_path(char *s, size_t len)
{
   settings_t *settings = config_get_ptr();
   const char *dir      = settings ? settings->paths.path_libretro_info : NULL;
   if (!dir || !*dir)
      return false;
   fill_pathname_join_special(s, dir, FILE_PATH_CORE_PROBE_CACHE, len);
   return true;
}

static bool core_probe_stamp(const char *path, int64_t *size, int64_t *mtime)
{
   *size = path_get_size(path);
   return *size > 0 && path_get_mtime(path, mtime);
}

static core_probe_t *core_probe_find(const char *path)
{
   size_t i;
   for (i = 0; i < core_probes_count; i++)
      if (string_is_equal(core_probes[i].path, path))
         return &core_probes[i];
   return NULL;
}

/* Copies @src in, replacing the record of the same path */
static core_probe_t *core_probe_put(const core_probe_t *src)
{
   core_probe_t *dst = core_probe_find(src->path);
   char *path;

   if (!dst)
   {
      if (core_probes_count == core_probes_cap)
      {
         size_t cap        = core_probes_cap ? core_probes_cap * 2 : 8;
         core_probe_t *tmp = (core_probe_t*)realloc(core_probes,
               cap * sizeof(*tmp));
         if (!tmp)
            return NULL;
         core_probes       = tmp;
         core_probes_cap   = cap;
      }
      if (!(path = strdup(src->path)))
         return NULL;
      dst = &core_probes[core_probes_count++];
   }
   else
      path = dst->path;

   *dst      = *src;
   dst->path = path;
   return dst;
}

/* Splits the next tab-separated field off *line, in place */
static char *core_probe_field(char **line)
{
   char *start = *line;
   char *end;
   if (!start)
      return NULL;
   for (end = start; *end && *end != '\t'; end++) { }
   if (*end)
   {
      *end  = '\0';
      *line = end + 1;
   }
   else
      *line = NULL;
   return start;
}

static bool core_probe_parse_int64(const char *s, int64_t *out)
{
   int64_t v = 0;
   bool neg  = (*s == '-');
   if (neg)
      s++;
   if (!*s)
      return false;
   for (; *s; s++)
   {
      if (*s < '0' || *s > '9')
         return false;
      v = v * 10 + (*s - '0');
   }
   *out = neg ? -v : v;
   return true;
}

/* Reads the persisted records once, the first time one is asked for.
 * A line that does not parse is skipped: the core it names is opened
 * the next time, as if never seen. */
static void core_probe_read_file(void)
{
   /* Off the stack: libretro_get_system_info() holds a record there */
   char *file_path = (char*)malloc(PATH_MAX_LENGTH);
   void *buf       = NULL;
   int64_t len     = 0;
   char *line, *next;

   core_probes_read = true;
   if (     file_path
         && core_probe_file_path(file_path, PATH_MAX_LENGTH)
         && path_is_valid(file_path))
      filestream_read_file(file_path, &buf, &len);
   free(file_path);
   if (!buf)
      return;

   line = (char*)buf;
   if (strncmp(line, CORE_PROBE_FILE_HEADER,
            STRLEN_CONST(CORE_PROBE_FILE_HEADER)))
   {
      free(buf);
      return;
   }
   line += STRLEN_CONST(CORE_PROBE_FILE_HEADER);

   for (; line && *line; line = next)
   {
      core_probe_t rec;
      char *fields[9];
      char *cur = line;
      unsigned n;
      int64_t flags;

      if ((next = strchr(line, '\n')))
         *next++ = '\0';

      for (n = 0; n < 9 && cur; n++)
         fields[n] = core_probe_field(&cur);
      if (     n != 9 || cur
            || !core_probe_parse_int64(fields[0], &rec.size)
            || !core_probe_parse_int64(fields[1], &rec.mtime)
            || !core_probe_parse_int64(fields[2], &flags)
            || !*fields[3])
         continue;

      rec.flags = (uint8_t)flags;
      rec.path  = fields[3];
      strlcpy(rec.library_name,     fields[4], sizeof(rec.library_name));
      strlcpy(rec.library_version,  fields[5], sizeof(rec.library_version));
      strlcpy(rec.valid_extensions, fields[6], sizeof(rec.valid_extensions));
      strlcpy(rec.fullpath_exts,    fields[7], sizeof(rec.fullpath_exts));
      strlcpy(rec.memory_exts,      fields[8], sizeof(rec.memory_exts));
      if (     (rec.flags & CORE_PROBE_FLAG_STAMPED)
            && !(rec.flags & CORE_PROBE_FLAG_SUBSYSTEMS)
            && !core_probe_find(rec.path))
         core_probe_put(&rec);
   }

   free(buf);
}

static bool core_probe_field_ok(const char *s)
{
   return !strchr(s, '\t') && !strchr(s, '\n') && !strchr(s, '\r');
}

/* Writes every record that can be served, atomically.  Called when a
 * record changes - a core file seen for the first time or changed -
 * which has just cost a full open of the core. */
static void core_probe_write_file(void)
{
   char *file_path;
   char *buf;
   size_t i, cap, len;

   cap = STRLEN_CONST(CORE_PROBE_FILE_HEADER) + 1;
   for (i = 0; i < core_probes_count; i++)
      cap += 3 * 24 + 6 + strlen(core_probes[i].path)
           + sizeof(core_probes[i].library_name)
           + sizeof(core_probes[i].library_version)
           + 3 * CORE_PROBE_EXTS_SIZE;
   /* The path rides behind the records, off the stack */
   if (!(buf = (char*)malloc(cap + PATH_MAX_LENGTH)))
      return;
   file_path = buf + cap;
   if (!core_probe_file_path(file_path, PATH_MAX_LENGTH))
   {
      free(buf);
      return;
   }

   len = strlcpy(buf, CORE_PROBE_FILE_HEADER, cap);
   for (i = 0; i < core_probes_count; i++)
   {
      const core_probe_t *rec = &core_probes[i];
      int n;
      if (     !(rec->flags & CORE_PROBE_FLAG_STAMPED)
            ||  (rec->flags & CORE_PROBE_FLAG_SUBSYSTEMS)
            || !core_probe_field_ok(rec->path)
            || !core_probe_field_ok(rec->library_name)
            || !core_probe_field_ok(rec->library_version)
            || !core_probe_field_ok(rec->valid_extensions)
            || !core_probe_field_ok(rec->fullpath_exts)
            || !core_probe_field_ok(rec->memory_exts))
         continue;
      n = snprintf(buf + len, cap - len,
            "%" PRId64 "\t%" PRId64 "\t%u\t%s\t%s\t%s\t%s\t%s\t%s\n",
            rec->size, rec->mtime, (unsigned)rec->flags, rec->path,
            rec->library_name, rec->library_version,
            rec->valid_extensions, rec->fullpath_exts, rec->memory_exts);
      if (n < 0 || (size_t)n >= cap - len)
         break;
      len += (size_t)n;
   }

   if (!filestream_write_file_atomic(file_path, buf, (int64_t)len))
      RARCH_WARN("[Core] Could not write \"%s\".\n", file_path);
   free(buf);
}

/* The record for @path if it still describes the file there */
static const core_probe_t *core_probe_lookup(const char *path)
{
   int64_t size, mtime;
   const core_probe_t *rec;

   if (!core_probes_read)
      core_probe_read_file();
   if (     !(rec = core_probe_find(path))
         || !(rec->flags & CORE_PROBE_FLAG_STAMPED)
         ||  (rec->flags & CORE_PROBE_FLAG_SUBSYSTEMS)
         || !core_probe_stamp(path, &size, &mtime)
         ||  size  != rec->size
         ||  mtime != rec->mtime)
      return NULL;
   return rec;
}

void runloop_core_probe_cache_free(void)
{
   size_t i;
   for (i = 0; i < core_probes_count; i++)
      free(core_probes[i].path);
   free(core_probes);
   core_probes       = NULL;
   core_probes_count = 0;
   core_probes_cap   = 0;
   core_probes_read  = false;
}

bool runloop_core_probe_need_fullpath(const char *core_path,
      const char *ext, bool *need_fullpath)
{
   const core_probe_t *rec;
   size_t ext_len;

   if (     !core_path || !*core_path
         || !(rec = core_probe_find(core_path))
         ||  (rec->flags & CORE_PROBE_FLAG_OVERRIDES_CUT))
      return false;

   *need_fullpath = (rec->flags & CORE_PROBE_FLAG_NEED_FULLPATH) != 0;
   if (ext && (ext_len = strlen(ext)))
   {
      if (core_probe_ext_listed(rec->fullpath_exts, ext, ext_len))
         *need_fullpath = true;
      else if (core_probe_ext_listed(rec->memory_exts, ext, ext_len))
         *need_fullpath = false;
   }
   return true;
}

bool runloop_core_probe_live(void)
{
   return core_probe_live;
}
#endif

bool libretro_get_system_info(
      const char *path,
      struct retro_system_info *sysinfo,
      bool *load_no_content)
{
   struct retro_system_info dummy_info;
#ifdef HAVE_DYNAMIC
   core_probe_t probe;
   const core_probe_t *cached = NULL;
   dylib_t lib;
   bool no_game                 = false;
   bool live                    = false;
#endif
   runloop_state_t *runloop_st  = &runloop_state;

#ifdef HAVE_DYNAMIC
   core_probe_live              = false;
#endif
   if (string_ends_with_size(path,
            "builtin", strlen(path), STRLEN_CONST("builtin")))
      return false;

   dummy_info.library_name      = NULL;
   dummy_info.library_version   = NULL;
   dummy_info.valid_extensions  = NULL;
   dummy_info.need_fullpath     = false;
   dummy_info.block_extract     = false;

#ifdef HAVE_DYNAMIC
   if ((cached = core_probe_lookup(path)))
   {
      dummy_info.library_name     = cached->library_name;
      dummy_info.library_version  = cached->library_version;
      dummy_info.valid_extensions = cached->valid_extensions;
      dummy_info.need_fullpath    =
         (cached->flags & CORE_PROBE_FLAG_NEED_FULLPATH) != 0;
      dummy_info.block_extract    =
         (cached->flags & CORE_PROBE_FLAG_BLOCK_EXTRACT) != 0;
      if (load_no_content)
         *load_no_content = (cached->flags & CORE_PROBE_FLAG_NO_GAME) != 0;
      lib = NULL;
   }
   else
   {
      memset(&probe, 0, sizeof(probe));
      core_probe_capture = &probe;
      lib = libretro_get_system_info_lib(path, &dummy_info, &no_game,
            &live);
      core_probe_capture = NULL;
      core_probe_live    = live;
      if (!lib)
      {
         const char *err = NULL;
#ifdef HAVE_CORE_LOAD_CHECK
         /* Refused by the load check: already logged */
         if (core_load_check_refused(path))
            return false;
#endif
         err = dylib_error();
         RARCH_ERR("[Core] %s: \"%s\"\n",
               msg_hash_to_str(MSG_FAILED_TO_OPEN_LIBRETRO_CORE),
               path);
         if (err)
            RARCH_ERR("[Core] Error(s): %s\n", err);
         return false;
      }
      if (load_no_content)
         *load_no_content = no_game;
   }
   if (lib && !live)
   {
      /* Kept for the session, and on disk once its file is stamped */
      probe.path = (char*)path;
      if (dummy_info.library_name)
         strlcpy(probe.library_name, dummy_info.library_name,
               sizeof(probe.library_name));
      if (dummy_info.library_version)
         strlcpy(probe.library_version, dummy_info.library_version,
               sizeof(probe.library_version));
      if (dummy_info.valid_extensions)
         strlcpy(probe.valid_extensions, dummy_info.valid_extensions,
               sizeof(probe.valid_extensions));
      if (dummy_info.need_fullpath)
         probe.flags |= CORE_PROBE_FLAG_NEED_FULLPATH;
      if (dummy_info.block_extract)
         probe.flags |= CORE_PROBE_FLAG_BLOCK_EXTRACT;
      if (no_game)
         probe.flags |= CORE_PROBE_FLAG_NO_GAME;
      if (core_probe_stamp(path, &probe.size, &probe.mtime))
         probe.flags |= CORE_PROBE_FLAG_STAMPED;
      if (!core_probes_read)
         core_probe_read_file();
      if (core_probe_put(&probe) && (probe.flags & CORE_PROBE_FLAG_STAMPED))
         core_probe_write_file();
   }
#else
   /* the linked core is the running one once initialised: what it
    * declared is taken from the running state */
   if (load_no_content
         && (runloop_st->current_core.flags & RETRO_CORE_FLAG_INITED))
      *load_no_content = runloop_st->system.load_no_content;
   else if (load_no_content)
   {
      runloop_st->load_no_content_hook = load_no_content;

      /* load_no_content gets set in this callback. */
      retro_set_environment(runloop_environ_cb_get_system_info);

      /* It's possible that we just set get_system_info callback
       * to the currently running core.
       *
       * Make sure we reset it to the actual environment callback.
       * Ignore any environment callbacks here in case we're running
       * on the non-current core. */
      runloop_st->flags |=  RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB;
      retro_set_environment(runloop_environment_cb);
      runloop_st->flags &= ~RUNLOOP_FLAG_IGNORE_ENVIRONMENT_CB;
   }

   retro_get_system_info(&dummy_info);
#endif

   memcpy(sysinfo, &dummy_info, sizeof(*sysinfo));

   runloop_st->current_library_name[0]     = '\0';
   runloop_st->current_library_version[0]  = '\0';
   runloop_st->current_valid_extensions[0] = '\0';

   if ((dummy_info.library_name && *dummy_info.library_name))
      strlcpy(runloop_st->current_library_name,
            dummy_info.library_name,
            sizeof(runloop_st->current_library_name));
   if ((dummy_info.library_version && *dummy_info.library_version))
      strlcpy(runloop_st->current_library_version,
            dummy_info.library_version,
            sizeof(runloop_st->current_library_version));

   if (dummy_info.valid_extensions)
      strlcpy(runloop_st->current_valid_extensions,
            dummy_info.valid_extensions,
            sizeof(runloop_st->current_valid_extensions));

   sysinfo->library_name     = runloop_st->current_library_name;
   sysinfo->library_version  = runloop_st->current_library_version;
   sysinfo->valid_extensions = runloop_st->current_valid_extensions;

#ifdef HAVE_DYNAMIC
   if (lib)
      dylib_close(lib);
#endif
   return true;
}

bool runloop_init_libretro_symbols(
      enum rarch_core_type type,
      struct retro_core_t *inst,
      const char *lib_path)
{
#ifdef HAVE_DYNAMIC
   /* the library handle for use with the SYMBOL macro */
   dylib_t lib_handle_local;
   dylib_t *lib_handle_p = core_instance_lib_handle(inst);
#endif

   switch (type)
   {
      case CORE_TYPE_PLAIN:
         {
#ifdef HAVE_DYNAMIC
#ifdef HAVE_RUNAHEAD
            if (inst == &runloop_state.current_core)
#endif
            {
               const char *path = path_get(RARCH_PATH_CORE);

               if (!path || !*path)
               {
                  RARCH_ERR("[Core] Frontend is built for dynamic libretro cores, but "
                        "path is not set. Cannot continue.\n");
                  retroarch_fail(1, "init_libretro_symbols()");
               }

               RARCH_LOG("[Core] Loading dynamic libretro core from: \"%s\".\n",
                     path);

               if (!(*lib_handle_p = load_dynamic_core(
                           path,
                           path_get_ptr(RARCH_PATH_CORE),
                           path_get_realsize(RARCH_PATH_CORE)
                           )))
               {
                  const char *_msg = msg_hash_to_str(MSG_FAILED_TO_OPEN_LIBRETRO_CORE);
                  const char *err  = dylib_error();
#ifdef HAVE_CORE_LOAD_CHECK
                  /* Held back by the load check, which says why */
                  if (core_load_check_refused(path))
                     return false;
#endif
                  if (err)
                     RARCH_ERR("[Core] %s: \"%s\"\nError(s): %s\n", _msg, path, err);
                  else
                     RARCH_ERR("[Core] %s: \"%s\"\n", _msg, path);
                  runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                        MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
                  return false;
               }
               lib_handle_local = *lib_handle_p;
            }
#ifdef HAVE_RUNAHEAD
            else
            {
               /* for a secondary core, we already have a
                * primary library loaded, so we can skip
                * some checks and just load the library -
                * unless the caller has opened it already */
               if (!(lib_handle_local = *lib_handle_p))
               {
                  if (!(lib_handle_local = runloop_core_dylib_load(lib_path, false)))
                     return false;
                  *lib_handle_p = lib_handle_local;
               }
            }
#endif
#endif

            CORE_SYMBOLS(SYMBOL);
         }
         break;
      case CORE_TYPE_DUMMY:
         CORE_SYMBOLS(SYMBOL_DUMMY);
         break;
      case CORE_TYPE_FFMPEG:
#ifdef HAVE_FFMPEG_CORE
         CORE_SYMBOLS(SYMBOL_FFMPEG);
#endif
         break;
      case CORE_TYPE_MPV:
#ifdef HAVE_MPV
         CORE_SYMBOLS(SYMBOL_MPV);
#endif
         break;
      case CORE_TYPE_WEBM:
#ifdef HAVE_WEBMPLAYER
         CORE_SYMBOLS(SYMBOL_MEDIA);
#endif
         break;
      case CORE_TYPE_IMAGEVIEWER:
#ifdef HAVE_IMAGEVIEWER
         CORE_SYMBOLS(SYMBOL_IMAGEVIEWER);
#endif
         break;
      case CORE_TYPE_NETRETROPAD:
#if defined(HAVE_NETWORKING) && defined(HAVE_NETWORKGAMEPAD)
         CORE_SYMBOLS(SYMBOL_NETRETROPAD);
#endif
         break;
      case CORE_TYPE_VIDEO_PROCESSOR:
#if defined(HAVE_VIDEOPROCESSOR)
         CORE_SYMBOLS(SYMBOL_VIDEOPROCESSOR);
#endif
         break;
   }

   return true;
}

uint32_t runloop_get_flags(void)
{
   return runloop_state.flags;
}

/* The platform has taken the application away, or given it back:
 * paused and idle while it is away. */
void runloop_set_platform_paused(bool paused)
{
   if (paused)
      runloop_state.flags |=  (RUNLOOP_FLAG_PAUSED | RUNLOOP_FLAG_IDLE);
   else
      runloop_state.flags &= ~(RUNLOOP_FLAG_PAUSED | RUNLOOP_FLAG_IDLE);
}

/* Whether the keyboard callback in place is the frontend's own, which
 * is the one a replay feeds its recorded keys to. */
bool runloop_key_event_is_frontend(void)
{
   return     runloop_state.key_event
           && runloop_state.key_event == runloop_state.frontend_key_event;
}

/* Whether a core has content loaded. */
bool runloop_content_loaded(void)
{
   return (runloop_state.current_core.flags & RETRO_CORE_FLAG_GAME_LOADED) != 0;
}

void runloop_system_info_free(void)
{
   runloop_state_t *runloop_st   = &runloop_state;
   rarch_system_info_t *sys_info = &runloop_st->system;

   if (sys_info->subsystem.data)
      free(sys_info->subsystem.data);
   if (sys_info->ports.data)
      free(sys_info->ports.data);
   if (sys_info->mmaps.descriptors)
      free((void *)sys_info->mmaps.descriptors);

   sys_info->subsystem.data                           = NULL;
   sys_info->subsystem.size                           = 0;

   sys_info->ports.data                               = NULL;
   sys_info->ports.size                               = 0;

   sys_info->mmaps.descriptors                        = NULL;
   sys_info->mmaps.num_descriptors                    = 0;
   sys_info->mmaps.generation                         = ++runloop_mmap_generation;

#ifdef HAVE_MENU
   /* The menu's lists name the core (Unload Core, the Quick Menu):
    * a staged close frees this frames after the menu was rebuilt.
    * The name may point into a library already closed: never read.
    * A refresh already owed is left as it is: a close that waits
    * for nothing frees this before the Main Menu's full populate. */
   {
      struct menu_state *menu_st = menu_state_get_ptr();
      if (     sys_info->info.library_name
            && !(menu_st->flags & MENU_ST_FLAG_ENTRIES_NEED_REFRESH))
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                        |  MENU_ST_FLAG_PREVENT_POPULATE;
   }
#endif

   sys_info->info.library_name                        = NULL;
   sys_info->info.library_version                     = NULL;
   sys_info->info.valid_extensions                    = NULL;
   sys_info->info.need_fullpath                       = false;
   sys_info->info.block_extract                       = false;

   runloop_st->key_event                              = NULL;
   runloop_st->frontend_key_event                     = NULL;
   runloop_st->secondary_key_event                    = NULL;

   memset(&runloop_st->system, 0, sizeof(rarch_system_info_t));
}

static void runloop_frame_time_free(runloop_state_t *runloop_st)
{
   memset(&runloop_st->frame_time, 0,
         sizeof(struct retro_frame_time_callback));
   runloop_st->frame_time_last    = 0;
   runloop_st->max_frames         = 0;
}

static void runloop_audio_buffer_status_free(runloop_state_t *runloop_st)
{
   memset(&runloop_st->audio_buffer_status, 0,
         sizeof(struct retro_audio_buffer_status_callback));
   runloop_st->audio_latency = 0;
}

static void runloop_fastmotion_override_free(runloop_state_t *runloop_st,
      float fastforward_ratio)
{
   video_driver_state_t
      *video_st            = video_state_get_ptr();
   bool reset_frame_limit  = runloop_st->fastmotion_override.current.fastforward
         && (runloop_st->fastmotion_override.current.ratio >= 0.0f)
         && (runloop_st->fastmotion_override.current.ratio != fastforward_ratio);

   runloop_st->fastmotion_override.current.ratio          = 0.0f;
   runloop_st->fastmotion_override.current.fastforward    = false;
   runloop_st->fastmotion_override.current.notification   = false;
   runloop_st->fastmotion_override.current.inhibit_toggle = false;

   runloop_st->fastmotion_override.next.ratio             = 0.0f;
   runloop_st->fastmotion_override.next.fastforward       = false;
   runloop_st->fastmotion_override.next.notification      = false;
   runloop_st->fastmotion_override.next.inhibit_toggle    = false;

   runloop_st->fastmotion_override.pending                = false;

   if (reset_frame_limit)
      runloop_set_frame_limit(&video_st->av_info, fastforward_ratio);
}

void runloop_state_free(runloop_state_t *runloop_st)
{
   runloop_frame_time_free(runloop_st);
   runloop_audio_buffer_status_free(runloop_st);
   input_game_focus_free();
   runloop_fastmotion_override_free(runloop_st, config_get_ptr()->floats.fastforward_ratio);

   /* Only a single core options callback is used at present */
   runloop_st->core_options_callback.update_display = NULL;

   runloop_st->video_swap_interval_auto             = 1;
}

/**
 * uninit_libretro_symbols:
 *
 * Frees libretro core.
 *
 * Frees all core options, associated state, and
 * unbinds all libretro callback symbols.
 **/
static void uninit_libretro_symbols(
      struct retro_core_t *inst)
{
   runloop_state_t *runloop_st      = &runloop_state;
   input_driver_state_t *input_st   = input_state_get_ptr();
   audio_driver_state_t *audio_st   = audio_state_get_ptr();
   camera_driver_state_t *camera_st = camera_state_get_ptr();
   location_driver_state_t *loc_st  = location_state_get_ptr();
#ifdef HAVE_DYNAMIC
   dylib_t *lib_handle_p            = core_instance_lib_handle(inst);
   dylib_t lib_handle_local         = *lib_handle_p;

   *lib_handle_p                    = NULL;
#endif

   /* Clear the callback pointers BEFORE the core library is unmapped.
    * With the old order (dylib_close first, memset second) there was a
    * window in which current_core still held function pointers into an
    * already-unmapped .so. Anything observing runloop_state concurrently
    * - e.g. a second rarch_main instance spawned by an overlapping
    * Android activity lifecycle, whose APP_CMD_PAUSE handler flushes
    * save files via core_get_system_info() - would pass the non-NULL
    * pointer check and then jump into unmapped memory. Zeroing first
    * degrades that race to a benign NULL check instead of a SIGSEGV. */
   memset(inst, 0, sizeof(struct retro_core_t));

#ifdef HAVE_DYNAMIC
   if (lib_handle_local)
      dylib_close(lib_handle_local);
#ifdef HAVE_CORE_LOAD_CHECK
   core_load_check_unloaded();
#endif
#endif

#ifdef HAVE_OPENXR
   runloop_st->core_vr_content = false;
   video_driver_vr_content_clear();
#endif

   runloop_st->flags &= ~RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT;

   if (runloop_st->core_options)
   {
      runloop_deinit_core_options(
            (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE) ? true : false,
            path_get(RARCH_PATH_CORE_OPTIONS),
            runloop_st->core_options);
      runloop_st->flags                    &=
                  ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                  | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);
      runloop_st->core_options              = NULL;
   }
   runloop_system_info_free();
   audio_st->callback.callback              = NULL;
   audio_st->callback.set_state             = NULL;
   runloop_state_free(runloop_st);
   camera_st->active                        = false;
   camera_st->v2                            = false;
   camera_st->init_failed                   = false;
   camera_st->frame_sequence                = 0;
   loc_st->active                           = false;

   /* Core has finished utilising the input driver;
    * reset 'analog input requested' flags */
   memset(&input_st->analog_requested, 0,
         sizeof(input_st->analog_requested));
   memset(&input_st->touchpad_requested, 0,
         sizeof(input_st->touchpad_requested));

   /* Performance counters no longer valid. */
   runloop_st->perf_ptr_libretro  = 0;
   memset(runloop_st->perf_counters_libretro, 0,
         sizeof(runloop_st->perf_counters_libretro));
}

static retro_time_t runloop_core_runtime_tick(
      runloop_state_t *runloop_st,
      float slowmotion_ratio,
      retro_time_t current_time)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t flags                 = runloop_st->flags;
   double fps                     = video_st->av_info.timing.fps;
   retro_time_t frame_time        = 0;
   retro_time_t since             = current_time
      - runloop_st->core_runtime_last;

   /* A core that reports no frame rate - the dummy core, or one that
    * has not set its timing yet - has no frame time to count, and
    * neither has a rate so small that one frame outlasts a day. */
   if (fps > 0.0)
   {
      double frame_usec = (1.0 / fps) * 1000000.0;
      if (frame_usec < 86400000000.0)
         frame_time = (retro_time_t)frame_usec;
   }

   /* Account for slow motion */
   if (flags & RUNLOOP_FLAG_SLOWMOTION)
      frame_time = (retro_time_t)(frame_time * slowmotion_ratio);

   runloop_st->core_runtime_last = current_time;
   return runloop_core_runtime_step(frame_time, since,
         &runloop_st->core_runtime_credit);
}

/* Netplay and replays need every run to see the same clock. */
static bool runloop_calendar_held(void)
{
#ifdef HAVE_BSV_MOVIE
   if (input_state_get_ptr()->bsv_movie_state.flags & (
              BSV_FLAG_MOVIE_START_RECORDING
            | BSV_FLAG_MOVIE_START_PLAYBACK
            | BSV_FLAG_MOVIE_RECORDING
            | BSV_FLAG_MOVIE_PLAYBACK))
      return true;
#endif
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return true;
#endif
   return false;
}

static bool core_unload_game(void)
{
   runloop_state_t *runloop_st    = &runloop_state;

#ifdef HAVE_RUNAHEAD
   serialization_clear_history();
#endif
   video_driver_free_hw_context();
#ifdef HAVE_TEMPORAL_UPSCALER
   video_upscaler_clear_wanted();
#endif

   /* The core owns the buffer the cache points at and is about to
    * close: wait out any reader before it goes. */
   video_driver_cached_frame_retire();

   if ((runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED))
   {
      bool use_sram = (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM) != 0;
      RARCH_LOG("[Core] Unloading game...\n");
      event_save_items_unloading(use_sram, runloop_save_folder_off);
#ifdef HAVE_THREADS
      video_thread_core_context_take();
#endif
      CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
      runloop_st->current_core.retro_unload_game();
      CORE_SESSION_CONSOLE_GONE(runloop_st, 0);
      CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
#ifdef HAVE_THREADS
      video_thread_core_context_release();
#endif
      event_save_items_final(use_sram,
#if defined(HAVE_COMPRESSION)
            config_get_ptr()->uints.save_file_compression,
#else
            false,
#endif
            runloop_save_folder_off);
#ifdef HAVE_WEBMPLAYER
      if (runloop_st->current_core_type == CORE_TYPE_WEBM)
      {
         libretro_media_set_video_hw_refresh(NULL, NULL);
         libretro_media_set_video_planes_refresh(NULL, NULL);
         video_driver_movie_clear();
      }
#endif
      runloop_st->core_poll_type_override  = POLL_TYPE_OVERRIDE_DONTCARE;
      runloop_st->current_core.flags      &= ~RETRO_CORE_FLAG_GAME_LOADED;
   }

   calendar_time_clear();

   event_save_items_deinit();
   save_items_clear();

   /* A staged switch keeps the device running until its driver stage
    * sets it aside or closes it, so the menu's audio and its sounds
    * keep playing between the stages: only the core's audio is ended,
    * with the pause tail, and stays gated until the drivers are
    * rebuilt. */
   if (runloop_st->content_switching)
      audio_driver_jump_fade_begin();
   else
      audio_driver_stop();

#ifdef HAVE_MICROPHONE
   microphone_driver_stop();
#endif

   return true;
}

static void runloop_reset_auto_state_load(runloop_state_t *runloop_st)
{
   runloop_st->auto_state_load_pending   = false;
   runloop_st->auto_state_load_attempted = false;
   runloop_st->auto_state_load_ready     = false;
   runloop_st->auto_state_load_core_ran  = false;
   runloop_st->auto_state_load_waits     = 0;
   runloop_st->auto_state_load_asked     = false;
   runloop_st->auto_state_save_ready     = false;
   runloop_st->auto_state_kept           = false;
   runloop_st->auto_state_owned          = false;
   runloop_st->auto_state_wanted         = false;
   runloop_st->auto_state_bypass         = false;
   runloop_st->auto_state_interval_started = false;
}

static void runloop_apply_fastmotion_override(runloop_state_t *runloop_st,
      bool frame_time_counter_auto_reset,
      float fastforward_ratio_default,
      bool audio_fastforward_mute)
{
   float fastforward_ratio_current;
   video_driver_state_t *video_st                     = video_state_get_ptr();
   audio_driver_state_t *audio_st                     = audio_state_get_ptr();
   float fastforward_ratio_last                       =
                     (runloop_st->fastmotion_override.current.fastforward
                  && (runloop_st->fastmotion_override.current.ratio >= 0.0f)) ?
                        runloop_st->fastmotion_override.current.ratio :
                              fastforward_ratio_default;
#if defined(HAVE_GFX_WIDGETS)
   dispgfx_widget_t *p_dispwidget                     = dispwidget_get_ptr();
#endif

   memcpy(&runloop_st->fastmotion_override.current,
         &runloop_st->fastmotion_override.next,
         sizeof(runloop_st->fastmotion_override.current));

   /* Check if 'fastmotion' state has changed */
   if (((runloop_st->flags & RUNLOOP_FLAG_FASTMOTION) > 0) !=
         runloop_st->fastmotion_override.current.fastforward)
   {
      input_driver_state_t *input_st = input_state_get_ptr();
      if (runloop_st->fastmotion_override.current.fastforward)
         runloop_st->flags |=  RUNLOOP_FLAG_FASTMOTION;
      else
         runloop_st->flags &= ~RUNLOOP_FLAG_FASTMOTION;

      if (audio_fastforward_mute && (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
         AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_MUTED);
      else
         AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_MUTED);

      if (input_st)
      {
         if (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
            input_st->flags |=  INP_FLAG_NONBLOCKING;
         else
            input_st->flags &= ~INP_FLAG_NONBLOCKING;
      }

      /* Before audio blocks again, so the tail fits the room */
      if (!(runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
         audio_driver_fastforward_end();

      driver_set_nonblock_state();

      /* Reset frame time counter when toggling
       * fast-forward off, if required */
      if ( !(runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
          && frame_time_counter_auto_reset)
         video_st->frame_time_count = 0;

      /* Ensure fast forward widget is disabled when
       * toggling fast-forward off
       * (required if RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE
       * is called during core de-initialisation) */
#if defined(HAVE_GFX_WIDGETS)
      if (      p_dispwidget->active
            && !(runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
         video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_FASTMOTION;
#endif
   }

   /* Update frame limit, if required */
   fastforward_ratio_current = (runloop_st->fastmotion_override.current.fastforward
         && (runloop_st->fastmotion_override.current.ratio >= 0.0f)) ?
               runloop_st->fastmotion_override.current.ratio :
                     fastforward_ratio_default;

   if (fastforward_ratio_current != fastforward_ratio_last)
      runloop_set_frame_limit(&video_st->av_info,
            fastforward_ratio_current);
}

static void runloop_apply_fastmotion(bool enabled)
{
   runloop_state_t *runloop_st     = &runloop_state;
   input_driver_state_t *input_st = input_state_get_ptr();
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings          = config_get_ptr();

   if (enabled)
   {
      input_st->flags   |= INP_FLAG_NONBLOCKING;
      runloop_st->flags |= RUNLOOP_FLAG_FASTMOTION;
      command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);
   }
   else
   {
      input_st->flags   &= ~INP_FLAG_NONBLOCKING;
      runloop_st->flags &= ~RUNLOOP_FLAG_FASTMOTION;
   }

   if (settings->bools.audio_fastforward_mute && enabled)
      AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_MUTED);
   else
      AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_MUTED);

   if (!enabled)
      audio_driver_fastforward_end();

   driver_set_nonblock_state();

   if (!enabled && settings->bools.frame_time_counter_auto_reset)
      video_st->frame_time_count = 0;
}

static bool runloop_can_set_speed(void)
{
   if (!(runloop_state.flags & RUNLOOP_FLAG_CORE_RUNNING)
         || (runloop_state.flags & RUNLOOP_FLAG_PAUSED))
      return false;
#ifdef HAVE_NETWORKING
   if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_TIMESKIP, NULL))
      return false;
#endif
   return true;
}

bool runloop_set_fastmotion(bool enabled)
{
   if (((runloop_state.flags & RUNLOOP_FLAG_FASTMOTION) != 0) == enabled)
      return true;
   if (!runloop_can_set_speed()
         || runloop_state.fastmotion_override.pending
         || runloop_state.fastmotion_override.current.inhibit_toggle)
      return false;
   runloop_apply_fastmotion(enabled);
   return true;
}

bool runloop_set_slowmotion(bool enabled)
{
   if (((runloop_state.flags & RUNLOOP_FLAG_SLOWMOTION) != 0) == enabled)
      return true;
   if (!runloop_can_set_speed())
      return false;
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
   if (enabled)
      runloop_state.flags |= RUNLOOP_FLAG_SLOWMOTION;
   else
      runloop_state.flags &= ~RUNLOOP_FLAG_SLOWMOTION;
   return true;
}

void runloop_event_deinit_core(void)
{
   video_driver_state_t
      *video_st                = video_state_get_ptr();
   runloop_state_t *runloop_st = &runloop_state;
   settings_t        *settings = config_get_ptr();

#ifdef HAVE_COMMAND
   if (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES)
      command_run_frames_cancel("the content was closed");
   runloop_frame_work_set(RUNLOOP_WORK_PAUSE_LOADED, false);
   /* the next content's addresses mean something else, and its first
    * frame is not to find buttons held for this one */
   command_watch_clear();
   command_checkpoint_clear();
   command_run_frames_forget();
   input_driver_command_release(MAX_USERS);
#endif

   audio_driver_set_core_float(false);
   audio_driver_set_core_multi(false);
   nfc_reader_deinit();
   *settings->paths.path_nfc_tag = '\0';

#ifdef HAVE_THREADS
   /* Defensive: ensure the autosave worker thread is joined
    * before the core goes: what it asks for is copied out of
    * core_get_memory()'s memory, which retro_unload_game /
    * retro_deinit frees.
    *
    * The standard MAIN_DEINIT path already calls autosave_deinit
    * before reaching here, so this is normally a no-op. The error
    * paths in retroarch_main_init (the dummy-core fallback at
    * retroarch.c:8314 and the error: label at retroarch.c:8414)
    * reach CMD_EVENT_CORE_DEINIT without the explicit teardown,
    * which can leave a worker alive if event_init_content failed
    * after starting one. autosave_deinit is idempotent so the
    * extra call is safe regardless of which path got us here. */
   if (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
      autosave_deinit();
#endif

   runloop_reset_auto_state_load(runloop_st);

   /* Remap save and cleanup logic should be placed before
    * core_unload_game(), to ensure that input description data
    * does not become invalid before remaps are saved. */
   if ((runloop_st->flags & (
                 RUNLOOP_FLAG_REMAPS_CORE_ACTIVE
               | RUNLOOP_FLAG_REMAPS_CONTENT_DIR_ACTIVE
               | RUNLOOP_FLAG_REMAPS_GAME_ACTIVE))
         || (runloop_st->name.remapfile && *runloop_st->name.remapfile))
   {
      input_remapping_deinit(settings->bools.remap_save_on_exit);
      input_remapping_set_defaults(true);
   }
   else
      input_remapping_restore_global_config(true, false);

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   core_session_unload();
#endif
   core_unload_game();

   /* Reset core sensor tracking — the core is going away */
   {
      input_driver_state_t *input_st = input_state_get_ptr();
      input_st->core_accel_rate      = 0;
      input_st->core_gyro_rate       = 0;
      input_st->core_sub_sensors     = 0;
   }

   video_driver_cached_frame_retire();
#ifdef HAVE_CONFIGFILE
   config_save_video_screen_prefs(video_st->screen_prefs.library_name,
         &video_st->screen_prefs, &video_st->screen_shaders);
#endif
   memset(&video_st->screen_prefs, 0, sizeof(video_st->screen_prefs));
   /* After the prefs: the rows it publishes have the global values */
   video_driver_clear_views();
   video_screen_shaders_unload(&video_st->screen_shaders);
   /* The next content gets its own headset notice. */
   video_st->headset_notice_hz = 0;

   if (runloop_st->current_core.flags & RETRO_CORE_FLAG_INITED)
   {
      RARCH_LOG("[Core] Unloading core...\n");
#ifdef HAVE_RUNAHEAD
      serialization_close();
#endif
#ifdef HAVE_THREADS
      /* The core may still free its GL objects in retro_deinit() */
      video_thread_core_context_take();
#endif
      CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
      runloop_st->current_core.retro_deinit();
      CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
#ifdef HAVE_THREADS
      video_thread_core_context_release();
#endif
#if TARGET_OS_IPHONE
      exec_mem_ledger_free_all();
#endif
   }
#ifdef CORE_SESSION_BUS
   if (runloop_st->consoles_wrapped & RUNLOOP_CONSOLES_LINK)
      core_session_bus_end();
#endif

   /* A core may turn its LEDs or motors off as it unloads; no frame
    * follows to write that. */
   input_driver_flush_rumble();
   led_driver_flush();
   /* After retro_deinit, which may still send its notes-off */
   midi_driver_request(false);

   /* retro_deinit() may call
    * RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE
    * (i.e. to ensure that fastforwarding is
    * disabled on core close)
    * > Check for any pending updates */
   if (runloop_st->fastmotion_override.pending)
   {
      runloop_apply_fastmotion_override(runloop_st,
            settings->bools.frame_time_counter_auto_reset,
            settings->floats.fastforward_ratio,
            settings->bools.audio_fastforward_mute
            );
      runloop_st->fastmotion_override.pending = false;
   }

   RARCH_LOG("[Core] Unloading core symbols...\n");
   uninit_libretro_symbols(&runloop_st->current_core);
   runloop_st->current_core.flags &= ~RETRO_CORE_FLAG_SYMBOLS_INITED;

   /* Restore original refresh rate, if it has been changed
    * automatically in SET_SYSTEM_AV_INFO */
   if (video_st->video_refresh_rate_original)
      video_display_server_restore_refresh_rate();

   /* Recalibrate frame delay target */
   if (settings->bools.video_frame_delay_auto)
      video_st->frame_delay_target = 0;

   /* A staged content load keeps the drivers up through the close
    * and the next core's init, so the window keeps presenting; it
    * frees them itself, right before the new session's drivers_init. */
   if (!runloop_st->content_switching)
      driver_uninit(DRIVERS_CMD_ALL, (enum driver_lifetime_flags)0);

#ifdef HAVE_CONFIGFILE
   /* Reload the original config */
   if (runloop_st->flags & RUNLOOP_FLAG_OVERRIDES_ACTIVE)
      config_unload_override();
#endif
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   runloop_st->runtime_shader_preset_path[0] = '\0';
#endif
#ifdef HAVE_NETWORKING
   netplay_driver_ctl(RARCH_NETPLAY_CTL_SET_CORE_PACKET_INTERFACE, NULL);
#endif
   runloop_st->save_load_hold   = 0;
   runloop_st->core_run_held    = false;
   runloop_st->save_load_rescan = false;
   runloop_st->save_find_due    = false;
   content_lend_return(runloop_st->save_find_lend);
   runloop_st->save_find_lend = NULL;
   save_find_clear();
}

static bool runloop_path_init_subsystem(runloop_state_t *runloop_st)
{
   size_t i, j;
   const struct retro_subsystem_info *info = NULL;
   rarch_system_info_t           *sys_info = &runloop_st->system;
   bool subsystem_path_empty               = path_is_empty(RARCH_PATH_SUBSYSTEM);
   const char                *savefile_dir = runloop_st->savefile_dir;

   if (!sys_info || subsystem_path_empty)
      return false;

   /* For subsystems, we know exactly which RAM types are supported. */
   /* We'll handle this error gracefully later. */
   if ((info = libretro_find_subsystem_info(
         sys_info->subsystem.data,
         sys_info->subsystem.size,
         path_get(RARCH_PATH_SUBSYSTEM))))
   {
      /* No list when a subsystem was asked for with no content
       * (--subsystem with no files): the content load then says the
       * files are missing, rather than this reading through NULL */
      unsigned num_content = MIN(info->num_roms,
            (subsystem_path_empty || !runloop_st->subsystem_fullpaths)
            ? 0
            : (unsigned)runloop_st->subsystem_fullpaths->size);

      for (i = 0; i < num_content; i++)
      {
         for (j = 0; j < info->roms[i].num_memory; j++)
         {
            char ext[32];
            char savename[NAME_MAX_LENGTH];
            char path[PATH_MAX_LENGTH];
            size_t _len = 0;
            const struct retro_subsystem_memory_info *mem =
               (const struct retro_subsystem_memory_info*)
               &info->roms[i].memory[j];
            ext[  _len]  = '.';
            ext[++_len]  = '\0';
            strlcpy(ext + _len, mem->extension, sizeof(ext) - _len);
            fill_pathname(savename,
                  subsystem_path_at(runloop_st->subsystem_fullpaths, i), "",
                  sizeof(savename));

            if (path_is_directory(savefile_dir))
            {
               /* Use SRAM dir */
               /* Redirect content fullpath to save directory. */
               strlcpy(path, savefile_dir, sizeof(path));
               fill_pathname_dir(path, savename, ext, sizeof(path));
            }
            else
               fill_pathname(path, savename, ext, sizeof(path));

            RARCH_LOG("[Subsystem] %s \"%s\".\n",
               msg_hash_to_str(MSG_REDIRECTING_SAVEFILE_TO),
               path);

            savefile_add(path, mem->type);
         }
      }
   }

   /* Let other relevant paths be inferred
      from the main SRAM location. */
   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL))
      fill_pathname(runloop_st->name.savefile,
            runloop_st->runtime_content_path_basename,
            ".srm",
            sizeof(runloop_st->name.savefile));

   if (path_is_directory(runloop_st->name.savefile))
   {
      fill_pathname_dir(runloop_st->name.savefile,
            runloop_st->runtime_content_path_basename,
            ".srm",
            sizeof(runloop_st->name.savefile));
      RARCH_LOG("[Subsystem] %s \"%s\".\n",
            msg_hash_to_str(MSG_REDIRECTING_SAVEFILE_TO),
            runloop_st->name.savefile);
   }

   return true;
}

static void runloop_path_init_savefile_internal(runloop_state_t *runloop_st)
{
   path_deinit_savefile();
   path_init_savefile_new();
   if (!runloop_path_init_subsystem(runloop_st))
      path_init_savefile_rtc(runloop_st->name.savefile);
}

#ifdef HAVE_CLOUDSYNC
/* A main config folder was the one not found: cloud sync waits for it.
 * @s is room for a folder. */
static bool runloop_save_base_replaced(char *s, size_t len)
{
   size_t i;
   for (i = 0; i < 2; i++)
   {
      const char *configured = dir_get_ptr(i
            ? RARCH_DIR_SAVESTATE_CONFIGURED : RARCH_DIR_SAVEFILE_CONFIGURED);
      if (runloop_save_roots[i] == RUNLOOP_SAVE_ROOT_CONFIGURED)
         continue;
      strlcpy(s, *configured ? configured : g_defaults.dirs[i
            ? DEFAULT_DIR_SAVESTATE : DEFAULT_DIR_SRAM], len);
      if (*configured)
         runloop_save_root_resolve(s, len);
      if (string_is_equal(dir_get_ptr(i
            ? RARCH_DIR_SAVESTATE_BASE : RARCH_DIR_SAVEFILE_BASE), s))
         return true;
   }
   return false;
}
#endif

/* Once per content load, for the first root not found. */
static void runloop_save_folder_notice(void)
{
   char msg[DIR_MAX_LENGTH * 2 + 128];
   char dir[DIR_MAX_LENGTH];
   size_t i;
   for (i = 0; i < 2; i++)
   {
      const char *configured = dir_get_ptr(i
            ? RARCH_DIR_SAVESTATE_CONFIGURED : RARCH_DIR_SAVEFILE_CONFIGURED);
      if (runloop_save_roots[i] == RUNLOOP_SAVE_ROOT_CONFIGURED)
         continue;
      strlcpy(dir, configured, sizeof(dir));
      runloop_save_root_resolve(dir, sizeof(dir));
      if (runloop_save_roots[i] == RUNLOOP_SAVE_ROOT_FALLBACK)
         snprintf(msg, sizeof(msg),
               msg_hash_to_str(i
                  ? MSG_STATE_FOLDER_FALLBACK : MSG_SAVE_FOLDER_FALLBACK),
               dir,
               dir_get_ptr(i ? RARCH_DIR_SAVESTATE : RARCH_DIR_SAVEFILE));
      else
         snprintf(msg, sizeof(msg),
               msg_hash_to_str(i
                  ? MSG_STATE_FOLDER_MISSING : MSG_SAVE_FOLDER_MISSING),
               *dir ? dir : dir_get_ptr(i
                  ? RARCH_DIR_SAVESTATE : RARCH_DIR_SAVEFILE));
      if (string_is_equal(dir, configured))
         RARCH_WARN("[SRAM] %s\n", msg);
      else
         RARCH_WARN("[SRAM] %s (\"%s\" -> \"%s\")\n", msg, configured, dir);
      /* As save_file_notice_in() */
      runloop_msg_queue_push(msg, strlen(msg), 1, 180,
            !runloop_state.notices.count, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
#ifdef HAVE_CLOUDSYNC
      if (     config_get_ptr()->bools.cloud_sync_enable
            && runloop_save_base_replaced(dir, sizeof(dir)))
      {
         const char *_msg = msg_hash_to_str(MSG_CLOUD_SYNC_PAUSED_FALLBACK);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
      }
#endif
      break;
   }
}

static void runloop_path_init_savefile(runloop_state_t *runloop_st)
{
   bool    should_sram_be_used =
          (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
      && !(runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED);

   runloop_save_folder_notice();

#ifdef HAVE_NETWORKING
   /* With no save root, the folder's notice said so */
   if (     runloop_netplay_saves_off
         && runloop_save_roots[0] != RUNLOOP_SAVE_ROOT_NONE)
   {
      const char *_msg = msg_hash_to_str(MSG_NETPLAY_SAVES_OFF);
      RARCH_WARN("[SRAM] %s\n", _msg);
      /* As save_file_notice_in() */
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180,
            !runloop_st->notices.count, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   }
#endif

   if (should_sram_be_used)
      runloop_st->flags |=  RUNLOOP_FLAG_USE_SRAM;
   else
      runloop_st->flags &= ~RUNLOOP_FLAG_USE_SRAM;

   if (!(runloop_st->flags & RUNLOOP_FLAG_USE_SRAM))
      RARCH_LOG("[SRAM] %s\n",
            msg_hash_to_str(MSG_SRAM_WILL_NOT_BE_SAVED));
}

/* Where this content's safety copies and recovery files go. Set
 * before the save load, while no autosave worker runs. */
static void runloop_set_save_backup_roots(runloop_state_t *runloop_st,
      settings_t *settings)
{
   char *content_dir = (char*)malloc(DIR_MAX_LENGTH);
   char *config_dir  = (char*)malloc(DIR_MAX_LENGTH);
   char *app_data    = (char*)malloc(DIR_MAX_LENGTH);
   if (content_dir && config_dir && app_data)
   {
      const char *content = path_get(RARCH_PATH_CONTENT);
      content_dir[0]      = '\0';
      config_dir[0]       = '\0';
      if (!string_is_empty(content))
         fill_pathname_basedir(content_dir, content, DIR_MAX_LENGTH);
      fill_pathname_application_special(config_dir, DIR_MAX_LENGTH,
            APPLICATION_SPECIAL_DIRECTORY_CONFIG);
      if (!fill_pathname_application_data(app_data, DIR_MAX_LENGTH))
         app_data[0]      = '\0';
      save_backups_set_roots(dir_get_ptr(RARCH_DIR_SAVEFILE),
            dir_get_ptr(RARCH_DIR_SAVESTATE), content_dir,
            settings->paths.directory_system, config_dir, app_data,
            runloop_st->system.info.library_name);
   }
   free(content_dir);
   free(config_dir);
   free(app_data);
}

static bool runloop_save_listing_start(runloop_state_t *runloop_st);

/* The rest of a content load, once nothing holds its saves
 * (save_load_hold): from the frame loop when they were held. */
static void runloop_content_saves_ready(runloop_state_t *runloop_st)
{
   settings_t *settings                         = config_get_ptr();
#ifdef HAVE_BSV_MOVIE
   input_driver_state_t *input_st               = input_state_get_ptr();
#endif
#ifdef HAVE_CHEEVOS
   bool cheevos_enable                          =
      settings->bools.cheevos_enable;
   bool cheevos_hardcore_mode_enable            =
      settings->bools.cheevos_hardcore_mode_enable;
#endif
   bool entry_state_load                        = runloop_st->entry_state_slot > -1;
   bool auto_state_wait                         = false;
   bool held                                    =
      (runloop_st->save_load_hold & SAVE_LOAD_HOLD_PENDING) != 0;
   /* Held, the content load set the slots from the folders: set again
    * only when the hold may have changed them */
   bool rescan                                  = !held
      || runloop_st->save_load_rescan;
   bool state_picked                            = held
      && settings->ints.state_slot  != runloop_st->held_state_slot;
   bool replay_picked                           = held
      && settings->ints.replay_slot != runloop_st->held_replay_slot;

   runloop_st->save_load_hold                   = 0;
   runloop_st->save_load_rescan                 = false;

   content_sweep_state_temps(runloop_st->name.savestate,
         event_save_session_start());

   /* So the slots follow the folders as a startup sync left them,
    * unless one was picked meanwhile */
   if (rescan && !state_picked)
   {
      command_event_set_savestate_auto_index(settings);
      if (runloop_st->entry_state_slot > -1)
         configuration_set_int(settings, settings->ints.state_slot,
               runloop_st->entry_state_slot);
   }
   if (rescan && !replay_picked)
      command_event_set_replay_auto_index(settings);

   if (!event_load_save_files(runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_LOAD_DISABLED))
      RARCH_LOG("[SRAM] %s\n", msg_hash_to_str(MSG_SKIPPING_SRAM_LOAD));

   /* After the load, so the workers start from the loaded image and
    * an unchanged save is not written back. */
   if (runloop_st->flags & RUNLOOP_FLAG_USE_SRAM)
      command_event(CMD_EVENT_AUTOSAVE_INIT, NULL);

   runloop_st->auto_state_wanted =  settings->bools.savestate_auto_load
                                 || runloop_st->auto_state_load_asked;
   runloop_st->auto_state_bypass =  settings->bools.core_info_savestate_bypass;

   /*
    * Since the operations are asynchronous we can't
    * guarantee users will not use auto_load_state to cheat on
    * achievements so we forbid auto_load_state from happening
    * if cheevos_enable and cheevos_hardcode_mode_enable
    * are true.
    */
#ifdef HAVE_CHEEVOS
   if (     !cheevos_enable
         || !cheevos_hardcore_mode_enable)
#endif
   {
#ifdef HAVE_BSV_MOVIE
      /* Ignore entry state if we're doing bsv playback (we do want it
         for bsv recording though) */
      if (!(input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_START_PLAYBACK))
#endif
      {
         if (     entry_state_load
               && !command_event_load_entry_state(settings))
         {
            /* Loading the state failed, reset entry slot */
            runloop_st->entry_state_slot = -1;
         }
      }

#ifdef HAVE_BSV_MOVIE
      /* Ignore autoload state if we're doing bsv playback or recording */
      if (!(input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_START_RECORDING | BSV_FLAG_MOVIE_START_PLAYBACK)))
#endif
      {
         if (     runloop_st->entry_state_slot < 0
               && !core_session_pending()
               && (     settings->bools.savestate_auto_load
                     || runloop_st->auto_state_load_asked))
            auto_state_wait = command_event_load_auto_state();
      }
   }

   /* After the entry state's load, which drops a slot it fails on */
   if (runloop_st->runtime_log_slot > -1)
   {
      if (!state_picked)
         runloop_runtime_log_slot_set(runloop_st, settings,
               runloop_state_slot_on_disk(settings,
                  runloop_st->name.savestate, runloop_st->runtime_log_slot));
      runloop_st->runtime_log_slot = -1;
   }

   /* Automatic state saves wait for the auto-load */
   if (!auto_state_wait)
      runloop_st->auto_state_save_ready = true;

#ifdef HAVE_BSV_MOVIE
   movie_stop(input_st);
   if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_START_RECORDING)
   {
      configuration_set_uint(settings, settings->uints.rewind_granularity, 1);
      /* The record task defers itself until any state load has been
       * applied (task_moviectl_record_handler).  That guard must not
       * ask a queue finder: the unthreaded gather lifts every
       * running task off the queue before invoking any handler, so a
       * sibling load task is invisible to a finder and recording
       * starts first.  The
       * guard now reads a main-thread flag instead, so no
       * whole-queue wait is needed here to force the ordering. */
      movie_start_record(input_st, input_st->bsv_movie_state.movie_start_path);
   }
   else if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_START_PLAYBACK)
   {
      configuration_set_uint(settings, settings->uints.rewind_granularity, 1);
      movie_start_playback(input_st, input_st->bsv_movie_state.movie_start_path);
   }
#endif

   command_event(CMD_EVENT_NETPLAY_INIT, NULL);
   runloop_save_listing_start(runloop_st);
}

void runloop_save_load_hold(uint8_t bit)
{
   runloop_state.save_load_hold |= bit | SAVE_LOAD_HOLD_PENDING;
   /* A sync may download states or replays; discovery copies neither */
   if (bit & SAVE_LOAD_HOLD_CLOUD_SYNC)
      runloop_state.save_load_rescan = true;
}

/* The slots shown while the saves are held, once the content load has
 * set them; one changed by the time they load was picked */
static void runloop_save_load_note_slots(runloop_state_t *runloop_st,
      settings_t *settings)
{
   if (runloop_st->save_load_hold & SAVE_LOAD_HOLD_PENDING)
   {
      runloop_st->held_state_slot  = settings->ints.state_slot;
      runloop_st->held_replay_slot = settings->ints.replay_slot;
   }
}

void runloop_save_load_release(uint8_t bit)
{
   runloop_state.save_load_hold &= (uint8_t)~bit;
}

#ifdef HAVE_NETWORKING
/* A netplay client: its save RAM is the host's */
static bool runloop_netplay_client(void)
{
   return     netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL)
         && !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_SERVER, NULL)
         && !netplay_driver_ctl(
               RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE, NULL);
}
#endif

/* A save or state folder as written is relative: not "sd:/" (a
 * console's device), "\saves" (a drive's root) or "default" */
static bool runloop_save_dir_relative(const char *s)
{
   return    !string_is_empty(s)
          && !path_is_absolute(s)
          && !PATH_CHAR_IS_SLASH(*s)
          && !strchr(s, ':')
          && !string_is_equal(s, "default");
}

/* The running content's */
static void runloop_save_name_get(struct runloop_save_name *of)
{
   of->content          = path_get(RARCH_PATH_CONTENT);
   of->basename         = runloop_state.runtime_content_path_basename;
   of->archive_dir      = runloop_archive_dir;
   of->archive_outside  = runloop_archive_outside;
   of->archive_kept     = runloop_archive_kept;
   of->archive_unlisted = runloop_archive_unlisted;
}

/* The folder under @root an archive member's saves had while @folders,
 * its archive_dir or archive_outside, were part of its name; 0 when
 * there is none */
static size_t runloop_save_name_old(char *s, size_t len,
      const struct runloop_save_name *of, const char *folders,
      const char *root, bool in_content_dir, bool by_content,
      const char *core)
{
   size_t _len;
   const char *name = path_basename_nocompression(folders);
   if (     !*of->basename
         || !*name
         || (of->archive_kept && folders == of->archive_dir)
         || (!in_content_dir && !by_content))
      return 0;
   /* A kept name's @root is its own folder, not the archive's */
   if (of->archive_kept && in_content_dir)
   {
      strlcpy(s, of->content, len);
      path_basedir_wrapper(s);
      root = s;
   }
   _len = fill_pathname_join_special_ext(s, root,
         in_content_dir ? folders : "",
         by_content ? name : "", "", len);
   if (!string_is_empty(core))
      _len = fill_pathname_join(s, s, core, len);
   return _len;
}

/* Past this, " of M" counts no more discs */
#define RUNLOOP_SAVE_FIND_DISCS 16

/* @n, the content's other archive form, the other discs' names and @n
 * without its disc tag; an .m3u's first disc is the task's */
static void runloop_save_find_names(struct save_find_input *in,
      const char *n, const char *content)
{
   size_t at, end;
   unsigned disc, of, i;
   char s[NAME_MAX_LENGTH];
   const char *delim = NULL;
   if (!save_find_name_add(in, n, false, false))
      return;
   /* The archive's name for a member's, the member's for an archive's */
   if (!string_is_empty(content) && (delim = path_get_archive_delim(content)))
   {
      const char *a = delim;
      while (a > content && !PATH_CHAR_IS_SLASH(a[-1]))
         a--;
      strlcpy(s, a, (size_t)(delim - a) + 1 < sizeof(s)
            ? (size_t)(delim - a) + 1 : sizeof(s));
      path_remove_extension(s);
      save_find_name_add(in, s, true, false);
      strlcpy(s, path_basename_nocompression(delim + 1), sizeof(s));
      path_remove_extension(s);
      save_find_name_add(in, s, true, false);
   }
   if (save_find_disc_tag(n, &at, &end, &disc, &of) && at + 6 < sizeof(s))
   {
      unsigned discs = !of ? 4
         : of < RUNLOOP_SAVE_FIND_DISCS ? of : RUNLOOP_SAVE_FIND_DISCS;
      for (i = 1; i <= discs; i++)
      {
         int _len;
         if (i == disc)
            continue;
         /* " (Disc" or " (Disk" as written */
         memcpy(s, n, at + 6);
         if (of)
            _len = snprintf(s + at + 6, sizeof(s) - at - 6, " %u of %u)%s",
                  i, of, n + end);
         else
            _len = snprintf(s + at + 6, sizeof(s) - at - 6, " %u)%s",
                  i, n + end);
         if (_len > 0 && (size_t)_len < sizeof(s) - at - 6)
            save_find_name_add(in, s, false, true);
      }
      /* The tag cut out: the .m3u's name */
      strlcpy(s, n, at + 1);
      strlcat(s, n + end, sizeof(s));
      save_find_name_add(in, s, false, true);
   }
   if (     !string_is_empty(content)
         && string_is_equal_noncase(path_get_extension(content), "m3u"))
      in->m3u = strdup(content);
}

/* A folder discovery looks in, once; none past @room, nor this
 * session's own states folder */
static void runloop_save_find_dir(struct save_find_input *in, size_t room,
      const char *dir, const char *root, unsigned row, bool states)
{
   const char *core = runloop_state.system.info.library_name;
   if (     in->num_dirs < room
         && !(states && string_is_equal(dir,
               dir_get_ptr(RARCH_DIR_CURRENT_SAVESTATE)))
         && save_find_dir_init(in, &in->dirs[in->num_dirs], dir, root,
            row, states))
   {
      in->dirs[in->num_dirs].of_core = row == 2 && !string_is_empty(core)
         && string_is_equal(path_basename(dir), core);
      in->num_dirs++;
   }
}

/* Row @row: the layouts under @root; @s is scratch */
static void runloop_save_find_layouts(struct save_find_input *in,
      size_t room, char *s, const char *root, const char *content_dir_name,
      const char *core, bool plain, unsigned row, bool states)
{
   unsigned i;
   for (i = plain ? 0 : 1; i < 4; i++)
   {
      runloop_save_layout_dir(s, PATH_MAX_LENGTH, root, content_dir_name,
            core, (i & 2) != 0, (i & 1) != 0);
      runloop_save_find_dir(in, room, s, root, row, states);
   }
}

/* Rows 1-3 under @root, the content's folder when @beside, as saves or
 * @states: this system's other cores' folders and history's, @root's
 * layouts and those of its configured folder @conf when that is
 * relative, the content's folder with @row3; @p and @rel are scratch */
static void runloop_save_find_rows(struct save_find_input *in, size_t room,
      char *p, char *rel, const char *root, bool beside, const char *conf,
      const char *name, bool states, bool row3)
{
   size_t i;
   core_info_list_t *cores = NULL;
   playlist_t *history     = g_defaults.content_history;
   size_t num_history      = history ? playlist_size(history) : 0;
   const char *content     = path_get(RARCH_PATH_CONTENT);
   const char *core        = runloop_state.system.info.library_name;
   const char *info_dir    = config_get_ptr()->paths.path_libretro_info;
   struct runloop_save_name of;
   core_info_get_list(&cores);
   runloop_save_name_get(&of);
   /* Row 1: this system's other cores' folders */
   for (i = 0; in->system && *root && cores && i < cores->count; i++)
   {
      const core_info_t *c = &cores->list[i];
      if (     string_is_equal(c->systemname, in->system)
            && !string_is_empty(c->core_name)
            && !core_info_core_file_id_is_equal(c->path,
               path_get(RARCH_PATH_CORE)))
      {
         fill_pathname_join(p, root, c->core_name, PATH_MAX_LENGTH);
         runloop_save_find_dir(in, room, p, root, 1, states);
      }
   }
   /* Row 1: the cores history ran this content with; an uninstalled
    * one's folder is its info file's corename, which the task reads */
   for (i = 0; *root && !string_is_empty(content) && i < num_history; i++)
   {
      core_info_t *c                     = NULL;
      const struct playlist_entry *entry = NULL;
      playlist_get_index(history, i, &entry);
      if (!save_find_history_entry(entry, content,
               path_get(RARCH_PATH_CORE)))
         continue;
      if (!core_info_find(entry->core_path, &c))
         save_find_info_add(in, info_dir, entry->core_path);
      else if (!string_is_empty(c->core_name))
      {
         fill_pathname_join(p, root, c->core_name, PATH_MAX_LENGTH);
         runloop_save_find_dir(in, room, p, root, 1, states);
      }
   }
   /* Row 2, without the plain one beside the content: that is row 3 */
   if (*root)
   {
      runloop_save_find_layouts(in, room, p, root, name, core, !beside, 2,
            states);
      /* The folders an archive member's folders once named */
      for (i = 2; i < 8; i++)
         if (runloop_save_name_old(p, PATH_MAX_LENGTH, &of,
                  (i & 1) ? of.archive_outside : of.archive_dir, root,
                  beside, (i & 4) != 0, (i & 2) ? core : NULL))
            runloop_save_find_dir(in, room, p, root, 2, states);
      /* A name that keeps them had none while nothing beside the archive
       * shared it: the folder named after the archive's own */
      if (of.archive_kept && !beside)
      {
         char *delim;
         char dir_name[NAME_MAX_LENGTH];
         strlcpy(rel, content, PATH_MAX_LENGTH);
         if ((delim = (char*)path_get_archive_delim(rel)))
            *delim = '\0';
         fill_pathname_parent_dir_name(dir_name, rel, sizeof(dir_name));
         runloop_save_find_layouts(in, room, p, root, dir_name, core,
               false, 2, states);
      }
   }
   /* A relative configured folder, as the working directory placed it; a
    * root still relative is that folder already */
   if (     runloop_save_dir_relative(conf)
         && path_is_absolute(root)
         && strlcpy(rel, conf, PATH_MAX_LENGTH) < PATH_MAX_LENGTH
         && path_resolve_realpath(rel, PATH_MAX_LENGTH, false)
         && !string_is_equal(rel, root))
      runloop_save_find_layouts(in, room, p, rel, name, core, true, 2,
            states);
   /* Row 3: the content's folder; an archive member's is the
    * archive's */
   if (row3 && !string_is_empty(content))
   {
      strlcpy(p, content, PATH_MAX_LENGTH);
      path_basedir_wrapper(p);
      runloop_save_find_dir(in, room, p, p, 3, states);
      for (i = 0; i < 2; i++)
         if (runloop_save_name_old(rel, PATH_MAX_LENGTH, &of,
                  i ? of.archive_outside : of.archive_dir, p, true, false,
                  NULL))
            runloop_save_find_dir(in, room, rel, p, 3, states);
   }
}

#ifdef ANDROID
/* Defined in frontend/drivers/platform_unix.c; declared here rather
 * than via platform_unix.h, whose JNI includes host-side tooling
 * cannot preprocess. */
size_t android_default_dir(unsigned i, const char *leaf, char *s,
      size_t len);
#endif

/* The running platform; @s holds its strings (4 * DIR_MAX_LENGTH) */
static void runloop_save_find_platform(struct save_find_platform *p,
      char *s)
{
   memset(p, 0, sizeof(*p));
   p->os                 = SAVE_FIND_OS_OTHER;
#if !defined(RARCH_CONSOLE) && defined(RARCH_INTERNAL)
#if defined(ANDROID)
   p->os                 = SAVE_FIND_OS_ANDROID;
#elif defined(_WIN32)
   p->os                 = SAVE_FIND_OS_WINDOWS;
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
   p->os                 = SAVE_FIND_OS_MACOS;
#elif defined(__linux__)
   p->os                 = SAVE_FIND_OS_LINUX;
#endif
   fill_pathname_home_dir(s, DIR_MAX_LENGTH);
   p->home               = s;
#if defined(_WIN32) && !defined(__WINRT__)
   if (fill_pathname_application_data(s + DIR_MAX_LENGTH, DIR_MAX_LENGTH))
      p->appdata         = s + DIR_MAX_LENGTH;
#endif
#ifdef ANDROID
   {
      unsigned i;
      p->android_storage = "/storage/emulated/0";
      p->android_data    = "/data/user/0";
      p->packages[0]     = "com.retroarch";
      p->packages[1]     = "com.retroarch.aarch64";
      p->packages[2]     = "com.retroarch.ra32";
      for (i = 0; i < 3; i++)
         if (android_default_dir(i, NULL, s + (i + 1) * DIR_MAX_LENGTH,
                  DIR_MAX_LENGTH))
            p->android[i] = s + (i + 1) * DIR_MAX_LENGTH;
      /* This build's package first: its data folder bears its name */
      for (i = 1; p->android[2] && i < 3; i++)
         if (string_is_equal(path_basename(p->android[2]), p->packages[i]))
         {
            const char *pkg = p->packages[i];
            p->packages[i]  = p->packages[0];
            p->packages[0]  = pkg;
         }
   }
#endif
#endif
}

/* This install's default save folder @i in @s (empty when it has
 * none): g_defaults', then @p's Android roots'; false past the last */
static bool runloop_save_find_default(const struct save_find_platform *p,
      unsigned i, char *s)
{
   if (i > 3)
      return false;
   *s = '\0';
   if (!i)
      strlcpy(s, g_defaults.dirs[DEFAULT_DIR_SRAM], PATH_MAX_LENGTH);
   else if (!string_is_empty(p->android[i - 1]))
      fill_pathname_join(s, p->android[i - 1], "saves", PATH_MAX_LENGTH);
   return true;
}

/* Row 4: the default save folders' layouts; @s and @root are scratch */
static void runloop_save_find_defaults(struct save_find_input *in,
      size_t room, char *s, char *root, const struct save_find_platform *p,
      const char *content_dir_name, const char *core)
{
   unsigned i;
   for (i = 0; runloop_save_find_default(p, i, root); i++)
      if (*root)
         runloop_save_find_layouts(in, room, s, root, content_dir_name,
               core, true, 4, false);
}

/* Row 7: an old cloud sync's backups of @path in @assets, when it is
 * under @root, the save root its key was taken from ("saves/" and the
 * path below it); @s is scratch */
static void runloop_save_find_cloud(struct save_find_input *in, char *s,
      const char *root, const char *path, const char *assets)
{
   char *slash;
   size_t _len = root ? strlen(root) : 0;
   while (_len && PATH_CHAR_IS_SLASH(root[_len - 1]))
      _len--;
   if (     !_len || string_is_empty(assets)
         || strncmp(path, root, _len) || !PATH_CHAR_IS_SLASH(path[_len]))
      return;
   fill_pathname_join_special(s, assets, "cloud_backups", PATH_MAX_LENGTH);
   fill_pathname_join(s, s, "saves", PATH_MAX_LENGTH);
   fill_pathname_join(s, s, path + _len + 1, PATH_MAX_LENGTH);
   if ((slash = find_last_slash(s)))
      *slash = '\0';
   save_find_listing_add(in, s, 7);
}

/* Row 7: the folders copies of @in's files are in, and an old cloud
 * sync's backups of them, keyed under the main config's save root
 * (@base) or the session's (@root) */
static void runloop_save_find_listings(struct save_find_input *in,
      const char *root, const char *base, const char *assets)
{
   size_t i;
   char *s = (char*)malloc(PATH_MAX_LENGTH);
   if (!s)
      return;
   for (i = 0; i < in->num_files; i++)
   {
      if (save_backups_dir(s, PATH_MAX_LENGTH, in->files[i].path))
         save_find_listing_add(in, s, 7);
      runloop_save_find_cloud(in, s, base, in->files[i].path, assets);
      runloop_save_find_cloud(in, s, root, in->files[i].path, assets);
   }
   free(s);
}

/* Row 9: each folder that stood in for the configured save folder
 * @conf (resolved) and is not it, with the current layout; @s is
 * scratch */
static void runloop_save_find_fallbacks(struct save_find_input *in,
      size_t room, char *s, const char *conf, const char *name,
      const char *core)
{
   size_t i, k;
   size_t num                            = 0;
   const struct save_folders_note *notes = save_backups_fallback_notes(&num);
   settings_t *settings                  = config_get_ptr();
   bool by_content = settings->bools.sort_savefiles_by_content_enable;
   /* As the save redirect lays the configured folder out */
   const char *dir_name = runloop_save_dir_name_reserved(name) ? "" : name;
   bool by_core         = settings->bools.sort_savefiles_enable
      && (   string_is_empty(core) || !runloop_save_dir_name_reserved(core)
          || (by_content && *dir_name));
   for (i = 0; i < num; i++)
   {
      char **fallbacks;
      const char *used = notes[i].used;
      if (     notes[i].states || string_is_empty(used)
            || string_is_equal(used, conf))
         continue;
      strlcpy(s, notes[i].configured, PATH_MAX_LENGTH);
      runloop_save_root_resolve(s, PATH_MAX_LENGTH);
      if (!string_is_equal(s, conf))
         continue;
      for (k = 0; k < in->num_fallbacks; k++)
         if (string_is_equal(in->fallbacks[k], used))
            break;
      if (     k < in->num_fallbacks
            || !(fallbacks = (char**)realloc(in->fallbacks,
                  (in->num_fallbacks + 1) * sizeof(*fallbacks))))
         continue;
      in->fallbacks = fallbacks;
      /* As listed: the note is dropped by it */
      if (!(fallbacks[in->num_fallbacks] = strdup(used)))
         continue;
      in->num_fallbacks++;
      runloop_save_layout_dir(s, PATH_MAX_LENGTH, used, dir_name, core,
            by_content, by_core);
      runloop_save_find_dir(in, room, s, used, 9, false);
   }
   if (in->num_fallbacks)
      in->fallback_name = strdup(conf);
}

/* Discovery and the listing are off under netplay, a BSV movie
 * starting, a disabled save load or no save root */
static bool runloop_save_find_off(runloop_state_t *runloop_st)
{
   bool off =
         (runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_LOAD_DISABLED)
      || runloop_save_roots[0] == RUNLOOP_SAVE_ROOT_NONE;
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      off = true;
#endif
#ifdef HAVE_BSV_MOVIE
   if (input_state_get_ptr()->bsv_movie_state.flags
         & (BSV_FLAG_MOVIE_START_RECORDING | BSV_FLAG_MOVIE_START_PLAYBACK))
      off = true;
#endif
   return off;
}

/* N, the save file's name, without its player's tag into a new *@rest,
 * and that tag into a new *@tag; false, *@rest NULL, when out of memory */
static bool runloop_save_find_stem(runloop_state_t *runloop_st,
      char **rest, char **tag)
{
   char *stem;
   *rest = NULL;
   if (!(stem = strdup(path_basename(runloop_st->name.savefile))))
      return false;
   path_remove_extension(stem);
   if ((*rest = (char*)malloc(strlen(stem) + 1)))
   {
      save_find_player_tag(stem, *rest, strlen(stem) + 1);
      *tag = strdup(stem + strlen(*rest));
   }
   free(stem);
   return *rest != NULL;
}

/* Discovery for this content's save files, unless off. It takes the
 * content's lend; else the CRC task does.
 * True: it holds their load. */
static bool runloop_save_find_start(runloop_state_t *runloop_st)
{
   struct save_find_input *in = NULL;
   char *rest;
   char *p;
   struct save_find_platform running;
   const struct save_find_platform *plat = save_find_get_platform();
   struct string_list *common   = NULL;
   struct string_list *old      = NULL;
   playlist_t *history          = g_defaults.content_history;
   size_t num_history           = history ? playlist_size(history) : 0;
   char *strings                = NULL;
   core_info_t *core_info       = NULL;
   core_info_list_t *cores      = NULL;
   size_t room                  = 0;
   size_t rows                  = 0;
   size_t num_notes             = 0;
   const char *content          = path_get(RARCH_PATH_CONTENT);
   const char *root             = dir_get_ptr(RARCH_DIR_SAVEFILE);
   struct content_lend *lend    = runloop_st->save_find_lend;
   /* As the save redirect has it: the content's folder when saves are
    * kept beside it */
   bool beside                  =
         config_get_ptr()->bools.savefiles_in_content_dir
      || string_is_empty(root);
   bool off                     = runloop_save_find_off(runloop_st);
   runloop_st->save_find_lend = NULL;
   if (off || !(in = (struct save_find_input*)calloc(1, sizeof(*in))))
   {
      task_push_save_crc(lend, runloop_st->save_load_gen);
      return false;
   }
   in->gen        = runloop_st->save_load_gen;
   in->lend       = lend;
   in->crc        = runloop_st->save_find_crc;
   in->has_crc    = runloop_st->save_find_has_crc;
   in->offer_only = (runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED) != 0;
   if (     core_info_get_current_core(&core_info) && core_info
         && core_info->systemname)
      in->system  = strdup(core_info->systemname);
   /* N without its player's tag, which the task puts back on each name */
   if (runloop_save_find_stem(runloop_st, &rest, &in->player_tag))
      runloop_save_find_names(in, rest, content);
   free(rest);
   core_info_get_list(&cores);
   if (!plat && (strings = (char*)malloc(4 * DIR_MAX_LENGTH)))
   {
      runloop_save_find_platform(&running, strings);
      plat = &running;
   }
   /* Row 5: the older save roots */
   old = save_backups_old_roots(false);
   /* Row 6: the common locations, but this install's save folders and
    * the older ones */
   if (     (p = (char*)malloc(4 * PATH_MAX_LENGTH))
         && plat
         && (in->skip = string_list_new())
         && (common = string_list_new()))
   {
      unsigned k;
      union string_list_elem_attr attr;
      attr.i = 0;
      if (!string_is_empty(root))
         string_list_append(in->skip, root, attr);
      for (k = 0; runloop_save_find_default(plat, k, p); k++)
         if (*p)
            string_list_append(in->skip, p, attr);
      for (k = 0; old && k < old->size; k++)
         string_list_append(in->skip, old->elems[k].data, attr);
      save_find_common_roots(plat, false, in->skip, common);
   }
   /* The sum of folders per row: rows 1 to 3 for saves and states, and
    * 8 for each of those; 4's, 5's and 6's in four layouts */
   rows = (cores ? cores->count : 0) + num_history + 4 + 6 + 2 + 4 + 1 + 2;
   save_backups_fallback_notes(&num_notes);
   room = 3 * rows + 4 * 4 + (old ? 4 * old->size : 0)
        + (common ? 4 * common->size : 0) + num_notes;
   if (     p
         && (in->dirs = (struct save_find_dir*)calloc(room,
               sizeof(*in->dirs))))
   {
      size_t i, n;
      char name[NAME_MAX_LENGTH];
      char *save_root   = p + PATH_MAX_LENGTH;
      char *rel         = p + 2 * PATH_MAX_LENGTH;
      char *state_root  = p + 3 * PATH_MAX_LENGTH;
      const char *core  = runloop_st->system.info.library_name;
      const char *states = dir_get_ptr(RARCH_DIR_SAVESTATE);
      settings_t *settings = config_get_ptr();
      const char *info_dir = settings->paths.path_libretro_info;
      bool states_beside   = settings->bools.savestates_in_content_dir
         || string_is_empty(states);
      name[0]           = '\0';
      if (beside)
         fill_pathname_basedir(save_root,
               runloop_st->runtime_content_path_basename, PATH_MAX_LENGTH);
      else
         strlcpy(save_root, root, PATH_MAX_LENGTH);
      if (states_beside)
         fill_pathname_basedir(state_root,
               runloop_st->runtime_content_path_basename, PATH_MAX_LENGTH);
      else
         strlcpy(state_root, states, PATH_MAX_LENGTH);
      if (runloop_save_roots[1] == RUNLOOP_SAVE_ROOT_NONE)
         *state_root    = '\0';
      /* Even a name the root keeps: saves were once put there */
      if (*runloop_st->runtime_content_path_basename)
         fill_pathname_parent_dir_name(name,
               runloop_st->runtime_content_path_basename, sizeof(name));
      /* Row 9 first, for the rows after it; only when this load
       * checked the configured folder */
      if (     runloop_save_roots[0] == RUNLOOP_SAVE_ROOT_CONFIGURED
            && !beside
            && !retroarch_override_setting_is_set(
               RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL))
      {
         strlcpy(rel, dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED),
               PATH_MAX_LENGTH);
         runloop_save_root_resolve(rel, PATH_MAX_LENGTH);
         if (*rel)
            runloop_save_find_fallbacks(in, room, p, rel, name, core);
      }
      runloop_save_find_rows(in, room, p, rel, save_root, beside,
            dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED), name, false, true);
      /* None loaded (a launch with content, a build without a menu):
       * the task reads its file as CMD_EVENT_HISTORY_INIT would */
      if (     !history && *save_root && !string_is_empty(content)
            && !string_is_empty(info_dir)
            && settings->bools.history_list_enable
            && settings->uints.content_history_size
            && !(retroarch_get_flags() & RARCH_FLAGS_USER_DIRS_HELD)
            && !string_is_empty(settings->paths.path_content_history))
      {
         in->history      = strdup(settings->paths.path_content_history);
         in->history_size = settings->uints.content_history_size;
         in->content      = strdup(content);
         in->core         = strdup(path_get(RARCH_PATH_CORE));
         in->info_dir     = strdup(info_dir);
      }
      if (plat)
         runloop_save_find_defaults(in, room, p, rel, plat, name, core);
      for (i = 0; old && i < old->size; i++)
         runloop_save_find_layouts(in, room, p, old->elems[i].data, name,
               core, true, 5, false);
      for (i = 0; common && i < common->size; i++)
         runloop_save_find_layouts(in, room, p, common->elems[i].data, name,
               core, true, 6, false);
      /* Row 8: what netplay left in each row 1-3 folder (a row 2 layout
       * may be listed as row 1, the content's folder is row 3), and a
       * subsystem's memories under the running core's folder */
      for (i = 0, n = in->num_dirs; i < n; i++)
         if (in->dirs[i].row <= 3)
         {
            fill_pathname_join(p, in->dirs[i].dir, ".netplay",
                  PATH_MAX_LENGTH);
            runloop_save_find_dir(in, room, p, in->dirs[i].root, 8, false);
         }
      if (     *save_root && !string_is_empty(core)
            && !path_is_empty(RARCH_PATH_SUBSYSTEM))
      {
         fill_pathname_join(p, save_root, core, PATH_MAX_LENGTH);
         in->subsystem_dir = strdup(p);
      }
      if (*state_root)
         runloop_save_find_rows(in, room, p, rel, state_root,
               states_beside,
               dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED), name, true,
               true);
      if (in->num_info || in->history)
      {
         in->save_root  = strdup(save_root);
         if (*state_root)
            in->state_root = strdup(state_root);
      }
   }
   free(p);
   free(strings);
   string_list_free(common);
   string_list_free(old);
   if (     !in->player_tag || !in->num_names
         || string_is_empty(in->names[0].stem)
         || !event_save_find_files(in))
   {
      lend     = in->lend;
      in->lend = NULL;
      save_find_input_free(in);
      task_push_save_crc(lend, runloop_st->save_load_gen);
      return false;
   }
   runloop_save_find_listings(in, beside ? NULL : root,
         beside ? NULL : dir_get_ptr(RARCH_DIR_SAVEFILE_BASE),
         config_get_ptr()->paths.directory_core_assets);
   return task_push_save_find(in);
}

bool runloop_save_find_extra(const char *dir)
{
   char *rest;
   char *p;
   char name[NAME_MAX_LENGTH];
   struct save_find_input *in  = NULL;
   core_info_t *core_info      = NULL;
   core_info_list_t *cores     = NULL;
   playlist_t *history         = g_defaults.content_history;
   runloop_state_t *runloop_st = &runloop_state;
   size_t room                 = 0;
   if (     string_is_empty(dir) || !save_find_missing()
         || runloop_save_find_off(runloop_st)
         || !(in = (struct save_find_input*)calloc(1, sizeof(*in))))
      return false;
   in->gen        = runloop_st->save_load_gen;
   in->extra      = true;
   in->paths_only = true;
   if (     core_info_get_current_core(&core_info) && core_info
         && core_info->systemname)
      in->system  = strdup(core_info->systemname);
   if (runloop_save_find_stem(runloop_st, &rest, &in->player_tag))
      runloop_save_find_names(in, rest, path_get(RARCH_PATH_CONTENT));
   free(rest);
   core_info_get_list(&cores);
   name[0] = '\0';
   if (*runloop_st->runtime_content_path_basename)
      fill_pathname_parent_dir_name(name,
            runloop_st->runtime_content_path_basename, sizeof(name));
   /* Rows 1 and 2 with @dir as their root: this system's cores and
    * history's, the four layouts, the six old ones and a kept name's
    * two */
   room = (cores ? cores->count : 0)
      + (history ? playlist_size(history) : 0) + 4 + 6 + 2;
   if (     (p = (char*)malloc(2 * PATH_MAX_LENGTH))
         && (in->dirs = (struct save_find_dir*)calloc(room,
               sizeof(*in->dirs))))
      runloop_save_find_rows(in, room, p, p + PATH_MAX_LENGTH, dir, false,
            NULL, name, false, false);
   free(p);
   if (in->num_info)
      in->save_root = strdup(dir);
   if (     !in->player_tag || !in->num_names || !in->num_dirs
         || string_is_empty(in->names[0].stem)
         || !event_save_find_files(in))
   {
      save_find_input_free(in);
      return false;
   }
   return task_push_save_find(in);
}

/* Lists this content's copies and recovery files for Save Backups;
 * off as discovery is, and while a movie plays or records */
static bool runloop_save_listing_start(runloop_state_t *runloop_st)
{
   size_t i;
   char *rest;
   struct save_find_input *find = NULL;
   struct save_list_input *in   = NULL;
   bool off                     = runloop_save_find_off(runloop_st);
#ifdef HAVE_BSV_MOVIE
   if (input_state_get_ptr()->bsv_movie_state.flags
         & (BSV_FLAG_MOVIE_PLAYBACK | BSV_FLAG_MOVIE_RECORDING))
      off = true;
#endif
   if (     off
         || !(find = (struct save_find_input*)calloc(1, sizeof(*find)))
         || !(in = (struct save_list_input*)calloc(1, sizeof(*in))))
   {
      free(find);
      return false;
   }
   in->gen          = runloop_st->save_load_gen;
   in->changes      = save_backups_changes();
   find->paths_only = true;
   if (runloop_save_find_stem(runloop_st, &rest, &find->player_tag))
      save_find_name_add(find, rest, false, false);
   free(rest);
   if (     find->player_tag && find->num_names
         && event_save_find_files(find)
         && (in->files = (char**)calloc(find->num_files, sizeof(char*))))
   {
      for (i = 0; i < find->num_files; i++)
      {
         in->files[i]        = find->files[i].path;
         find->files[i].path = NULL;
      }
      in->num_files = find->num_files;
   }
   save_find_input_free(find);
   if (!in->num_files)
   {
      free(in->files);
      free(in);
      return false;
   }
   return task_push_save_list(in);
}

static bool event_init_content(
      runloop_state_t *runloop_st,
      settings_t *settings,
      input_driver_state_t *input_st)
{
   const enum rarch_core_type current_core_type = runloop_st->current_core_type;
   uint8_t flags                                = content_get_flags();

   runloop_reset_auto_state_load(runloop_st);
   runloop_st->save_load_hold                   = 0;
   runloop_st->core_run_held                    = false;
   runloop_st->save_load_rescan                 = false;
   runloop_st->save_load_gen++;
   runloop_st->save_find_due                    = false;
   content_lend_return(runloop_st->save_find_lend);
   runloop_st->save_find_lend                   = NULL;
   runloop_st->save_find_has_crc                = false;
   runloop_st->runtime_log_slot                 = -1;
   save_find_clear();

   if (current_core_type == CORE_TYPE_PLAIN)
      runloop_st->flags |=  RUNLOOP_FLAG_USE_SRAM;
   else
      runloop_st->flags &= ~RUNLOOP_FLAG_USE_SRAM;

   /* No content to be loaded for dummy core,
    * just successfully exit. */
   if (current_core_type == CORE_TYPE_DUMMY)
      return true;

   content_set_subsystem_info();
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* again, as a subsystem's: the core's redirect named them after ROM 0 */
   if (core_session_pending())
   {
      const char *roms[CORE_SESSION_MAX];
      unsigned count = core_session_pending();
      unsigned k;
      for (k = 0; k < count && k < CORE_SESSION_MAX; k++)
         roms[k] = core_session_rom(k);
      runloop_path_set_session_names(roms, k);
   }
#endif

   if (flags & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT)
      runloop_path_init_savefile_internal(runloop_st);

   runloop_path_fill_names();

   if (!content_init())
   {
#ifdef HAVE_MENU
      /* Single-click playlist return */
      if (settings->bools.input_menu_singleclick_playlists)
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;

      /* Return from empty Quick Menu if core is manually loaded and needs reloading */
      if (!path_is_empty(RARCH_PATH_CORE_LAST))
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_PENDING_CLOSE_CONTENT;
#endif
      return false;
   }

   runloop_path_init_savefile(runloop_st);
   runloop_set_save_backup_roots(runloop_st, settings);
#ifdef HAVE_BSV_MOVIE
   /* console 0's input alone cannot replay a session. Before the record
    * and the save search, which a replay keeps off */
   if (     core_session_pending()
         && (input_st->bsv_movie_state.flags
            & (BSV_FLAG_MOVIE_START_RECORDING | BSV_FLAG_MOVIE_START_PLAYBACK)))
   {
      input_st->bsv_movie_state.flags &= ~(BSV_FLAG_MOVIE_START_RECORDING
            | BSV_FLAG_MOVIE_START_PLAYBACK);
      RARCH_WARN("[Session] Replays are off in a session.\n");
   }
#endif
   {
      struct save_records_session s;
      core_info_t *core_info    = NULL;
      struct content_lend *lend = content_lend_take();
      bool borrow               = false;
      memset(&s, 0, sizeof(s));
      s.core_name    = runloop_st->system.info.library_name;
      s.core_version = runloop_st->system.info.library_version;
      if (core_info_get_current_core(&core_info) && core_info)
         s.system    = core_info->systemname;
      s.content_path = path_get(RARCH_PATH_CONTENT);
      s.content_size = -1;
#ifdef HAVE_NETWORKING
      s.off          = runloop_netplay_client();
#endif
#ifdef HAVE_BSV_MOVIE
      if (input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_START_RECORDING
               | BSV_FLAG_MOVIE_START_PLAYBACK))
         s.off       = true;
#endif
      if (!s.off)
      {
         if (lend)
            s.content_size = (int64_t)content_lend_size(lend);
         if (task_content_load_crc32(&s.crc))
            s.has_crc      = true;
#ifdef HAVE_COMPRESSION
         else if (path_contains_compressed_file(s.content_path))
         {
            uint64_t size  = 0;
            if ((s.crc = file_archive_get_file_crc32_and_size(
                     s.content_path, &size)))
            {
               s.has_crc      = true;
               s.content_size = (int64_t)size;
            }
            else
               borrow         = lend != NULL;
         }
#endif
         else
            borrow         = lend != NULL;
      }
      event_save_records_session(&s);
      /* For discovery, which hashes it or hands it to the CRC task */
      if (borrow)
         runloop_st->save_find_lend = lend;
      else
         content_lend_return(lend);
      runloop_st->save_find_crc     = s.crc;
      runloop_st->save_find_has_crc = s.has_crc;
   }
   {
      /* A not-loaded .auto an earlier session left held */
      char *auto_path = (char*)malloc(PATH_MAX_LENGTH);
      if (auto_path && runloop_get_savestate_path(auto_path,
               PATH_MAX_LENGTH, -1))
         content_auto_state_sweep(auto_path);
      free(auto_path);
   }
   {
      /* The folders in use go in save_folders.json, with a note of a
       * fallback */
      size_t i = runloop_save_roots[0] != RUNLOOP_SAVE_ROOT_CONFIGURED
         ? 0 : 1;
      if (runloop_save_roots[i] != RUNLOOP_SAVE_ROOT_CONFIGURED)
         save_backups_note_folders(dir_get_ptr(i
                  ? RARCH_DIR_SAVESTATE_CONFIGURED
                  : RARCH_DIR_SAVEFILE_CONFIGURED),
               dir_get_ptr(i ? RARCH_DIR_SAVESTATE : RARCH_DIR_SAVEFILE),
               i == 1, false);
      else
         save_backups_note_folders(NULL, NULL, false, false);
   }

   /* Set entry slot from playlist entry if available */
   {
#ifdef HAVE_MENU
      playlist_t *playlist       = playlist_get_cached();
      struct menu_state *menu_st = menu_state_get_ptr();
      menu_handle_t *menu        = menu_st->driver_data;

      if (playlist && menu)
      {
         const struct playlist_entry *entry = NULL;

         playlist_get_index(playlist, menu->rpl_entry_selection_ptr, &entry);

         if (entry && PLAYLIST_ENTRY_SLOT(entry) > 0)
            runloop_st->entry_state_slot = PLAYLIST_ENTRY_SLOT(entry);
      }

      /* The slot picked from the entry's Load State list, captured
       * when the load was asked for: the menu has moved on since. */
      if (menu && menu->state_slot_run_pending)
      {
         runloop_st->entry_state_slot      = menu->state_slot_run;
         runloop_st->auto_state_load_asked = menu->state_slot_run < 0;
         menu->state_slot_run_pending      = false;
      }
#endif
      /* Use This Save's relaunch: no state slot over the save it chose */
      if (save_find_use_reload())
         runloop_st->entry_state_slot = -1;

      /* Set current active state slot */
      if (runloop_st->entry_state_slot > -1)
         configuration_set_int(settings, settings->ints.state_slot, runloop_st->entry_state_slot);
   }

#ifdef HAVE_CLOUDSYNC
   /* A sync in flight may replace these saves: they load once it ends
    * (task_cloud_sync_cb), and the frame loop runs meanwhile. */
   if (task_cloud_sync_in_progress())
   {
      const char *_msg = msg_hash_to_str(MSG_CLOUD_SYNC_WAITING);
      RARCH_LOG("[CloudSync] %s\n", _msg);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, false, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      runloop_save_load_hold(SAVE_LOAD_HOLD_CLOUD_SYNC);
   }
#endif

   /* A Use This Save job, closed before it ended, still writes: the
    * saves load once it has (save_find_use_callback) */
   if (save_find_use_running())
      runloop_save_load_hold(SAVE_LOAD_HOLD_USE_JOB);

   /* After the sync, which may bring the missing saves, or the job, so
    * nothing found is copied over or under the save it writes */
   if (runloop_st->save_load_hold
         & (SAVE_LOAD_HOLD_CLOUD_SYNC | SAVE_LOAD_HOLD_USE_JOB))
      runloop_st->save_find_due = true;
   else
      runloop_save_find_start(runloop_st);

   if (!runloop_st->save_load_hold)
      runloop_content_saves_ready(runloop_st);
   else
   {
      /* Shown while held, as without a hold; set again once the saves
       * load */
      command_event_set_savestate_auto_index(settings);
      command_event_set_replay_auto_index(settings);
      if (runloop_st->entry_state_slot > -1)
         configuration_set_int(settings, settings->ints.state_slot,
               runloop_st->entry_state_slot);
   }

   return true;
}

static void runloop_runtime_log_init(runloop_state_t *runloop_st)
{
   settings_t *settings                = config_get_ptr();
   const char *content_path            = path_get(RARCH_PATH_CONTENT);
   const char *core_path               = path_get(RARCH_PATH_CORE);

   runloop_st->core_runtime_last       = cpu_features_get_time_usec();
   runloop_st->core_runtime_credit     = 0;
   runloop_st->core_runtime_usec       = 0;

   /* Have to cache content and core path here, otherwise
    * logging fails if new content is loaded without
    * closing existing content
    * i.e. RARCH_PATH_CONTENT and RARCH_PATH_CORE get
    * updated when the new content is loaded, which
    * happens *before* command_event_runtime_log_deinit
    * -> using RARCH_PATH_CONTENT and RARCH_PATH_CORE
    *    directly in command_event_runtime_log_deinit
    *    can therefore lead to the runtime of the currently
    *    loaded content getting written to the *new*
    *    content's log file... */
   memset(runloop_st->runtime_content_path,
         0, sizeof(runloop_st->runtime_content_path));
   memset(runloop_st->runtime_core_path,
         0, sizeof(runloop_st->runtime_core_path));

   if (content_path && *content_path)
      strlcpy(runloop_st->runtime_content_path,
            content_path,
            sizeof(runloop_st->runtime_content_path));

   if (core_path && *core_path)
      strlcpy(runloop_st->runtime_core_path,
            core_path,
            sizeof(runloop_st->runtime_core_path));

   if (     !settings->bools.content_runtime_log
         && !settings->bools.content_runtime_log_aggregate)
      return;

   if (     (content_path && *content_path)
         && (core_path && *core_path))
   {
      int slot = runloop_runtime_log_read_state_slot(settings,
            runloop_st->runtime_content_path,
            runloop_st->runtime_core_path);
      /* Held, it is checked again once the saves load: the hold's sync
       * may still change the state folder */
      if (runloop_st->save_load_hold)
         runloop_st->runtime_log_slot = (int16_t)slot;
      runloop_runtime_log_slot_set(runloop_st, settings,
            runloop_state_slot_on_disk(settings,
               runloop_st->name.savestate, slot));
   }
}

/* Init runtime log and read current state slot; the slots held content
 * shows are noted once both have set them */
static void runloop_content_slots_init(runloop_state_t *runloop_st,
      settings_t *settings)
{
   runloop_runtime_log_init(runloop_st);

   if (runloop_st->entry_state_slot > -1)
      configuration_set_int(settings, settings->ints.state_slot, runloop_st->entry_state_slot);

   runloop_save_load_note_slots(runloop_st, settings);
}

/* The facts the pace decision reads, from this iteration's state, as
 * one word. Read here, in one place, so every path sees the same
 * iteration. */
static unsigned runloop_menu_rate(settings_t *settings,
      runloop_state_t *runloop_st, bool menu_pause_libretro);

/* The low-latency release, asked of the video driver for this iteration
 * from what the pace decision already knows: the mode the setting
 * wants where a content frame will follow at normal speed, nothing
 * otherwise. What the driver answers, and why nothing was asked, is
 * kept on video_st for the statistics line. Returns the facts with
 * PACE_FACT_DRIVER_PACING added when the mode is in effect. */
static runloop_pace_facts_t runloop_driver_pacing_gather(settings_t *settings,
      runloop_state_t *runloop_st, video_driver_state_t *video_st,
      runloop_pace_facts_t f)
{
   unsigned want                  = settings->uints.video_driver_pacing;
   unsigned reason                = VIDEO_DRIVER_PACING_REASON_NONE;
   bool asked;
   const video_poke_interface_t *poke = video_st->poke;
   if (want >= VIDEO_DRIVER_PACING_LAST)
      want = VIDEO_DRIVER_PACING_OFF;
   asked = want != VIDEO_DRIVER_PACING_OFF;
   if (!want)
      reason = VIDEO_DRIVER_PACING_REASON_OFF;
   else if (!poke || !poke->driver_pacing_set || !video_st->data)
      reason = VIDEO_DRIVER_PACING_REASON_DRIVER;
   /* A present paced to a scanline is its own release */
   else if (settings->bools.video_scanline_sync)
      reason = VIDEO_DRIVER_PACING_REASON_MODE;
   else if (!runloop_pace_driver_owns(f | PACE_FACT_DRIVER_PACING,
            runloop_pace_sources(f)))
      reason = VIDEO_DRIVER_PACING_REASON_SUSPENDED;
   if (reason != VIDEO_DRIVER_PACING_REASON_NONE)
      want = VIDEO_DRIVER_PACING_OFF;
   /* The driver keeps the mode on its swapchain; it is told OFF once,
    * and asked again every frame while wanted, since a replaced
    * swapchain comes up without it. */
   if (want || video_st->driver_pacing_mode)
   {
      unsigned answer = (poke && poke->driver_pacing_set && video_st->data)
         ? poke->driver_pacing_set(video_st->data, want)
         : (unsigned)VIDEO_DRIVER_PACING_REASON_DRIVER;
      if (want)
         reason = answer;
      video_st->driver_pacing_mode = (uint8_t)
         ((answer == VIDEO_DRIVER_PACING_REASON_NONE) ? want : VIDEO_DRIVER_PACING_OFF);
   }
   video_st->driver_pacing_reason = (uint8_t)reason;
   if (reason == VIDEO_DRIVER_PACING_REASON_NONE)
      f |= PACE_FACT_DRIVER_PACING;
   else
   {
      /* nothing could take it: runloop_pace_driver_fallback() */
      if (asked && (   reason == VIDEO_DRIVER_PACING_REASON_DRIVER
                    || reason == VIDEO_DRIVER_PACING_REASON_DEVICE
                    || reason == VIDEO_DRIVER_PACING_REASON_SWAPCHAIN
                    || reason == VIDEO_DRIVER_PACING_REASON_FAILED
                    || reason == VIDEO_DRIVER_PACING_REASON_CORE))
         f |= PACE_FACT_DRIVER_PACING_MISSING;
      runloop_st->driver_pacing_frame_id     = 0;
      video_st->driver_pacing_id             = 0;
      video_st->driver_pacing_interval_us    = 0;
   }
   return f;
}

static runloop_pace_facts_t runloop_pace_gather(settings_t *settings,
      bool menu_pause_libretro, bool core_ran)
{
   runloop_state_t *runloop_st    = &runloop_state;
   input_driver_state_t *input_st = input_state_get_ptr();
   audio_driver_state_t *audio_st = audio_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_pace_facts_t f         = 0;
   if (settings->bools.video_vsync)                        f |= PACE_FACT_VSYNC;
   if (input_st->flags & INP_FLAG_NONBLOCKING)             f |= PACE_FACT_NONBLOCKING;
   if (runloop_st->flags & RUNLOOP_FLAG_FORCE_NONBLOCK)    f |= PACE_FACT_FORCE_NONBLOCK;
   if (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)        f |= PACE_FACT_FASTMOTION;
   if (runloop_st->flags & RUNLOOP_FLAG_PAUSED)            f |= PACE_FACT_PAUSED;
   if (runloop_st->flags & RUNLOOP_FLAG_FOCUSED)           f |= PACE_FACT_FOCUSED;
#ifdef HAVE_MENU
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)   f |= PACE_FACT_MENU_ALIVE;
#endif
   f |= runloop_menu_rate(settings, runloop_st, menu_pause_libretro);
   if (     settings->bools.vrr_runloop_enable
         && !video_st->headset_interval)                   f |= PACE_FACT_VRR;
#ifdef HAVE_THREADS
   if (video_st->thread_wrapper_active)                    f |= PACE_FACT_WRAPPER;
   if (settings->bools.video_threaded_display_pacing)      f |= PACE_FACT_DISPLAY_PACING;
#endif
   if (     (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
         && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_WROTE))  f |= PACE_FACT_AUDIO_HOLDING;
   if (settings->bools.video_scanline_sync)                f |= PACE_FACT_SCANLINE_SYNC;
   if (video_st->scanline[SCANLINE_TARGET])                f |= PACE_FACT_SCANLINE_LOCKED;
   if (settings->bools.audio_rate_control)                 f |= PACE_FACT_RATE_CONTROL;
   if (     runloop_st->vsync_outruns
         && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         && !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK)
         && !audio_st->callback.callback)                  f |= PACE_FACT_VSYNC_OUTRUNS;
   if (video_context_driver_presentable())                 f |= PACE_FACT_PRESENTABLE;
   if (runloop_st->frame_limit_minimum_time)               f |= PACE_FACT_FRAME_LIMIT;
   if (core_ran)                                           f |= PACE_FACT_CORE_RAN;
   if (     core_ran
         && video_st->dupe_skip_hold
         && settings->bools.video_skip_dupe_frames)        f |= PACE_FACT_DUPE_SKIP;
   return runloop_driver_pacing_gather(settings, runloop_st, video_st, f);
}

size_t runloop_pace_string(char *s, size_t len)
{
   runloop_state_t *runloop_st = &runloop_state;
   unsigned pace               = runloop_st->pace;
   size_t   _len               = 0;
   s[0] = '\0';
   if (pace & RUNLOOP_PACE_VSYNC)
      _len += strlcpy(s + _len, "VSync", len - _len);
   if (pace & RUNLOOP_PACE_AUDIO)
      _len += strlcpy(s + _len, _len ? "+Audio" : "Audio", len - _len);
#ifdef HAVE_MENU
   if (pace & RUNLOOP_PACE_SCANLINE && menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      _len += strlcpy(s + _len, _len ? "+Scanline" : "Scanline", len - _len);
   else
#endif
   if (pace & RUNLOOP_PACE_SCANLINE)
      _len += strlcpy(s + _len, _len ? "+SL" : "SL", len - _len);
   if (pace & RUNLOOP_PACE_DISPLAY)
      _len += strlcpy(s + _len, _len ? "+Display" : "Display", len - _len);
   if (pace & RUNLOOP_PACE_TIMER)
      _len += strlcpy(s + _len, _len ? "+Timer" : "Timer", len - _len);
   if (pace & RUNLOOP_PACE_DRIVER)
      _len += strlcpy(s + _len, _len ? "+Driver" : "Driver", len - _len);
   if (pace & RUNLOOP_PACE_NOWINDOW)
      _len += strlcpy(s + _len, _len ? "+NoWindow" : "NoWindow", len - _len);
   if (!_len)
      _len  = strlcpy(s, "None", len);
   return _len;
}

size_t runloop_driver_pacing_string(char *s, size_t len)
{
   static const char *modes[VIDEO_DRIVER_PACING_LAST] = { "Off", "On", "On+Boost" };
   /* Indexed by enum video_driver_pacing_reason; the first is "in effect" */
   static const char *reasons[VIDEO_DRIVER_PACING_REASON_LAST] = {
      NULL,
      NULL,
      "no backend in this video driver",
      "waiting for the video thread",
      "not offered by the GPU driver",
      "no native swapchain",
      "Scanline Sync",
      "driver error",
      "menu, pause, fast-forward or unfocused",
      "the core made the device without it"
   };
   video_driver_state_t *video_st = video_state_get_ptr();
   unsigned want   = config_get_ptr()->uints.video_driver_pacing;
   unsigned reason = video_st->driver_pacing_reason;
   size_t _len;
   if (want >= VIDEO_DRIVER_PACING_LAST)
      want = VIDEO_DRIVER_PACING_OFF;
   if (reason >= VIDEO_DRIVER_PACING_REASON_LAST)
      reason = VIDEO_DRIVER_PACING_REASON_NONE;
   _len = strlcpy(s, modes[want], len);
   if (want && reason != VIDEO_DRIVER_PACING_REASON_NONE && reasons[reason])
   {
      _len += strlcpy(s + _len, " (off: ", len - _len);
      _len += strlcpy(s + _len, reasons[reason], len - _len);
      _len += strlcpy(s + _len, ")", len - _len);
   }
   return _len;
}

void runloop_set_frame_limit(
      const struct retro_system_av_info *av_info,
      float fastforward_ratio)
{
#ifdef HAVE_CHEEVOS
   if (fastforward_ratio < 1.0f && rcheevos_hardcore_active())
      fastforward_ratio = 0.0f; /* force into "< 0.1f" check on next line */
#endif

   if (fastforward_ratio < 0.1f)
   {
      runloop_state.frame_limit_minimum_time    = 0;
      runloop_state.frame_limit_minimum_time_ns = 0;
   }
   else
   {
      float fps = av_info->timing.fps;
      runloop_state.frame_limit_minimum_time = (fps > 0.0f)
         ? (retro_time_t)roundf(1000000.0f / (fps * fastforward_ratio))
         : 0;
      runloop_state.frame_limit_minimum_time_ns = (fps > 0.0f)
         ? (int64_t)(1000000000.0 / ((double)fps * fastforward_ratio))
         : 0;
   }
}

float runloop_get_fastforward_ratio(
      settings_t *settings,
      struct retro_fastforwarding_override *fastmotion_override)
{
   if (      fastmotion_override->fastforward
         && (fastmotion_override->ratio >= 0.0f))
      return fastmotion_override->ratio;
   return settings->floats.fastforward_ratio;
}

void runloop_set_video_swap_interval(
      settings_t *settings)
{
   runloop_state_t *runloop_st    = &runloop_state;
   video_driver_state_t *video_st = video_state_get_ptr();
   float video_refresh_rate       = settings->floats.video_refresh_rate;
   float audio_max_timing_skew    = settings->floats.audio_max_timing_skew;
   float input_fps                = video_st->av_info.timing.fps;
   float timing_fps               = retro_atomic_load_acquire_int(&video_st->crt_switching_active)
         ? input_fps : video_refresh_rate;
   unsigned swap_interval_config  = settings->uints.video_swap_interval;
   unsigned black_frame_insertion = settings->uints.video_black_frame_insertion;
   unsigned shader_subframes      = settings->uints.video_shader_subframes;
   unsigned ceiling;
   bool vrr_runloop_enable        = settings->bools.vrr_runloop_enable;

   /* If automatic swap interval selection is
    * disabled, just record user-set value */
   if (swap_interval_config != 0)
   {
      runloop_st->video_swap_interval_auto = swap_interval_config;
      return;
   }

   /* > If VRR is enabled, swap interval is irrelevant,
    *   just set to 1
    * > If BFI is active set swap interval to 1
    * > If Shader Subframes active, set swap interval to 1 */
   if (   (vrr_runloop_enable)
       || (black_frame_insertion)
       || (shader_subframes > 1)
      )
   {
      runloop_st->video_swap_interval_auto = 1;
      return;
   }

   /* A driver that cannot hold a frame for the full multiple takes the
    * ceiling down to what it can present, so the interval derived and
    * the interval presented are the same number. */
   ceiling = video_display_server_get_swap_interval_cap();
   if ((ceiling == 0) || (ceiling > MAXIMUM_SWAP_INTERVAL))
      ceiling = MAXIMUM_SWAP_INTERVAL;

   runloop_st->video_swap_interval_auto =
         runloop_video_swap_interval_for(timing_fps, input_fps,
               audio_max_timing_skew, ceiling);
}

unsigned runloop_get_video_swap_interval(
      unsigned swap_interval_config)
{
   runloop_state_t *runloop_st = &runloop_state;
   return (swap_interval_config != 0)
         ? swap_interval_config
         : runloop_st->video_swap_interval_auto;
}

/*
   Returns rotation requested by the core regardless of if it has been
   applied with the final video rotation
*/
unsigned int retroarch_get_core_requested_rotation(void)
{
   return runloop_state.system.core_requested_rotation;
}

/*
   Returns final rotation including both user chosen video rotation
   and core requested rotation if allowed by video_allow_rotate
*/
unsigned int retroarch_get_rotation(void)
{
   return config_get_ptr()->uints.video_rotation + runloop_state.system.rotation;
}

static void retro_run_null(void) { } /* Stub function callback impl. */

static bool core_verify_api_version(runloop_state_t *runloop_st)
{
   unsigned api_version        = runloop_st->current_core.retro_api_version();
   if (api_version != RETRO_API_VERSION)
   {
      RARCH_WARN("[Core] %s\n", msg_hash_to_str(MSG_LIBRETRO_ABI_BREAK));
      return false;
   }
   RARCH_LOG("[Core] %s: %u, %s: %u\n",
         msg_hash_to_str(MSG_VERSION_OF_LIBRETRO_API),
         api_version,
         msg_hash_to_str(MSG_COMPILED_AGAINST_API),
         RETRO_API_VERSION
         );
   return true;
}

/* The poll mode in force: the core's override if it has set one, the
 * user's setting otherwise. */
static INLINE enum poll_type core_poll_type_current(void)
{
   const enum poll_type_override_t
      core_poll_type_override  = runloop_state.core_poll_type_override;
   return (core_poll_type_override > POLL_TYPE_OVERRIDE_DONTCARE)
      ? (enum poll_type)(core_poll_type_override - 1)
      : (enum poll_type)(runloop_state.current_core.poll_type);
}

/* The content frame's input sample, wherever the poll type puts it:
 * the marker the low-latency backend wants at exactly that point. */
static INLINE void runloop_driver_pacing_input_sampled(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   if (runloop_st->driver_pacing_frame_id)
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      if (video_st->poke && video_st->poke->driver_pacing_mark)
         video_st->poke->driver_pacing_mark(video_st->data,
               runloop_st->driver_pacing_frame_id, VIDEO_DRIVER_PACING_MARK_INPUT_SAMPLE);
   }
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Cleared by core_run each iteration of a session: its first poll, of
 * any console, polls the devices */
static bool core_session_polled;

/* A pointer or gun off console k's screens reads off-screen */
static int16_t core_input_session_point(unsigned k, unsigned port,
      unsigned device, unsigned idx, unsigned id)
{
   bool pointer  = (device & RETRO_DEVICE_MASK) == RETRO_DEVICE_POINTER;
   unsigned id_x = pointer
      ? RETRO_DEVICE_ID_POINTER_X : RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X;
   unsigned id_y = pointer
      ? RETRO_DEVICE_ID_POINTER_Y : RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y;
   int16_t x     = input_driver_state_wrapper(port, device, idx, id_x);
   int16_t y     = input_driver_state_wrapper(port, device, idx, id_y);

   if (video_driver_session_point(k, &x, &y))
   {
      if (id == id_x)
         return x;
      if (id == id_y)
         return y;
   }
   else if (id == id_x || id == id_y)
      return -0x8000;
   else if (id == (pointer ? RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN
            : RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN))
      return 1;
   else if (pointer && id == RETRO_DEVICE_ID_POINTER_PRESSED)
      return 0;
   return input_driver_state_wrapper(port, device, idx, id);
}

#endif

/* A plain callback's poll: no session is up while it is given */
static INLINE void core_input_poll_plain(struct retro_core_t *core)
{
   runloop_driver_pacing_input_sampled();
   input_driver_poll();
   core->flags |= RETRO_CORE_FLAG_INPUT_POLLED;
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* A session callback's poll: once the ports are laid out, the
 * iteration's later polls only mark their console */
static INLINE void core_input_poll_now(struct retro_core_t *core)
{
   if (!runloop_state.consoles[0].port_count)
   {
      core_input_poll_plain(core);
      return;
   }
   if (!core_session_polled)
   {
      runloop_driver_pacing_input_sampled();
      input_driver_poll();
      core_session_polled = true;
   }
   core->flags |= RETRO_CORE_FLAG_INPUT_POLLED;
}
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Console k's port p is global port port_base + p; before the layout,
 * the global port p. Out of line and polling for itself, so its frame and
 * stack protector stay off a normal launch's queries; slot last, so the
 * callback's arguments pass through unmoved. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static int16_t core_input_session_state(unsigned port,
      unsigned device, unsigned idx, unsigned id, unsigned slot)
{
   struct retro_core_t *core    = slot
      ? core_instance_of_slot(slot) : &runloop_state.current_core;
   unsigned k                   = CORE_INSTANCE_SLOT_CONSOLE(slot);
   const runloop_console_t *rec = &runloop_state.consoles[k];

   if (     !(core->flags & RETRO_CORE_FLAG_INPUT_POLLED)
         && core_poll_type_current() == POLL_TYPE_LATE)
      core_input_poll_now(core);

   if (!runloop_state.consoles[0].port_count)
      return input_driver_state_wrapper(port, device, idx, id);
   if (port >= rec->port_count)
      return 0;
   switch (device & RETRO_DEVICE_MASK)
   {
      /* console 0's */
      case RETRO_DEVICE_KEYBOARD:
      case RETRO_DEVICE_MOUSE:
         if (k)
            return 0;
         break;
      case RETRO_DEVICE_POINTER:
      case RETRO_DEVICE_LIGHTGUN:
         return core_input_session_point(k, rec->port_base + port, device,
               idx, id);
      default:
         break;
   }
   return input_driver_state_wrapper(rec->port_base + port, device, idx, id);
}
#endif

/* The core's input_state callback, in every poll mode.
 *
 * Under late polling the frame's first query polls. Whether late
 * polling is in force is read here, at the call, and not when the
 * callback is given to the core. The callback used to be chosen once,
 * at load, between this one and a plain one with no poll in it; the
 * mode, though, can change afterwards - Poll Type Behavior in the menu,
 * or a core's override. A core loaded with normal or early polling and
 * switched to late kept the plain callback: nothing polled during the
 * frame, the only poll left was the fallback after retro_run(), and
 * the core read input sampled before the previous frame's pacing wait,
 * up to a frame older than late polling is for.
 *
 * RETRO_CORE_FLAG_INPUT_POLLED is set by whichever poll the mode calls
 * for - before retro_run() (early), in input_poll (normal), or here
 * (late) - so past the frame's poll a query costs one test in every
 * mode. */
static int16_t core_input_state_inst(unsigned slot, unsigned port,
      unsigned device, unsigned idx, unsigned id)
{
   struct retro_core_t *core;
   CORE_INSTANCE_PROBE("input_state", NULL, slot);
   /* a session's console 0 is given core_input_state_cb_console0 */
   core = slot ? core_instance_of_slot(slot) : &runloop_state.current_core;
   if (     !(core->flags & RETRO_CORE_FLAG_INPUT_POLLED)
         && core_poll_type_current() == POLL_TYPE_LATE)
      core_input_poll_plain(core);

   return input_driver_state_wrapper(port, device, idx, id);
}

static int16_t core_input_state_cb(unsigned port,
      unsigned device, unsigned idx, unsigned id)
{
   return core_input_state_inst(CORE_INSTANCE_MAIN_SLOT, port, device, idx,
         id);
}

static void core_input_poll_inst(unsigned slot)
{
   CORE_INSTANCE_PROBE("input_poll", NULL, slot);
   if (core_poll_type_current() == POLL_TYPE_NORMAL)
      core_input_poll_plain(slot
            ? core_instance_of_slot(slot) : &runloop_state.current_core);
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* A session console's input_poll: the iteration's first polls */
static void core_input_session_poll_inst(unsigned slot)
{
   CORE_INSTANCE_PROBE("input_poll", NULL, slot);
   if (core_poll_type_current() == POLL_TYPE_NORMAL)
      core_input_poll_now(slot
            ? core_instance_of_slot(slot) : &runloop_state.current_core);
}
#endif

static void core_input_state_poll_maybe(void)
{
   core_input_poll_inst(CORE_INSTANCE_MAIN_SLOT);
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
#define CORE_INPUT_STATE_CB_CONSOLE(k) \
static int16_t core_input_state_cb_console##k(unsigned port, \
      unsigned device, unsigned idx, unsigned id) \
{ \
   CORE_INSTANCE_PROBE("input_state", NULL, CORE_INSTANCE_CONSOLE_SLOT(k)); \
   return core_input_session_state(port, device, idx, id, \
         CORE_INSTANCE_CONSOLE_SLOT(k)); \
}
#define CORE_INPUT_STATE_POLL_MAYBE_CONSOLE(k) \
static void core_input_state_poll_maybe_console##k(void) \
{ \
   core_input_session_poll_inst(CORE_INSTANCE_CONSOLE_SLOT(k)); \
}
CORE_INPUT_STATE_CB_CONSOLE(0)
CORE_INSTANCE_FOR_CONSOLES(CORE_INPUT_STATE_CB_CONSOLE)
CORE_INPUT_STATE_POLL_MAYBE_CONSOLE(0)
CORE_INSTANCE_FOR_CONSOLES(CORE_INPUT_STATE_POLL_MAYBE_CONSOLE)

const retro_input_state_t core_input_state_console[RUNLOOP_CONSOLES] = {
   core_input_state_cb_console0,
   CORE_INSTANCE_CONSOLE_FNS(core_input_state_cb)
};

/* Console 0's input_state, by whether its ports are laid out */
static retro_input_state_t core_input_state_main(void)
{
   return runloop_state.consoles[0].port_count
      ? core_input_state_cb_console0 : core_input_state_cb;
}

void runloop_session_input_state(void)
{
   retro_input_state_t state_cb    = core_input_state_main();
   retro_input_poll_t poll_cb      = runloop_state.consoles[0].port_count
      ? core_input_state_poll_maybe_console0 : core_input_state_poll_maybe;
   runloop_state.retro_ctx.state_cb = state_cb;
   runloop_state.input_poll_callback_original = poll_cb;
   if (runloop_state.current_core.retro_set_input_state)
      runloop_state.current_core.retro_set_input_state(state_cb);
   if (runloop_state.current_core.retro_set_input_poll)
      runloop_state.current_core.retro_set_input_poll(poll_cb);
}
const retro_input_poll_t core_input_poll_console[RUNLOOP_CONSOLES] = {
   core_input_state_poll_maybe_console0,
   CORE_INSTANCE_CONSOLE_FNS(core_input_state_poll_maybe)
};
#endif


/**
 * core_init_libretro_cbs:
 * @data           : pointer to retro_callbacks object
 *
 * Initializes libretro callbacks, and binds the libretro callbacks
 * to default callback functions.
 **/
static void core_init_libretro_cbs(runloop_state_t *runloop_st,
      struct retro_callbacks *cbs)
{
   retro_input_state_t state_cb = core_input_state_cb;

   runloop_st->current_core.retro_set_video_refresh(video_driver_frame);
   runloop_st->current_core.retro_set_audio_sample(audio_driver_sample);
   runloop_st->current_core.retro_set_audio_sample_batch(audio_driver_sample_batch);
   runloop_st->current_core.retro_set_input_state(state_cb);
   runloop_st->current_core.retro_set_input_poll(core_input_state_poll_maybe);

   runloop_st->input_poll_callback_original    = core_input_state_poll_maybe;

   core_set_default_callbacks(cbs);

#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_DATA_INITED, NULL))
      core_set_netplay_callbacks();
#endif
}


static bool runloop_event_load_core(runloop_state_t *runloop_st,
      unsigned poll_type_behavior)
{
   video_driver_state_t *video_st     = video_state_get_ptr();
   runloop_st->current_core.poll_type = (enum poll_type)poll_type_behavior;

   if (!core_verify_api_version(runloop_st))
      return false;
   core_init_libretro_cbs(runloop_st, &runloop_st->retro_ctx);

   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_get_system_av_info(&video_st->av_info);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* the driver is sized for the session frame; timing stays console 0's */
   if (core_session_pending() >= 2)
   {
      runloop_st->consoles[0].av_info = video_st->av_info;
      video_driver_session_size(core_session_pending(),
            VIDEO_SCALE_PACK(video_st->av_info.geometry.max_width,
               video_st->av_info.geometry.max_height));
      video_driver_session_geometry(&video_st->av_info.geometry);
   }
#endif

   RARCH_LOG("[Core] Geometry: %ux%u, Aspect: %.4f, FPS: %.4f, Sample rate: %.0f Hz.\n",
         video_st->av_info.geometry.base_width, video_st->av_info.geometry.base_height,
         video_st->av_info.geometry.aspect_ratio,
         video_st->av_info.timing.fps,
         video_st->av_info.timing.sample_rate);

   return true;
}

#ifdef HAVE_COMPRESSION
/* @content is a file inside an archive ("game.zip#track03.bin", which
 * is how a scanned playlist lists it) and the core takes archives
 * itself: the name everything is filed under is the archive's, not the
 * member's. False, @s as it was, when it is no such file. */
static bool runloop_archive_basename(char *s, size_t len,
      const char *content)
{
   const char *delim   = (content && *content) ? path_get_archive_delim(content) : NULL;
   size_t _len;
   char *dot;

   if (!delim)
      return false;
   _len = (size_t)(delim - content);
   if (_len == 0 || _len >= len)
      return false;
   memcpy(s, content, _len);
   s[_len] = '\0';
   /* (without the archive's extension, as runloop_path_set_basename()
    * leaves a path) */
   if (     (dot = strrchr(s, '.'))
         && (dot - s > 0)
         && !strchr(dot, '/')
#ifdef _WIN32
         && !strchr(dot, '\\')
#endif
      )
      *dot = '\0';
   return true;
}

/* See runloop_event_init_core(). */
static void runloop_path_set_basename_to_archive(runloop_state_t *runloop_st)
{
   if (!runloop_archive_basename(runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->runtime_content_path_basename),
            path_get(RARCH_PATH_CONTENT)))
      return;
   runloop_archive_dir[0]     = '\0';
   runloop_archive_outside[0] = '\0';
   runloop_archive_kept       = false;
   runloop_archive_unlisted   = false;
   runloop_path_set_names();
}

/* Whether @path has a ".." folder */
static bool runloop_path_climbs(const char *path)
{
   const char *s = path;
   while ((s = strstr(s, "..")))
   {
      if (     (s == path || PATH_CHAR_IS_SLASH(s[-1]))
            && (!s[2] || PATH_CHAR_IS_SLASH(s[2])))
         return true;
      s += 2;
   }
   return false;
}

/* Past this many archives beside a member's, none is listed */
#define RUNLOOP_ARCHIVES_LISTED 32

/* Whether @archive has a member named @name, extension and case aside,
 * outside the first @dir_len bytes' folder of @member (if any).
 * *@unlisted: @archive could not be listed. */
static bool runloop_archive_has_name(const char *archive,
      const char *name, const char *member, size_t dir_len, bool *unlisted)
{
   size_t i;
   char other[NAME_MAX_LENGTH];
   const char *entry;
   bool found               = false;
   struct file_archive_paths *list = file_archive_read_paths(archive, NULL);
   if (!list)
   {
      if (unlisted)
         *unlisted = true;
      return false;
   }
   for (i = 0, entry = list->names; i < list->size && !found;
         i++, entry += strlen(entry) + 1)
   {
      const char *ebase = path_basename_nocompression(entry);
      if (     member
            && (size_t)(ebase - entry) == dir_len
            && !strncmp(entry, member, dir_len))
         continue;
      strlcpy(other, ebase, sizeof(other));
      path_remove_extension(other);
      found = string_is_equal_case_insensitive(name, other);
   }
   free(list);
   return found;
}

/* Whether @ext is @own or one of @exts ("sfc|smc"), case aside */
static bool runloop_ext_is_content(const char *ext, const char *own,
      const char *exts)
{
   size_t _len = strlen(ext);
   if (!_len)
      return false;
   if (string_is_equal_case_insensitive(ext, own))
      return true;
   while (exts && *exts)
   {
      size_t i        = 0;
      const char *end = strchr(exts, '|');
      size_t n        = end ? (size_t)(end - exts) : strlen(exts);
      while (     i < n && i < _len
            && tolower((unsigned char)exts[i])
            == tolower((unsigned char)ext[i]))
         i++;
      if (i == n && n == _len)
         return true;
      exts = end ? end + 1 : NULL;
   }
   return false;
}

/* Whether @file is the member's own archive, named @arc */
static bool runloop_archive_is_own(const char *file, const char *arc)
{
#ifdef _WIN32
   return string_is_equal_case_insensitive(file, arc);
#else
   return string_is_equal(file, arc);
#endif
}

/* Whether @path's member, named without its folders in the archive,
 * would share its saves: with a member of its name in another folder
 * there, a loose game of its name in @dir, the archive's folder (one
 * the core takes, @exts, or of the member's extension), or a member of
 * another archive there, or that archive's own name. Names are
 * compared without extension, case aside. More than
 * RUNLOOP_ARCHIVES_LISTED archives there are not listed: it would.
 * *@unlisted: its own archive, or @dir while there, could not be
 * listed. */
static bool runloop_archive_name_shared(const char *path, const char *dir,
      const char *exts, bool *unlisted)
{
   size_t i, dir_len;
   char name[NAME_MAX_LENGTH];
   char other[NAME_MAX_LENGTH];
   char arc[NAME_MAX_LENGTH];
   struct dir_listing *list;
   unsigned archives  = 0;
   bool shared        = false;
   const char *delim  = path_get_archive_delim(path);
   const char *base   = path_basename_nocompression(path);
   const char *own    = path_get_extension(base);
   const char *s      = path;
   if (!delim || base <= delim)
      return false;
   for (i = 0; path + i < delim; i++)
      if (PATH_CHAR_IS_SLASH(path[i]))
         s = path + i + 1;
   strlcpy(arc, s, MIN(sizeof(arc), (size_t)(delim - s) + 1));
   dir_len = base - delim - 1;
   strlcpy(name, base, sizeof(name));
   path_remove_extension(name);
   if (!*name)
      return false;
   if (runloop_archive_has_name(path, name, delim + 1, dir_len, unlisted))
      return true;
   if (!(list = dir_paths_new(dir, NULL, false, false, false, false)))
   {
      if (path_is_directory(dir))
         *unlisted = true;
      return false;
   }
   for (i = 0; i < list->size && !shared; i++)
   {
      const char *entry = list->entries[i].name;
      const char *ebase = path_basename_nocompression(entry);
      if (path_is_compressed_file(entry))
      {
         archives++;
         if (runloop_archive_is_own(ebase, arc))
            continue;
      }
      else if (!runloop_ext_is_content(path_get_extension(entry), own, exts))
         continue;
      strlcpy(other, ebase, sizeof(other));
      path_remove_extension(other);
      shared = string_is_equal_case_insensitive(name, other);
   }
   if (archives > RUNLOOP_ARCHIVES_LISTED)
      shared = true;
   for (i = 0; i < list->size && !shared; i++)
   {
      const char *entry = list->entries[i].name;
      if (     path_is_compressed_file(entry)
            && !runloop_archive_is_own(path_basename_nocompression(entry), arc))
         shared = runloop_archive_has_name(entry, name, NULL, 0, NULL);
   }
   dir_listing_free(list);
   return shared;
}

/* Once the core has said what content it takes (@exts): a member whose
 * saves, named @s without its folders @archive_dir in the archive, would
 * be another game's gets them back in @s. */
static bool runloop_archive_keep_dir(char *s, size_t len,
      const char *archive_dir, const char *path, const char *exts,
      bool *unlisted)
{
   char dir[DIR_MAX_LENGTH];
   if (     !*archive_dir
         || !path
         || !path_get_archive_delim(path))
      return false;
   fill_pathname_basedir(dir, s, sizeof(dir));
   if (!runloop_archive_name_shared(path, dir, exts, unlisted))
      return false;
   runloop_archive_kept_name(s, len, path);
   return true;
}

static void runloop_path_set_basename_kept(runloop_state_t *runloop_st,
      const char *path, const char *exts)
{
   if (     runloop_archive_kept
         || !runloop_archive_keep_dir(
            runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->runtime_content_path_basename),
            runloop_archive_dir, path, exts, &runloop_archive_unlisted))
      return;
   runloop_archive_kept = true;
   runloop_path_set_names();
}
#endif

bool runloop_event_init_core(
      settings_t *settings,
      void *input_data,
      enum rarch_core_type type,
      const char *old_savefile_dir,
      const char *old_savestate_dir)
{
   size_t _len;
   runloop_state_t *runloop_st     = &runloop_state;
   input_driver_state_t *input_st  = (input_driver_state_t*)input_data;
   video_driver_state_t *video_st  = video_state_get_ptr();
#ifdef HAVE_CONFIGFILE
   bool auto_overrides_enable      = settings->bools.auto_overrides_enable;
   bool auto_remaps_enable         = false;
   const char *dir_input_remapping = NULL;
#endif
   bool initial_disk_change_enable = true;
   bool show_set_initial_disk_msg  = false;
   unsigned poll_type_behavior     = 0;
   float fastforward_ratio         = 0.0f;
   rarch_system_info_t *sys_info   = core_instance_system(
         &runloop_st->current_core);

   /* Init core info files */
   command_event(CMD_EVENT_CORE_INFO_INIT, NULL);
   {
      /* What CMD_EVENT_LOAD_CORE_PERSIST provides, without its open
       * and close of the core: the system info, library strings and
       * no-game support come from the handle opened below. */
      const char *core_path = path_get(RARCH_PATH_CORE);
#ifdef HAVE_DYNAMIC
      if (     core_path && *core_path
            && !string_ends_with_size(core_path, "builtin",
               strlen(core_path), STRLEN_CONST("builtin")))
#endif
         core_info_load(core_path);
   }

   /* Load symbols */
   if (!runloop_init_libretro_symbols(type, &runloop_st->current_core, NULL))
      return false;
#ifdef HAVE_CORE_LOAD_CHECK
   /* A plain core's load tells the check itself */
   if (type != CORE_TYPE_PLAIN && type != CORE_TYPE_DUMMY)
      core_load_check_builtin_loaded();
#endif
#ifdef HAVE_RUNAHEAD
   /* Remember last core type created, so creating a
    * secondary core will know what core type to use. */
   runloop_st->last_core_type              = type;
#endif
   if (!runloop_st->current_core.retro_run)
      runloop_st->current_core.retro_run   = retro_run_null;
   runloop_st->current_core.flags         |= RETRO_CORE_FLAG_SYMBOLS_INITED;
   runloop_st->current_core.retro_get_system_info(&sys_info->info);

   runloop_st->current_library_name[0]     = '\0';
   runloop_st->current_library_version[0]  = '\0';
   runloop_st->current_valid_extensions[0] = '\0';
   if (sys_info->info.library_name)
      strlcpy(runloop_st->current_library_name,
            sys_info->info.library_name,
            sizeof(runloop_st->current_library_name));
   if (sys_info->info.library_version)
      strlcpy(runloop_st->current_library_version,
            sys_info->info.library_version,
            sizeof(runloop_st->current_library_version));
   if (sys_info->info.valid_extensions)
      strlcpy(runloop_st->current_valid_extensions,
            sys_info->info.valid_extensions,
            sizeof(runloop_st->current_valid_extensions));

   if (!sys_info->info.library_name)
      sys_info->info.library_name = msg_hash_to_str(MSG_UNKNOWN);
   if (!sys_info->info.library_version)
      sys_info->info.library_version = "v0";

   /* "<program> <core name> <core version>", cut at the buffer's end:
    * strlcpy() returns what it was given, and a core's long name used
    * as an index wrote past title_buf and then copied the version with
    * a wrapped, unbounded size */
   {
      int part;
      const char *parts[2];
      const size_t title_size = sizeof(video_st->title_buf);

      parts[0] = sys_info->info.library_name;
      parts[1] = sys_info->info.library_version;

      if ((_len = strlcpy(video_st->title_buf,
                  msg_hash_to_str(MSG_PROGRAM), title_size)) >= title_size)
         _len = title_size - 1;

      for (part = 0; part < 2; part++)
      {
         if (!parts[part] || !*parts[part] || _len + 3 > title_size)
            continue;
         video_st->title_buf[_len++] = ' ';
         if ((_len += strlcpy(video_st->title_buf + _len, parts[part],
                     title_size - _len)) >= title_size)
            _len = title_size - 1;
      }
      video_st->title_buf_len = (uint8_t)_len;
   }

   if (!sys_info->info.valid_extensions)
   strlcpy(sys_info->valid_extensions, DEFAULT_EXT,
         sizeof(sys_info->valid_extensions));

#ifdef HAVE_COMPRESSION
   /* A core that takes archives itself (block_extract) is handed the
    * archive and decides for itself what in it is the content: the
    * content is the archive. A path into the archive named everything
    * after the member instead - states, saves, cheats, and the
    * overrides and remaps loaded next - and for a disc image packed in
    * an archive that is "track03" for every game there is. Now that
    * the core has said which kind it is, they are named after the
    * archive, as they are when it is loaded by its own path. (The save
    * directories are set from the name further down, as always.) */
   if (     sys_info->info.block_extract
         && path_is_empty(RARCH_PATH_SUBSYSTEM))
      runloop_path_set_basename_to_archive(runloop_st);
   else if (path_is_empty(RARCH_PATH_SUBSYSTEM))
      runloop_path_set_basename_kept(runloop_st,
            path_get(RARCH_PATH_CONTENT), sys_info->info.valid_extensions);
#endif

#ifdef HAVE_CONFIGFILE
   if (auto_overrides_enable)
      config_load_override(&runloop_st->system);
#endif

   /* The core's own screen choices, over its overrides */
   memset(&video_st->screen_prefs, 0, sizeof(video_st->screen_prefs));
   video_st->screen_prefs.core_loaded = (type != CORE_TYPE_DUMMY);
   if (video_st->screen_prefs.core_loaded)
   {
      strlcpy(video_st->screen_prefs.library_name,
            sys_info->info.library_name,
            sizeof(video_st->screen_prefs.library_name));
#ifdef HAVE_CONFIGFILE
      if (config_load_video_screen_prefs(video_st->screen_prefs.library_name,
               &video_st->screen_prefs, &video_st->screen_shaders))
         video_screen_shaders_prepare(&video_st->screen_shaders,
               video_st->screen_prefs.values, RETRO_VIDEO_SCREENS_MAX,
               settings->paths.directory_video_shader);
#endif
   }
   video_driver_views_refresh_hdr(video_st, settings);

   /* Cannot access these settings-related parameters
    * until *after* config overrides have been loaded */
#ifdef HAVE_CONFIGFILE
   auto_remaps_enable         = settings->bools.auto_remaps_enable;
   dir_input_remapping        = settings->paths.directory_input_remapping;
#endif
   initial_disk_change_enable = settings->bools.initial_disk_change_enable;
   show_set_initial_disk_msg  = settings->bools.notification_show_set_initial_disk;
   poll_type_behavior         = settings->uints.input_poll_type_behavior;
   fastforward_ratio          = runloop_get_fastforward_ratio(
         settings, &runloop_st->fastmotion_override.current);

#ifdef HAVE_CHEEVOS
   /* Assume the core supports achievements unless it tells us otherwise */
   rcheevos_set_support_cheevos(true);
#endif

   /* Load auto-shaders on the next occasion */
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   video_driver_modify_disp_flags(VIDEO_FLAG_SHADER_PRESETS_NEED_RELOAD, 0);
   runloop_st->shader_delay_timer.timer_begin = false; /* not initialized */
   runloop_st->shader_delay_timer.timer_end   = false; /* not expired */
#endif

   /* Reset video format to libretro's default, and with it the hold
    * its HDR frames had on the HDR mode */
   video_st->pix_fmt = RETRO_PIXEL_FORMAT_0RGB1555;
   video_st->hdr_main_held = false;

   /* Set save redirection paths */
   runloop_path_set_redirect(settings, old_savefile_dir, old_savestate_dir);

   save_items_loading();

   /* Set core environment.  A core declares no-game support from
    * retro_set_environment, so the flag starts clear for this one. */
   sys_info->load_no_content = false;
   runloop_st->current_core.retro_set_environment(runloop_environment_cb);

   /* The dummy stands in for the selected core, which the menu
    * describes - on static builds, the linked core. */
   if (type == CORE_TYPE_DUMMY)
      command_event(CMD_EVENT_LOAD_CORE_PERSIST, NULL);

   /* Load any input remap files
    * > Note that we always cache the current global
    *   input settings when initialising a core
    *   (regardless of whether remap files are loaded)
    *   so settings can be restored when the core is
    *   unloaded - i.e. core remapping options modified
    *   at runtime should not 'bleed through' into the
    *   master config file */
   input_remapping_cache_global_config();
#ifdef HAVE_CONFIGFILE
   if (auto_remaps_enable)
   {
      /* Reset the in-memory remap state before searching for
       * tier files. The unload paths in runloop_event_deinit_core
       * and CMD_EVENT_UNLOAD_CORE only call set_defaults when a
       * REMAPS_*_ACTIVE flag is set or a remapfile name is cached;
       * unsaved per-port edits made via the Quick Menu set neither,
       * so the per-port input_remap_ids arrays survive content
       * close. Without this reset, those stale edits leak into the
       * next session even when no remap file is present.
       *
       * Placed at the content-load call site rather than inside
       * config_load_remap itself, so the menu remap-file deletion
       * path (menu_cbs_ok.c) is unaffected: deleting a non-active
       * tier file while a higher-priority tier is active continues
       * to leave the active tier in place, and deleting the active
       * tier still falls back to the next-priority tier as before.
       *
       * If a tier file is found below, input_remapping_load_file()
       * calls set_defaults() itself before applying the file's
       * bindings, so this reset is harmless on the found-file
       * path. */
      input_remapping_set_defaults(false);
      config_load_remap(dir_input_remapping, &runloop_st->system);
   }
#endif

   video_driver_cached_frame_invalidate();

   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_init();
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   runloop_st->current_core.flags         |= RETRO_CORE_FLAG_INITED;

   /* Attempt to set initial disk index */
   if (initial_disk_change_enable)
      disk_control_set_initial_index(
         &sys_info->disk_control,
         path_get(RARCH_PATH_CONTENT),
         runloop_st->savefile_dir);

   if (!event_init_content(runloop_st, settings, input_st))
   {
      runloop_st->flags &= ~RUNLOOP_FLAG_CORE_RUNNING;
      memset(&video_st->screen_prefs, 0, sizeof(video_st->screen_prefs));
      video_screen_shaders_unload(&video_st->screen_shaders);
      return false;
   }

   /* Verify that initial disk index was set correctly */
   disk_control_verify_initial_index(&sys_info->disk_control,
         show_set_initial_disk_msg, initial_disk_change_enable);

   if (!runloop_event_load_core(runloop_st, poll_type_behavior))
   {
      runloop_reset_auto_state_load(runloop_st);
      memset(&video_st->screen_prefs, 0, sizeof(video_st->screen_prefs));
      video_screen_shaders_unload(&video_st->screen_shaders);
      return false;
   }

   runloop_set_frame_limit(&video_st->av_info, fastforward_ratio);
   runloop_st->frame_limit_anchor_ns    = (int64_t)cpu_features_get_time_usec()
      * 1000;

   runloop_content_slots_init(runloop_st, settings);

   return true;
}

void runloop_flush_save_files(void)
{
   if (runloop_state.flags & RUNLOOP_FLAG_USE_SRAM)
   {
#if defined(HAVE_COMPRESSION)
      settings_t *settings = config_get_ptr();
      event_flush_kept_save_files(true,
            settings->uints.save_file_compression);
#else
      event_flush_kept_save_files(true, false);
#endif
   }
   else
      runloop_recover_save_files(true);
}

void runloop_recover_save_files(bool sync)
{
   if (runloop_save_folder_off)
      event_recover_save_files(sync);
}

bool runloop_save_files_recovered(void)
{
   return runloop_save_folder_off && event_save_files_recovered();
}

bool runloop_save_files_off(void)
{
   return runloop_save_folder_off;
}

static retro_atomic_int_t runloop_save_files_request
   = RETRO_ATOMIC_INT_INITIALIZER(0);

void runloop_request_save_files(void)
{
   retro_atomic_store_release_int(&runloop_save_files_request, 1);
}

/* Main thread, between frames */
static void runloop_take_save_files_request(void)
{
   if (retro_atomic_fetch_and_int(&runloop_save_files_request, 0))
      runloop_flush_save_files();
}

void runloop_pause_checks(void)
{
#ifdef HAVE_PRESENCE
   presence_userdata_t userdata;
#endif
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   float video_refresh_rate       = settings->floats.video_refresh_rate;
   float fastforward_ratio        = settings->floats.fastforward_ratio;
   runloop_state_t *runloop_st    = &runloop_state;
   bool is_paused                 = !!(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
   bool is_idle                   = !!(runloop_st->flags & RUNLOOP_FLAG_IDLE);
#if defined(HAVE_GFX_WIDGETS)
   dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();
   bool widgets_active            = p_dispwidget->active;
   if (widgets_active)
   {
      if (is_paused)
         video_st->main_flags |=  VIDEO_FLAG_WIDGETS_PAUSED;
      else
         video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_PAUSED;
   }
#endif

   if (is_paused)
   {
#if defined(HAVE_GFX_WIDGETS)
      if (!widgets_active)
#endif
      {
         const char *_msg = msg_hash_to_str(MSG_PAUSED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 1, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }

      if (!is_idle)
         video_driver_cached_frame();

      midi_driver_set_all_sounds_off();
      /* Same idea as the MIDI silence above, for the audio stream: end it on
       * a ramp rather than wherever the waveform happened to be. */
      audio_driver_pause_fade(true);

      runloop_flush_save_files();

#ifdef HAVE_PRESENCE
      userdata.status = PRESENCE_GAME_PAUSED;
      command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
#endif

#ifdef HAVE_LAKKA
      set_cpu_scaling_signal(CPUSCALING_EVENT_FOCUS_MENU);
#endif

      /* Limit paused frames to video refresh. */
      runloop_st->frame_limit_minimum_time = runloop_content_frame_time_us(
            ((video_st->video_refresh_rate_original)
               ? video_st->video_refresh_rate_original
               : video_refresh_rate));
      runloop_st->frame_limit_minimum_time_ns = runloop_content_frame_time_ns(
            (video_st->video_refresh_rate_original)
               ? video_st->video_refresh_rate_original
               : video_refresh_rate);
   }
   else
   {
#ifdef HAVE_LAKKA
      set_cpu_scaling_signal(CPUSCALING_EVENT_FOCUS_CORE);
#endif

      /* Restore frame limit. */
      runloop_set_frame_limit(&video_st->av_info, fastforward_ratio);

      /* Ramp back up rather than restarting mid-waveform. Not while the
       * menu still holds the core: nothing resumes until it closes, and
       * that close ramps it. */
#ifdef HAVE_MENU
      if (!(   (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
            && settings->bools.menu_pause_libretro
#ifdef HAVE_NETWORKING
            && netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL)
#endif
         ))
#endif
         audio_driver_pause_fade(false);
   }

#if defined(HAVE_TRANSLATE) && defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ai_service_overlay_get_state() == 1)
      gfx_widgets_ai_service_overlay_unload();
#endif

   /* Signal/reset paused rewind to take the initial step */
   runloop_st->run_frames_and_pause = -1;

   /* Ignore frame delay target temporarily */
   video_st->frame_delay_pause      = true;
}

struct subsystem_paths *path_get_subsystem_list(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   return runloop_st->subsystem_fullpaths;
}

void runloop_path_fill_names(void)
{
   runloop_state_t *runloop_st    = &runloop_state;
#ifdef HAVE_BSV_MOVIE
   input_driver_state_t *input_st = input_state_get_ptr();
#endif

   runloop_path_init_savefile_internal(runloop_st);

#ifdef HAVE_BSV_MOVIE
   strlcpy(input_st->bsv_movie_state.movie_auto_path,
         runloop_st->name.replay,
         sizeof(input_st->bsv_movie_state.movie_auto_path));
#endif

   if (!*runloop_st->runtime_content_path_basename)
      return;

   if (!*runloop_st->name.ups)
   {
      size_t _len = strlcpy(runloop_st->name.ups,
            runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->name.ups));
      strlcpy_lit(runloop_st->name.ups       + _len,
            ".ups",
            sizeof(runloop_st->name.ups) - _len);
   }

   if (!*runloop_st->name.bps)
   {
      size_t _len = strlcpy(runloop_st->name.bps,
            runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->name.bps));
      strlcpy_lit(runloop_st->name.bps       + _len,
            ".bps",
            sizeof(runloop_st->name.bps) - _len);
   }

   if (!*runloop_st->name.ips)
   {
      size_t _len = strlcpy(runloop_st->name.ips,
            runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->name.ips));
      strlcpy_lit(runloop_st->name.ips       + _len,
            ".ips",
            sizeof(runloop_st->name.ips) - _len);
   }

   if (!*runloop_st->name.xdelta)
   {
      size_t _len = strlcpy(runloop_st->name.xdelta,
            runloop_st->runtime_content_path_basename,
            sizeof(runloop_st->name.xdelta));
      strlcpy_lit(runloop_st->name.xdelta       + _len,
            ".xdelta",
            sizeof(runloop_st->name.xdelta) - _len);
   }
}


/* Creates folder and core options stub file for subsequent runs */
bool core_options_create_override(bool game_specific)
{
   char options_path[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st = &runloop_state;
   const char *_msg            = NULL;
   config_file_t *conf         = NULL;

   options_path[0]             = '\0';

   if (game_specific)
   {
      /* Get options file path (game-specific) */
      if (!validate_per_core_options(options_path,
               sizeof(options_path),
               true,
               runloop_st->system.info.library_name,
               path_basename_nocompression(path_get(RARCH_PATH_BASENAME))))
         goto error;
   }
   else
   {
      /* Sanity check - cannot create a folder-specific
       * override if a game-specific override is
       * already active */
      if (runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE)
         goto error;

      /* Get options file path (folder-specific) */
      if (!validate_folder_options(
               options_path,
               sizeof(options_path), true))
         goto error;
   }

   /* Open config file */
   if (!(conf = config_file_new_from_path_to_string(options_path)))
      if (!(conf = config_file_new_alloc()))
         goto error;

   /* Write config file */
   core_option_manager_flush(runloop_st->core_options, conf);

   if (!config_file_write(conf, options_path, true))
      goto error;
   core_option_manager_mark_saved(runloop_st->core_options);

   RARCH_LOG("[Core] Core options file created: \"%s\".\n", options_path);
   _msg = msg_hash_to_str(MSG_CORE_OPTIONS_FILE_CREATED_SUCCESSFULLY);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);

   path_set(RARCH_PATH_CORE_OPTIONS, options_path);
   if (game_specific)
   {
      runloop_st->flags |=  RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
      runloop_st->flags &= ~RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;
   }
   else
   {
      runloop_st->flags &= ~RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
      runloop_st->flags |=  RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;
   }

   config_file_free(conf);
   ui_companion_driver_notify_core_options();
   return true;

error:
   _msg = msg_hash_to_str(MSG_ERROR_SAVING_CORE_OPTIONS_FILE);
   runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);

   if (conf)
      config_file_free(conf);

   return false;
}

bool core_options_remove_override(bool game_specific)
{
   char new_options_path[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st      = &runloop_state;
   settings_t *settings             = config_get_ptr();
   core_option_manager_t *coreopts  = runloop_st->core_options;
   bool per_core_options            = !settings->bools.global_core_options;
   const char *path_core_options    = settings->paths.path_core_options;
   const char *current_options_path = NULL;
   config_file_t *conf              = NULL;
   bool folder_options_active       = false;
   size_t i;

   new_options_path[0]              = '\0';

   /* Sanity check 1 - if there are no core options
    * or no overrides are active, there is nothing to do */
   if (          !coreopts
         || (    (!(runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE))
              && (!(runloop_st->flags & RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE))
      ))
      return true;

   /* Sanity check 2 - can only remove an override
    * if the specified type is currently active */
   if (      game_specific
         && !(runloop_st->flags & RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE)
      )
      goto error;

   /* Get current options file path */
   current_options_path = path_get(RARCH_PATH_CORE_OPTIONS);
   if (!current_options_path || !*current_options_path)
      goto error;

   /* Remove current options file, if required */
   if (path_is_valid(current_options_path))
      filestream_delete(current_options_path);
   for (i = 0; i < coreopts->size; i++)
      coreopts->opts[i].saved_index = coreopts->opts[i].default_index;

   /* Reload any existing 'parent' options file
    * > If we have removed a game-specific config,
    *   check whether a folder-specific config
    *   exists */
   if (   game_specific
       && validate_folder_options(
          new_options_path,
          sizeof(new_options_path), false)
       && path_is_valid(new_options_path))
      folder_options_active = true;

   /* > If a folder-specific config does not exist,
    *   or we removed it, check whether we have a
    *   top-level config file */
   if (!folder_options_active)
   {
      /* Try core-specific options, if enabled */
      if (per_core_options)
      {
         const char *core_name = runloop_st->system.info.library_name;
         per_core_options      = validate_per_core_options(
               new_options_path, sizeof(new_options_path), true,
                     core_name, core_name);
      }

      /* ...otherwise use global options */
      if (!per_core_options)
      {
         if (path_core_options && *path_core_options)
            strlcpy(new_options_path,
                  path_core_options, sizeof(new_options_path));
         else if (!path_is_empty(RARCH_PATH_CONFIG))
            fill_pathname_resolve_relative(
                  new_options_path, path_get(RARCH_PATH_CONFIG),
                        FILE_PATH_CORE_OPTIONS_CONFIG, sizeof(new_options_path));
      }
   }

   if (!*new_options_path)
      goto error;

   /* > If we have a valid file, load it */
   if (   folder_options_active
       || path_is_valid(new_options_path))
   {
      size_t j;

      if (!(conf = config_file_new_from_path_to_string(new_options_path)))
         goto error;

      for (i = 0; i < coreopts->size; i++)
      {
         struct config_entry_list *entry = NULL;
         struct core_option      *option = (struct core_option*)&coreopts->opts[i];
         if (!option)
            continue;
         if (!(entry = config_get_entry(conf, option->key)))
            continue;
         if (!entry->value || !*entry->value)
            continue;

         /* Set current config value from file entry */
         for (j = 0; j < option->num_values; j++)
         {
            if (string_is_equal(option->vals[j].value, entry->value))
            {
               option->index       = j;
               option->saved_index = j;
               break;
            }
         }
      }

      coreopts->updated = true;

#ifdef HAVE_CHEEVOS
      rcheevos_validate_config_settings();
#endif
   }

   /* Update runloop status */
   if (folder_options_active)
   {
      path_set(RARCH_PATH_CORE_OPTIONS, new_options_path);
      runloop_st->flags &= ~RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE;
      runloop_st->flags |=  RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE;
   }
   else
   {
      path_clear(RARCH_PATH_CORE_OPTIONS);
      runloop_st->flags &= ~(RUNLOOP_FLAG_GAME_OPTIONS_ACTIVE
                           | RUNLOOP_FLAG_FOLDER_OPTIONS_ACTIVE);

      /* Update config file path/object stored in
       * core option manager struct */
      strlcpy(coreopts->conf_path, new_options_path,
            sizeof(coreopts->conf_path));

      if (conf)
      {
         config_file_free(coreopts->conf);
         coreopts->conf = conf;
         conf           = NULL;
      }
   }


   {
      const char *_msg = msg_hash_to_str(MSG_CORE_OPTIONS_FILE_REMOVED_SUCCESSFULLY);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
   }

   if (conf)
      config_file_free(conf);

   ui_companion_driver_notify_core_options();
   return true;

error:
   {
      const char *_msg = msg_hash_to_str(MSG_ERROR_REMOVING_CORE_OPTIONS_FILE);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }

   if (conf)
      config_file_free(conf);

   return false;
}

void core_options_reset(const char* label)
{
   size_t i;
   runloop_state_t *runloop_st     = &runloop_state;
   core_option_manager_t *coreopts = runloop_st->core_options;

   /* If there are no loaded core options, or the menu entry
    * was indicating a reset for a specific core instead,
    * do a "cold reset" (deletion of options file) */
   if (!coreopts || (label && *label))
   {
      settings_t *settings             = config_get_ptr();
      const char *core_name            = label;
      char per_core_options_path[PATH_MAX_LENGTH];

      RARCH_DBG("[Core] Core options cold reset, label from menu entry \"%s\", loaded core \"%s\".\n",
                label, runloop_st->system.info.library_name);

      if (!label || !*label)
         core_name = runloop_st->system.info.library_name;

      if (settings->bools.global_core_options)
      {
         RARCH_WARN("[Core] Core options cold reset is not supported when global core options are used, deletion skipped.\n");
         return;
      }

      /* Get current options file path */
      per_core_options_path[0]      = '\0';
      validate_per_core_options(
            per_core_options_path, sizeof(per_core_options_path), true,
            core_name, core_name);

      if (!*per_core_options_path)
      {
         RARCH_ERR("[Core] Core options file could not be located, deletion skipped.\n");
         return;
      }
      /* Remove current options file, if possible */
      if (path_is_valid(per_core_options_path))
      {
         RARCH_WARN("[Core] Deleting core options file: \"%s\".\n", per_core_options_path);
         filestream_delete(per_core_options_path);
      }
      else
      {
         RARCH_ERR("[Core] Core options file path is not valid, deletion skipped: \"%s\".\n", per_core_options_path);
         return;
      }
   }
   else if (coreopts->size < 1)
   {
      RARCH_WARN("[Core] Core options reset invoked but there are no options.\n");
      return;
   }
   else
   {
      for (i = 0; i < coreopts->size; i++)
         coreopts->opts[i].index = coreopts->opts[i].default_index;

      coreopts->updated = true;

#ifdef HAVE_CHEEVOS
      rcheevos_validate_config_settings();
#endif
   }

   {
      const char *_msg = msg_hash_to_str(MSG_CORE_OPTIONS_RESET);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 100, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   }
}

/* Writes the current core option values to whichever
 * options file is active (game-specific, folder-specific,
 * or the per-core/global 'default' file), without freeing
 * anything and without user-facing notifications.
 * Returns false only if a write was attempted and failed.
 * If @out_path is non-NULL, receives the file path used
 * (or NULL when there are no core options). */
static bool runloop_core_options_write(const char **out_path)
{
   runloop_state_t *runloop_st     = &runloop_state;
   core_option_manager_t *coreopts = runloop_st->core_options;
   const char *path_core_options   = path_get(RARCH_PATH_CORE_OPTIONS);
   bool ret                        = false;

   if (out_path)
      *out_path = NULL;

   /* If there are no core options, there
    * is nothing to do */
   if (!coreopts || (coreopts->size < 1))
      return true;

   /* Check whether game/folder-specific options file
    * is being used */
   if (path_core_options && *path_core_options)
   {
      config_file_t *conf_tmp = NULL;

      /* Attempt to load existing file */
      if (path_is_valid(path_core_options))
         conf_tmp = config_file_new_from_path_to_string(path_core_options);

      /* Create new file if required */
      if (!conf_tmp)
         conf_tmp = config_file_new_alloc();

      if (conf_tmp)
      {
         core_option_manager_flush(coreopts, conf_tmp);

         ret = config_file_write(conf_tmp, path_core_options, true);
         config_file_free(conf_tmp);
      }
   }
   else
   {
      /* We are using the 'default' core options file */
      path_core_options = coreopts->conf_path;

      if (path_core_options && *path_core_options)
      {
         core_option_manager_flush(coreopts, coreopts->conf);

         /* We must *guarantee* that a file gets written
          * to disk if any options differ from the current
          * options file contents. Must therefore handle
          * the case where the 'default' file does not
          * exist (e.g. if it gets deleted manually while
          * a core is running) */
         if (!path_is_valid(path_core_options))
            coreopts->conf->flags |= CONF_FILE_FLG_MODIFIED;

         ret = config_file_write(coreopts->conf,
               path_core_options, true);
      }
   }

   if (ret)
      core_option_manager_mark_saved(coreopts);

   if (out_path)
      *out_path = path_core_options;

   return ret;
}

/* Quietly persists core options to disk.
 *
 * The automatic save otherwise only happens in
 * runloop_deinit_core_options(), at the very end of core
 * teardown - after the auto save-state, retro_unload_game(),
 * retro_deinit() and dylib_close(). A crash or process kill
 * anywhere in that sequence, or before it (Android can reclaim
 * the process at any point after onPause()), loses every option
 * change made during the session. Calling this beforehand makes
 * those changes durable; the late save is kept, and is a no-op
 * unless the core changed an option during teardown, since
 * config_file_write() only writes a modified config and clears
 * the flag once it has. */
void runloop_core_options_save(void)
{
   const char *path = NULL;

   if (!runloop_core_options_write(&path))
      RARCH_ERR("[Core] Failed to save core options to \"%s\".\n",
            path ? path : "UNKNOWN");
}

void core_options_flush(void)
{
   size_t _len;
   char msg[128];
   enum message_queue_category category
                                   = MESSAGE_QUEUE_CATEGORY_INFO;
   runloop_state_t *runloop_st     = &runloop_state;
   core_option_manager_t *coreopts = runloop_st->core_options;
   const char *path_core_options   = NULL;
   const char *core_options_file   = NULL;
   bool ret                        = false;

   msg[0] = '\0';

   /* If there are no core options, there
    * is nothing to do */
   if (!coreopts || (coreopts->size < 1))
      return;

   ret = runloop_core_options_write(&path_core_options);

   /* Get options file name for display purposes */
   if (path_core_options && *path_core_options)
      core_options_file = path_basename_nocompression(path_core_options);

   if (!core_options_file || !*core_options_file)
      core_options_file = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_UNKNOWN);

   if (ret)
   {
      _len = strlcpy(msg, msg_hash_to_str(MSG_CORE_OPTIONS_FLUSHED),
            sizeof(msg));
      RARCH_LOG(
            "[Core] Saved core options to \"%s\".\n",
            path_core_options ? path_core_options : "UNKNOWN");
   }
   else
   {
      _len = strlcpy(msg, msg_hash_to_str(MSG_CORE_OPTIONS_FLUSH_FAILED),
            sizeof(msg));
      RARCH_ERR(
            "[Core] Failed to save core options to \"%s\".\n",
            path_core_options ? path_core_options : "UNKNOWN");
      category = MESSAGE_QUEUE_CATEGORY_ERROR;
   }

   _len += snprintf(msg + _len, sizeof(msg) - _len, " \"%s\"",
         core_options_file);

   runloop_msg_queue_push(msg, _len, 1, 100, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, category);
}

bool runloop_notices_init(struct runloop_notices *notices)
{
   unsigned i;
   if (!notices->entries)
      notices->entries = (struct runloop_notice*)malloc(
            RUNLOOP_NOTICE_CAPACITY * sizeof(*notices->entries));
   notices->count = 0;
   for (i = 0; i < RUNLOOP_NOTICE_CAPACITY; i++)
      notices->order[i] = (uint8_t)i;
   return notices->entries != NULL;
}

void runloop_notices_deinit(struct runloop_notices *notices)
{
   free(notices->entries);
   notices->entries = NULL;
   notices->count = 0;
}

static void runloop_notice_push(struct runloop_notices *notices,
      const char *msg, unsigned priority, unsigned duration, bool flush,
      enum message_queue_category category)
{
   unsigned pos, parent;
   uint8_t slot;
   struct runloop_notice *notice;
   if (flush)
      notices->count = 0;
   if (!notices->entries || notices->count == RUNLOOP_NOTICE_CAPACITY)
      return;
   pos = notices->count++;
   slot = notices->order[pos];
   notice = &notices->entries[slot];
   notice->len = strlcpy(notice->msg, msg ? msg : "", sizeof(notice->msg));
   if (notice->len >= sizeof(notice->msg))
      notice->len = sizeof(notice->msg) - 1;
   notice->priority = priority;
   notice->duration = duration ? duration : 1;
   notice->category = category;
   while (pos)
   {
      parent = (pos - 1) / 2;
      if (notices->entries[notices->order[parent]].priority >= priority)
         break;
      notices->order[pos] = notices->order[parent];
      pos = parent;
   }
   notices->order[pos] = slot;
}

const struct runloop_notice *runloop_notice_take(struct runloop_notices *notices,
      bool whole)
{
   unsigned pos = 0, child;
   uint8_t front, last;
   if (!notices->count)
      return NULL;
   front = notices->order[0];
   if (!whole && notices->entries[front].duration > 1)
   {
      notices->entries[front].duration--;
      return &notices->entries[front];
   }
   last = notices->order[--notices->count];
   while ((child = 2 * pos + 1) < notices->count)
   {
      if (child + 1 < notices->count
            && notices->entries[notices->order[child + 1]].priority
             > notices->entries[notices->order[child]].priority)
         child++;
      if (notices->entries[last].priority >= notices->entries[notices->order[child]].priority)
         break;
      notices->order[pos] = notices->order[child];
      pos = child;
   }
   notices->order[pos] = last;
   notices->order[notices->count] = front;
   return &notices->entries[front];
}

const char *runloop_notice_frame(struct runloop_notices *notices)
{
   const struct runloop_notice *notice = runloop_notice_take(notices, false);
   return notice ? notice->msg : NULL;
}

void runloop_msg_queue_push(
      const char *msg,
      size_t len,
      unsigned prio, unsigned duration,
      bool flush,
      char *title,
      enum message_queue_icon icon,
      enum message_queue_category category)
{
#if defined(HAVE_GFX_WIDGETS)
   dispgfx_widget_t *p_dispwidget;
   bool widgets_active;
#endif
#ifdef HAVE_ACCESSIBILITY
   settings_t *settings;
   bool accessibility_enable;
   unsigned accessibility_narrator_speech_speed;
   access_state_t *access_st;
#endif
   runloop_state_t *runloop_st    = &runloop_state;

#ifdef HAVE_THREADS
   /* A worker's message crosses to the main thread here, whole,
    * before anything below reads the settings or touches a widget:
    * that work belongs to the main thread, and the drain at the top
    * of the iterate replays the message there, a frame late at most
    * - the cadence the message queue shows things at anyway. */
   if (runloop_msg_queue_off_main(runloop_st))
   {
      runloop_defer_msg(runloop_st, msg, len, prio, duration,
            flush, title, icon, category, false);
      return;
   }
#endif

#if defined(HAVE_GFX_WIDGETS)
   p_dispwidget   = dispwidget_get_ptr();
   widgets_active = p_dispwidget->active;
#endif
#ifdef HAVE_ACCESSIBILITY
   settings       = config_get_ptr();
   accessibility_enable = settings->bools.accessibility_enable;
   accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
   access_st      = access_state_get_ptr();
#endif

#ifdef HAVE_ACCESSIBILITY
   if (is_accessibility_enabled(
            accessibility_enable,
            access_st->enabled))
      accessibility_speak_priority(
            accessibility_enable,
            accessibility_narrator_speech_speed,
            (char*) msg, 0);
#endif
#if defined(HAVE_GFX_WIDGETS)
   if (widgets_active)
   {
      gfx_widgets_msg_queue_push(NULL, msg,
            roundf((float)duration / 60.0f * 1000.0f), category);
      duration = duration * 60 / 1000;
   }
   else
#endif
   {
      runloop_notice_push(&runloop_st->notices, msg, prio, duration, flush, category);
   }

   ui_companion_driver_msg_queue_push(
         msg, prio, duration, flush);

}

static void runloop_load_deferred_auto_state(void);

/* Fills the save items registered since the last frame start */
static void runloop_save_items_fill(runloop_state_t *runloop_st)
{
   bool filling = event_save_items_fill_pending();
   bool sram_load_disabled =
      (runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_LOAD_DISABLED) != 0;
   /* A new card with no file fills nothing, but a rewind to before it
    * would give it the old card's bytes */
   if (     !event_save_items_fill(sram_load_disabled)
         && (!filling || event_save_items_fill_pending()))
      return;
   /* A rollback to a state from before the fill would undo it */
#ifdef HAVE_RUNAHEAD
   runahead_drop_history();
#endif
#ifdef HAVE_REWIND
   command_event(CMD_EVENT_REWIND_REINIT, NULL);
#endif
#ifdef HAVE_NETWORKING
   /* As after a state load; the clients get the filled bytes */
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_SERVER, NULL))
      netplay_driver_ctl(RARCH_NETPLAY_CTL_LOAD_SAVESTATE, NULL);
#endif
}

#ifdef HAVE_MENU
/* Display the libretro core's framebuffer onscreen. */
static bool display_menu_libretro(
      runloop_state_t *runloop_st,
      input_driver_state_t *input_st,
      float slowmotion_ratio,
      bool libretro_running,
      retro_time_t current_time)
{
   bool runloop_idle             = !!(runloop_st->flags & RUNLOOP_FLAG_IDLE);
   video_driver_state_t*video_st = video_state_get_ptr();

   if (     video_st->poke
         && video_st->poke->set_texture_enable)
   {
      bool fullscreen = false;
#if defined(RARCH_MOBILE) && defined(HAVE_PIX16)
      /* The threaded driver consumes this before Pix16's frame callback. */
      fullscreen = menu_state_get_ptr()->driver_ctx == &menu_ctx_pix16;
#endif
      video_st->poke->set_texture_enable(video_st->data, true, fullscreen);
   }

   if (libretro_running)
   {
      if (!(input_st->flags & INP_FLAG_BLOCK_LIBRETRO_INPUT))
         input_st->flags |= INP_FLAG_BLOCK_LIBRETRO_INPUT;

      video_driver_ff_frameskip_decide(current_time);
      calendar_time_set_held(runloop_calendar_held());
      runloop_save_items_fill(runloop_st);
      runloop_st->in_core_frame = true;
      /* Scanline Sync needs the time spent in the core behind the menu. */
      runloop_st->core_run_time = RUNLOOP_NOW(runloop_st, CPU_FEATURES_MARK());
      if (!core_run())
         runloop_st->menu_core_skipped = true;
      else
      {
         runloop_st->core_frames++;
         event_save_items_ran();
      }
      runloop_st->in_core_frame = false;
      runloop_load_deferred_auto_state();
      runloop_st->core_runtime_usec       +=
         runloop_core_runtime_tick(runloop_st, slowmotion_ratio, current_time);
      input_st->flags                     &= ~INP_FLAG_BLOCK_LIBRETRO_INPUT;

      return false;
   }

   if (runloop_idle)
   {
#ifdef HAVE_PRESENCE
      presence_userdata_t userdata;
      userdata.status = PRESENCE_GAME_PAUSED;

      command_event(CMD_EVENT_PRESENCE_UPDATE, &userdata);
#endif
      return false;
   }

   return true;
}
#endif

#define HOTKEY_CHECK(cmd1, cmd2, cond, cond2) \
   { \
      static bool old_pressed                   = false; \
      bool pressed                              = BIT256_GET(current_bits, cmd1); \
      if (pressed && !old_pressed) \
         if (cond) \
            command_event(cmd2, cond2); \
      old_pressed                               = pressed; \
   }

#define HOTKEY_CHECK3(cmd1, cmd2, cmd3, cmd4, cmd5, cmd6) \
   { \
      static bool old_pressed                   = false; \
      static bool old_pressed2                  = false; \
      static bool old_pressed3                  = false; \
      bool pressed                              = BIT256_GET(current_bits, cmd1); \
      bool pressed2                             = BIT256_GET(current_bits, cmd3); \
      bool pressed3                             = BIT256_GET(current_bits, cmd5); \
      if (pressed && !old_pressed) \
         command_event(cmd2, (void*)(intptr_t)0); \
      else if (pressed2 && !old_pressed2) \
         command_event(cmd4, (void*)(intptr_t)0); \
      else if (pressed3 && !old_pressed3) \
         command_event(cmd6, (void*)(intptr_t)0); \
      old_pressed                               = pressed; \
      old_pressed2                              = pressed2; \
      old_pressed3                              = pressed3; \
   }

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
/* One site for the game's frames and a fullscreen viewer's: a key
 * held across the two is one press. */
static VIDEO_NOINLINE void runloop_shader_hotkeys(const input_bits_t *bits)
{
   static bool old_next   = false;
   static bool old_prev   = false;
   static bool old_toggle = false;
   bool next              = BIT256_GET_PTR(bits, RARCH_SHADER_NEXT);
   bool prev              = BIT256_GET_PTR(bits, RARCH_SHADER_PREV);
   bool toggle            = BIT256_GET_PTR(bits, RARCH_SHADER_TOGGLE);

   if (next && !old_next)
      command_event(CMD_EVENT_SHADER_NEXT, NULL);
   else if (prev && !old_prev)
      command_event(CMD_EVENT_SHADER_PREV, NULL);
   else if (toggle && !old_toggle)
      command_event(CMD_EVENT_SHADER_TOGGLE, NULL);

   old_next               = next;
   old_prev               = prev;
   old_toggle             = toggle;
}
#endif

static void runloop_pause_toggle(
      bool pause_pressed, bool old_pause_pressed,
      bool focused, bool old_focus)
{
   runloop_state_t *runloop_st         = &runloop_state;

   if (focused)
   {
      if (pause_pressed && !old_pause_pressed)
      {
         /* Keep track of hotkey triggered pause to
          * distinguish it from menu triggered pause */
         runloop_st->paused_hotkey = !(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
         command_event(CMD_EVENT_PAUSE_TOGGLE, NULL);
      }
      else if (!old_focus)
         command_event(CMD_EVENT_UNPAUSE, NULL);
   }
   else if (old_focus)
      command_event(CMD_EVENT_PAUSE, NULL);
}

static INLINE bool runloop_is_libretro_running(runloop_state_t* runloop_st, bool menu_pause_libretro)
{
   return ((runloop_is_inited()))
      &&  !(runloop_st->flags & RUNLOOP_FLAG_PAUSED)
      &&  (!menu_pause_libretro
      &&    runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING);
}

/* Which Menu Frame Rate holds this iteration, as the pace fact that
 * names it, or 0 when neither does: the menu is down; netplay is on,
 * whose sessions keep the core's own pacing; or, at 'Content Rate', the
 * core is running behind the menu, which then runs at the content's rate
 * already, or there is no content rate to hold to. */
static unsigned runloop_menu_rate(settings_t *settings,
      runloop_state_t *runloop_st, bool menu_pause_libretro)
{
#ifdef HAVE_MENU
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      return 0;
#ifdef HAVE_NETWORKING
   if (netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL))
      return 0;
#endif
   if (settings->uints.menu_frame_rate != MENU_FRAME_RATE_CONTENT)
      return PACE_FACT_MENU_DISPLAY_RATE;
   if (     runloop_is_libretro_running(runloop_st, menu_pause_libretro)
         || !(video_state_get_ptr()->av_info.timing.fps > 0.0))
      return 0;
   return PACE_FACT_MENU_CONTENT_RATE;
#else
   return 0;
#endif
}

bool runloop_menu_display_rate(void)
{
   settings_t *settings = config_get_ptr();
   return (runloop_menu_rate(settings, &runloop_state,
            settings->bools.menu_pause_libretro)
         & PACE_FACT_MENU_DISPLAY_RATE) != 0;
}

bool runloop_menu_content_rate(void)
{
   settings_t *settings = config_get_ptr();
   return (runloop_menu_rate(settings, &runloop_state,
            settings->bools.menu_pause_libretro)
         & PACE_FACT_MENU_CONTENT_RATE) != 0;
}

#ifdef HAVE_MENU
/* The display's rate as the frame limiter paces to it: the configured
 * one (the original one, under a refresh rate switch) or, with @window,
 * that of the monitor the window is on, where one is known - which on a
 * desktop of several is the one that matters. */
static float runloop_display_hz(video_driver_state_t *video_st,
      settings_t *settings, bool window)
{
   float hz = 0.0f;
   if (window)
      hz = video_driver_get_window_refresh_rate();
   if (!(hz > 0.0f))
      hz = (video_st->video_refresh_rate_original)
         ? video_st->video_refresh_rate_original
         : settings->floats.video_refresh_rate;
   /* A rate of nothing paces nothing; the frame time helpers take
    * 60 Hz for it too */
   return (hz > 0.0f) ? hz : 60.0f;
}

/* Whether the core running behind the menu at 'Display Rate' is due a
 * frame. It runs on the content's own clock - a period a frame, from
 * when it was last due - while the menu runs at the display's, so a
 * 60 fps core keeps its speed under a 240 Hz menu. A frame due within
 * half a display period runs now: the next iteration would be half a
 * period late, and holding to the nearest vblank keeps the cadence even
 * where the display is a whole multiple of the content. */
static bool runloop_menu_core_due(runloop_state_t *runloop_st,
      video_driver_state_t *video_st, settings_t *settings,
      retro_time_t now_us)
{
   float   refresh = runloop_display_hz(video_st, settings, true);
   int64_t period  = runloop_content_frame_time_ns(
         (float)video_st->av_info.timing.fps);
   int64_t now     = (int64_t)now_us * 1000;
   int64_t half    = (refresh > 0.0f)
      ? (int64_t)(500000000.0 / (double)refresh) : 0;

   if (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
      period = (int64_t)((double)period * settings->floats.slowmotion_ratio);

   /* The first frame under the menu, or after a stall of more than a
    * few frames: due now, and the schedule restarts from here rather
    * than catching up. */
   if (     !runloop_st->menu_core_due_ns
         || now - runloop_st->menu_core_due_ns > 4 * period)
      runloop_st->menu_core_due_ns = now;

   if (now + half < runloop_st->menu_core_due_ns)
      return false;
   runloop_st->menu_core_due_ns += period;
   return true;
}

/* The menu's audio writes block only where the menu is held to the
 * content's rate. At 'Display Rate' they never hold the loop: the
 * silence it feeds is measured out by the clock and the core behind
 * it, if running, writes what it makes. Brought back into line every
 * menu iteration, so a setting changed in the menu, or a core started
 * or stopped behind it, takes effect at once; leaving the menu restores
 * the usual state through driver_set_nonblock_state(). */
static void runloop_menu_audio_nonblock(settings_t *settings,
      input_driver_state_t *input_st, audio_driver_state_t *audio_st,
      bool display_rate)
{
   bool want = display_rate
      || !settings->bools.audio_sync
      || (input_st->flags & INP_FLAG_NONBLOCKING);
   bool have = (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_NONBLOCK) != 0;
   if (     want != have
         && (AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
         && audio_st->context_audio_data)
      audio_driver_set_nonblock_state(want);
}
#endif

static retro_atomic_int_t runloop_inited
   = RETRO_ATOMIC_INT_INITIALIZER(0);

void runloop_is_inited_set(void)
{
   retro_atomic_store_release_int(&runloop_inited, 1);
}

void runloop_is_inited_clear(void)
{
   retro_atomic_store_release_int(&runloop_inited, 0);
}

bool runloop_is_inited(void)
{
   return retro_atomic_load_acquire_int(&runloop_inited) != 0;
}

/* The pause / unfocused wait: what it waits for is user input, so
 * where the windowing system offers a waitable event transport the
 * display server blocks on it, with ten milliseconds as the bound
 * rather than the schedule; where it offers none the bound is the
 * sleep it always was. Readiness only - nothing is dispatched here,
 * the next input poll consumes as before. */
#if !(defined(__EMSCRIPTEN__) && !defined(EMSCRIPTEN_ASYNCIFY) && !defined(PROXY_TO_PTHREAD))
static void runloop_idle_wait(void)
{
   if (!video_display_server_idle_wait(10))
      retro_sleep(10);
}
#endif

#ifdef HAVE_REWIND
/* The rewind buffer a load asked for: one full serialize of the core,
 * taken on the frame after the load, before the core runs. */
static VIDEO_NOINLINE void runloop_rewind_init_pending(
      runloop_state_t *runloop_st)
{
   runloop_st->rewind_st.flags &= ~STATE_MGR_REWIND_ST_FLAG_INIT_PENDING;
   command_event(CMD_EVENT_REWIND_INIT, NULL);
}
#endif

static retro_atomic_int_t runloop_savestate_files_gen
   = RETRO_ATOMIC_INT_INITIALIZER(0);

void runloop_savestate_files_changed(void)
{
   retro_atomic_fetch_add_int(&runloop_savestate_files_gen, 1);
}

/* The last date looked up. The State Slot row asks for its date every
 * frame the menu draws it, and the answer only changes when a state
 * file does, so the stat and the formatting are done once per change
 * of file, slot, content or date style. */
static struct runloop_slot_date_cache
{
   uint32_t name_hash;
   uint32_t style_key;
   int      files_gen;
   int      slot;
   uint8_t  len;
   bool     valid;
   char     text[71];
} runloop_slot_date_cache;

/* Every slot's modification time from the last walk of the state
 * folder, kept until a state is written or deleted (files_gen), the
 * content's state name changes or more slots are wanted than were
 * walked. Reopening the slot dropdown, or a slot hotkey after it was
 * open, reads the disk again only when something there changed. */
static struct runloop_slot_mtime_table
{
   int64_t  mtimes[SAVESTATE_SLOT_COUNT_MAX + 1];
   /* Bit slot + 1: the slot's thumbnail was there at the walk */
   uint8_t  png_bits[(SAVESTATE_SLOT_COUNT_MAX + 1 + 7) / 8];
   size_t   found;
   uint32_t name_hash;
   int      files_gen;
   int      count;
} runloop_slot_mtime_table;

static uint32_t runloop_savestate_name_hash(const char *name_savestate)
{
   uint32_t name_hash = 5381;
   const char *c;
   for (c = name_savestate; c && *c; c++)
      name_hash = name_hash * 33 + (uint8_t)*c;
   return name_hash;
}

static bool runloop_slot_mtime_table_valid(
      const struct runloop_slot_mtime_table *table,
      int files_gen, uint32_t name_hash, int count)
{
   return     table->count     >= count
           && table->count     >  0
           && table->files_gen == files_gen
           && table->name_hash == name_hash;
}

const int64_t *runloop_state_slot_mtimes(const char *name_savestate,
      int count, size_t *found)
{
   struct runloop_slot_mtime_table *table = &runloop_slot_mtime_table;
   /* Read before the walk: a state finished during it moves the
    * counter on, and the next call walks again */
   int files_gen      = retro_atomic_load_acquire_int(
         &runloop_savestate_files_gen);
   uint32_t name_hash = runloop_savestate_name_hash(name_savestate);

   if (count > SAVESTATE_SLOT_COUNT_MAX)
      count = SAVESTATE_SLOT_COUNT_MAX;
   if (!runloop_slot_mtime_table_valid(table, files_gen, name_hash, count))
   {
      table->found     = command_event_savestate_slot_mtimes(
            name_savestate, table->mtimes, table->png_bits, count);
      table->count     = count;
      table->files_gen = files_gen;
      table->name_hash = name_hash;
   }
   if (found)
      *found = table->found;
   return table->mtimes;
}

bool runloop_state_slot_thumbnail_known(const char *name_savestate,
      int state_slot, bool *present)
{
   const struct runloop_slot_mtime_table *table = &runloop_slot_mtime_table;
   int files_gen = retro_atomic_load_acquire_int(
         &runloop_savestate_files_gen);

   if (     state_slot < -1
         || !runloop_slot_mtime_table_valid(table, files_gen,
               runloop_savestate_name_hash(name_savestate), state_slot + 1))
      return false;
   *present = (table->png_bits[(state_slot + 1) >> 3]
         >> ((state_slot + 1) & 7)) & 1;
   return true;
}

/* Writes ": <date>", @path's modification time in the menu's
 * date/time style, at @s; nothing (and 0) when there is no file or no
 * room. A time-only style still gets the date, which is what tells
 * slots apart. */
size_t runloop_state_path_append_date(char *s, size_t len,
      const char *path, const settings_t *settings)
{
   int64_t mtime;
   if (len < 4 || !path_get_mtime(path, &mtime))
      return 0;
   return runloop_state_mtime_append_date(s, len, mtime, settings);
}

/* runloop_state_path_append_date() for a time already read */
size_t runloop_state_mtime_append_date(char *s, size_t len,
      int64_t mtime, const settings_t *settings)
{
   struct tm tm_;
   time_t t;
   size_t _len;

   if (len < 4)
      return 0;

   t = (time_t)mtime;
   if (!rtime_localtime(&t, &tm_))
      return 0;

#ifdef HAVE_MENU
   {
      unsigned style = settings->uints.menu_timedate_style;
      switch (style)
      {
         case MENU_TIMEDATE_STYLE_HMS:
            style = MENU_TIMEDATE_STYLE_YMD_HMS;
            break;
         case MENU_TIMEDATE_STYLE_HM:
            style = MENU_TIMEDATE_STYLE_YMD_HM;
            break;
         case MENU_TIMEDATE_STYLE_HMS_AMPM:
            style = MENU_TIMEDATE_STYLE_YMD_HMS_AMPM;
            break;
         case MENU_TIMEDATE_STYLE_HM_AMPM:
            style = MENU_TIMEDATE_STYLE_YMD_HM_AMPM;
            break;
         default:
            break;
      }
      /* Formatted where it is wanted: no staging buffer */
      _len = menu_timedate_format(s + 2, len - 2,
            style, settings->uints.menu_timedate_date_separator, &tm_);
   }
#else
   (void)settings;
   _len = strftime(s + 2, len - 2, "%Y-%m-%d %H:%M:%S", &tm_);
#endif

   if (!_len || _len + 2 >= len)
   {
      *s = '\0';
      return 0;
   }
   s[0] = ':';
   s[1] = ' ';
   return _len + 2;
}

/* Appends ": <date>" holding the slot's save state modification time;
 * appends nothing for an empty slot. Kept: see the cache above. */
VIDEO_NOINLINE size_t runloop_state_slot_append_date(
      char *s, size_t len, const char *name_savestate, int state_slot,
      const settings_t *settings)
{
   struct runloop_slot_date_cache *cache = &runloop_slot_date_cache;
   char path[PATH_MAX_LENGTH];
   int files_gen      = retro_atomic_load_acquire_int(
         &runloop_savestate_files_gen);
   uint32_t name_hash = runloop_savestate_name_hash(name_savestate);
   uint32_t style_key = 0;

#ifdef HAVE_MENU
   style_key = settings->uints.menu_timedate_style
      | (settings->uints.menu_timedate_date_separator << 16);
#endif

   if (     !cache->valid
         || cache->files_gen != files_gen
         || cache->slot      != state_slot
         || cache->name_hash != name_hash
         || cache->style_key != style_key)
   {
      cache->valid     = true;
      cache->files_gen = files_gen;
      cache->slot      = state_slot;
      cache->name_hash = name_hash;
      cache->style_key = style_key;
      cache->text[0]   = '\0';
      /* A slot the last folder walk covered still has that time: no
       * path and no stat */
      if (     state_slot >= -1
            && runloop_slot_mtime_table_valid(&runloop_slot_mtime_table,
               files_gen, name_hash, state_slot + 1))
      {
         int64_t mtime = runloop_slot_mtime_table.mtimes[state_slot + 1];
         cache->len    = (uint8_t)(mtime
            ? runloop_state_mtime_append_date(cache->text,
               sizeof(cache->text), mtime, settings)
            : 0);
      }
      else
         cache->len    = (uint8_t)(runloop_savestate_name_slot_path(
                  path, sizeof(path), name_savestate, state_slot)
            ? runloop_state_path_append_date(cache->text,
                  sizeof(cache->text), path, settings)
            : 0);
   }

   if (!cache->len || len <= cache->len)
      return 0;
   memcpy(s, cache->text, cache->len + 1);
   return cache->len;
}

static enum runloop_state_enum runloop_check_state(
      input_driver_state_t *input_st,
      audio_driver_state_t *audio_st,
      video_driver_state_t *video_st,
      uico_driver_state_t   *uico_st,
      bool err_on_init,
      settings_t *settings,
      retro_time_t current_time,
      bool netplay_allow_pause,
      bool netplay_allow_timeskip)
{
   input_bits_t current_bits;
#ifdef HAVE_MENU
#endif
   gfx_display_t            *p_disp    = disp_get_ptr();
   runloop_state_t *runloop_st         = &runloop_state;
   static bool old_focus               = true;
   struct retro_callbacks *cbs         = &runloop_st->retro_ctx;
   bool is_focused                     = false;
   bool is_alive                       = false;
   uint64_t frame_count                = 0;
   bool focused                        = true;
   /* Snapshot of the output size. The video thread sets it through
    * video_driver_set_output_dims() while this function runs, so it
    * is re-read before the menu/widgets pass further down. */
   unsigned output_dims                = 0;
   bool rarch_is_initialized           = !!runloop_is_inited();
   bool runloop_paused                 = !!(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
   bool pause_nonactive                = settings->bools.pause_nonactive;
   bool menu_pause_libretro            = settings->bools.menu_pause_libretro;
#ifdef HAVE_MENU
   struct menu_state *menu_st          = menu_state_get_ptr();
   menu_handle_t *menu                 = menu_st->driver_data;
   bool menu_driver_binding_state      = !!(menu_st->flags & MENU_ST_FLAG_IS_BINDING);
   bool menu_was_alive                 = !!(menu_st->flags & MENU_ST_FLAG_ALIVE);
   bool display_kb                     = menu_input_dialog_get_display_kb();
#endif
#if defined(HAVE_GFX_WIDGETS)
   dispgfx_widget_t *p_dispwidget      = dispwidget_get_ptr();
   bool widgets_active                 = p_dispwidget->active;
#endif
#ifdef HAVE_CHEEVOS
   static bool old_hardcore_active     = false;
   bool cheevos_hardcore_active        = false;
#endif

#if defined(HAVE_TRANSLATE) && defined(HAVE_GFX_WIDGETS)
   if (gfx_widgets_ai_service_overlay_get_state() == 3)
   {
      command_event(CMD_EVENT_PAUSE, NULL);
      gfx_widgets_ai_service_overlay_set_state(1);
   }
#endif

#ifdef HAVE_LIBNX
   /* Should be called once per frame */
   if (!appletMainLoop())
      return RUNLOOP_STATE_QUIT;
#endif

#ifdef _3DS
   /* Should be called once per frame */
   if (!aptMainLoop())
      return RUNLOOP_STATE_QUIT;
#endif

   BIT256_CLEAR_ALL_PTR(&current_bits);

   input_st->flags    &= ~(INP_FLAG_BLOCK_LIBRETRO_INPUT
                         | INP_FLAG_BLOCK_HOTKEY);

   if (input_st->flags & INP_FLAG_KB_MAPPING_BLOCKED)
      input_st->flags |= INP_FLAG_BLOCK_HOTKEY;

   input_driver_collect_system_input(input_st, settings, &current_bits);

#ifdef HAVE_MENU
   /* (The menu's controller combination has pressed the menu toggle by
    * now, if it is set and held: input_combos_frame().) */

   /* What was down when the menu opened or closed, a bind or a text
    * entry ended or the mouse clicked is held back, each control until
    * it is let go (input_driver_hold_held_input()). While it is, the
    * pause is kept as it was. */
   if (input_driver_hold_bits(&current_bits))
   {
      if (      runloop_paused
            && !runloop_st->paused_hotkey
            &&  menu_pause_libretro)
         BIT256_SET(current_bits, RARCH_PAUSE_TOGGLE);
      else if (runloop_st->paused_hotkey)
      {
         /* Restore pause if pause is triggered with both hotkey and menu,
          * and restore cached video frame to continue properly to
          * paused state from non-paused menu */
         if (menu_pause_libretro)
            command_event(CMD_EVENT_PAUSE, NULL);
         else
            video_driver_cached_frame();
      }
   }
#endif

   /* Pump this thread's own window queue every iteration, threaded
    * video included. With threaded video the RetroArch window lives on
    * the video thread and pumps itself from the driver's alive(), but
    * the companion windows are created here, and PeekMessage(NULL)
    * only ever returns the calling thread's messages, so this is the
    * only pump they have: gated off, they went "Not Responding" the
    * moment threaded video was on. Under non-threaded video the main
    * window's messages are on this queue too and win32_check_window()
    * also pumps them; whichever runs first dispatches, nothing is seen
    * twice. Cocoa's process_events is a no-op. */
   {
      const ui_application_t *application = uico_st->drv
         ? uico_st->drv->application
         : NULL;
      if (application)
         application->process_events();
   }

   frame_count = video_st->frame_count;
   /* current_video and data have independent lifetimes: driver_uninit()
    * clears data while leaving the vtable pointer installed, and only
    * retroarch_deinit_drivers() clears current_video.  Every alive()
    * implementation dereferences its argument, so the handle has to be
    * checked as well as the vtable. */
   is_alive    = (video_st->current_video && video_st->data)
      ? video_st->current_video->alive(video_st->data)
      : true;
   is_focused  = VIDEO_HAS_FOCUS(video_st);

   /* command_event_reinit() declines or defers these; each ends in a
    * reinit of its own */
   if (     video_driver_hdr_main_poll()
         && !runloop_is_content_switching()
         && !recording_gpu_reinit_pending())
   {
      int reinit_flags = DRIVER_VIDEO_AND_INPUT_MASK;
      command_event(CMD_EVENT_REINIT, &reinit_flags);
   }

#ifdef HAVE_MENU
   if (menu_driver_binding_state)
      BIT256_CLEAR_ALL(current_bits);
#endif

   /* Automatic mouse grab on focus */
   if (     settings->bools.input_auto_mouse_grab
         && (is_focused)
         && (is_focused != (((runloop_st->flags & RUNLOOP_FLAG_FOCUSED)) > 0)))
      input_pointer_capture_hold(INPUT_CAPTURE_AUTO_FOCUS);

   if (is_focused)
      runloop_st->flags |=  RUNLOOP_FLAG_FOCUSED;
   else
      runloop_st->flags &= ~RUNLOOP_FLAG_FOCUSED;

   /* One read of the output size, shared by the overlay and
    * FULL aspect checks below. */
   output_dims = video_driver_get_output_dims();

#ifdef HAVE_OVERLAY
   if (settings->bools.input_overlay_enable)
   {
      static unsigned last_dims                      = 0;
      bool check_next_rotation                       = true;
      bool input_overlay_hide_when_gamepad_connected = settings->bools.input_overlay_hide_when_gamepad_connected;
      bool input_overlay_auto_rotate                 = settings->bools.input_overlay_auto_rotate;

      /* Check whether overlay should be hidden
       * when a gamepad is connected */
      if (input_overlay_hide_when_gamepad_connected)
      {
         static bool last_controller_connected = false;
         bool controller_connected             = (input_config_get_device_name(0) != NULL);

         /* When pointer input is enabled, soft-hide instead of
          * unloading so mouse/lightgun input remains functional.
          * Level-triggered: enforce flag state every frame. */
         if (   settings->bools.input_overlay_pointer_enable
             && input_st->overlay_ptr)
         {
            if (controller_connected)
               input_st->overlay_ptr->flags |=  INPUT_OVERLAY_GAMEPAD_HIDDEN;
            else
               input_st->overlay_ptr->flags &= ~INPUT_OVERLAY_GAMEPAD_HIDDEN;
         }
         else if (controller_connected != last_controller_connected)
         {
            if (controller_connected)
               input_overlay_unload();
            else
               input_overlay_init();
         }

         last_controller_connected = controller_connected;
      }

#if defined(ANDROID)
      /* Hide the on-screen overlay while a stylus is in use, and bring
       * it back once the pen has been idle for a moment (the window is
       * android_input.c's). The overlay is hidden, not unloaded:
       * unloading and reloading a pack is file and texture work, and a
       * pen leaving and returning would trigger it over and over while
       * a core runs. While hidden it takes no touches and answers no
       * pointer queries (INPUT_OVERLAY_STYLUS_HIDDEN), so the pen
       * reaches the core through the input driver whether or not the
       * overlay is set up as a pointing device.
       * Level-triggered, like the gamepad soft-hide above: the overlay
       * can be replaced at any time, so the flag is set on whichever
       * one is current this frame. */
      if (input_st->overlay_ptr)
      {
         if (     settings->bools.input_stylus_enable
               && settings->bools.input_stylus_hide_overlay
               && android_input_stylus_recently_active())
            input_st->overlay_ptr->flags |=  INPUT_OVERLAY_STYLUS_HIDDEN;
         else
            input_st->overlay_ptr->flags &= ~INPUT_OVERLAY_STYLUS_HIDDEN;
      }
#endif

      /* Check next overlay hotkey */
      HOTKEY_CHECK(RARCH_OVERLAY_NEXT, CMD_EVENT_OVERLAY_NEXT, true, &check_next_rotation);

      /* Check whether video aspect has changed */
      if (output_dims != last_dims)
      {
         /* Update scaling/offset factors */
         command_event(CMD_EVENT_OVERLAY_SET_SCALE_FACTOR, NULL);

         /* Check overlay rotation, if required */
         if (input_overlay_auto_rotate)
            input_overlay_auto_rotate_(output_dims,
                  settings->bools.input_overlay_enable,
                  input_st->overlay_ptr);

         last_dims = output_dims;
      }

      /* Check OSK hotkey */
      HOTKEY_CHECK(RARCH_OSK, CMD_EVENT_OSK_TOGGLE, true, NULL);
   }
#endif

   /*
    * If the Aspect Ratio is FULL then update the aspect ratio to the
    * current output size (the full window).
    *
    * This keeps its own last_dims rather than sharing the overlay
    * block's: the two checks are gated independently, so a shared
    * value updated by one would hide a size change from the other.
    *
    * It is polled here rather than driven from
    * video_driver_set_output_dims() because that is called from the
    * video thread under threaded video, while
    * video_driver_set_aspect_ratio() issues blocking driver pokes
    * through the thread wrapper.
    */
   if (settings->uints.video_aspect_ratio_idx == ASPECT_RATIO_FULL)
   {
      static unsigned last_dims                      = 0;

      /* Check whether video aspect has changed */
      if (output_dims != last_dims)
      {
         /* Update set aspect ratio so the full matches the current video width & height */
         command_event(CMD_EVENT_VIDEO_SET_ASPECT_RATIO, NULL);

         last_dims = output_dims;
      }
   }

   /* Check reset hotkey */
   if (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
   {
      static bool reset_key     = false;
      static bool old_reset_key = false;
      bool trig_reset_key;

      reset_key                 = BIT256_GET(current_bits, RARCH_RESET);
      trig_reset_key            = reset_key && !old_reset_key;
      old_reset_key             = reset_key;

      /* Check double press if enabled */
      if (     trig_reset_key
            && settings->bools.confirm_reset)
      {
         static retro_time_t reset_key_time   = 0;
         retro_time_t cur_time                = current_time;
         trig_reset_key                       = (cur_time - reset_key_time < QUIT_DELAY_USEC);
         reset_key_time                       = cur_time;

         if (!trig_reset_key)
         {
            const char *_msg = msg_hash_to_str(MSG_PRESS_AGAIN_TO_RESET);
            float target_hz  = 0.0;

            runloop_environment_cb(
                  RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE, &target_hz);

            runloop_msg_queue_push(_msg, strlen(_msg), 1, QUIT_DELAY_USEC * target_hz / 1000000,
                  true, NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         }
      }

      if (trig_reset_key)
         command_event(CMD_EVENT_RESET, NULL);
   }

   /* Check close content hotkey */
   if (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING)
   {
      static bool close_key     = false;
      static bool old_close_key = false;
      bool trig_close_key;

      close_key                 = BIT256_GET(current_bits, RARCH_CLOSE_CONTENT_KEY);
      trig_close_key            = close_key && !old_close_key;
      old_close_key             = close_key;

      /* Check double press if enabled */
      if (     trig_close_key
            && settings->bools.confirm_close)
      {
         static retro_time_t close_key_time   = 0;
         retro_time_t cur_time                = current_time;
         trig_close_key                       = (cur_time - close_key_time < QUIT_DELAY_USEC);
         close_key_time                       = cur_time;

         if (!trig_close_key)
         {
            const char *_msg = msg_hash_to_str(MSG_PRESS_AGAIN_TO_CLOSE_CONTENT);
            float target_hz  = 0.0;

            runloop_environment_cb(
                  RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE, &target_hz);

            runloop_msg_queue_push(_msg, strlen(_msg), 1, QUIT_DELAY_USEC * target_hz / 1000000,
                  true, NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         }
      }

      if (trig_close_key)
         command_event(CMD_EVENT_CLOSE_CONTENT, NULL);
   }

   /* Quit has passed the per-control hold above. A controller button
    * still waiting for release must not suppress a new quit key. */
   {
      static bool quit_key       = false;
      static bool old_quit_key   = false;
      static bool runloop_exec   = false;
      bool trig_quit_key;

      quit_key                 = BIT256_GET(current_bits, RARCH_QUIT_KEY);
      trig_quit_key            = quit_key && !old_quit_key;

      /* The quit controller combination presses the quit hotkey, when
       * it is set and held (input_combos_frame()): like the key, it
       * counts on the frame it is first down, or one press would also
       * be the second press that 'confirm_quit' asks for. */
      old_quit_key             = quit_key;

      /* Check double press if enabled */
      if (     trig_quit_key
            && settings->bools.confirm_quit)
      {
         static retro_time_t quit_key_time   = 0;
         retro_time_t cur_time               = current_time;
         trig_quit_key                       = (cur_time - quit_key_time < QUIT_DELAY_USEC);
         quit_key_time                       = cur_time;

         if (!trig_quit_key)
         {
            const char *_msg = msg_hash_to_str(MSG_PRESS_AGAIN_TO_QUIT);
            float target_hz  = 0.0;

            runloop_environment_cb(
                  RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE, &target_hz);

            runloop_msg_queue_push(_msg, strlen(_msg), 1, QUIT_DELAY_USEC * target_hz / 1000000,
                  true, NULL, MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         }
      }

      if (RUNLOOP_TIME_TO_EXIT(trig_quit_key))
      {
         bool quit_runloop           = false;
#ifdef HAVE_SCREENSHOTS
         unsigned runloop_max_frames = runloop_st->max_frames;

         if (     (runloop_max_frames != 0)
               && (frame_count >= runloop_max_frames)
               && (runloop_st->flags & RUNLOOP_FLAG_MAX_FRAMES_SCREENSHOT))
         {
            const char *screenshot_path = NULL;
            bool fullpath               = false;

            if (!*runloop_st->max_frames_screenshot_path)
               screenshot_path          = path_get(RARCH_PATH_BASENAME);
            else
            {
               fullpath                 = true;
               screenshot_path          = runloop_st->max_frames_screenshot_path;
            }

            RARCH_LOG("[Screenshot] Taking a screenshot before exiting...\n");

            /* Take a screenshot before we exit. */
            if (!take_screenshot(settings->paths.directory_screenshot,
                     screenshot_path,
                     false,
                     video_driver_cached_frame_is_hw_render(),
                     fullpath,
                     false))
            {
               RARCH_ERR("[Screenshot] Could not take a screenshot before exiting.\n");
            }
         }
#endif

         if (runloop_exec)
            runloop_exec = false;

         if (runloop_st->flags & RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED)
         {
            bool load_dummy_core = false;

            runloop_st->flags   &= ~RUNLOOP_FLAG_CORE_SHUTDOWN_INITIATED;

            /* Check whether dummy core should be loaded
             * instead of exiting RetroArch completely
             * (aborts shutdown if invoked) */
            if (settings->bools.load_dummy_on_core_shutdown)
            {
               load_dummy_core    = true;
               runloop_st->flags &= ~RUNLOOP_FLAG_SHUTDOWN_INITIATED;
            }

            /* Unload current core, and load dummy if
             * required */
            if (!command_event(CMD_EVENT_UNLOAD_CORE, &load_dummy_core))
            {
               runloop_st->flags |= RUNLOOP_FLAG_SHUTDOWN_INITIATED;
               quit_runloop       = true;
            }

            if (!load_dummy_core)
               quit_runloop = true;
         }
         else
            quit_runloop                 = true;

         runloop_st->flags              &= ~RUNLOOP_FLAG_CORE_RUNNING;

         if (quit_runloop)
         {
            old_quit_key                 = quit_key;
            return RUNLOOP_STATE_QUIT;
         }
      }
   }

#ifdef HAVE_MENU
   /* Check menu hotkey */
   {
      static bool old_pressed = false;
      bool pressed            = BIT256_GET(current_bits, RARCH_MENU_TOGGLE)
         && memcmp(settings->arrays.menu_driver, "null", 5) != 0;
      bool core_type_is_dummy = runloop_st->current_core_type == CORE_TYPE_DUMMY;

      if (pressed && !old_pressed)
      {
         bool core_is_running    = runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING;

         if (menu_st->flags & MENU_ST_FLAG_ALIVE)
         {
            if (!menu_driver_dismiss_fullscreen() && rarch_is_initialized
                  && !core_type_is_dummy && core_is_running)
               retroarch_menu_running_finished(false);
         }
         else
            retroarch_menu_running();
      }
      /* Initial menu toggle on startup; a stream being received has the
       * screen instead, and the menu comes back when it ends */
      else if (core_type_is_dummy && !(menu_st->flags & MENU_ST_FLAG_ALIVE)
#ifdef HAVE_PYROWAVE
            && !record_pyrowave_receiver_active()
#endif
            )
         retroarch_menu_running();

      old_pressed             = pressed;
   }
#endif

#if defined(HAVE_MENU) || defined(HAVE_GFX_WIDGETS)
   /* The menu lays out at its window's size: one eye's for per-eye UI */
   output_dims = video_driver_get_ui_layer_dims(VIDEO_WINDOW_UI_MENU);

   gfx_animation_update(
         current_time,
         settings->bools.menu_timedate_enable,
         settings->floats.menu_ticker_speed,
         output_dims);

#if defined(HAVE_GFX_WIDGETS)
   if (widgets_active)
   {
      bool rarch_force_fullscreen = ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags) &
         VIDEO_FLAG_FORCE_FULLSCREEN) ? true : false;
      bool video_is_fullscreen    = settings->bools.video_fullscreen
                                 || rarch_force_fullscreen;

#ifdef HAVE_THREADS
      /* Under the threaded video wrapper the worker lays out,
       * animates and iterates the widgets (gfx_widgets_worker_step());
       * what that asks of this thread is done here - and so are the
       * badge loads the achievement widgets ask for from over there */
      if (retro_atomic_load_relaxed_int(&p_dispwidget->worker))
      {
#ifdef HAVE_CHEEVOS
         rcheevos_badge_cache_service();
#endif
         gfx_widgets_iterate_main();
      }
      else
#endif
         gfx_widgets_iterate(
               p_disp,
               settings,
               video_driver_get_ui_layer_dims(
                  VIDEO_WINDOW_UI_NOTIFICATIONS),
               video_is_fullscreen,
               settings->paths.directory_assets,
               settings->paths.path_font,
               VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st));
   }
#ifdef HAVE_THREADS
   /* A teardown handed off when they went, and an init put off by it */
   else if (gfx_widgets_poll_teardown())
      command_event(CMD_EVENT_OSD_NOTIFICATION_TOGGLE, NULL);
#endif
   /* The camera picture is fed here, the widget only draws it */
   gfx_widget_camera_pip_update(widgets_active);
#endif

#ifdef HAVE_MENU
#ifdef HAVE_CONFIGFILE
   /* A staged launch may close the menu before the request runs.
    * Replacing the config can recreate the menu driver, so do it
    * before taking menu pointers. */
   if (     !(menu_st->flags & MENU_ST_FLAG_ALIVE)
         && (menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE)
         && !runloop_st->content_switching
         && !task_content_load_pending())
   {
      bool config_save_on_exit = settings->bools.config_save_on_exit;
      menu_st->flags          &= ~MENU_ST_FLAG_PENDING_CONFIG_REPLACE;
      config_replace(config_save_on_exit, menu_st->pending_config_path);
      return RUNLOOP_STATE_POLLED_AND_CONTINUE;
   }
#endif

   /* With the menu closed too: the desktop companion shows these rows */
   menu_setting_video_screens_shown();
   if (menu_st->flags & MENU_ST_FLAG_ALIVE)
   {
      enum menu_action action;
      /* last frame's buttons and hotkeys: only the words are kept */
      static uint32_t menu_old_bits[ARRAY_SIZE(current_bits.data)];
      /* the time of the poll whose bits arrive next frame */
      static retro_time_t input_poll_time_us;
      bool focused                  = false;
      /* only its words are filled: menu_event() reads no more */
      input_bits_t trigger_input;
      unsigned screensaver_timeout  = settings->uints.menu_screensaver_timeout;

      /* Get current time */
      menu_st->current_time_us      = current_time;
      /* 'current_bits' was collected from the previous poll. On the
       * first menu frame that poll was taken outside the menu, so
       * the current time stands in for it. */
      if (!menu_was_alive)
         input_poll_time_us         = current_time;
      menu_st->input_time_us        = input_poll_time_us;
      input_poll_time_us            = current_time;

      input_driver_poll_between_frames(cbs->poll_cb);

      /* What is newly down, and this frame kept as the next one's
       * last, in one pass. Recorded here, not at the end of the
       * block: several pending-action paths below (config replace,
       * quick menu, startup page, close content) return early, which
       * would otherwise leave 'menu_old_bits' a stale baseline and a
       * still-held button re-reported as a fresh press next frame */
      {
         unsigned w;
         for (w = 0; w < ARRAY_SIZE(menu_old_bits); w++)
         {
            uint32_t cur              = current_bits.data[w];
            trigger_input.data[w]     = cur & ~menu_old_bits[w];
            menu_old_bits[w]          = cur;
         }
      }

      action                    = (enum menu_action)menu_event(
            settings,
            &current_bits, &trigger_input, display_kb);
#ifdef HAVE_NETWORKING
      if (!netplay_allow_pause)
         focused = true;
      else
#endif
      {
         if (pause_nonactive)
            focused = is_focused || video_driver_headset_focused();
         else
            focused = true;
      }

      /* Check whether menu screensaver should be enabled */
      if (     (screensaver_timeout > 0)
            && (menu_st->flags   & MENU_ST_FLAG_SCREENSAVER_SUPPORTED)
            && (!(menu_st->flags & MENU_ST_FLAG_SCREENSAVER_ACTIVE))
            && ((menu_st->current_time_us - menu_st->input_last_time_us)
             > ((retro_time_t)screensaver_timeout * 1000000)))
      {
         menu_st->flags |= MENU_ST_FLAG_SCREENSAVER_ACTIVE;
         if (menu_st->driver_ctx->environ_cb)
            menu_st->driver_ctx->environ_cb(MENU_ENVIRON_ENABLE_SCREENSAVER,
                     NULL, menu_st->userdata);
      }

      /* Iterate the menu driver for one frame. */

      /* A paused core asks for the views status only when it runs, so a
       * change (Stereo Mode, a headset) may show or hide its options. */
      if (     video_driver_views_status_changed()
            && retroarch_ctl(RARCH_CTL_CORE_OPTION_UPDATE_DISPLAY, NULL))
         menu_st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                         | MENU_ST_FLAG_PREVENT_POPULATE;

#ifdef HAVE_CONFIGFILE
      /* config_replace() may free and recreate the menu driver, so it
       * never runs from within menu iteration. A content load in
       * flight owns the session until it is through. */
      if (     (menu_st->flags & MENU_ST_FLAG_PENDING_CONFIG_REPLACE)
            && !runloop_st->content_switching
            && !task_content_load_pending())
      {
         bool config_save_on_exit = settings->bools.config_save_on_exit;
         menu_st->flags          &= ~MENU_ST_FLAG_PENDING_CONFIG_REPLACE;
         config_replace(config_save_on_exit, menu_st->pending_config_path);
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }
#endif

      /* If the user had requested that the Quick Menu
       * be spawned during the previous frame, do this now
       * and exit the function to go to the next frame. */
      if (menu_st->flags & MENU_ST_FLAG_PENDING_QUICK_MENU)
      {
         /* We are going to push a new menu; ensure
          * that the current one is cached for animation
          * purposes */
         if (menu_st->driver_ctx && menu_st->driver_ctx->list_cache)
            menu_st->driver_ctx->list_cache(menu_st->userdata,
                  MENU_LIST_PLAIN, MENU_ACTION_NOOP);

         p_disp->flags |= GFX_DISP_FLAG_MSG_FORCE;

         generic_action_ok_displaylist_push("", NULL,
               "", 0, 0, 0, ACTION_OK_DL_CONTENT_SETTINGS);

         menu_st->selection_ptr  = 0;
         menu_st->flags         &= ~MENU_ST_FLAG_PENDING_QUICK_MENU;
         menu_st->flags         &= ~MENU_ST_FLAG_PENDING_STARTUP_PAGE;
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }
      /* Navigate to initial startup page */
      else if (menu_st->flags & MENU_ST_FLAG_PENDING_STARTUP_PAGE)
      {
         unsigned startup_page = settings->uints.menu_startup_page;

         switch (startup_page)
         {
            default:
            case MENU_STARTUP_PAGE_MAIN_MENU:
               break;
            case MENU_STARTUP_PAGE_HISTORY:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_HISTORY_TAB),
                     NULL,
                     msg_hash_to_str(MENU_ENUM_LABEL_LOAD_CONTENT_HISTORY),
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_GENERIC);
               break;
            case MENU_STARTUP_PAGE_FAVORITES:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES_TAB),
                     NULL,
                     MENU_ENUM_LABEL_FAVORITES_TAB_STR,
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_FAVORITES_LIST);
               break;
            case MENU_STARTUP_PAGE_CONTENTLESS_CORES:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CONTENTLESS_CORES_TAB),
                     NULL,
                     MENU_ENUM_LABEL_GOTO_CONTENTLESS_CORES_STR,
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_CONTENTLESS_CORES_LIST);
               break;
            case MENU_STARTUP_PAGE_EXPLORE:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_EXPLORE_TAB),
                     NULL,
                     MENU_ENUM_LABEL_GOTO_EXPLORE_STR,
                     MENU_EXPLORE_TAB,
                     0, 0, ACTION_OK_DL_EXPLORE_LIST);
               break;
            case MENU_STARTUP_PAGE_PLAYLISTS:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_PLAYLISTS_TAB),
                     NULL,
                     MENU_ENUM_LABEL_PLAYLISTS_TAB_STR,
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_CONTENT_COLLECTION_LIST);
               break;
            case MENU_STARTUP_PAGE_LOAD_CONTENT:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_LOAD_CONTENT_LIST),
                     NULL,
                     msg_hash_to_str(MENU_ENUM_LABEL_LOAD_CONTENT_LIST),
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_GENERIC);
               break;
            case MENU_STARTUP_PAGE_START_DIRECTORY:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FAVORITES),
                     settings->paths.directory_menu_content,
                     MENU_ENUM_LABEL_FAVORITES_STR,
                     MENU_SETTING_ACTION_FAVORITES_DIR,
                     0, 0, ACTION_OK_DL_CONTENT_LIST);
               break;
            case MENU_STARTUP_PAGE_DOWNLOADS:
               generic_action_ok_displaylist_push(
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DOWNLOADED_FILE_DETECT_CORE_LIST),
                     settings->paths.directory_core_assets,
                     MENU_ENUM_LABEL_DOWNLOADED_FILE_DETECT_CORE_LIST_STR,
                     MENU_SETTING_ACTION,
                     0, 0, ACTION_OK_DL_CONTENT_LIST);
               break;
         }

         if (startup_page != MENU_STARTUP_PAGE_MAIN_MENU)
         {
            menu_displaylist_info_t info;

            menu_displaylist_info_init(&info);

            info.flags |= MD_FLAG_NEED_PUSH;

            menu_displaylist_process(&info);
            menu_displaylist_info_free(&info);
         }

         menu_st->flags &= ~MENU_ST_FLAG_PENDING_STARTUP_PAGE;
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }
      else if (   ((menu_st->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT)
               || (menu_st->flags & MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH))
               && !runloop_st->content_switching)
      {
         menu_list_t *menu_list    = menu_st->entries.list;
         menu_rows_t *menu_stack   = menu_list ? MENU_LIST_GET(menu_list, (unsigned)0) : NULL;
         const char *deferred_path = menu ? menu->deferred_path : NULL;
         const char *flush_target  = MENU_ENUM_LABEL_MAIN_MENU_STR;
         size_t stack_offset       = 1;
         unsigned i                = 0;
         bool reset_navigation     = true;

         /* Loop backwards through the menu stack to
          * find a known reference point */
         for (; menu_stack && (menu_stack->size >= stack_offset);
                stack_offset++)
         {
            const char *parent_label = menu_stack->list[
               menu_stack->size - stack_offset].label;

            if (!parent_label || !*parent_label)
               continue;

            /* If core was launched via a playlist or Explore, flush
             * to playlist entry menu */
            if (     (  string_is_equal(parent_label, MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR)
                     || string_is_equal(parent_label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
                  && deferred_path && *deferred_path
               )
            {
               if (string_is_equal(parent_label, MENU_ENUM_LABEL_EXPLORE_TAB_STR))
                  flush_target = MENU_ENUM_LABEL_EXPLORE_TAB_STR;
               else
                  flush_target = MENU_ENUM_LABEL_DEFERRED_RPL_ENTRY_ACTIONS_STR;
               break;
            }
            /* If core was launched via 'Contentless Cores' menu,
             * flush to 'Contentless Cores' menu */
            else if (   string_is_equal(parent_label,
                           MENU_ENUM_LABEL_CONTENTLESS_CORES_TAB_STR)
                     || string_is_equal(parent_label,
                           MENU_ENUM_LABEL_DEFERRED_CONTENTLESS_CORES_LIST_STR))
            {
               flush_target     = parent_label;
               reset_navigation = false;
               break;
            }
         }

         if (     (menu_st->flags & MENU_ST_FLAG_PENDING_CLOSE_CONTENT)
               || !(menu_st->flags & MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH))
            command_event(CMD_EVENT_UNLOAD_CORE, NULL);

         menu_entries_flush_stack(flush_target, 0);
         /* An annoyance - some menu drivers (Ozone...) set
          * MENU_ST_FLAG_PREVENT_POPULATE in awkward
          * places, which can cause breakage here when flushing
          * the menu stack. We therefore have to unset
          * MENU_ST_FLAG_PREVENT_POPULATE */
         menu_st->flags &= ~MENU_ST_FLAG_PREVENT_POPULATE;

         /* Single-click playlist return */
         if (settings->bools.input_menu_singleclick_playlists && reset_navigation)
         {
            size_t new_selection = menu_st->selection_ptr;
            menu_entries_pop_stack(&new_selection, 0, 0);
            menu_st->selection_ptr = new_selection;
            reset_navigation = false;
         }

         /* Ozone requires thumbnail refreshing */
         if (menu_st->driver_ctx && menu_st->driver_ctx->refresh_thumbnail_image)
            menu_st->driver_ctx->refresh_thumbnail_image(
                  menu_st->userdata, i, MENU_THUMBNAIL_REFRESH_CONTENT);

         if (reset_navigation)
            menu_st->selection_ptr = 0;

         menu_st->flags &= ~(MENU_ST_FLAG_PENDING_CLOSE_CONTENT
                           | MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH);

         /* Reload core on launch failure if manually loaded */
         if (     !path_is_empty(RARCH_PATH_CORE_LAST)
               && !(menu_st->flags & MENU_ST_FLAG_PENDING_RELOAD_CORE))
         {
            menu_st->flags |= MENU_ST_FLAG_PENDING_RELOAD_CORE;
            menu_st->flags |= MENU_ST_FLAG_PENDING_ENV_SHUTDOWN_FLUSH;
         }
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }
      else
      {
#ifdef HAVE_COMMAND
         /* a MENU request's action, run as the menu's own input is */
         action = (enum menu_action)command_menu_action(action);
#endif
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
         /* Here, before the menu iterates: a redraw asked for from the
          * frame is cleared when the menu's texture goes up */
         menu_setting_video_screen_windows_moved();
#endif
         if (!menu_driver_iterate(menu_st, p_disp, anim_get_ptr(),
                  settings, action, current_time))
         {
            if (err_on_init)
            {
               content_ctx_info_t content_info = {0};
               task_push_start_dummy_core(&content_info);
            }
            else
               retroarch_menu_running_finished(false);
         }
#ifdef HAVE_COMMAND
         command_menu_iterated();
#endif
      }

      /* Handle pending core reload separately after menu driver iterate */
      if (     (menu_st->flags & MENU_ST_FLAG_PENDING_RELOAD_CORE)
            && !runloop_st->content_switching)
      {
#ifdef HAVE_DYNAMIC
         const char *a = path_get(RARCH_PATH_CORE_LAST);
#endif
         menu_st->flags &= ~MENU_ST_FLAG_PENDING_RELOAD_CORE;

#ifdef HAVE_DYNAMIC
         if (a && *a)
         {
            /* Reload the core library only. The active session at
             * this point is the dummy core, so the current core
             * type must remain CORE_TYPE_DUMMY. Loading through
             * task_push_load_new_core() latched CORE_TYPE_PLAIN
             * (and RUNLOOP_FLAG_HAS_SET_CORE) here, which made the
             * frontend believe real content was running: after
             * 'Close Content' on a contentless (SUPPORT_NO_GAME)
             * core the menu could be toggled out into the dummy
             * session, CORE_RUNNING became set, and the Main Menu
             * then offered only the Quick Menu entry while
             * Load/Start/Unload Core became unreachable until a
             * new game was loaded or RetroArch was restarted. */
            path_set(RARCH_PATH_CORE, a);
            command_event(CMD_EVENT_LOAD_CORE, NULL);
            menu_st->flags |=  MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                            |  MENU_ST_FLAG_PREVENT_POPULATE;
         }
#endif
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }

#ifdef HAVE_CORE_SIGNATURES
      if (     !runloop_st->content_switching
            && menu_core_warning_iterate(menu_st))
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
#endif

      if (focused || !(runloop_st->flags & RUNLOOP_FLAG_IDLE))
      {
#ifdef HAVE_NETWORKING
         const bool menu_pauses_core = menu_pause_libretro && netplay_allow_pause;
#else
         const bool menu_pauses_core = menu_pause_libretro;
#endif
         const bool libretro_running = runloop_is_libretro_running(runloop_st,
               menu_pauses_core);
         const bool display_rate     = (runloop_menu_rate(settings,
                  runloop_st, menu_pauses_core)
               & PACE_FACT_MENU_DISPLAY_RATE) != 0;
         /* At 'Display Rate' a core running behind the menu keeps its
          * own clock (see runloop_menu_core_due()); fast-forward still
          * runs it every iteration, as fast as the menu goes. */
         bool core_due               = true;
         runloop_st->menu_core_skipped = false;
         if (     libretro_running
               && display_rate
               && !(runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
         {
            core_due = runloop_menu_core_due(runloop_st, video_st,
                  settings, current_time);
            runloop_st->menu_core_skipped = !core_due;
         }
         else
            runloop_st->menu_core_due_ns = 0;

         runloop_menu_audio_nonblock(settings, input_st, audio_st,
               display_rate);

         /* menu_driver_iterate() above dispatches entry actions, which
          * can tear down and recreate the menu handle (menu driver
          * change, any CMD_EVENT_REINIT from an action) - the pointer
          * cached at the top of this function is stale from here on.
          * Re-fetch before the render block below reads and writes
          * through it; the second re-fetch further down covers
          * core_run() inside display_menu_libretro() invalidating it
          * again. */
         menu = menu_st->driver_data;

         if (menu)
         {
            bool cached_after_texture = false;
            if (BIT64_GET(menu->state, MENU_STATE_RENDER_FRAMEBUFFER))
               p_disp->flags |= GFX_DISP_FLAG_FB_DIRTY;

            if (BIT64_GET(menu->state, MENU_STATE_RENDER_MESSAGEBOX)
                  && *MENU_STATE_TEXT(menu))
            {
               if (menu->driver_ctx->render_messagebox)
                  menu->driver_ctx->render_messagebox(
                        menu->userdata,
                        MENU_STATE_TEXT(menu));

            }

            if (BIT64_GET(menu->state, MENU_STATE_BLIT))
            {
               if (menu->driver_ctx->render)
                  menu->driver_ctx->render(
                        menu->userdata,
                        output_dims,
                        (runloop_st->flags & RUNLOOP_FLAG_IDLE) ? true : false);
            }

            if (      (menu_st->flags & MENU_ST_FLAG_ALIVE)
                  && !(runloop_st->flags & RUNLOOP_FLAG_IDLE))
            {
#if defined(HAVE_THREADS) && defined(HAVE_RGUI)
               /* A running core can submit video inside core_run(). Give
                * that submission the menu drawn for this iteration. RGUI
                * clears the dirty flag on publication. Keep the normal
                * post-core update for redraws and driver reinitialization. */
               if (libretro_running && (p_disp->flags & GFX_DISP_FLAG_FB_DIRTY)
                     && (menu = menu_st->driver_data) != NULL
                     && menu->driver_ctx == &menu_ctx_rgui
                     && VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st)
                     && !menu_driver_media_startup_token())
                  menu->driver_ctx->set_texture(menu->userdata);
#endif
               /* A frame the core is not due presents the last one it
                * made, with the menu over it */
               if (display_menu_libretro(runloop_st, input_st,
                        settings->floats.slowmotion_ratio,
                        libretro_running && core_due, current_time))
               {
                  /* A paused threaded RGUI frame consumes the menu texture
                   * during submission. Publish this iteration's drawing first. */
#if defined(HAVE_THREADS) && defined(HAVE_RGUI)
                  cached_after_texture = !libretro_running
                        && menu->driver_ctx == &menu_ctx_rgui
                        && VIDEO_DRIVER_IS_THREADED_INTERNAL(video_st);
#endif
                  if (!cached_after_texture)
                     video_driver_cached_frame();
               }
            }

            /* Core execution inside display_menu_libretro() can trigger
             * a driver reinit (e.g. RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
             * -> CMD_EVENT_REINIT), which frees and recreates the menu
             * handle - the cached pointer must be re-fetched before it
             * is dereferenced again */
            if ((menu = menu_st->driver_data))
            {
               if (menu->driver_ctx && menu->driver_ctx->set_texture)
                  menu->driver_ctx->set_texture(menu->userdata);

               menu->state            = 0;
            }
            if (cached_after_texture)
               video_driver_cached_frame();
         }

         /* Feed the audio device one frame of silence while the core is
          * not running behind the menu, so the stream never starves or
          * stops: the device stays in the same state it is in during
          * play, rate control keeps its footing, and menu sounds, the
          * mixer and thumbnail video playback mix into this stream
          * through audio_driver_flush(), which in the menu is driven only
          * from here. */
         if (!libretro_running)
            audio_driver_menu_sample(display_rate ? current_time : 0);
      }

      /* Note: 'menu_old_bits' is recorded earlier, immediately after
       * 'trigger_input' is derived */

      /* Handle dialog confirmed event */
      if (menu_st->dialog_st.pending_cmd != CMD_EVENT_NONE)
      {
         /* Event also wants to resume */
         if (!command_event((enum event_command)menu_st->dialog_st.pending_cmd, NULL))
            command_event(CMD_EVENT_RESUME, NULL);

         menu_dialog_confirm_clear(menu_st);
         return RUNLOOP_STATE_POLLED_AND_CONTINUE;
      }

      if (     !focused
            || (runloop_st->flags & RUNLOOP_FLAG_IDLE)
            || (runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED))
         return RUNLOOP_STATE_POLLED_AND_SLEEP;
   }
   else
#endif /* HAVE_MENU */
#endif /* defined(HAVE_MENU) || defined(HAVE_GFX_WIDGETS) */
   {
      if (runloop_st->flags & RUNLOOP_FLAG_IDLE)
      {
         input_driver_poll_between_frames(cbs->poll_cb);
         return RUNLOOP_STATE_POLLED_AND_SLEEP;
      }
   }

   /* Check fullscreen hotkey: a screen's own window with the keyboard
    * focus toggles its own Fullscreen, else the main window toggles */
#if defined(HAVE_VIDEO_WINDOWS) && !defined(VIDEO_WINDOWS_PLACED)
   HOTKEY_CHECK(RARCH_FULLSCREEN_TOGGLE_KEY, CMD_EVENT_FULLSCREEN_TOGGLE,
         !video_driver_window_fullscreen_toggle(), NULL);
#else
   HOTKEY_CHECK(RARCH_FULLSCREEN_TOGGLE_KEY, CMD_EVENT_FULLSCREEN_TOGGLE, true, NULL);
#endif

   /* Check Blank Unused Screens hotkey */
   HOTKEY_CHECK(RARCH_BLANK_UNUSED_TOGGLE, CMD_EVENT_BLANK_UNUSED_TOGGLE, true, NULL);

   /* Check turbo toggle hotkey */
   HOTKEY_CHECK(RARCH_TURBO_FIRE_TOGGLE, CMD_EVENT_TURBO_FIRE_TOGGLE, true, NULL);

   /* Check mouse grab hotkey */
   HOTKEY_CHECK(RARCH_GRAB_MOUSE_TOGGLE, CMD_EVENT_GRAB_MOUSE_TOGGLE, true, NULL);

   /* Check Game Focus hotkey */
   {
      enum input_game_focus_cmd_type game_focus_cmd = GAME_FOCUS_CMD_TOGGLE;
      HOTKEY_CHECK(RARCH_GAME_FOCUS_TOGGLE, CMD_EVENT_GAME_FOCUS_TOGGLE, true, &game_focus_cmd);
   }

   /* Check UI companion hotkey */
   HOTKEY_CHECK(RARCH_UI_COMPANION_TOGGLE, CMD_EVENT_UI_COMPANION_TOGGLE, true, NULL);

   /* Check FPS hotkey */
   HOTKEY_CHECK(RARCH_FPS_TOGGLE, CMD_EVENT_FPS_TOGGLE, true, NULL);

   /* Check statistics hotkey */
   HOTKEY_CHECK(RARCH_STATISTICS_TOGGLE, CMD_EVENT_STATISTICS_TOGGLE, true, NULL);

   /* Check laser pointer hotkey: here, so it works in the menu too */
   HOTKEY_CHECK(RARCH_LASER_POINTER_TOGGLE, CMD_EVENT_LASER_POINTER_TOGGLE, true, NULL);

   /* Check headset view hotkey */
   HOTKEY_CHECK(RARCH_HEADSET_VIEW_TOGGLE, CMD_EVENT_HEADSET_VIEW_TOGGLE, true, NULL);

   /* Check headset edit hotkey: here, so it works in the menu too */
   HOTKEY_CHECK(RARCH_HEADSET_EDIT_SCREENS, CMD_EVENT_HEADSET_EDIT_SCREENS, true, NULL);

   /* Check netplay host hotkey */
   HOTKEY_CHECK(RARCH_NETPLAY_HOST_TOGGLE, CMD_EVENT_NETPLAY_HOST_TOGGLE, true, NULL);

   /* Volume stepping + acceleration */
   {
      static unsigned volume_hotkey_delay        = 0;
      static unsigned volume_hotkey_delay_active = 0;
      unsigned volume_hotkey_delay_default       = 6;
      bool volume_hotkey_up                      = BIT256_GET(
            current_bits, RARCH_VOLUME_UP);
      bool volume_hotkey_down                    = BIT256_GET(
            current_bits, RARCH_VOLUME_DOWN);

      if (     (volume_hotkey_up   && !volume_hotkey_down)
            || (volume_hotkey_down && !volume_hotkey_up))
      {
         if (volume_hotkey_delay > 0)
            volume_hotkey_delay--;
         else
         {
            if (volume_hotkey_up)
               command_event(CMD_EVENT_VOLUME_UP, NULL);
            else if (volume_hotkey_down)
               command_event(CMD_EVENT_VOLUME_DOWN, NULL);

            if (volume_hotkey_delay_active > 0)
               volume_hotkey_delay_active--;
            volume_hotkey_delay = volume_hotkey_delay_active;
         }
      }
      else
      {
         volume_hotkey_delay        = 0;
         volume_hotkey_delay_active = volume_hotkey_delay_default;
      }
   }

   /* Check audio mute hotkey */
   HOTKEY_CHECK(RARCH_MUTE, CMD_EVENT_AUDIO_MUTE_TOGGLE, true, NULL);

#ifdef HAVE_SCREENSHOTS
   /* Check screenshot hotkey */
   HOTKEY_CHECK(RARCH_SCREENSHOT, CMD_EVENT_TAKE_SCREENSHOT, true, NULL);
#endif

   /* Check headset recenter hotkey: here, so it works in the menu too */
   HOTKEY_CHECK(RARCH_HEADSET_RECENTER, CMD_EVENT_HEADSET_RECENTER, true, NULL);

#ifdef HAVE_CHEEVOS
   /* Make sure not to evaluate this before calling menu_driver_iterate
    * as that may change its value */
   cheevos_hardcore_active = rcheevos_hardcore_active();

   /* Hardcore begins or ends on its own schedule (the game's
    * achievements load in the background), while a fast-forward keeps
    * the limit it was engaged with: set it again, so a ratio below 1x
    * is lifted for as long as hardcore holds. Paused, unpausing sets it. */
   if (cheevos_hardcore_active != old_hardcore_active)
   {
      old_hardcore_active = cheevos_hardcore_active;
      if (     (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
            && !runloop_paused)
         command_event(CMD_EVENT_SET_FRAME_LIMIT, NULL);
   }

   if (!cheevos_hardcore_active)
#endif
   {
      /* Check rewind hotkey */
      /* > Must do this before MENU_ITERATE to not lose rewind steps
       *   while menu is active when menu pause is disabled */
      {
#ifdef HAVE_REWIND
         char s[128];
         bool rewinding      = false;
         static bool old_rewind_pressed = false;
         bool rewind_pressed = BIT256_GET(current_bits, RARCH_REWIND);
         unsigned t          = 0;

         s[0]                = '\0';

#ifdef HAVE_MENU
         /* Don't allow rewinding while menu is active */
         if (menu_st->flags & MENU_ST_FLAG_ALIVE)
            rewind_pressed   = false;
#endif
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         /* never back past the first packet, though the buffer is
          * dropped only at core_run's poll */
         if (core_session_pending() && core_session_linked())
            rewind_pressed   = false;
#endif
         /* The new card is registered but not filled: the old one's
          * bytes would go into it */
         if (event_save_items_fill_pending())
            rewind_pressed   = false;

         /* Prevent rewind hold while paused to rewind only one frame */
         if (     runloop_paused
               && rewind_pressed
               && old_rewind_pressed
               && !runloop_st->run_frames_and_pause)
         {
            input_driver_poll_between_frames(cbs->poll_cb);
            return RUNLOOP_STATE_PAUSE;
         }

         if (runloop_st->rewind_st.flags & STATE_MGR_REWIND_ST_FLAG_INIT_PENDING)
#ifdef CORE_INSTANCE_HAVE_CONSOLES
            /* a session's buffer waits for every console */
            if (!core_session_pending() || core_session_up())
#endif
            runloop_rewind_init_pending(runloop_st);

#ifdef HAVE_RUNAHEAD
         /* The preemptive frames save the same state before the frame
          * runs: the push waits for that save and shares its serialize */
         if (runloop_st->preempt_data)
            runloop_st->rewind_st.flags |=  STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
         else
            runloop_st->rewind_st.flags &= ~STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
#endif

         rewinding           = state_manager_check_rewind(
               &runloop_st->rewind_st,
               &runloop_st->current_core,
               rewind_pressed,
               settings->uints.rewind_granularity,
               runloop_paused
#ifdef HAVE_MENU
                     || (  (menu_st->flags & MENU_ST_FLAG_ALIVE)
                        && menu_pause_libretro)
#endif
               ,
               s, sizeof(s), &t);

         if (rewind_pressed != old_rewind_pressed)
         {
            if (settings->bools.audio_rewind_mute && rewind_pressed)
               AUDIO_FLAGS_SET(audio_st, AUDIO_FLAG_MUTED);
            else
               AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_MUTED);
         }

         old_rewind_pressed = rewind_pressed;

#if defined(HAVE_GFX_WIDGETS)
         if (widgets_active)
         {
            if (rewinding && settings->bools.notification_show_fast_forward)
               video_st->main_flags |=  VIDEO_FLAG_WIDGETS_REWINDING;
            else
               video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_REWINDING;
         }
         else
#endif
         {
            if (rewinding && settings->bools.notification_show_fast_forward)
               runloop_msg_queue_push(s, strlen(s), 0, t, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }

         if (     rewinding
               && runloop_paused
#ifdef HAVE_MENU
               && !(menu_st->flags & MENU_ST_FLAG_ALIVE)
#endif
            )
         {
            input_driver_poll_between_frames(cbs->poll_cb);
            /* Run a few frames on first press after pausing to
             * prevent going forwards for the first frame */
            if (runloop_st->run_frames_and_pause == -1)
            {
               runloop_st->flags               &= ~RUNLOOP_FLAG_PAUSED;
               runloop_st->run_frames_and_pause = 3;
               audio_driver_pause_fade(false);
            }
            return RUNLOOP_STATE_ITERATE;
         }
#endif
      }
   }

   /* Check pause hotkey in menu */
#ifdef HAVE_MENU
   if (menu_st->flags & MENU_ST_FLAG_ALIVE)
   {
      static bool old_pause_pressed = false;
      bool pause_pressed            = BIT256_GET(current_bits, RARCH_PAUSE_TOGGLE);

      /* Decide pause hotkey */
      runloop_pause_toggle(
            pause_pressed, old_pause_pressed,
            focused, old_focus);

      old_focus           = focused;
      old_pause_pressed   = pause_pressed;
   }
#endif

#ifdef HAVE_MENU
   /* Stop checking the rest of the hotkeys if menu is alive */
   if (menu_st->flags & MENU_ST_FLAG_ALIVE)
   {
#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
      /* A fullscreen viewer's picture is drawn through the shader */
      if (!display_kb && menu_driver_fullscreen_viewer())
         runloop_shader_hotkeys(&current_bits);
#endif
      return RUNLOOP_STATE_MENU;
   }
#endif

#ifdef HAVE_NETWORKING
   if (netplay_allow_pause)
#endif
   /* A core that has run no frame cannot be paused, and waiting for
    * focus instead would present nothing: OpenXR gives focus only to
    * a session that presents. */
   if (pause_nonactive && (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING))
      focused                = is_focused
                            || video_driver_headset_focused();

   /* Check pause hotkey */
   {
      static bool old_frameadvance  = false;
      static bool old_pause_pressed = false;
      static bool pauseframeadvance = false;
      bool frameadvance_pressed     = false;
      bool frameadvance_trigger     = false;
      bool pause_pressed            = BIT256_GET(current_bits, RARCH_PAUSE_TOGGLE);
      bool pause_on_disconnect      = settings->bools.pause_on_disconnect;

      /* Reset frameadvance pause when triggering pause */
      if (pause_pressed)
         pauseframeadvance          = false;

      /* Allow unpausing with Start */
      if (runloop_paused && pause_on_disconnect)
         pause_pressed             |= BIT256_GET(current_bits, RETRO_DEVICE_ID_JOYPAD_START);

#ifdef HAVE_CHEEVOS
      if (cheevos_hardcore_active)
      {
         if (!(runloop_st->flags & RUNLOOP_FLAG_PAUSED))
         {
            /* In hardcore mode, the user is only allowed to pause infrequently. */
            if ((pause_pressed && !old_pause_pressed) ||
               (!focused && old_focus && pause_nonactive))
            {
               /* If the user is trying to pause, check to see if it's allowed. */
               if (!rcheevos_is_pause_allowed())
               {
                  pause_pressed = false;
                  if (pause_nonactive)
                     focused = true;
               }
            }
         }
      }
      else /* frame advance not allowed in hardcore */
#endif
      {
         frameadvance_pressed = BIT256_GET(current_bits, RARCH_FRAMEADVANCE);
         /* RUN_FRAMES advances one frame each iteration until through */
         frameadvance_trigger = (frameadvance_pressed && !old_frameadvance)
            || (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES);

         /* FRAMEADVANCE will set us into special pause mode. */
         if (frameadvance_trigger)
         {
            pauseframeadvance = true;
            if (!(runloop_st->flags & RUNLOOP_FLAG_PAUSED))
               pause_pressed = true;
         }
      }

      /* Decide pause hotkey */
      runloop_pause_toggle(
            pause_pressed, old_pause_pressed,
            focused, old_focus);

      old_focus           = focused;
      old_pause_pressed   = pause_pressed;
      old_frameadvance    = frameadvance_pressed;

      if (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
      {
#ifdef HAVE_REWIND
         /* Frame advance must also trigger rewind save */
         if (frameadvance_trigger && runloop_paused)
            state_manager_check_rewind(
               &runloop_st->rewind_st,
               &runloop_st->current_core,
               false,
               settings->uints.rewind_granularity,
               false,
               NULL, 0, NULL);
#endif

         /* Check if it's not oneshot */
#ifdef HAVE_REWIND
         if (!(frameadvance_trigger || BIT256_GET(current_bits, RARCH_REWIND)))
#else
         if (!frameadvance_trigger)
#endif
            focused = false;
#ifdef HAVE_CHEEVOS
         else if (!cheevos_hardcore_active)
#else
         else
#endif
            runloop_paused = false;

         /* Drop to RUNLOOP_STATE_POLLED_AND_SLEEP if frameadvance is triggered */
         if (pauseframeadvance)
            runloop_paused = false;
      }
   }

   /* Check recording hotkey */
   HOTKEY_CHECK(RARCH_RECORDING_TOGGLE, CMD_EVENT_RECORDING_TOGGLE, true, NULL);

   /* Check streaming hotkey */
   HOTKEY_CHECK(RARCH_STREAMING_TOGGLE, CMD_EVENT_STREAMING_TOGGLE, true, NULL);

   /* Check Run-Ahead hotkey */
   HOTKEY_CHECK(RARCH_RUNAHEAD_TOGGLE, CMD_EVENT_RUNAHEAD_TOGGLE, true, NULL);

   /* Check Preemptive Frames hotkey */
   HOTKEY_CHECK(RARCH_PREEMPT_TOGGLE, CMD_EVENT_PREEMPT_TOGGLE, true, NULL);

   /* Check AI Service hotkey */
   HOTKEY_CHECK(RARCH_AI_SERVICE, CMD_EVENT_AI_SERVICE_TOGGLE, true, NULL);

#ifdef HAVE_NETWORKING
   /* Check netplay hotkeys */
   HOTKEY_CHECK(RARCH_NETPLAY_PING_TOGGLE, CMD_EVENT_NETPLAY_PING_TOGGLE, true, NULL);
   HOTKEY_CHECK(RARCH_NETPLAY_GAME_WATCH, CMD_EVENT_NETPLAY_GAME_WATCH, true, NULL);
   HOTKEY_CHECK(RARCH_NETPLAY_PLAYER_CHAT, CMD_EVENT_NETPLAY_PLAYER_CHAT, true, NULL);
   HOTKEY_CHECK(RARCH_NETPLAY_FADE_CHAT_TOGGLE, CMD_EVENT_NETPLAY_FADE_CHAT_TOGGLE, true, NULL);
#endif


   if (!focused && !runloop_paused)
   {
      input_driver_poll_between_frames(cbs->poll_cb);
      return RUNLOOP_STATE_POLLED_AND_SLEEP;
   }

   /* Do delayed disk insert when disk is changed without ejecting */
   if (runloop_st->pending_disk_control_insert)
   {
      runloop_st->pending_disk_control_insert--;

      if (!runloop_st->pending_disk_control_insert)
      {
         rarch_system_info_t *sys_info = &runloop_st->system;

         if (sys_info)
            disk_control_set_eject_state(&sys_info->disk_control, false, true);
#ifdef HAVE_MENU
         menu_state_get_ptr()->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH
                                     | MENU_ST_FLAG_PREVENT_POPULATE;
#endif
      }
   }

   /* Apply any pending fastmotion override parameters */
   if (runloop_st->fastmotion_override.pending)
   {
      runloop_apply_fastmotion_override(runloop_st,
            settings->bools.frame_time_counter_auto_reset,
            settings->floats.fastforward_ratio,
            settings->bools.audio_fastforward_mute);
      runloop_st->fastmotion_override.pending = false;
   }

   /* Check fastmotion hotkeys */
   /* To avoid continuous switching if we hold the button down, we require
    * that the button must go from pressed to unpressed back to pressed
    * to be able to toggle between them.
    */
   if (!runloop_st->fastmotion_override.current.inhibit_toggle)
   {
      static bool old_button_state            = false;
      static bool old_hold_button_state       = false;
      bool new_button_state                   = BIT256_GET(
            current_bits, RARCH_FAST_FORWARD_KEY);
      bool new_hold_button_state              = BIT256_GET(
            current_bits, RARCH_FAST_FORWARD_HOLD_KEY);
      bool check2                             = new_button_state && !old_button_state;

      if (!check2)
         check2 = old_hold_button_state != new_hold_button_state;

      /* Don't allow fastmotion while paused */
      if (check2 && runloop_paused)
      {
         new_button_state      = false;
         new_hold_button_state = false;
         input_st->flags      |= INP_FLAG_NONBLOCKING;
      }

#ifdef HAVE_NETWORKING
      if (check2 && !netplay_allow_timeskip)
         check2 = false;
#endif

      if (check2)
      {
         runloop_apply_fastmotion(
               !(input_st->flags & INP_FLAG_NONBLOCKING));
      }

      old_button_state                  = new_button_state;
      old_hold_button_state             = new_hold_button_state;
   }

   /* Display fast-forward notification, unless
    * disabled via override */
   if (  !runloop_st->fastmotion_override.current.fastforward
       || runloop_st->fastmotion_override.current.notification)
   {
      /* > Use widgets, if enabled */
#if defined(HAVE_GFX_WIDGETS)
      if (widgets_active)
      {
         if (settings->bools.notification_show_fast_forward)
         {
            if (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
               video_st->main_flags |=  VIDEO_FLAG_WIDGETS_FASTMOTION;
            else
               video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_FASTMOTION;
         }
         else
            video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_FASTMOTION;
      }
      else
#endif
      {
         /* > If widgets are disabled, display fast-forward
          *   status via OSD text for 1 frame every frame */
         if (   (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
             && settings->bools.notification_show_fast_forward)
         {
            const char *_msg = msg_hash_to_str(MSG_FAST_FORWARD);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 1, false, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
      }
   }
#if defined(HAVE_GFX_WIDGETS)
   else
      video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_FASTMOTION;
#endif

#ifdef HAVE_CHEEVOS
   if (!cheevos_hardcore_active)
#endif
   {
      {
         /* Check slowmotion hotkeys */
         static bool old_slowmotion_button_state      = false;
         static bool old_slowmotion_hold_button_state = false;
         bool new_slowmotion_button_state             = BIT256_GET(
               current_bits, RARCH_SLOWMOTION_KEY);
         bool new_slowmotion_hold_button_state        = BIT256_GET(
               current_bits, RARCH_SLOWMOTION_HOLD_KEY);

         /* Don't allow slowmotion while paused */
         if (runloop_paused)
         {
            new_slowmotion_button_state      = false;
            new_slowmotion_hold_button_state = false;
         }

         if (new_slowmotion_button_state && !old_slowmotion_button_state)
         {
            if (!(runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION))
               runloop_st->flags |=  RUNLOOP_FLAG_SLOWMOTION;
            else
               runloop_st->flags &= ~RUNLOOP_FLAG_SLOWMOTION;
         }
         else if (old_slowmotion_hold_button_state != new_slowmotion_hold_button_state)
         {
            if (new_slowmotion_hold_button_state)
               runloop_st->flags |=  RUNLOOP_FLAG_SLOWMOTION;
            else
               runloop_st->flags &= ~RUNLOOP_FLAG_SLOWMOTION;
         }

#ifdef HAVE_NETWORKING
         if ((runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
               && !netplay_allow_timeskip)
            runloop_st->flags &= ~RUNLOOP_FLAG_SLOWMOTION;
#endif

         if (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
         {
            if (settings->uints.video_black_frame_insertion)
               if (!(runloop_st->flags & RUNLOOP_FLAG_IDLE))
                  video_driver_cached_frame();

#if defined(HAVE_GFX_WIDGETS)
            if (!widgets_active)
#endif
            {
#ifdef HAVE_REWIND
               struct state_manager_rewind_state
                  *rewind_st = &runloop_st->rewind_st;
               if (rewind_st->flags
                     & STATE_MGR_REWIND_ST_FLAG_FRAME_IS_REVERSED)
               {
                  const char *_msg = msg_hash_to_str(MSG_SLOW_MOTION_REWIND);
                  runloop_msg_queue_push(_msg, strlen(_msg), 1, 1, false, NULL,
                        MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
               }
               else
#endif
               {
                  const char *_msg = msg_hash_to_str(MSG_SLOW_MOTION);
                  runloop_msg_queue_push(_msg, strlen(_msg), 1, 1, false, NULL,
                        MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
               }
            }
         }

         old_slowmotion_button_state                  = new_slowmotion_button_state;
         old_slowmotion_hold_button_state             = new_slowmotion_hold_button_state;
      }

#if defined(HAVE_GFX_WIDGETS)
      if (widgets_active)
      {
         if (settings->bools.notification_show_fast_forward)
         {
            if (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
               video_st->main_flags |=  VIDEO_FLAG_WIDGETS_SLOWMOTION;
            else
               video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_SLOWMOTION;
         }
         else
            video_st->main_flags &= ~VIDEO_FLAG_WIDGETS_SLOWMOTION;
      }
#endif
   }

   /* Check save state slot hotkeys */
   {
      int state_slot                = settings->ints.state_slot;
      static bool old_slot_increase = false;
      static bool old_slot_decrease = false;
      bool slot_increase            = BIT256_GET(current_bits, RARCH_STATE_SLOT_PLUS);
      bool slot_decrease            = BIT256_GET(current_bits, RARCH_STATE_SLOT_MINUS);
      bool check                    = false;

      if (slot_increase && !old_slot_increase)
      {
         check = true;
         state_slot++;
         /* Wrap-around to 0 */
         /* Slot count starts from 0 therefore slot size must be -1 */
         if (state_slot > SETTINGS_SAVESTATE_SLOT_SIZE(settings) - 1)
            state_slot = 0;
      }
      else if (slot_decrease && !old_slot_decrease)
      {
         check = true;
         state_slot--;
         /* Wrap to Auto */
         if (state_slot < 0)
            state_slot = -1;
      }

      if (check)
      {
         size_t _len;
         char msg[128];
         bool slot_widget = false;

         configuration_set_int(settings, settings->ints.state_slot, state_slot);

#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_SCREENSHOTS)
         slot_widget = dispwidget_get_ptr()->active
               && settings->bools.savestate_thumbnail_enable;
#endif
         /* The slot widget's caption is the slot and its date; a
          * message names the setting first. Either is written in
          * place, once. */
         _len = 0;
         if (!slot_widget)
         {
            _len  = strlcpy(msg, msg_hash_to_str(MSG_STATE_SLOT), sizeof(msg));
            _len += strlcpy(msg + _len, " ", sizeof(msg) - _len);
         }
         if (_len < sizeof(msg))
         {
            if (state_slot < 0)
               _len += strlcpy(msg + _len, "Auto", sizeof(msg) - _len);
            else
               _len += snprintf(msg + _len, sizeof(msg) - _len, "#%d", state_slot);
         }
         if (_len >= sizeof(msg))
            _len = sizeof(msg) - 1;
         _len += runloop_state_slot_append_date(msg + _len,
               sizeof(msg) - _len,
               runloop_st->name.savestate,
               state_slot, settings);

#if defined(HAVE_GFX_WIDGETS) && defined(HAVE_SCREENSHOTS)
         if (slot_widget)
         {
            char path[PATH_MAX_LENGTH];
            gfx_savestate_thumbnail_get_path(path, sizeof(path),
                  runloop_st->name.savestate, state_slot);
            gfx_widget_state_slot_show(dispwidget_get_ptr(), msg, path);
         }
         else
#endif
#ifdef HAVE_GFX_WIDGETS
         if (dispwidget_get_ptr()->active)
            gfx_widget_set_generic_message(msg, 1000);
         else
#endif
            runloop_msg_queue_push(msg, _len, 2, 60, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      }

      old_slot_increase = slot_increase;
      old_slot_decrease = slot_decrease;
   }
   /* Check replay slot hotkeys */
   {
      static bool old_should_replay_slot_increase = false;
      static bool old_should_replay_slot_decrease = false;
      bool should_slot_increase            = BIT256_GET(
            current_bits, RARCH_REPLAY_SLOT_PLUS);
      bool should_slot_decrease            = BIT256_GET(
            current_bits, RARCH_REPLAY_SLOT_MINUS);
      bool check1                          = true;
      bool check2                          = should_slot_increase && !old_should_replay_slot_increase;
      int addition                         = 1;
      int replay_slot                      = settings->ints.replay_slot;

      if (!check2)
      {
         check2                            = should_slot_decrease && !old_should_replay_slot_decrease;
         check1                            = replay_slot > -1;
         addition                          = -1;

         /* Wrap-around to 999 */
         if (check2 && !check1 && replay_slot + addition < -1)
         {
            replay_slot = 1000;
            check1      = true;
         }
      }
      /* Wrap-around to -1 (Auto) */
      else if (replay_slot + addition > 999)
         replay_slot    = -2;

      if (check2)
      {
         size_t _len;
         char msg[128];
         int cur_replay_slot                = replay_slot + addition;

         if (check1)
            configuration_set_int(settings, settings->ints.replay_slot,
                  cur_replay_slot);
         _len  = strlcpy(msg, msg_hash_to_str(MSG_REPLAY_SLOT), sizeof(msg));
         _len += snprintf(msg + _len, sizeof(msg) - _len,
                  ": %d", settings->ints.replay_slot);

         if (cur_replay_slot < 0)
            _len += strlcpy_lit(msg + _len, " (Auto)", sizeof(msg) - _len);

#ifdef HAVE_GFX_WIDGETS
         if (dispwidget_get_ptr()->active)
            gfx_widget_set_generic_message(msg, 1000);
         else
#endif
            runloop_msg_queue_push(msg, _len, 2, 60, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);

         RARCH_LOG("[Replay] %s\n", msg);
      }

      old_should_replay_slot_increase = should_slot_increase;
      old_should_replay_slot_decrease = should_slot_decrease;
   }

   /* Check save state hotkeys */
   HOTKEY_CHECK(RARCH_SAVE_STATE_KEY, CMD_EVENT_SAVE_STATE, true, NULL);
   HOTKEY_CHECK(RARCH_LOAD_STATE_KEY, CMD_EVENT_LOAD_STATE, true, NULL);

   /* Check VRR runloop hotkey */
   HOTKEY_CHECK(RARCH_VRR_RUNLOOP_TOGGLE, CMD_EVENT_VRR_RUNLOOP_TOGGLE, true, NULL);

   /* Check bsv movie hotkeys */
   HOTKEY_CHECK(RARCH_PLAY_REPLAY_KEY, CMD_EVENT_PLAY_REPLAY, true, NULL);
   HOTKEY_CHECK(RARCH_RECORD_REPLAY_KEY, CMD_EVENT_RECORD_REPLAY, true, NULL);
   HOTKEY_CHECK(RARCH_HALT_REPLAY_KEY, CMD_EVENT_HALT_REPLAY, true, NULL);
   HOTKEY_CHECK(RARCH_SAVE_REPLAY_CHECKPOINT_KEY, CMD_EVENT_SAVE_REPLAY_CHECKPOINT, true, NULL);
   HOTKEY_CHECK(RARCH_PREV_REPLAY_CHECKPOINT_KEY, CMD_EVENT_PREV_REPLAY_CHECKPOINT, true, NULL);
   HOTKEY_CHECK(RARCH_NEXT_REPLAY_CHECKPOINT_KEY, CMD_EVENT_NEXT_REPLAY_CHECKPOINT, true, NULL);

   /* Check Disc Control hotkeys */
   HOTKEY_CHECK3(
         RARCH_DISK_EJECT_TOGGLE, CMD_EVENT_DISK_EJECT_TOGGLE,
         RARCH_DISK_NEXT,         CMD_EVENT_DISK_NEXT,
         RARCH_DISK_PREV,         CMD_EVENT_DISK_PREV);

   /* Check cheat hotkeys */
   HOTKEY_CHECK3(
         RARCH_CHEAT_INDEX_PLUS,  CMD_EVENT_CHEAT_INDEX_PLUS,
         RARCH_CHEAT_INDEX_MINUS, CMD_EVENT_CHEAT_INDEX_MINUS,
         RARCH_CHEAT_TOGGLE,      CMD_EVENT_CHEAT_TOGGLE);

#ifdef HAVE_VIDEO_FILTER
   /* Check Video Filter hotkey */
   HOTKEY_CHECK(RARCH_VIDEO_FILTER_TOGGLE, CMD_VIDEO_FILTER_TOGGLE, true, NULL);
#endif

#if defined(HAVE_CG) || defined(HAVE_GLSL) || defined(HAVE_SLANG) || defined(HAVE_HLSL)
   /* Check shader hotkeys */
   runloop_shader_hotkeys(&current_bits);

   {
      /* Check shader hold hotkey */
      static bool old_shader_hold_button_state = false;
      bool new_shader_hold_button_state        = BIT256_GET(
            current_bits, RARCH_SHADER_HOLD);

      if (old_shader_hold_button_state != new_shader_hold_button_state)
         command_event(CMD_EVENT_SHADER_TOGGLE, NULL);

      old_shader_hold_button_state             = new_shader_hold_button_state;
   }

   if (settings->bools.video_shader_watch_files)
   {
      static rarch_timer_t timer = {0};
      static bool need_to_apply  = false;

      if (video_shader_check_for_changes())
      {
         need_to_apply = true;

         if (!timer.timer_begin)
         {
            timer.timeout_us  = SHADER_FILE_WATCH_DELAY_MSEC * 1000;
            timer.current     = cpu_features_get_time_usec();
            timer.timeout_end = timer.current + timer.timeout_us;
            timer.timer_begin = true;
            timer.timer_end   = false;
         }
      }

      /* If a file is modified atomically (moved/renamed from a different file),
       * we have no idea how long that might take.
       * If we're trying to re-apply shaders immediately after changes are made
       * to the original file(s), the filesystem might be in an in-between
       * state where the new file hasn't been moved over yet and the original
       * file was already deleted. This leaves us no choice but to wait an
       * arbitrary amount of time and hope for the best.
       */
      if (need_to_apply)
      {
         timer.current        = current_time;
         timer.timeout_us     = timer.timeout_end - timer.current;

         if (     !timer.timer_end
               &&  timer.timeout_us <= 0)
         {
            timer.timer_end   = true;
            timer.timer_begin = false;
            timer.timeout_end = 0;
            need_to_apply     = false;
            command_event(CMD_EVENT_SHADERS_APPLY_CHANGES, NULL);
         }
      }
   }

   if (      settings->uints.video_shader_delay
         && !runloop_st->shader_delay_timer.timer_end)
   {
      if (!runloop_st->shader_delay_timer.timer_begin)
      {
         runloop_st->shader_delay_timer.timeout_us     = settings->uints.video_shader_delay * 1000;
         runloop_st->shader_delay_timer.current        = cpu_features_get_time_usec();
         runloop_st->shader_delay_timer.timeout_end    = runloop_st->shader_delay_timer.current
                                                       + runloop_st->shader_delay_timer.timeout_us;
         runloop_st->shader_delay_timer.timer_begin    = true;
         runloop_st->shader_delay_timer.timer_end      = false;
      }
      else
      {
         runloop_st->shader_delay_timer.current        = current_time;
         runloop_st->shader_delay_timer.timeout_us     = runloop_st->shader_delay_timer.timeout_end
                                                       - runloop_st->shader_delay_timer.current;

         if (runloop_st->shader_delay_timer.timeout_us <= 0)
         {
            runloop_st->shader_delay_timer.timer_end   = true;
            runloop_st->shader_delay_timer.timer_begin = false;
            runloop_st->shader_delay_timer.timeout_end = 0;

            {
               const char *preset          = video_shader_get_current_shader_preset();
               enum rarch_shader_type type = video_shader_parse_type(preset);
               video_shader_apply_shader(settings, type, preset, false);
            }
         }
      }
   }
#endif

   if (runloop_paused)
   {
      input_driver_poll_between_frames(cbs->poll_cb);
      return RUNLOOP_STATE_PAUSE;
   }
#if HAVE_MENU
   if (menu_was_alive && (runloop_st->flags & RUNLOOP_FLAG_CORE_RUNNING))
      return RUNLOOP_STATE_MENU;
#endif
   return RUNLOOP_STATE_ITERATE;
}



/**
 * runloop_iterate:
 *
 * Run Libretro core in RetroArch for one frame.
 *
 * Returns: 0 on success, 1 if we have to wait until
 * button input in order to wake up the loop,
 * -1 if we forcibly quit out of the RetroArch iteration loop.
 **/
/* Recovery from a lost GPU device, with a bound on how hard it is
 * tried. A device lost once - a TDR, a driver update, a GPU reset -
 * comes back on the first rebuild, and that rebuild happens at once.
 * A device that is lost again straight after being rebuilt is a
 * driver or hardware that is failing, and rebuilding every frame on
 * it is a busy loop of full driver reinitialisations, each of which
 * fails: the retries back off instead, doubling from one second, and
 * after a run of them the rebuild is abandoned with a message rather
 * than attempted forever. A loss well clear of the previous one (a
 * minute or more) is a fresh incident and starts the count again. */
#define GPU_LOST_RETRY_BASE_USEC   1000000
#define GPU_LOST_RETRY_MAX_USEC   16000000
#define GPU_LOST_GIVE_UP_AFTER     6
#define GPU_LOST_FRESH_AFTER_USEC 60000000

static void runloop_gpu_device_lost(runloop_state_t *runloop_st)
{
   retro_time_t now = cpu_features_get_time_usec();
   int reinit_flags = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK
      | DRIVER_MENU_MASK;

   /* Not yet due: leave the flag set and try again on a later frame */
   if (now < runloop_st->gpu_lost_retry_at)
      return;

   video_driver_modify_disp_flags(0, VIDEO_FLAG_GPU_DEVICE_LOST);

   if (     runloop_st->gpu_lost_count
         && now - runloop_st->gpu_lost_last > GPU_LOST_FRESH_AFTER_USEC)
      runloop_st->gpu_lost_count = 0;
   runloop_st->gpu_lost_last = now;
   runloop_st->gpu_lost_count++;

   if (runloop_st->gpu_lost_count > GPU_LOST_GIVE_UP_AFTER)
   {
      const char *msg = "The GPU device keeps being lost; giving up on recovering the video driver.";
      RARCH_ERR("[Video] %s\n", msg);
      runloop_msg_queue_push(msg, strlen(msg), 1, 240, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
      /* Look again only after a fresh incident's worth of time */
      runloop_st->gpu_lost_retry_at = now + GPU_LOST_FRESH_AFTER_USEC;
      return;
   }

   if (runloop_st->gpu_lost_count > 1)
   {
      retro_time_t delay = (retro_time_t)GPU_LOST_RETRY_BASE_USEC
         << (runloop_st->gpu_lost_count - 2);
      if (delay > GPU_LOST_RETRY_MAX_USEC)
         delay = GPU_LOST_RETRY_MAX_USEC;
      runloop_st->gpu_lost_retry_at = now + delay;
      RARCH_ERR("[Video] The GPU device was lost again (%u in a row); "
            "next rebuild in %u ms.\n",
            runloop_st->gpu_lost_count, (unsigned)(delay / 1000));
   }
   else
   {
      runloop_st->gpu_lost_retry_at = 0;
      RARCH_ERR("[Video] The GPU device was lost; reinitialising the video driver.\n");
   }

   video_driver_hw_device_lost_note();
   command_event(CMD_EVENT_REINIT, &reinit_flags);
}

int runloop_iterate(void)
{
   retro_time_t pace_limit_min;
   retro_time_t pace_now;
   int64_t      pace_limit_ns;
   runloop_pace_facts_t  pace_facts;
   input_driver_state_t         *input_st = input_state_get_ptr();
   audio_driver_state_t         *audio_st = audio_state_get_ptr();
   video_driver_state_t         *video_st = video_state_get_ptr();
   recording_state_t              *rec_st = recording_state_get_ptr();
   uico_driver_state_t           *uico_st = uico_state_get_ptr();
   settings_t *settings                   = config_get_ptr();
   runloop_state_t *runloop_st            = &runloop_state;
   bool vrr_runloop_enable                = settings->bools.vrr_runloop_enable;
   retro_time_t current_time;

#ifdef HAVE_NETWORKING
   bool netplay_is_enabled                = netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL);
   bool netplay_allow_timeskip            = netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_TIMESKIP, NULL);
   bool netplay_allow_pause               = netplay_driver_ctl(RARCH_NETPLAY_CTL_ALLOW_PAUSE, NULL);
#else
   bool netplay_allow_timeskip            = false;
   bool netplay_allow_pause               = false;
#endif
#ifdef HAVE_MENU
   bool menu_pause_libretro               = settings->bools.menu_pause_libretro && netplay_allow_pause;
   bool core_paused                       =
            !!(runloop_st->flags & RUNLOOP_FLAG_PAUSED)
         || (menu_pause_libretro && (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE));
#else
   bool menu_pause_libretro               = settings->bools.menu_pause_libretro;
   bool core_paused                       = !!(runloop_st->flags & RUNLOOP_FLAG_PAUSED);
#endif
   float slowmotion_ratio                 = settings->floats.slowmotion_ratio;
   bool frame_advanced                    = false;
   bool savestate_automatic_enable        = settings->uints.savestate_automatic_interval > 0;

   /* The iteration's one clock reading, and the perf counter's with it:
    * the core's start, the frame's time and the iteration's end are
    * this moved on by the counter (RUNLOOP_NOW), and the pair tells the
    * counter's rate where the platform does not state it */
   current_time               = cpu_features_get_time_usec();
   runloop_st->iter_mark      = CPU_FEATURES_MARK_WITH(current_time);
   runloop_st->iter_time      = current_time;
   cpu_features_perf_calibrate(current_time);

   recording_gpu_poll();
   runloop_msg_queue_drain_deferred();
#ifdef HAVE_CORE_LOAD_CHECK
   if (     (runloop_st->frame_work & RUNLOOP_WORK_CORE_PARK)
         && !runloop_st->quit_pending)
      core_load_check_iterate();
#endif

   /* A quit waiting for its state to be written: the core is not run
    * and nothing is read but the input the window needs drained; the
    * last frame and the "Saving state" notice are presented, paced as
    * any frame is, until the quit is finished and the loop ends. */
   if (runloop_st->quit_pending)
   {
      if (retroarch_main_quit_poll())
      {
         runloop_st->frame_limit_anchor_ns = 0;
         runloop_st->flags                &= ~RUNLOOP_FLAG_CORE_RUNNING;
         return -1;
      }
      input_driver_poll_between_frames(input_driver_poll);
      video_driver_cached_frame();
      return 1;
   }

   /* A video driver that lost its GPU device - a TDR on Windows, a GPU
    * reset elsewhere - sets this from whichever thread saw it, and
    * nothing it does on that device works from then on: every frame
    * fails, and the window shows whatever the last good present left.
    * Rebuilding the video driver here, on the thread that owns
    * drivers, is the recovery: the context comes back on the
    * recovered device, and a hardware core gets context_reset. */
   if ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
         & VIDEO_FLAG_GPU_DEVICE_LOST)
      runloop_gpu_device_lost(runloop_st);

   if ((uint32_t)retro_atomic_load_relaxed_int(&video_st->flags)
         & VIDEO_FLAG_DRIVER_REINIT)
   {
      int reinit_flags = DRIVER_VIDEO_MASK | DRIVER_INPUT_MASK
         | DRIVER_MENU_MASK;
      video_driver_modify_disp_flags(0, VIDEO_FLAG_DRIVER_REINIT);
      RARCH_LOG("[Video] Reinitialising the video driver at its request.\n");
      command_event(CMD_EVENT_REINIT, &reinit_flags);
   }

#ifdef HAVE_DISCORD
   if (runloop_st->frame_work & RUNLOOP_WORK_DISCORD)
      discord_poll(current_time);
#endif

#ifdef HAVE_BSV_MOVIE
   if (input_st->bsv_movie_state_next_handle)
      bsv_movie_dequeue_next(input_st);
#endif

#ifdef ANDROID
   /* Outside the core. APP_CMD_PAUSE is read by the input driver's poll,
    * which a core enters from within retro_run(), so the save it asks for
    * is performed here instead of where the command arrives. */
   android_input_flush_pending_state();

   /* Same poll, same reason: entering Java is only safe on the OS
    * stack, and a libco core reaches the poll on its own. */
   android_input_flush_pending_haptics();
#endif

   /* A save asked for off the main thread or inside the core's frame */
   runloop_take_save_files_request();

   /* Tick deferred shader compilation (one pass per frame) */
   video_driver_shader_deferred_tick();
   video_driver_screen_shaders_tick();

#ifdef HAVE_OPENXR
   video_driver_headset_poll();
#endif

   if (runloop_st->frame_time.callback)
   {
      /* Updates frame timing if frame timing callback is in use by the core.
       * Limits frame time if fast forward ratio throttle is enabled. */
      retro_usec_t runloop_last_frame_time = runloop_st->frame_time_last;
      retro_time_t current                 = current_time;
      bool is_locked_fps                   = (
               (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
            || (input_st->flags & INP_FLAG_NONBLOCKING))
             | !!rec_st->data;
      retro_time_t delta                   = (!runloop_last_frame_time || is_locked_fps)
         ? runloop_st->frame_time.reference
         : (current - runloop_last_frame_time);

      if (is_locked_fps)
         runloop_st->frame_time_last  = 0;
      else
      {
         runloop_st->frame_time_last  = current;

         if (runloop_st->flags & RUNLOOP_FLAG_SLOWMOTION)
            delta /= slowmotion_ratio;
      }

      if (!core_paused)
         runloop_st->frame_time.callback(delta);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      runloop_st->consoles_frame_time  = delta;
      runloop_st->consoles_frame_timed = !core_paused;
#endif
   }

   /* Update audio buffer occupancy if buffer status
    * callback is in use by the core */
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (     runloop_st->audio_buffer_status.callback
         || (     core_session_pending()
               && core_session_buffer_status_wanted()))
#else
   if (runloop_st->audio_buffer_status.callback)
#endif
   {
      bool audio_buf_active        = false;
      unsigned audio_buf_occupancy = 0;
      bool audio_buf_underrun      = false;

      if (!(    (runloop_st->flags & RUNLOOP_FLAG_PAUSED)
            || !(AUDIO_FLAGS_GET(audio_st) & AUDIO_FLAG_ACTIVE)
            || !(audio_st->output_samples_buf))
            && audio_st->current_audio->write_avail
            && audio_st->context_audio_data
            && audio_st->buffer_size)
      {
         size_t audio_buf_avail;

         if ((audio_buf_avail = audio_st->current_audio->write_avail(
               audio_st->context_audio_data)) > audio_st->buffer_size)
            audio_buf_avail = audio_st->buffer_size;

         audio_buf_occupancy = (unsigned)(100 - (audio_buf_avail * 100) /
               audio_st->buffer_size);

         /* Elsewhere, we standardise on a 'low water mark'
          * of 25% of the total audio buffer size - use
          * the same metric here (can be made more sophisticated
          * if required - i.e. determine buffer occupancy in
          * terms of usec, and weigh this against the expected
          * frame time) */
         audio_buf_underrun  = audio_buf_occupancy < 25;

         audio_buf_active    = true;
      }

      if (!core_paused)
      {
         if (runloop_st->audio_buffer_status.callback)
            runloop_st->audio_buffer_status.callback(
                  audio_buf_active, audio_buf_occupancy, audio_buf_underrun);
#ifdef CORE_INSTANCE_HAVE_CONSOLES
         if (core_session_pending())
            core_session_buffer_status(audio_buf_active, audio_buf_occupancy,
                  audio_buf_underrun);
#endif
      }
   }

   /* A driver's request to be reinitialised - a device change or an
    * unplug - is taken here, once a frame, on the main thread with no
    * audio lock held: the reinit frees the state lock and joins the
    * audio thread, so it cannot run from a flush or from that thread. */
   if (audio_driver_take_reinit_request())
   {
      RARCH_LOG("[Audio] Driver reinit requested...\n");
      command_event(CMD_EVENT_AUDIO_REINIT, NULL);
#ifdef HAVE_MICROPHONE
      command_event(CMD_EVENT_MICROPHONE_REINIT, NULL);
#endif
   }

   /* Away, the audio device is stopped before the runloop waits for the
    * platform: after the reinit above and the background save, either
    * of which can start it again. */
   if (     !(runloop_st->flags & RUNLOOP_FLAG_IDLE)
         != !audio_st->away)
      audio_driver_set_away((runloop_st->flags & RUNLOOP_FLAG_IDLE) != 0);

#ifdef HAVE_THREADS
   if (runloop_st->flags & RUNLOOP_FLAG_AUTOSAVE)
      autosave_check();
#endif
   if (save_find_listing_stale())
      runloop_save_listing_start(runloop_st);
   save_find_use_check();

#ifdef HAVE_COMMAND
   /* before the frame is decided: a STEPS checkpoint with the core off
    * the stack, and a list it ends runs no frame past it */
   if (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES)
      command_run_frames_between();
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* before core_run's autosave lock and the menu's own paths */
   if (     core_session_pending()
         && !runloop_st->content_closing
         && (!runloop_st->content_switching || task_content_session_waiting()))
   {
      core_session_close_failed();
      if (task_content_session_waiting())
      {
         /* A paused menu still needs staged bring-up. Keep the switch
          * guard through that poll so core_run cannot poll it again. */
         if (core_session_up())
            task_content_session_finished(true);
         else
            core_session_poll();
      }
   }
#endif

   switch ((enum runloop_state_enum)runloop_check_state(
            input_st, audio_st, video_st,
            uico_st,
            ((retroarch_get_flags() & RARCH_FLAGS_ERR_ON_INIT) > 0),
            settings, current_time, netplay_allow_pause,
            netplay_allow_timeskip))
   {
      case RUNLOOP_STATE_QUIT:
         runloop_st->frame_limit_anchor_ns = 0;
         runloop_st->flags                &= ~RUNLOOP_FLAG_CORE_RUNNING;
         command_event(CMD_EVENT_QUIT, NULL);
         /* Waiting for a state to be written: the frames go on until
          * it is, at the top of this function. */
         if (runloop_st->quit_pending)
            return 1;
         return -1;
      case RUNLOOP_STATE_POLLED_AND_CONTINUE:
         runloop_st->pace = RUNLOOP_PACE_NONE;
         AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_WROTE);
         /* Config replaced, startup page pushed, core loaded, dialog
          * command run, list cache flushed: one-shot work is done and
          * the next iteration should begin fresh. Nothing to wait for;
          * the 10 ms below was a visible stall on every one of them. */
         if (runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
            return -1;
         return 1;
      case RUNLOOP_STATE_POLLED_AND_SLEEP:
         runloop_st->pace = RUNLOOP_PACE_NONE;
         AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_WROTE);
         if (runloop_st->flags & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
            return -1;
#ifdef HAVE_NETWORKING
         /* FIXME: This is an ugly way to tell Netplay this... */
         netplay_driver_ctl(RARCH_NETPLAY_CTL_PAUSE, NULL);
#endif
#if defined(__EMSCRIPTEN__) && !defined(EMSCRIPTEN_ASYNCIFY) && !defined(PROXY_TO_PTHREAD)
         /* A deferred main-loop timeout: the browser's yield, not a
          * wait of ours. */
         platform_emscripten_deferred_sleep(10);
#else
#if defined(ANDROID)
         /* When IDLE, android_input_poll() already blocked on the looper
          * until the OS sent something; a wait on top only delays the
          * response to it. Unfocused-but-foreground still waits. */
         if (!(runloop_st->flags & RUNLOOP_FLAG_IDLE))
#endif
            runloop_idle_wait();
#endif
         return 1;
      case RUNLOOP_STATE_PAUSE:
#ifdef HAVE_NETWORKING
         /* FIXME: This is an ugly way to tell Netplay this... */
         netplay_driver_ctl(RARCH_NETPLAY_CTL_PAUSE, NULL);
#endif
#ifdef HAVE_BSV_MOVIE
         if (input_st->bsv_movie_state.flags &
               (BSV_FLAG_MOVIE_FORCE_CHECKPOINT |
                     BSV_FLAG_MOVIE_PREV_CHECKPOINT |
                     BSV_FLAG_MOVIE_NEXT_CHECKPOINT |
                     BSV_FLAG_MOVIE_SEEK_TO_FRAME))
         {
            runloop_st->flags &= ~RUNLOOP_FLAG_PAUSED;
            runloop_st->run_frames_and_pause = 2;
            audio_driver_pause_fade(false);
         }
#endif
         video_driver_cached_frame();
         goto end;
      case RUNLOOP_STATE_MENU:
#if defined(HAVE_MENU) && defined(HAVE_NETWORKING)
         /* FIXME: This is an ugly way to tell Netplay this... */
         if (menu_pause_libretro && netplay_is_enabled)
            netplay_driver_ctl(RARCH_NETPLAY_CTL_PAUSE, NULL);
#endif

#ifdef HAVE_CHEEVOS
         if (runloop_st->frame_work & RUNLOOP_WORK_CHEEVOS)
         {
            if (   runloop_is_libretro_running(runloop_st, menu_pause_libretro)
                && !runloop_st->menu_core_skipped)
               rcheevos_test();
            else
               rcheevos_idle();
         }
#endif

#ifdef HAVE_MENU
         {
            unsigned menu_rate = runloop_menu_rate(settings, runloop_st,
                  menu_pause_libretro);
            /* Menu Frame Rate 'Content Rate', the core paused behind the
             * menu: the content's period. The silence the menu feeds holds
             * the loop there when audio blocks; when it does not, the
             * timer does (see runloop_pace_sources()). */
            if (menu_rate & PACE_FACT_MENU_CONTENT_RATE)
            {
               runloop_set_frame_limit(&video_st->av_info, 1.0f);
               goto end;
            }
            /* When content is actively running behind the menu (menu_pause_libretro
             * is off), core_run() -> audio_driver_write() already paces the iterate
             * loop at the audio buffer's drain rate -- i.e. the core's natural fps.
             * Layering the refresh-rate timer throttle below on top of that is
             * redundant double-pacing: two clocks holding one loop drift
             * against each other and the slower one wins, so the sleep lands
             * after the audio low-water mark and stutters audio.  Defer
             * pacing to the audio backpressure path. Not at Menu Frame Rate
             * 'Display Rate': there the core runs on its own clock, its
             * audio does not block, and the menu takes the display's pace
             * below. */
            else if (   settings->bools.audio_sync
                     && !(menu_rate & PACE_FACT_MENU_DISPLAY_RATE)
                     && runloop_is_libretro_running(runloop_st, menu_pause_libretro))
            {
               /* Make sure no stale frame_limit_minimum_time from a prior
                * iteration (e.g. just before menu_pause_libretro was toggled
                * off) leaks into the sleep block below. */
               runloop_st->frame_limit_minimum_time    = 0;
               runloop_st->frame_limit_minimum_time_ns = 0;
               goto end;
            }
            else if ((  (settings->bools.video_vsync)
                     || (settings->bools.video_scanline_sync))
                  && (runloop_st->flags & RUNLOOP_FLAG_FOCUSED)
#ifdef HAVE_THREADS
                  /* Behind the threaded video wrapper vsync holds the
                   * video thread, not this one: at 'Display Rate' the
                   * timer below holds the menu instead */
                  && !(   (menu_rate & PACE_FACT_MENU_DISPLAY_RATE)
                       && video_st->thread_wrapper_active)
#endif
                  )
               goto end;

            /* Otherwise run menu in video refresh rate speed. */
            if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
            {
               /* At 'Display Rate', the rate of the monitor the window
                * is on */
               float hz = runloop_display_hz(video_st, settings,
                     (menu_rate & PACE_FACT_MENU_DISPLAY_RATE) != 0);
               runloop_st->frame_limit_minimum_time = (retro_time_t)
                  roundf(1000000.0f / hz);
               runloop_st->frame_limit_minimum_time_ns =
                  runloop_content_frame_time_ns(hz);
            }
            else
               runloop_set_frame_limit(&video_st->av_info, settings->floats.fastforward_ratio);
         }
#endif
         goto end;
      case RUNLOOP_STATE_ITERATE:
         /* A staged content load has no core to run between its
          * stages: poll, present what is on screen, and pace as a
          * paused frame does. */
         if (runloop_st->content_switching)
         {
            input_driver_poll_between_frames(input_driver_poll);
            video_driver_cached_frame();
            goto end;
         }
         runloop_st->flags       |= RUNLOOP_FLAG_CORE_RUNNING;
         break;
   }

   /* Before any retro_run() of this frame: run-ahead and preemptive
    * frames call it without core_run(). */
   runloop_save_items_fill(runloop_st);

#ifdef HAVE_THREADS
   if (runloop_st->flags & RUNLOOP_FLAG_AUTOSAVE)
      autosave_lock();
#endif

   /* driver_camera_start() raised the bit only with a pollable
    * driver and registered caps; stop, teardown and a camera_allow
    * change drop it. */
   if (runloop_st->frame_work & RUNLOOP_WORK_CAMERA)
      camera_driver_poll();

#ifdef HAVE_OPENXR
   if (runloop_st->core_vr_content)
      video_driver_vr_sample_tracking();
#endif

   /* Measure the time between core_run() and video_driver_frame() */
   runloop_st->core_run_time = RUNLOOP_NOW(runloop_st, CPU_FEATURES_MARK());
   /* Whether this frame is presented, before the core makes it: a core
    * that asks (GET_AUDIO_VIDEO_ENABLE) need not render a frame that
    * fast-forward drops */
   video_driver_ff_frameskip_decide(runloop_st->core_run_time);

   calendar_time_set_held(runloop_calendar_held());
   runloop_st->in_core_frame = true;
   {
#ifdef HAVE_RUNAHEAD
      bool run_ahead_enabled            = settings->bools.run_ahead_enabled;
      unsigned run_ahead_num_frames     = settings->uints.run_ahead_frames;
      bool run_ahead_hide_warnings      = settings->bools.run_ahead_hide_warnings;
      bool run_ahead_secondary_instance = settings->bools.run_ahead_secondary_instance;
      /* Run Ahead Feature replaces the call to core_run in this loop */
      bool want_runahead                = run_ahead_enabled
            && (run_ahead_num_frames > 0)
            && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE);
#ifdef HAVE_NETWORKING
      want_runahead                     = want_runahead && !netplay_is_enabled;
#endif
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (core_session_pending())
         /* Preemptive Frames run ahead in a session. Packets between the
          * consoles lie in no state, as for rewind. */
         want_runahead                  = (run_ahead_enabled
                  || settings->bools.preemptive_frames_enable)
            && (run_ahead_num_frames > 0)
            && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE)
            && !core_session_linked();
#endif

      /* GET_VARIABLE consumes the update. Until then, history is dropped
       * each frame and Preemptive Frames cannot build a replay window. */
      if ((!want_runahead && runloop_st->runahead_state_owned) ||
          (runloop_st->core_options && runloop_st->core_options->updated))
         serialization_clear_history();

      if (!want_runahead)
         video_screen_images_show_main();
      /* core_run() alone knows the content's saves are held */
      if (runloop_st->save_load_hold)
         frame_advanced = core_run();
      else if (want_runahead)
         frame_advanced = runahead_run(
               runloop_st,
               run_ahead_num_frames,
               run_ahead_hide_warnings,
               run_ahead_secondary_instance);
      else if (runloop_st->preempt_data)
         frame_advanced = preempt_run(runloop_st->preempt_data, runloop_st);
      else
#endif
         frame_advanced = core_run();
   }
   runloop_st->in_core_frame = false;
   if (frame_advanced)
   {
      runloop_st->core_frames++;
      event_save_items_ran();
   }

   /* Only a retained gameplay frame ages a hold pulse. Speculative
    * frames, extra polls and the core running behind the menu do not. */
   if (frame_advanced && input_st->hold_btns.release_ports)
      input_hold_frame_advance(&input_st->hold_btns);

#ifdef HAVE_REWIND
   /* A push the preemptive frames did not get to take */
   state_manager_push_deferred(&runloop_st->rewind_st, NULL, 0);
#endif

   runloop_load_deferred_auto_state();

   if (frame_advanced && runloop_save_folder_seed)
   {
      runloop_save_folder_seed = false;
      event_seed_recovered_save_files();
   }

#ifdef HAVE_COMMAND
   if (frame_advanced && (runloop_st->frame_work & RUNLOOP_WORK_RUN_FRAMES))
      command_run_frames_tick();
   else if (frame_advanced
         && (runloop_st->frame_work & RUNLOOP_WORK_FREE_FRAME))
      command_run_frames_free_frame();
   /* LOAD_CONTENT ... paused, from no running core: pausing waits for
    * the first frame, which is what marks a core running */
   if (frame_advanced && (runloop_st->frame_work & RUNLOOP_WORK_PAUSE_LOADED))
   {
      runloop_frame_work_set(RUNLOOP_WORK_PAUSE_LOADED, false);
      command_event(CMD_EVENT_PAUSE, NULL);
   }
#elif !defined(HAVE_CHEEVOS)
   (void)frame_advanced;
#endif

   /* Increment runtime tick counter after each call to
    * core_run() or run_ahead() */
   runloop_st->core_runtime_usec += runloop_core_runtime_tick(
         runloop_st, slowmotion_ratio, current_time);

#ifdef HAVE_CHEEVOS
   if (runloop_st->frame_work & RUNLOOP_WORK_CHEEVOS)
   {
      if (frame_advanced)
         rcheevos_test();
      else
         rcheevos_idle();
   }
#endif
#ifdef HAVE_CHEATS
   if (runloop_st->frame_work & RUNLOOP_WORK_CHEATS)
      cheat_manager_apply_retro_cheats();
#endif

   /* The core's rumble and LED calls stored what it asked for; write
    * the frame's last values now that it is off the stack. After the
    * cheats, which can rumble too. One load and a compare each when
    * nothing was set. */
   input_driver_flush_rumble();
   led_driver_flush();
   /* a first press, or a controller beginning or ending to share a
    * player, seen by this frame's poll: the core is told now, with the
    * core off the stack */
   if (input_st->first_press_pending)
      input_first_press_apply();
#ifdef HAVE_PRESENCE
   /* "In a game" does not change at the core rate; the sinks
    * (Discord at 10 Hz, Steam) are written on the same cadence. */
   if (runloop_st->frame_work & RUNLOOP_WORK_PRESENCE)
      presence_poll(PRESENCE_GAME, current_time);
#endif
#ifdef HAVE_BSV_MOVIE
   /* The movie handle lives on input_st, which this frame already
    * has in cache; no bit needed. */
   if (input_st->bsv_movie_state_handle)
   {
      if (!BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
         bsv_movie_next_frame(input_st,
               settings->uints.replay_checkpoint_interval,
               settings->bools.replay_checkpoint_deserialize);
      if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_END)
      {
         bool netplay_movie = BSV_MOVIE_IS_NETPLAY(
               input_st->bsv_movie_state_handle);
         movie_stop(input_st);
         if (!netplay_movie)
            command_event(CMD_EVENT_PAUSE, NULL);
      }
   }
#endif

#ifdef HAVE_THREADS
   /* Whatever the flag says: a held load ends inside core_run() and may
    * turn autosave off. Without the lock this does nothing. */
   autosave_unlock();
#endif

   /* Check if we should save state automatically */
   if (savestate_automatic_enable)
      content_save_state_automatic(current_time);

end:
   if (vrr_runloop_enable)
   {
      if (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
         runloop_set_frame_limit(&video_st->av_info,
               runloop_get_fastforward_ratio(settings,
                  &runloop_st->fastmotion_override.current));
      /* The menu at Menu Frame Rate 'Display Rate' keeps the display's
       * period the menu path set; the content's is for the content. */
      else if (!(runloop_menu_rate(settings, runloop_st, menu_pause_libretro)
               & PACE_FACT_MENU_DISPLAY_RATE))
         runloop_set_frame_limit(&video_st->av_info, 1.0f);
   }

   /* Record which sources held the pace this iteration. The other three
    * block inside their own subsystems; only the timer is decided here.
    * See enum runloop_pace_source.
    *
    * Computed at the end of the iteration and read by the overlay during
    * the next one - one frame stale by design. It must not be reset at
    * the top of the iteration: the overlay reads it from inside
    * video_driver_frame(), which runs between the top and here, and a
    * reset there made it read NONE on every frame. Paths that return
    * before this block set it themselves, through the same function. */
   /* How long the last iteration actually took, smoothed: the only way
    * to tell a source that is holding the loop from one that merely
    * says it is - headless SDL2 with no vblank sets the vsync bit and
    * blocks on nothing.
    *
    * This instant stands for the whole block below: the pace gather and
    * the decision between here and the limiter are flag tests, so the
    * frame's end is this instant and the limiter schedules against it. */
   pace_now = RUNLOOP_NOW(runloop_st, CPU_FEATURES_MARK());
   if (runloop_st->pace_iter_last)
   {
      retro_time_t delta = pace_now - runloop_st->pace_iter_last;
      /* Samples longer than a quarter second are not pacing, they
       * are a stall - a state load, a shader rebuild, a menu that
       * blocked - and one of them dragged an eight-sample average
       * from 60 fps to 8 in testing, taking several frames to
       * recover. Nothing that is really holding the loop runs
       * slower than 4 fps, so they are dropped rather than
       * smoothed. */
      if (runloop_pace_sample_usable(delta))
      {
         if (runloop_st->pace_period_usec)
            runloop_st->pace_period_usec +=
                  (delta - runloop_st->pace_period_usec) / 8;
         else
            runloop_st->pace_period_usec = delta;
      }
   }
   runloop_st->pace_iter_last = pace_now;
   /* What the frame limiter below will pace to. Normally the
    * fast-forward limit; replaced by the content frame time when
    * nothing else is pacing at all (see below). */
   pace_limit_min   = runloop_st->frame_limit_minimum_time;
   pace_limit_ns    = runloop_st->frame_limit_minimum_time_ns;

   /* One decision from this iteration's facts, gathered once - see
    * runloop_pace_decide() in runloop.h, and the table in
    * samples/runloop/pacing that pins it row by row. The audio write
    * flag is read by the gather and cleared here. */
   pace_facts       = runloop_pace_gather(settings, menu_pause_libretro,
         frame_advanced);
   AUDIO_FLAGS_CLEAR(audio_st, AUDIO_FLAG_WROTE);
   runloop_st->pace = runloop_pace_sources(pace_facts);

   /* Nothing to present to - a minimised or zero-sized window, a
    * surface the compositor has suspended, a swapchain that could not
    * be created. The frame goes nowhere and nothing display-side can
    * hold the loop; left alone, it spins. The wait belongs here, with
    * the rest of the pacing, and only when nothing else holds the
    * loop - audio still blocks with the window hidden, and fast-forward
    * is meant to run unthrottled. */
   if (runloop_pace_no_window(runloop_st->pace, pace_facts))
      runloop_st->pace |= RUNLOOP_PACE_NOWINDOW;

   if (runloop_st->pace & RUNLOOP_PACE_NOWINDOW)
   {
      /* One frame of content time, so a window that comes back is
       * noticed within a frame and the core keeps its own rate while
       * hidden. */
      retro_sleep_us((unsigned)runloop_content_frame_time_us(video_st->core_hz));
      return 1;
   }

   /* Nothing at all is holding the loop: vsync off, audio sync off or
    * not writing, no scanline lock, and no fast-forward limit to fall
    * back on - frame_limit_minimum_time is zero whenever the ratio is
    * "unlimited", which is the default, so the timer clause above
    * cannot engage however slowly the core is running. The timer holds
    * the loop to the display rate, which audio rate control can follow
    * and which Scanline Sync is aiming at while it recalibrates. */
   if (runloop_pace_gap_engages(runloop_st->pace,
            (pace_facts & PACE_FACT_NONBLOCKING)   != 0,
            (pace_facts & PACE_FACT_FASTMOTION)    != 0,
            (pace_facts & PACE_FACT_SCANLINE_SYNC) != 0,
            (pace_facts & PACE_FACT_RATE_CONTROL)  != 0))
   {
      runloop_st->pace         |= RUNLOOP_PACE_TIMER;
      pace_limit_min            = runloop_content_frame_time_us(
            (video_st->video_refresh_rate_original)
               ? video_st->video_refresh_rate_original
               : settings->floats.video_refresh_rate);
      pace_limit_ns             = runloop_content_frame_time_ns(
            (video_st->video_refresh_rate_original)
               ? video_st->video_refresh_rate_original
               : settings->floats.video_refresh_rate);
   }
   else if (   runloop_pace_driver_fallback(pace_facts, runloop_st->pace)
            || runloop_pace_dupe_skip_engages(pace_facts, runloop_st->pace)
            || runloop_pace_outrun_engages(pace_facts, runloop_st->pace))
   {
      runloop_st->pace         |= RUNLOOP_PACE_TIMER;
      pace_limit_min            = runloop_content_frame_time_us(
            video_st->core_hz);
      pace_limit_ns             = runloop_content_frame_time_ns(
            video_st->core_hz);
   }

   /* The low-latency backend releases the next frame: the hold is the
    * driver's signal, taken here where the frame delay would have
    * slept, before the next iteration samples input. The timer's
    * period, where the timer would hold, goes to it as the minimum
    * present interval; nothing is slept twice. A release the driver
    * could not give leaves the frame to the pacing below, and the
    * limiter's schedule restarts rather than catching up. */
   if (runloop_st->pace & RUNLOOP_PACE_DRIVER)
   {
      retro_time_t period = runloop_content_frame_time_us(video_st->core_hz);
      /* The interval the next frame's sleep is to keep, carried to the
       * presenter with that frame */
      video_st->driver_pacing_interval_us = runloop_pace_driver_interval(
            runloop_st->pace, pace_limit_min, period);
      if (video_st->poke->driver_pacing_wait(video_st->data,
            runloop_st->driver_pacing_frame_id,
            runloop_st->driver_pacing_next_id + 1,
            (unsigned)(2 * period + 10000)))
      {
         uint64_t id                        = ++runloop_st->driver_pacing_next_id;
         runloop_st->driver_pacing_frame_id = id;
         video_st->driver_pacing_id         = id;
         runloop_st->frame_limit_anchor_ns  = 0;
         if (video_st->poke->driver_pacing_mark)
            video_st->poke->driver_pacing_mark(video_st->data, id,
                  VIDEO_DRIVER_PACING_MARK_SIMULATION_START);
         goto driver_paced;
      }
      runloop_st->driver_pacing_frame_id = 0;
      video_st->driver_pacing_id         = 0;
      runloop_st->pace                  &= ~RUNLOOP_PACE_DRIVER;
   }

   /* if there's a fast forward limit, inject sleeps to keep from going too fast. */
   {
      retro_time_t frame_limit_min = pace_limit_min;
      if (runloop_st->pace & RUNLOOP_PACE_TIMER)
      {
         const retro_time_t end_frame_time = pace_now;

         const retro_time_t to_sleep_us = runloop_pace_schedule(
               &runloop_st->frame_limit_anchor_ns,
               pace_limit_ns ? pace_limit_ns : (int64_t)frame_limit_min * 1000,
               end_frame_time);
         if (to_sleep_us > 0)
         {
#if defined(__EMSCRIPTEN__) && !defined(EMSCRIPTEN_ASYNCIFY) && !defined(PROXY_TO_PTHREAD)
            /* Emscripten paces through a deferred main loop timeout
             * that is expressed in whole milliseconds, so it cannot
             * act on a sub-millisecond remainder, nor spin. */
            platform_emscripten_deferred_sleep((int)(to_sleep_us / 1000));
#else
            /* Sleep short of the deadline by the measured margin,
             * then spin the remainder: the sleep decides how much is
             * spun, the deadline decides where the frame lands. The
             * sleep is absolute - retro_sleep_until_us re-arms
             * against the deadline itself - so the time between
             * reading the clock and entering the kernel, and any
             * early or interrupted wake, no longer land in the
             * margin; what the margin measures now is purely the
             * kernel's own overshoot, which is what it was for. */
            const retro_time_t deadline = runloop_st->frame_limit_anchor_ns / 1000;
            retro_time_t now            = end_frame_time;
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
            /* The deadline as a perf counter reading: the spin and the
             * margin's sample then read a register, not the clock. 0
             * while the counter's rate is not known yet. */
            retro_perf_tick_t until     = cpu_features_perf_from_usec(
                  deadline - runloop_st->iter_time);
            if (until)
               until                   += runloop_st->iter_mark;
#endif
            if (to_sleep_us > runloop_st->frame_limit_margin)
            {
               const retro_time_t asked_until =
                     deadline - runloop_st->frame_limit_margin;
               retro_sleep_until_us(asked_until);
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
               if (until)
                  now = RUNLOOP_NOW(runloop_st, CPU_FEATURES_MARK());
               else
#endif
                  now = cpu_features_get_time_usec();
               runloop_st->frame_limit_margin = runloop_pace_margin_update(
                     runloop_st->frame_limit_margin,
                     now - asked_until, frame_limit_min);
            }
#ifdef CPU_FEATURES_PERF_COUNTER_CHEAP
            if (until)
            {
               while ((int64_t)(until - cpu_features_get_perf_counter()) > 0)
                  retro_cpu_relax();
            }
            else
#endif
            while (now < deadline)
            {
               retro_cpu_relax();
               now = cpu_features_get_time_usec();
            }
#endif
            return 1;
         }

      }
   }

   /* Frame delay. */
   if (     !(input_st->flags & INP_FLAG_NONBLOCKING)
         || (runloop_st->flags & RUNLOOP_FLAG_FASTMOTION))
      video_frame_delay(video_st, settings);

driver_paced:
   /* Set paused state after x frames */
   if (runloop_st->run_frames_and_pause > 0)
   {
      runloop_st->run_frames_and_pause--;
      if (!runloop_st->run_frames_and_pause)
      {
         runloop_st->flags |= RUNLOOP_FLAG_PAUSED;
         audio_driver_pause_fade(true);
      }
   }

   return 0;
}

void runloop_msg_queue_deinit(void)
{
   runloop_state_t *runloop_st = &runloop_state;

#ifdef HAVE_THREADS
   {
      mpsc_stack_node_t *link =
            mpsc_stack_drain(&runloop_st->msg_queue_deferred);
      while (link)
      {
         struct runloop_deferred_msg *node =
               (struct runloop_deferred_msg *)link;
         link = link->next;
         free(node);
      }
   }
#endif

   runloop_notices_deinit(&runloop_st->notices);

}

void runloop_msg_queue_drain_deferred(void)
{
#ifdef HAVE_THREADS
   runloop_state_t *runloop_st = &runloop_state;
   mpsc_stack_node_t *link     = NULL;

   if (mpsc_stack_empty(&runloop_st->msg_queue_deferred))
      return;

   /* The stack chains newest-first; replay oldest-first. */
   link = mpsc_stack_reverse(
         mpsc_stack_drain(&runloop_st->msg_queue_deferred));
   while (link)
   {
      struct runloop_deferred_msg *node =
            (struct runloop_deferred_msg *)link;
      const char *msg = (const char*)(node + 1);
      link = link->next;
      if (node->core_status)
      {
         /* The STATUS slot's own rule, applied here on the main
          * thread: overwrite only at the same or higher priority. */
         if (   !runloop_st->core_status_msg.len
             || (runloop_st->core_status_msg.priority <= node->prio))
         {
            if (*msg)
            {
               /* The same store the direct path makes, for the same
                * reason: the guard bites on the held priority. */
               runloop_core_status_copy(&runloop_st->core_status_msg, msg);
               runloop_st->core_status_msg.priority = node->prio;
               runloop_st->core_status_msg.duration = (float)node->duration;
            }
            else
            {
               runloop_st->core_status_msg.str[0]   = '\0';
               runloop_st->core_status_msg.priority = 0;
               runloop_st->core_status_msg.duration = 0.0f;
               runloop_st->core_status_msg.len      = 0;
            }
         }
      }
      else
         runloop_msg_queue_push(msg, node->len, node->prio,
               node->duration, node->flush, node->title,
               node->icon, node->category);
      free(node);
   }
#endif
}

void runloop_msg_queue_init(void)
{
   runloop_state_t *runloop_st = &runloop_state;

   runloop_msg_queue_deinit();
   runloop_notices_init(&runloop_st->notices);
#ifdef HAVE_THREADS
   mpsc_stack_init(&runloop_st->msg_queue_deferred);
   runloop_st->msg_queue_main_id = sthread_get_current_thread_id();
#endif

}

void runloop_task_msg_queue_push(retro_task_t *task, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
#if defined(HAVE_GFX_WIDGETS)
#ifdef HAVE_ACCESSIBILITY
   access_state_t *access_st      = access_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   bool accessibility_enable      = settings->bools.accessibility_enable;
   unsigned accessibility_narrator_speech_speed = settings->uints.accessibility_narrator_speech_speed;
#endif
   dispgfx_widget_t *p_dispwidget = dispwidget_get_ptr();
   bool widgets_active            = p_dispwidget->active;

   /* An empty message only completes an existing widget's task link. */
   if (widgets_active)
   {
      if (*msg)
      {
         ui_companion_driver_msg_queue_push(msg,
               prio, task ? duration : duration * 60 / 1000, flush);
#ifdef HAVE_ACCESSIBILITY
         if (is_accessibility_enabled(
               accessibility_enable,
               access_st->enabled))
            accessibility_speak_priority(
                  accessibility_enable,
                  accessibility_narrator_speech_speed,
                  (char*)msg, 0);
#endif
      }
      gfx_widgets_msg_queue_push(task, msg, duration,
            MESSAGE_QUEUE_CATEGORY_INFO);
   }
   else
#endif
   if (*msg)
      runloop_msg_queue_push(msg, strlen(msg), prio, duration, flush, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
}

bool runloop_get_current_savestate_path(char *s, size_t len)
{
   settings_t *settings        = config_get_ptr();
   int state_slot              = settings ? settings->ints.state_slot : 0;
   return runloop_get_savestate_path(s, len, state_slot);
}

bool runloop_get_savestate_path(char *s, size_t len, int state_slot)
{
   return runloop_savestate_name_slot_path(s, len,
         runloop_state.name.savestate, state_slot) != 0;
}

/* Returns the path's length, 0 when there is no state name */
size_t runloop_savestate_name_slot_path(char *s, size_t len,
      const char *name_savestate, int state_slot)
{
   size_t _len;

   if (!s || !len || !name_savestate || !*name_savestate)
      return 0;

   if (state_slot < 0)
      _len = fill_pathname_join_delim(s, name_savestate, "auto", '.', len);
   else
   {
      _len = strlcpy(s, name_savestate, len);
      if (state_slot > 0 && _len < len)
         _len += snprintf(s + _len, len - _len, "%d", state_slot);
   }

   return (_len < len) ? _len : len - 1;
}

bool runloop_savestate_exists(int slot)
{
   return runloop_savestate_name_exists(runloop_state.name.savestate, slot);
}

bool runloop_savestate_name_exists(const char *name_savestate, int slot)
{
   char path[PATH_MAX_LENGTH];
   return runloop_savestate_name_slot_path(path, sizeof(path),
         name_savestate, slot) && path_is_valid(path);
}

bool runloop_get_replay_path(char *s, size_t len, int slot)
{
   size_t _len;
   runloop_state_t *runloop_st = &runloop_state;
   const char *name_replay     = NULL;

   if (!s)
      return false;

   name_replay = runloop_st->name.replay;
   if (!name_replay || !*name_replay)
      return false;

   _len = strlcpy(s, name_replay, len);
   if (slot >= 0)
      snprintf(s + _len, len - _len, "%d", slot);

   return true;
}


bool runloop_get_entry_state_path(char *s, size_t len, int slot)
{
   size_t _len;
   runloop_state_t *runloop_st = &runloop_state;
   const char *name_savestate  = NULL;
   if (!s)
      return false;
   name_savestate              = runloop_st->name.savestate;
   if (!name_savestate || !*name_savestate)
      return false;
   _len = strlcpy(s, name_savestate, len);
   snprintf(s + _len, len - _len, "%d.entry", slot);
   return true;
}

void runloop_set_current_core_type(
      enum rarch_core_type type, bool explicitly_set)
{
   runloop_state_t *runloop_st                = &runloop_state;

   if (runloop_st->flags & RUNLOOP_FLAG_HAS_SET_CORE)
      return;

   if (explicitly_set)
   {
      runloop_st->flags                      |= RUNLOOP_FLAG_HAS_SET_CORE;
      runloop_st->explicit_current_core_type  = type;
   }
   runloop_st->current_core_type              = type;
}

bool core_set_default_callbacks(void *data)
{
   struct retro_callbacks *cbs  = (struct retro_callbacks*)data;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   retro_input_state_t state_cb = core_input_state_main();
#else
   retro_input_state_t state_cb = core_input_state_cb;
#endif

   cbs->frame_cb                = video_driver_frame;
   cbs->sample_cb               = audio_driver_sample;
   cbs->sample_batch_cb         = audio_driver_sample_batch;
   cbs->state_cb                = state_cb;
   cbs->poll_cb                 = input_driver_poll;

   return true;
}

#ifdef HAVE_NETWORKING
/**
 * core_set_netplay_callbacks:
 *
 * Set the I/O callbacks to use netplay's interceding callback system. Should
 * only be called while initializing netplay.
 **/
bool core_set_netplay_callbacks(void)
{
   runloop_state_t *runloop_st        = &runloop_state;

   if (!netplay_driver_ctl(RARCH_NETPLAY_CTL_USE_CORE_PACKET_INTERFACE, NULL))
   {
      /* Force normal poll type for netplay. */
      runloop_st->current_core.poll_type = POLL_TYPE_NORMAL;

      /* And use netplay's interceding callbacks */
      runloop_st->current_core.retro_set_video_refresh(video_frame_net);
      runloop_st->current_core.retro_set_audio_sample(audio_sample_net);
      runloop_st->current_core.retro_set_audio_sample_batch(audio_sample_batch_net);
      runloop_st->current_core.retro_set_input_state(input_state_net);
      /* The float batch entry the core holds by pointer is gated, not
       * swapped. */
      audio_driver_set_float_gate(audio_float_gate_net);
   }

   return true;
}

/**
 * core_unset_netplay_callbacks
 *
 * Unset the I/O callbacks from having used netplay's interceding callback
 * system. Should only be called while uninitializing netplay.
 */
bool core_unset_netplay_callbacks(void)
{
   struct retro_callbacks cbs;
   runloop_state_t *runloop_st  = &runloop_state;

   if (!core_set_default_callbacks(&cbs))
      return false;

   runloop_st->current_core.retro_set_video_refresh(cbs.frame_cb);
   runloop_st->current_core.retro_set_audio_sample(cbs.sample_cb);
   runloop_st->current_core.retro_set_audio_sample_batch(cbs.sample_batch_cb);
   audio_driver_set_float_gate(NULL);
   runloop_st->current_core.retro_set_input_state(cbs.state_cb);

   return true;
}
#endif

bool core_set_cheat(retro_ctx_cheat_info_t *info)
{
   runloop_state_t *runloop_st       = &runloop_state;
#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   settings_t *settings              = config_get_ptr();
   bool run_ahead_enabled            = false;
   unsigned run_ahead_frames         = 0;
   bool run_ahead_secondary_instance = false;
   bool want_runahead                = false;

   if (settings)
   {
      run_ahead_enabled              = settings->bools.run_ahead_enabled;
      run_ahead_frames               = settings->uints.run_ahead_frames;
      run_ahead_secondary_instance   = settings->bools.run_ahead_secondary_instance;
      want_runahead                  = run_ahead_enabled
            && (run_ahead_frames > 0)
            && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE);
#ifdef HAVE_NETWORKING
      if (want_runahead)
         want_runahead               = !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL);
#endif
      want_runahead                  = want_runahead && !core_session_pending();
   }
#endif

   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_cheat_set(info->index, info->enabled, info->code);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);

#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   if (     (want_runahead)
         && (run_ahead_secondary_instance)
         && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_SECONDARY_CORE_AVAILABLE)
         && (secondary_core_ensure_exists(runloop_st, settings)
             == RUNAHEAD_COPY_READY)
         && (runloop_st->secondary_core.retro_cheat_set))
      runloop_st->secondary_core.retro_cheat_set(
            info->index, info->enabled, info->code);
#endif

   return true;
}

bool core_reset_cheat(void)
{
   runloop_state_t *runloop_st       = &runloop_state;
#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   settings_t *settings              = config_get_ptr();
   bool run_ahead_enabled            = false;
   unsigned run_ahead_frames         = 0;
   bool run_ahead_secondary_instance = false;
   bool want_runahead                = false;

   if (settings)
   {
      run_ahead_enabled              = settings->bools.run_ahead_enabled;
      run_ahead_frames               = settings->uints.run_ahead_frames;
      run_ahead_secondary_instance   = settings->bools.run_ahead_secondary_instance;
      want_runahead                  = run_ahead_enabled
         && (run_ahead_frames > 0)
         && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_AVAILABLE);
#ifdef HAVE_NETWORKING
      if (want_runahead)
         want_runahead               = !netplay_driver_ctl(RARCH_NETPLAY_CTL_IS_ENABLED, NULL);
#endif
      want_runahead                  = want_runahead && !core_session_pending();
   }
#endif

   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_cheat_reset();
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);

#if defined(HAVE_RUNAHEAD) && (defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB))
   if (   (want_runahead)
       && (run_ahead_secondary_instance)
       && (runloop_st->flags & RUNLOOP_FLAG_RUNAHEAD_SECONDARY_CORE_AVAILABLE)
       && (secondary_core_ensure_exists(runloop_st, settings)
           == RUNAHEAD_COPY_READY)
       && (runloop_st->secondary_core.retro_cheat_reset))
      runloop_st->secondary_core.retro_cheat_reset();
#endif

   return true;
}

bool core_set_poll_type(unsigned type)
{
   runloop_state_t *runloop_st        = &runloop_state;
   runloop_st->current_core.poll_type = (enum poll_type)type;
   return true;
}

bool core_set_controller_port_device(retro_ctx_controller_info_t *pad)
{
   runloop_state_t *runloop_st    = &runloop_state;
   input_driver_state_t *input_st = input_state_get_ptr();
   if (!pad)
      return false;

   /* We are potentially 'connecting' a entirely different
    * type of virtual input device, which may or may not
    * support analog inputs. We therefore have to reset
    * the 'analog input requested' flag for this port - but
    * since port mapping is arbitrary/mutable, it is easiest
    * to simply reset the flags for all ports.
    * Correct values will be registered at the next call
    * of 'input_state()' */
   memset(&input_st->analog_requested, 0,
         sizeof(input_st->analog_requested));
   memset(&input_st->touchpad_requested, 0,
         sizeof(input_st->touchpad_requested));

#if defined(HAVE_RUNAHEAD)
   serialization_clear_history();
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   runahead_remember_controller_port_device(runloop_st, pad->port, pad->device);
#endif
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* a session's global port is a port of the console holding it */
   if (runloop_st->consoles[0].port_count)
   {
      unsigned k;
      for (k = 0; k < RUNLOOP_CONSOLES; k++)
      {
         runloop_console_t *rec = &runloop_st->consoles[k];
         if (     pad->port < rec->port_base
               || pad->port - rec->port_base >= rec->port_count)
            continue;
         CORE_SESSION_CONSOLE_ENTER(runloop_st, k);
         if (k)
            rec->core.retro_set_controller_port_device(
                  pad->port - rec->port_base, pad->device);
         else
            runloop_st->current_core.retro_set_controller_port_device(
                  pad->port, pad->device);
         CORE_SESSION_CONSOLE_LEAVE(runloop_st, k);
         break;
      }
      return true;
   }
#endif
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_set_controller_port_device(pad->port, pad->device);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   return true;
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* Consoles 1+ unload before console 0 with their files still in the save
 * list, which the rest of the close may read: a console that is gone has
 * no core to ask, so it has no memory. No name for save_items_can_register():
 * a session's consoles register no save items. */
static bool core_get_memory_console(retro_ctx_memory_info_t *info)
{
   unsigned console = RUNLOOP_MEMORY_CONSOLE(info->id);
   unsigned type    = RUNLOOP_MEMORY_TYPE(info->id);

   info->size = 0;
   info->data = NULL;
   if (     console < RUNLOOP_CONSOLES
         && (runloop_state.consoles[console].core.flags
            & RETRO_CORE_FLAG_GAME_LOADED))
   {
      struct retro_core_t *core = &runloop_state.consoles[console].core;
      CORE_SESSION_CONSOLE_ENTER(&runloop_state, console);
      info->size  = core->retro_get_memory_size(type);
      info->data  = core->retro_get_memory_data(type);
      CORE_SESSION_CONSOLE_LEAVE(&runloop_state, console);
   }
   return true;
}
#endif

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   const char *was;
   const char **callback          = &save_items_state_get_ptr()->callback;
   runloop_state_t *runloop_st    = &runloop_state;
#ifdef HAVE_THREADS
   const char *unnamed            = NULL;
   bool worker                    = runloop_msg_queue_off_main(runloop_st);
#endif
   if (!info)
      return false;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (runloop_st->savefile_consoles && RUNLOOP_MEMORY_CONSOLE(info->id))
      return core_get_memory_console(info);
#endif
#ifdef HAVE_THREADS
   /* A worker's ask leaves the main thread's registry alone */
   if (worker)
   {
      callback = &unnamed;
      retro_atomic_store_release_size(&runloop_asking_worker,
            (size_t)sthread_get_current_thread_id());
   }
#endif
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   was         = *callback;
   *callback   = "retro_get_memory_size";
   info->size  = runloop_st->current_core.retro_get_memory_size(info->id);
   *callback   = "retro_get_memory_data";
   info->data  = runloop_st->current_core.retro_get_memory_data(info->id);
   *callback   = was;
#ifdef HAVE_THREADS
   if (worker)
      retro_atomic_store_release_size(&runloop_asking_worker, 0);
#endif
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   return true;
}

bool core_load_game(retro_ctx_load_content_info_t *load_info)
{
   bool             game_loaded   = false;
   runloop_state_t *runloop_st    = &runloop_state;

   video_driver_cached_frame_invalidate();
#ifdef HAVE_WEBMPLAYER
   if (runloop_st->current_core_type == CORE_TYPE_WEBM)
   {
      libretro_media_set_video_hw_refresh(video_driver_movie_refresh, NULL);
      libretro_media_set_video_planes_refresh(video_driver_movie_planes,
            NULL);
   }
#endif

#ifdef HAVE_RUNAHEAD
   runahead_set_load_content_info(runloop_st, load_info);
#if defined(HAVE_DYNAMIC) || defined(HAVE_DYLIB)
   runahead_clear_controller_port_map(runloop_st);
#endif
#endif

   set_save_state_in_background(false);

   calendar_time_set_held(runloop_calendar_held());
   calendar_time_capture();

   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
#ifdef HAVE_IMAGEVIEWER
   if (!load_info && runloop_st->current_core_type == CORE_TYPE_IMAGEVIEWER &&
         task_content_pending_image())
      game_loaded = libretro_imageviewer_load_memory(task_content_pending_image());
   else
#endif
   if (load_info && load_info->special)
      game_loaded = runloop_st->current_core.retro_load_game_special(
            load_info->special->id, load_info->info, load_info->count);
   else if (load_info && (load_info->first_path && *load_info->first_path))
      game_loaded = runloop_st->current_core.retro_load_game(load_info->info);
   else if (content_get_flags() & CONTENT_ST_FLAG_CORE_DOES_NOT_NEED_CONTENT)
      game_loaded = runloop_st->current_core.retro_load_game(NULL);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);

   /* Whatever the core set while loading: its first frame may be some
    * way off, behind the menu or a pause. */
   input_driver_flush_rumble();
   led_driver_flush();

   if (game_loaded)
   {
      /* If 'game_loaded' is true at this point, then
       * core is actually running; register that any
       * changes to global remap-related parameters
       * should be reset once core is deinitialised */
      input_state_get_ptr()->flags   |=  INP_FLAG_REMAPPING_CACHE_ACTIVE;
      runloop_st->current_core.flags |=  RETRO_CORE_FLAG_GAME_LOADED;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (core_session_pending() >= 2)
         core_session_game_loaded();
#endif

#ifdef HAVE_GAME_AI
      {
         retro_ctx_memory_info_t ram;
         ram.id = RETRO_MEMORY_SYSTEM_RAM;
         core_get_memory(&ram);
         /* load models */
         game_ai_load(load_info->info->path, ram.data, ram.size, libretro_log_cb);
      }
#endif
      return true;
   }

   runloop_st->current_core.flags &= ~RETRO_CORE_FLAG_GAME_LOADED;
   return false;
}

bool core_get_system_info(struct retro_system_info *sysinfo)
{
   runloop_state_t *runloop_st  = &runloop_state;
   if (!sysinfo || !runloop_st->current_core.retro_get_system_info)
      return false;
   runloop_st->current_core.retro_get_system_info(sysinfo);
   return true;
}

bool core_unserialize(retro_ctx_serialize_info_t *info)
{
   runloop_state_t *runloop_st  = &runloop_state;
   bool ok;
   if (!info)
      return false;
#ifdef HAVE_THREADS
   video_thread_core_context_take();
#endif
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   ok = runloop_st->current_core.retro_unserialize(info->data_const, info->size);
   CORE_SESSION_CONSOLE_MOVED(runloop_st, 0);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
#ifdef HAVE_THREADS
   video_thread_core_context_release();
#endif
   if (!ok)
      return false;

#ifdef HAVE_RUNAHEAD
   serialization_clear_history();
#endif
#ifdef HAVE_NETWORKING
   netplay_driver_ctl(RARCH_NETPLAY_CTL_LOAD_SAVESTATE, info);
#endif
#if HAVE_RUNAHEAD
   command_event(CMD_EVENT_PREEMPT_RESET_BUFFER, NULL);
#endif

   return true;
}

bool core_unserialize_special(retro_ctx_serialize_info_t *info)
{
   bool ret;
   runloop_state_t *runloop_st = &runloop_state;

   if (!info)
      return false;

   runloop_st->flags |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   ret = runloop_st->current_core.retro_unserialize(info->data_const, info->size);
   CORE_SESSION_CONSOLE_MOVED(runloop_st, 0);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   runloop_st->flags &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;

#ifdef HAVE_NETWORKING
   if (ret)
      netplay_driver_ctl(RARCH_NETPLAY_CTL_LOAD_SAVESTATE, info);
#endif

   return ret;
}

bool core_serialize(retro_ctx_serialize_info_t *info)
{
   runloop_state_t *runloop_st  = &runloop_state;
   bool ok;
   if (!info)
      return false;
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   ok = runloop_st->current_core.retro_serialize(info->data, info->size);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   return ok;
}

bool core_serialize_special(retro_ctx_serialize_info_t *info)
{
   bool ret;
   runloop_state_t *runloop_st = &runloop_state;

   if (!info)
      return false;

   runloop_st->flags |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   ret                = runloop_st->current_core.retro_serialize(
                        info->data, info->size);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   runloop_st->flags &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;

   return ret;
}

size_t core_serialize_size(void)
{
   runloop_state_t *runloop_st  = &runloop_state;
   size_t val;
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   val = runloop_st->current_core.retro_serialize_size();
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   return val;
}

size_t core_serialize_size_special(void)
{
   size_t val;
   runloop_state_t *runloop_st = &runloop_state;
   runloop_st->flags |=  RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   val                = runloop_st->current_core.retro_serialize_size();
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
   runloop_st->flags &= ~RUNLOOP_FLAG_REQUEST_SPECIAL_SAVESTATE;

   return val;
}

uint64_t core_serialization_quirks(void)
{
   runloop_state_t *runloop_st  = &runloop_state;
   return runloop_st->current_core.serialization_quirks_v;
}

void core_reset(void)
{
   runloop_state_t *runloop_st    = &runloop_state;

#ifdef HAVE_RUNAHEAD
   serialization_clear_history();
#endif

   /* Drop video-driver caches of core-owned GPU resources before
    * retro_reset() is allowed to destroy them. No-op on software
    * cores or on drivers that do not implement the hook. */
   video_driver_invalidate_hw_render_cache();

   /* retro_reset() may reallocate the core's framebuffer. */
   video_driver_cached_frame_retire();
#ifdef HAVE_THREADS
   video_thread_core_context_take();
#endif
   CORE_SESSION_CONSOLE_ENTER(runloop_st, 0);
   runloop_st->current_core.retro_reset();
   CORE_SESSION_CONSOLE_MOVED(runloop_st, 0);
   CORE_SESSION_CONSOLE_LEAVE(runloop_st, 0);
#ifdef HAVE_THREADS
   video_thread_core_context_release();
#endif
}

/* Frames the deferred auto-load waits at most for items' fills */
#define AUTO_STATE_LOAD_FILL_FRAMES 10

static void runloop_load_deferred_auto_state(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   settings_t *settings;

   if (!runloop_st->auto_state_load_pending)
      return;

   settings = config_get_ptr();

   if (     !settings->bools.savestate_auto_load
         && !runloop_st->auto_state_load_asked)
   {
      runloop_st->auto_state_load_pending   = false;
      runloop_st->auto_state_load_ready     = false;
      runloop_st->auto_state_load_core_ran  = false;
      runloop_st->auto_state_load_attempted = true;
      runloop_st->auto_state_save_ready     = true;
      RARCH_LOG("[State] Deferred auto-load canceled because Auto Load State is disabled.\n");
      return;
   }

   /* a session takes no auto state */
   if (     runloop_st->content_closing
         || core_session_pending()
         || !(runloop_st->current_core.flags & RETRO_CORE_FLAG_GAME_LOADED))
   {
      runloop_st->auto_state_load_pending   = false;
      runloop_st->auto_state_load_ready     = false;
      runloop_st->auto_state_load_core_ran  = false;
      runloop_st->auto_state_load_attempted = true;
      runloop_st->auto_state_save_ready     = true;
      return;
   }

   /* A core may need several frames before serialization is available. */
   if (!runloop_st->auto_state_load_core_ran || !core_serialize_size())
      return;

   /* Items the core registered are filled from their files at the next
    * frame start; the state goes over them after. */
   if (     runloop_st->auto_state_load_waits < AUTO_STATE_LOAD_FILL_FRAMES
         && event_save_items_fill_pending())
   {
      runloop_st->auto_state_load_waits++;
      return;
   }

   runloop_st->auto_state_load_pending   = false;
   runloop_st->auto_state_load_attempted = true;
   runloop_st->auto_state_load_ready     = true;
   if (!command_event_load_auto_state())
      runloop_st->auto_state_save_ready  = true;
   runloop_st->auto_state_load_ready     = false;
   runloop_st->auto_state_load_core_ran  = false;
}

bool core_run(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   struct retro_core_t *
      current_core             = &runloop_st->current_core;
   const enum poll_type_override_t
      core_poll_type_override  = runloop_st->core_poll_type_override;
   enum poll_type new_poll_type= (core_poll_type_override != POLL_TYPE_OVERRIDE_DONTCARE)
      ? (enum poll_type)(core_poll_type_override - 1)
      : (enum poll_type)(current_core->poll_type);
   bool early_polling          = (new_poll_type == POLL_TYPE_EARLY);
   bool late_polling           = (new_poll_type == POLL_TYPE_LATE);
   bool ran                    = false;
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   bool session                = core_session_pending() != 0;
#endif
#ifdef HAVE_NETWORKING
   /* Declared with the other locals and assigned below, so the
    * closing guard can return before netplay's pre-frame call
    * without putting a declaration after a statement. */
   bool netplay_preframe;
#endif

   /* The core is being torn down, or replaced: do not run it.
    *
    * retro_run() must not be entered once closing has begun, because
    * the teardown unloads the library that function lives in.  A
    * staged content load closes the core and then returns to the
    * frame loop - while a save state task is still inside the core,
    * and between its stages - so frames run here with the flags set.
    *
    * Poll and present anyway rather than returning bare, so input
    * keeps being drained and whatever the close has put on screen
    * keeps being drawn.  Same shape as the netplay-paused case
    * below, for the same reason: a frame that stops being produced
    * reads as a hang. */
   if (runloop_st->content_closing || runloop_st->content_switching)
   {
      input_driver_poll_between_frames(input_driver_poll);
      video_driver_cached_frame();
      return false;
   }

#ifdef HAVE_PYROWAVE
   if (record_pyrowave_receiver_active())
   {
      input_driver_poll_between_frames(input_driver_poll);
      record_pyrowave_receiver_frame();
      return false;
   }
#endif
   /* Not before its saves load (save_load_hold); they load at the first
    * frame nothing holds them, and the core runs from the next one. */
   if (runloop_st->save_load_hold)
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      uint64_t shown                 = video_st->frame_count;
      runloop_st->core_run_held      = true;
      if (runloop_st->save_load_hold == SAVE_LOAD_HOLD_PENDING)
      {
         bool held = false;
         if (runloop_st->save_find_due)
         {
            runloop_st->save_find_due = false;
            held = runloop_save_find_start(runloop_st);
         }
         if (!held)
            runloop_content_saves_ready(runloop_st);
      }
      input_driver_poll_between_frames(input_driver_poll);
      video_driver_cached_frame();
      /* --max-frames counts the frames the content runs: how many pass
       * while its saves are held depends on how long the hold takes */
      if (runloop_st->max_frames)
         runloop_st->max_frames += (unsigned)(video_st->frame_count - shown);
      return false;
   }

#ifdef CORE_INSTANCE_HAVE_CONSOLES
   /* Until every console is up, as in a content switch */
   if (session && !core_session_poll())
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      uint64_t shown                 = video_st->frame_count;
      input_driver_poll_between_frames(input_driver_poll);
      video_driver_cached_frame();
      /* as while held: how many pass depends on how long the consoles
       * take to come up */
      if (runloop_st->max_frames)
         runloop_st->max_frames += (unsigned)(video_st->frame_count - shown);
      return false;
   }
#endif

#ifdef HAVE_NETWORKING
   netplay_preframe            = netplay_driver_ctl(
         RARCH_NETPLAY_CTL_PRE_FRAME, NULL);

   if (!netplay_preframe)
   {
      /* Paused due to netplay. We must poll and display something so that a
       * netplay peer pausing doesn't just hang. */
      input_driver_poll_between_frames(input_driver_poll);
      video_driver_cached_frame();
      return false;
   }
#endif

   /* The flag says whether this frame's poll has happened. Early
    * polling polls here; normal and late start the frame without it,
    * and input_poll or the first input_state sets it. */
#ifdef CORE_INSTANCE_HAVE_CONSOLES
   if (session)
      core_session_polled = false;
#endif
   if (early_polling)
   {
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (session)
         core_input_poll_now(current_core);
      else
#endif
         core_input_poll_plain(current_core);
   }
   else
      current_core->flags &= ~RETRO_CORE_FLAG_INPUT_POLLED;

   /* Content can be marked CORE_RUNNING after a failed/partial load
    * (e.g. archive member opened with no core).  Never call through
    * a NULL retro_run — that is an immediate SIGSEGV. */
   if (current_core->retro_run)
   {
      /* The flags this iteration's checks flipped, fast-forward above
       * all, reach the frame's own audio rather than the next frame's. */
      audio_driver_publish_runloop();
#ifdef HAVE_THREADS
      /* One GL context handed between the threads: the core's for the
       * frame, the video thread's between frames. */
      video_thread_core_context_take();
#endif
#ifdef CORE_INSTANCE_HAVE_CONSOLES
      /* every console once, then the one present */
      if (session)
      {
         core_session_run();
         video_driver_session_present();
         /* the fallback below is for an iteration no console polled */
         if (core_session_polled)
            current_core->flags |= RETRO_CORE_FLAG_INPUT_POLLED;
      }
      else
#endif
         current_core->retro_run();
#ifdef HAVE_THREADS
      video_thread_core_context_release();
#endif
      ran = true;
      runloop_st->core_run_held = false;
      if (runloop_st->auto_state_load_pending)
         runloop_st->auto_state_load_core_ran = true;
      audio_driver_frame_end();
      recording_start_frame();
   }

#ifdef HAVE_GAME_AI
   {
      settings_t *settings           = config_get_ptr();
      bool override_p1               = settings->bools.game_ai_override_p1;
      bool override_p2               = settings->bools.game_ai_override_p2;
      bool show_debug                = settings->bools.game_ai_show_debug;

      /* Skip the call entirely when no GameAI feature is active for this
       * frame. Avoids per-frame indirect dispatch into the loaded GameAI
       * library (game_ai_lib_set_show_debug) that game_ai_think runs
       * unconditionally when an AI has been instantiated. */
      if (override_p1 || override_p2 || show_debug)
      {
         video_driver_state_t *video_st = video_state_get_ptr();
         struct game_ai_think_ctx ctx;
         ctx.override_p1 = override_p1;
         ctx.override_p2 = override_p2;
         ctx.show_debug  = show_debug;
         ctx.pix_fmt     = video_st->pix_fmt;
         /* Same-thread access (we're on the runloop thread, same as
          * the producer), but route through cached_frame_read for
          * lifecycle correctness once the field becomes private. */
         video_driver_cached_frame_read(&ctx, runloop_game_ai_think_cb);
      }
   }
#endif

   if (      late_polling
         && (!(current_core->flags & RETRO_CORE_FLAG_INPUT_POLLED)))
      input_driver_poll();

#ifdef HAVE_NETWORKING
   netplay_driver_ctl(RARCH_NETPLAY_CTL_POST_FRAME, NULL);
#endif
   return ran;
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
/* A frame of a session past the iteration's own, for run-ahead: every
 * console once, on the input the iteration has polled */
void core_run_session_ahead(void)
{
   core_session_polled               = true;
   runloop_state.current_core.flags &= ~RETRO_CORE_FLAG_INPUT_POLLED;
#ifdef HAVE_THREADS
   video_thread_core_context_take();
#endif
   core_session_run();
   video_driver_session_present();
#ifdef HAVE_THREADS
   video_thread_core_context_release();
#endif
   audio_driver_frame_end();
}
#endif

bool core_has_set_input_descriptor(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   return ((runloop_st->current_core.flags &
            RETRO_CORE_FLAG_HAS_SET_INPUT_DESCRIPTORS) > 0);
}

/* The extension-less path a content's saves are named after. */
static void runloop_content_basename(char *s, size_t len, const char *path)
{
   char *dst = NULL;

   strlcpy(s, path, len);

#ifdef HAVE_COMPRESSION
   /* Removing extension is a bit tricky for compressed files.
    * Basename means:
    * /file/to/path/game.extension should be:
    * /file/to/path/game
    *
    * Two things to consider here are: /file/to/path/ is expected
    * to be a directory and "game" is a single file. This is used for
    * states and srm default paths.
    *
    * For compressed files we have:
    *
    * /file/to/path/comp.7z#game.extension and
    * /file/to/path/comp.7z#folder/game.extension
    *
    * The choice I take here is:
    * /file/to/path/game as basename. We might end up in a writable
    * directory then and the name of srm and states are meaningful.
    *
    */
   path_basedir_wrapper(s);
   /* A member's own folders in the archive are left out, unless its
    * saves would then be another game's (runloop_event_init_core()) */
   if (*s)
      fill_pathname_dir(s, path_basename_nocompression(path), "", len);
#endif

   /* Truncate path to last dot, but not when the path is
    * relative and begins with a dot. */
   if (     (dst = strrchr(s, '.'))
         && (dst - s > 0))
      *dst = '\0';
}

#ifdef HAVE_COMPRESSION
/* The folders of @path, a file inside an archive, in there; "" if none.
 * Folders that climb are in @outside as they are (else ""), and @s is one
 * name made of the archive's and theirs: "pack_zip____up_" and a checksum
 * for "pack.zip#../up/Game.sfc". The checksum keeps two members apart
 * whose names read alike or are cut, or they would have one save. Every
 * slash counts as "/" in it and the archive's name as lower case: a path
 * may be spelled with either slash, and in another case where that is the
 * same file. */
static void runloop_content_archive_dir(char *s, char *outside, size_t len,
      const char *path)
{
   size_t i, n;
   char *dst;
   const char *arc;
   const char *delim;
   uint32_t crc      = 0;
   /* A folder's name is under NAME_MAX_LENGTH */
   const size_t room = NAME_MAX_LENGTH - sizeof("_00000000");
   *outside = '\0';
   strlcpy(s, path_basename(path), len);
   if ((dst = find_last_slash(s)))
      *dst = '\0';
   else
      *s = '\0';
   if (!runloop_path_climbs(s) || !(delim = path_get_archive_delim(path)))
      return;
   strlcpy(outside, s, len);
   arc = delim;
   while (arc > path && !PATH_CHAR_IS_SLASH(arc[-1]))
      arc--;
   n = path_basename_nocompression(path) - 1 - arc;
   for (i = 0; i < n; i++)
   {
      uint8_t c = PATH_CHAR_IS_SLASH(arc[i]) ? '/' : (uint8_t)arc[i];
      uint8_t k = arc + i < delim ? (uint8_t)TOLOWER(c) : c;
      crc       = encoding_crc32(crc, &k, 1);
      if (i < room)
         s[i]   = (c == '.' || c == '/' || c == '\\' || c == '#')
               ? '_' : (char)c;
   }
   if (n > room)
   {
      /* Not inside a UTF-8 character */
      for (n = room; n && (arc[n] & 0xC0) == 0x80;)
         n--;
   }
   snprintf(s + n, len - n, "_%08lx", (unsigned long)crc);
}

void runloop_archive_kept_name(char *s, size_t len, const char *path)
{
   char *dot;
   char dir[DIR_MAX_LENGTH];
   char outside[DIR_MAX_LENGTH];
   strlcpy(s, path, len);
   path_basedir_wrapper(s);
   runloop_content_archive_dir(dir, outside, sizeof(dir), path);
   if (*outside)
   {
      fill_pathname_join(s, s, dir, len);
      fill_pathname_join(s, s, path_basename_nocompression(path), len);
      path_remove_extension(s);
      return;
   }
   fill_pathname_dir(s, path, "", len);
   if (     (dot = strrchr(s, '.'))
         && (dot - s > 0))
      *dot = '\0';
}
#endif

void runloop_path_set_basename(const char *path)
{
   runloop_state_t *runloop_st = &runloop_state;
   path_set(RARCH_PATH_CONTENT, path);
   runloop_content_basename(runloop_st->runtime_content_path_basename,
         sizeof(runloop_st->runtime_content_path_basename), path);
#ifdef HAVE_COMPRESSION
   runloop_content_archive_dir(runloop_archive_dir,
         runloop_archive_outside, sizeof(runloop_archive_dir), path);
   runloop_archive_kept     = false;
   runloop_archive_unlisted = false;
#endif
}

void runloop_path_set_names(void)
{
   runloop_state_t *runloop_st = &runloop_state;
   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL))
      fill_pathname(runloop_st->name.savefile,
             runloop_st->runtime_content_path_basename,
             ".srm",
             sizeof(runloop_st->name.savefile));

   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_STATE_PATH, NULL))
      fill_pathname(runloop_st->name.savestate,
            runloop_st->runtime_content_path_basename,
            ".state",
            sizeof(runloop_st->name.savestate));

#ifdef HAVE_BSV_MOVIE
   if (!retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_STATE_PATH, NULL))
      fill_pathname(
            runloop_st->name.replay,
            runloop_st->runtime_content_path_basename,
            ".replay",
            sizeof(runloop_st->name.replay));
#endif

#ifdef HAVE_CHEATS
   if (*runloop_st->runtime_content_path_basename)
      fill_pathname(
            runloop_st->name.cheatfile,
            runloop_st->runtime_content_path_basename,
            ".cht",
            sizeof(runloop_st->name.cheatfile));
#endif
}

/* @make: a missing @dir is made, else only said to be makeable */
static bool runloop_save_root_usable(const char *dir, bool make)
{
   char parent[DIR_MAX_LENGTH];
   if (path_is_directory(dir))
      return true;
   /* One level only: never a chain under a missing mount point */
   fill_pathname_parent_dir(parent, dir, sizeof(parent));
   return     *parent && path_is_directory(parent)
           && (!make || path_mkdir(dir));
}

#ifdef CORE_INSTANCE_HAVE_CONSOLES
static void runloop_save_dir_old(char *s, size_t len,
      const struct runloop_save_name *of, const char *root,
      bool in_content_dir, bool by_content, const char *core, bool states);

/* Whether @path is console 0's save file or a lower console's. Save
 * paths are compared resolved, so a ROM given relative and absolute, or
 * through a link, clashes; @path is resolved once for every compare. */
static bool runloop_console_save_taken(const runloop_state_t *runloop_st,
      unsigned console, const char *path)
{
   unsigned k;
   bool taken     = false;
   bool path_real = false;
   /* @path resolved, then each other path in turn */
   char *real     = (char*)malloc(2 * PATH_MAX_LENGTH);
   char *other    = real ? real + PATH_MAX_LENGTH : NULL;

   if (real)
   {
      strlcpy(real, path, PATH_MAX_LENGTH);
      path_real = path_resolve_realpath_weak(real, PATH_MAX_LENGTH) != NULL;
   }
   for (k = 0; !taken && k < console; k++)
   {
      /* console 0's save is the runloop's own */
      const char *b = k ? runloop_st->consoles[k].savefile
                        : runloop_st->name.savefile;
      const char *a = path;
      if (!b || !*b)
         continue;
      if (path_real)
      {
         strlcpy(other, b, PATH_MAX_LENGTH);
         if (path_resolve_realpath_weak(other, PATH_MAX_LENGTH))
         {
            a = real;
            b = other;
         }
      }
      /* as content_savefile_is_live compares */
      taken = string_is_equal_noncase(a, b);
   }
   free(real);
   return taken;
}

/* What a console's saves are named after, its name in @s, @archive_dir
 * and @archive_outside, as runloop_path_set_basename() and
 * runloop_event_init_core() leave the running content's */
static void runloop_console_save_name(struct runloop_save_name *of,
      char *s, size_t len, char *archive_dir, char *archive_outside,
      size_t dir_len, const char *content)
{
#ifdef HAVE_COMPRESSION
   const struct retro_system_info *info = &runloop_state.system.info;
#endif
   of->content          = content;
   of->basename         = s;
   of->archive_dir      = archive_dir;
   of->archive_outside  = archive_outside;
   of->archive_kept     = false;
   of->archive_unlisted = false;
   *archive_dir         = '\0';
   *archive_outside     = '\0';
   runloop_content_basename(s, len, content);
#ifdef HAVE_COMPRESSION
   if (info->block_extract)
      runloop_archive_basename(s, len, content);
   else
   {
      runloop_content_archive_dir(archive_dir, archive_outside, dir_len,
            content);
      of->archive_kept  = runloop_archive_keep_dir(s, len, archive_dir,
            content, info->valid_extensions, &of->archive_unlisted);
   }
#else
   (void)dir_len;
#endif
}

bool runloop_path_console_save(unsigned console, const char *content_path,
      const char *save_root, bool sort_by_content, bool sort_by_core,
      runloop_console_save_t *out)
{
   size_t _len;
   bool usable;
   struct runloop_save_name of;
   char name[NAME_MAX_LENGTH];
   char content_dir_name[NAME_MAX_LENGTH];
   char archive_dir[DIR_MAX_LENGTH];
   char archive_outside[DIR_MAX_LENGTH];
   char player[24];
   bool beside                 = !save_root;
   runloop_state_t *runloop_st = &runloop_state;
   const char *library_name    = runloop_st->system.info.library_name;

   /* the content's basename until the name is made */
   runloop_console_save_name(&of, out->savefile, sizeof(out->savefile),
         archive_dir, archive_outside, sizeof(archive_dir), content_path);
   strlcpy(name, path_basename(out->savefile), sizeof(name));

   if (beside)
   {
      fill_pathname_basedir(out->save_root, out->savefile,
            sizeof(out->save_root));
      if (of.archive_kept)
         path_mkdir(out->save_root);
   }
   else
      strlcpy(out->save_root, save_root, sizeof(out->save_root));
   strlcpy(out->savefile_dir, out->save_root, sizeof(out->savefile_dir));

   /* No folder is made under a root that can't be used: console 0's
    * saves are off then, and every console's go to recovery files */
   usable =    runloop_save_roots[0] != RUNLOOP_SAVE_ROOT_NONE
            && *out->save_root
            && runloop_save_root_usable(out->save_root, true);

   if (library_name && *library_name)
   {
      if (!sort_by_content && !sort_by_core)
         runloop_save_dir_old(out->savefile_dir, sizeof(out->savefile_dir),
               &of, out->save_root, beside, false, NULL, false);
      else if (usable)
      {
         content_dir_name[0] = '\0';
         if (sort_by_content)
            fill_pathname_parent_dir_name(content_dir_name, out->savefile,
                  sizeof(content_dir_name));
         if (runloop_save_dir_name_reserved(content_dir_name))
            content_dir_name[0] = '\0';
         if (     !*content_dir_name
               && runloop_save_dir_name_reserved(library_name))
            sort_by_core     = false;
         runloop_save_layout_dir(out->savefile_dir,
               sizeof(out->savefile_dir), out->save_root, content_dir_name,
               library_name, sort_by_content, sort_by_core);
         runloop_save_dir_old(out->savefile_dir, sizeof(out->savefile_dir),
               &of, out->save_root, beside, sort_by_content,
               sort_by_core ? library_name : NULL, false);
         if (     !path_is_directory(out->savefile_dir)
               && !path_mkdir(out->savefile_dir))
            strlcpy(out->savefile_dir, out->save_root,
                  sizeof(out->savefile_dir));
      }
   }

   fill_pathname_join(out->savefile, out->savefile_dir, name,
         sizeof(out->savefile));
   _len = strlen(out->savefile);
   strlcpy(out->savefile + _len, FILE_PATH_SRM_EXTENSION,
         sizeof(out->savefile) - _len);
   if (runloop_console_save_taken(runloop_st, console, out->savefile))
   {
      snprintf(out->savefile + _len, sizeof(out->savefile) - _len,
            FILE_PATH_CONSOLE_SAVE_SUFFIX FILE_PATH_SRM_EXTENSION,
            console + 1);
      /* a ROM can be named as the suffix makes it */
      if (runloop_console_save_taken(runloop_st, console, out->savefile))
      {
         RARCH_ERR("[Session] Console %u's save file \"%s\" is another"
               " console's.\n", console + 1, out->savefile);
         return false;
      }
   }

   snprintf(player, sizeof(player), FILE_PATH_CONSOLE_SAVE_DIR, console + 1);
   fill_pathname_join(out->savefile_dir, out->savefile_dir, player,
         sizeof(out->savefile_dir));
   return !usable
      || path_is_directory(out->savefile_dir)
      || path_mkdir(out->savefile_dir);
}

/* Consoles 1+ of a pending session, their saves under @save_root, or NULL:
 * each beside its own ROM. Kept out of line, so its locals stay out of
 * runloop_path_set_redirect's frame. */
#if defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
static void runloop_path_console_saves(const char *save_root,
      bool sort_by_content, bool sort_by_core)
{
   unsigned k;
   runloop_state_t *runloop_st = &runloop_state;
   unsigned count              = core_session_pending();
   runloop_console_save_t *out =
      (runloop_console_save_t*)malloc(sizeof(*out));

   for (k = 1; k < count && k < RUNLOOP_CONSOLES; k++)
   {
      runloop_console_t *rec = &runloop_st->consoles[k];

      free(rec->savefile);
      free(rec->savefile_dir);
      rec->savefile          = NULL;
      rec->savefile_dir      = NULL;
      if (out && runloop_path_console_save(k, core_session_rom(k),
               save_root, sort_by_content, sort_by_core, out))
      {
         rec->savefile     = strdup(out->savefile);
         rec->savefile_dir = strdup(out->savefile_dir);
      }
      else
         rec->failed       = true;
   }
   free(out);
}
#endif

#ifdef HAVE_CLOUDSYNC
static const char *runloop_save_base_missing(void)
{
   const char *dir = dir_get_ptr(RARCH_DIR_SAVEFILE_BASE);
   if (*dir && !path_is_directory(dir))
      return dir;
   dir = dir_get_ptr(RARCH_DIR_SAVESTATE_BASE);
   if (*dir && !path_is_directory(dir))
      return dir;
   return NULL;
}

void runloop_save_base_check(void)
{
   /* Logged once per folder: a load redirects more than once */
   static char logged[DIR_MAX_LENGTH];
   const char *missing = runloop_save_base_missing();
   if (!missing)
      *logged = '\0';
   else if (!string_is_equal(missing, logged))
   {
      RARCH_WARN("[CloudSync] Paused: \"%s\" is not a directory.\n",
            missing);
      strlcpy(logged, missing, sizeof(logged));
   }
   task_cloud_sync_set_paused(missing != NULL);
}
#endif

void runloop_save_root_set_config(const char *path)
{
   strlcpy(runloop_save_config_dir, path ? path : "",
         sizeof(runloop_save_config_dir));
   /* Absolute: a core's chdir() must not move it */
   if (*runloop_save_config_dir)
      path_resolve_realpath(runloop_save_config_dir,
            sizeof(runloop_save_config_dir), false);
   path_basedir(runloop_save_config_dir);
}

void runloop_save_root_resolve(char *s, size_t len)
{
   static bool logged = false;
   char dir[DIR_MAX_LENGTH];
   size_t _len = strlcpy(dir, s, sizeof(dir));
   if (!*runloop_save_config_dir || !runloop_save_dir_relative(s))
      return;
   /* Never a cut path */
   if (     _len < sizeof(dir)
         && strlen(runloop_save_config_dir) + _len + 1 < len)
   {
      fill_pathname_resolve_relative(s, runloop_save_config_dir, dir, len);
      if (strlen(s) + 1 < len)
         return;
      strlcpy(s, dir, len);
   }
   if (!logged)
      RARCH_WARN("[SRAM] Folder \"%s\" is too long under \"%s\"; "
            "using it as written.\n", s, runloop_save_config_dir);
   logged = true;
}

static enum runloop_save_root runloop_save_root_pick(char *s, size_t len,
      const char *configured, const char *def, bool make)
{
   const char *dir = (configured && *configured) ? configured : def;
   strlcpy(s, dir ? dir : "", len);
   if (dir == configured)
      runloop_save_root_resolve(s, len);
   if (!*s || runloop_save_root_usable(s, make))
      return RUNLOOP_SAVE_ROOT_CONFIGURED;
   if (dir != def && def && *def && runloop_save_root_usable(def, make))
   {
      strlcpy(s, def, len);
      return RUNLOOP_SAVE_ROOT_FALLBACK;
   }
   return RUNLOOP_SAVE_ROOT_NONE;
}

enum runloop_save_root runloop_save_root_check(char *s, size_t len,
      const char *configured, const char *def)
{
   return runloop_save_root_pick(s, len, configured, def, true);
}

bool runloop_save_dir_name_reserved(const char *name)
{
   return string_is_equal_noncase(name, SAVE_BACKUPS_DIR)
       || string_is_equal_noncase(name, SAVE_BACKUPS_RECORDS_DIR)
       || string_is_equal_noncase(name, SAVE_BACKUPS_SYSTEM_DIR)
       || string_is_equal_noncase(name, SAVE_BACKUPS_CORE_CLOUD_SYNC);
}

size_t runloop_save_layout_dir(char *s, size_t len, const char *root,
      const char *content_dir_name, const char *core,
      bool by_content, bool by_core)
{
   size_t _len;
   if (by_content && !string_is_empty(content_dir_name))
      _len = fill_pathname_join_special(s, root, content_dir_name, len);
   else
      _len = strlcpy(s, root, len);
   if (by_core && !string_is_empty(core))
      _len = fill_pathname_join(s, s, core, len);
   return _len;
}

#ifdef HAVE_COMPRESSION
/* Named after a game, never its save: cue sheets, soft patches, text,
 * checksums, images and what RetroArch itself writes there */
#define RUNLOOP_SAVE_DIR_COMPANIONS \
      "cue|ips|bps|ups|xdelta|txt|nfo|pdf|xml|sfv|md5" \
      "|png|jpg|jpeg|bmp|webp|tga|cht|lpl|ldci"

/* @path, of extension @ext, is content or what comes with it */
static bool runloop_save_dir_not_save(const struct runloop_save_name *of,
      const char *path, const char *ext)
{
   return path_is_compressed_file(path)
       || runloop_ext_is_content(ext, path_get_extension(of->content),
            runloop_state.system.info.valid_extensions)
       || runloop_ext_is_content(ext, "m3u", RUNLOOP_SAVE_DIR_COMPANIONS);
}
#endif

/* The extension of @path when it can be a save of the game @name, @_len
 * long: its name and one extension, not a state's or a replay's */
static const char *runloop_save_dir_save_ext(
      const struct runloop_save_name *of, const char *path,
      const char *name, size_t _len)
{
   const char *ext = path_basename_nocompression(path);
   if (strncmp(ext, name, _len) || ext[_len] != '.')
      return NULL;
   ext += _len + 1;
   if (     !*ext || strchr(ext, '.')
         || !strncmp(ext, "state", STRLEN_CONST("state"))
         || string_starts_with_case_insensitive(ext, "replay"))
      return NULL;
#ifdef HAVE_COMPRESSION
   if (runloop_save_dir_not_save(of, path, ext))
      return NULL;
#else
   (void)of;
#endif
   return ext;
}

/* Whether @dir has this content's save (its .srm or a save item's
 * file named after it), or any of its states. @outside: @dir is out of
 * the folders saves go in, where no save item was kept: only its .srm
 * and .rtc count. */
static bool runloop_save_dir_has_saves(const struct runloop_save_name *of,
      const char *dir, bool states, bool outside)
{
   size_t i, _len;
   bool found = false;
   char path[PATH_MAX_LENGTH];
   struct dir_listing *list;
   const char *name = path_basename_nocompression(of->basename);

   _len = fill_pathname_join_special(path, dir, name, sizeof(path));
   if (_len + STRLEN_CONST(".state.auto") >= sizeof(path))
      return false;
   if (!states)
   {
      strlcpy(path + _len, FILE_PATH_SRM_EXTENSION, sizeof(path) - _len);
      if (path_is_valid(path))
         return true;
      if (outside)
      {
         strlcpy(path + _len, ".rtc", sizeof(path) - _len);
         return path_is_valid(path);
      }
      /* A save item's file named after the game: one extension, not a
       * state's */
      if (!(list = dir_paths_new(dir, NULL, false, true, false, false)))
         return false;
      _len = strlen(name);
      for (i = 0; i < list->size && !found; i++)
         found = runloop_save_dir_save_ext(of, list->entries[i].name, name,
               _len) != NULL;
      dir_listing_free(list);
      return found;
   }
   _len += strlcpy(path + _len, FILE_PATH_STATE_EXTENSION,
         sizeof(path) - _len);
   if (path_is_valid(path))
      return true;
   strlcpy(path + _len, ".auto", sizeof(path) - _len);
   if (path_is_valid(path))
      return true;

   /* Numbered slots: listed, as command_scan_states() finds them */
   if (!(list = dir_paths_new(dir, NULL, false, true, false, false)))
      return false;
   path[_len] = '\0';
   name       = path_basename_nocompression(path);
   _len       = strlen(name);
   for (i = 0; i < list->size && !found; i++)
   {
      const char *slot = path_basename_nocompression(list->entries[i].name);
      if (strncmp(slot, name, _len) || !*(slot += _len))
         continue;
      while (*slot >= '0' && *slot <= '9')
         slot++;
      found = !*slot;
   }
   dir_listing_free(list);
   return found;
}

/* Whether @dir has the file @name.@ext, spelled as its file system
 * tells names apart */
static bool runloop_save_dir_has_ext(const char *dir, const char *name,
      const char *ext)
{
   char path[PATH_MAX_LENGTH];
   size_t _len = fill_pathname_join_special(path, dir, name, sizeof(path));
   if (_len + 1 + strlen(ext) >= sizeof(path))
      return false;
   path[_len++] = '.';
   strlcpy(path + _len, ext, sizeof(path) - _len);
   return path_is_valid(path) && !path_is_directory(path);
}

/* Whether @s has a .srm, or a save of a kind old folder @dir has */
static bool runloop_save_dir_same_kind(const struct runloop_save_name *of,
      const char *s, const char *dir)
{
   size_t i, j, _len;
   bool same = false;
   struct dir_listing *olds, *news;
   const char *name = path_basename_nocompression(of->basename);
   if (runloop_save_dir_has_ext(s, name, &FILE_PATH_SRM_EXTENSION[1]))
      return true;
   if (!(olds = dir_paths_new(dir, NULL, false, true, false, false)))
      return false;
   if (!(news = dir_paths_new(s, NULL, false, true, false, false)))
   {
      dir_listing_free(olds);
      return false;
   }
   _len = strlen(name);
   for (i = 0; i < news->size && !same; i++)
   {
      const char *ext = runloop_save_dir_save_ext(of,
            news->entries[i].name, name, _len);
      /* Any .srm left is a spelling that is never opened */
      if (!ext || string_is_equal_case_insensitive(ext,
               &FILE_PATH_SRM_EXTENSION[1]))
         continue;
      for (j = 0; j < olds->size && !same; j++)
      {
         const char *old = runloop_save_dir_save_ext(of,
               olds->entries[j].name, name, _len);
         same =    old && string_is_equal_case_insensitive(old, ext)
               && runloop_save_dir_has_ext(s, name, old);
      }
   }
   dir_listing_free(olds);
   dir_listing_free(news);
   return same;
}

/* Whether @path leads out of the folder it starts in: "../up" does,
 * "x/../up" does not */
static bool runloop_path_climbs_out(const char *path)
{
   unsigned depth = 0;
   while (*path)
   {
      size_t n = 0;
      while (path[n] && !PATH_CHAR_IS_SLASH(path[n]))
         n++;
      if (n == 2 && path[0] == '.' && path[1] == '.')
      {
         if (!depth--)
            return true;
      }
      else if (n > 1 || (n && *path != '.'))
         depth++;
      path += path[n] ? n + 1 : n;
   }
   return false;
}

/* An archive member's folders inside the archive were part of its
 * name: folders beside the content, and the last one named the folder
 * sorting by content made. @s, this root's folder now, becomes the
 * folder that name gave while it has the game's saves and @s has no
 * .srm and none of their kind, or whenever it is there after a failed
 * listing: it may be a kept name's. */
static void runloop_save_dir_old(char *s, size_t len,
      const struct runloop_save_name *of, const char *root,
      bool in_content_dir, bool by_content, const char *core, bool states)
{
   unsigned i;
   char dir[DIR_MAX_LENGTH];
   for (i = 0; i < 2; i++)
   {
      const char *folders = i ? of->archive_outside : of->archive_dir;
      const char *name    = path_basename_nocompression(folders);
      /* With a kept name, a folder of its name inside @root is another
       * game's: "saves/up" is "up/Game.sfc"'s, not "../up/Game.sfc"'s */
      if (     (by_content && runloop_save_dir_name_reserved(name))
            || (i && of->archive_kept
               && !runloop_path_climbs_out(in_content_dir ? folders : name))
            || !runloop_save_name_old(dir, sizeof(dir), of, folders, root,
                  in_content_dir, by_content, core))
         continue;
      if (     !string_is_equal(dir, s)
            && path_is_directory(dir)
            && (     (of->archive_unlisted && !i)
               || (   runloop_save_dir_has_saves(of, dir, states, i != 0)
                  && !(states
                     ? runloop_save_dir_has_saves(of, s, true, false)
                     : runloop_save_dir_same_kind(of, s, dir)))))
         strlcpy(s, dir, len);
   }
}

void runloop_savestate_name_for_basename(settings_t *settings,
      const char *basename, const char *core, char *s, size_t len)
{
   size_t _len;
   char dir[DIR_MAX_LENGTH];
   char content_dir_name[NAME_MAX_LENGTH];
   bool sorted               = false;
   /* The root a load has or makes; NONE keeps the names in it */
   bool root_made            = false;
   bool root_none            = false;
   bool by_content           = settings->bools.sort_savestates_by_content_enable;
   bool by_core              = settings->bools.sort_savestates_enable;
   bool in_content_dir       = settings->bools.savestates_in_content_dir;
   bool state_path_set       = retroarch_override_setting_is_set(
         RARCH_OVERRIDE_SETTING_STATE_PATH, NULL);
   const char *dir_savestate = dir_get_ptr(RARCH_DIR_SAVESTATE);

   if (!basename || !*basename)
   {
      *s = '\0';
      return;
   }

   strlcpy(dir, dir_savestate ? dir_savestate : "", sizeof(dir));
   /* The root runloop_path_set_redirect() checks, never made here */
   if (!in_content_dir && !state_path_set)
   {
      root_none = runloop_save_root_pick(dir, sizeof(dir),
            dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED),
            g_defaults.dirs[DEFAULT_DIR_SAVESTATE], false)
         == RUNLOOP_SAVE_ROOT_NONE;
      root_made = *dir != '\0';
   }
   if (!*dir || in_content_dir)
      fill_pathname_basedir(dir, basename, sizeof(dir));

   _len = strcspn(basename, "/\\");
   if (     *dir
         && !root_none
         && core && *core
#ifdef HAVE_MENU
         && !string_is_equal(core,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE))
#endif
         && (by_core || by_content)
         /* Content right under a drive: no folder is made for it */
         && !(   by_content
              && _len && basename[_len - 1] == ':'
              && path_basename(basename) == basename + _len + 1))
   {
      /* No content or core folder right under the root takes a name
       * the root keeps; under a content folder a core's name is free */
      content_dir_name[0] = '\0';
      if (     by_content
            && (  !fill_pathname_parent_dir_name(content_dir_name,
                     basename, sizeof(content_dir_name))
               || runloop_save_dir_name_reserved(content_dir_name)))
         content_dir_name[0] = '\0';
      if (runloop_save_dir_name_reserved(core) && !*content_dir_name)
         by_core = false;
      /* @s is scratch until the result is written */
      runloop_save_layout_dir(s, len, dir, content_dir_name, core,
            by_content, by_core);
      strlcpy(dir, s, sizeof(dir));
      /* a load creates the folder; a missing one holds no states */
      sorted = true;
   }

   /* With a core, a folder takes the content's name: the savestate
    * folder, else a state path set from outside (-S, overrides) that
    * is one.  Otherwise that path stands as it is, and without it the
    * state sits next to the content. */
   if (core && *core)
   {
      if (!*dir || !(sorted || root_made || path_is_directory(dir)))
      {
         *dir = '\0';
         if (     state_path_set
               && path_is_directory(runloop_state.name.savestate))
            strlcpy(dir, runloop_state.name.savestate, sizeof(dir));
      }
      if (*dir)
      {
         fill_pathname_join(s, dir, path_basename(basename), len);
         strlcat(s, FILE_PATH_STATE_EXTENSION, len);
         return;
      }
   }
   if (state_path_set)
   {
      if (s != runloop_state.name.savestate)
         strlcpy(s, runloop_state.name.savestate, len);
   }
   else
      fill_pathname(s, basename, FILE_PATH_STATE_EXTENSION, len);
}

void runloop_savestate_name_for_content(settings_t *settings,
      const char *content_path, const char *core, char *s, size_t len)
{
   char basename[PATH_MAX_LENGTH];

   if (!content_path || !*content_path)
   {
      *s = '\0';
      return;
   }
   runloop_content_basename(basename, sizeof(basename), content_path);
   runloop_savestate_name_for_basename(settings, basename, core, s, len);
}

void runloop_path_set_redirect(settings_t *settings,
      const char *old_savefile_dir,
      const char *old_savestate_dir)
{
   char content_dir_name[DIR_MAX_LENGTH];
   char new_savefile_dir[DIR_MAX_LENGTH];
   char new_savestate_dir[DIR_MAX_LENGTH];
   char intermediate_savefile_dir[DIR_MAX_LENGTH];
   char intermediate_savestate_dir[DIR_MAX_LENGTH];
   struct runloop_save_name of;
   runloop_state_t *runloop_st       = &runloop_state;
   struct retro_system_info *sysinfo = &runloop_st->system.info;
   bool sort_savefiles               = settings->bools.sort_savefiles_enable;
   bool sort_savefiles_by_content    = settings->bools.sort_savefiles_by_content_enable;
   bool sort_savestates              = settings->bools.sort_savestates_enable;
   bool sort_savestates_by_content   = settings->bools.sort_savestates_by_content_enable;
   bool savefiles_in_content_dir     = settings->bools.savefiles_in_content_dir;
   bool savestates_in_content_dir    = settings->bools.savestates_in_content_dir;

   content_dir_name[0] = '\0';

   /* Initialize current save directories
    * with the values from the config. */
   strlcpy(intermediate_savefile_dir, old_savefile_dir, sizeof(intermediate_savefile_dir));
   strlcpy(intermediate_savestate_dir, old_savestate_dir, sizeof(intermediate_savestate_dir));

#ifdef HAVE_NETWORKING
   runloop_netplay_dir = false;
   if (runloop_netplay_saves_off)
   {
      runloop_netplay_saves_off  = false;
      runloop_st->flags         &= ~RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   }
#endif

   /* The configured roots are checked again at each load */
   if (runloop_save_folder_off)
   {
      runloop_save_folder_off  = false;
      runloop_save_folder_seed = false;
      runloop_st->flags       &= ~RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   }
   runloop_save_roots[0] = RUNLOOP_SAVE_ROOT_CONFIGURED;
   runloop_save_roots[1] = RUNLOOP_SAVE_ROOT_CONFIGURED;
   if (     !savefiles_in_content_dir
         && !retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_SAVE_PATH, NULL))
   {
      runloop_save_roots[0] = runloop_save_root_check(
            intermediate_savefile_dir, sizeof(intermediate_savefile_dir),
            dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED),
            g_defaults.dirs[DEFAULT_DIR_SRAM]);
      dir_set(RARCH_DIR_SAVEFILE, intermediate_savefile_dir);
      if (     runloop_save_roots[0] == RUNLOOP_SAVE_ROOT_NONE
            && !(runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED))
      {
         runloop_save_folder_off  = true;
         runloop_save_folder_seed = true;
         runloop_st->flags       |= RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
      }
   }
   if (     !savestates_in_content_dir
         && !retroarch_override_setting_is_set(
            RARCH_OVERRIDE_SETTING_STATE_PATH, NULL))
   {
      runloop_save_roots[1] = runloop_save_root_check(
            intermediate_savestate_dir, sizeof(intermediate_savestate_dir),
            dir_get_ptr(RARCH_DIR_SAVESTATE_CONFIGURED),
            g_defaults.dirs[DEFAULT_DIR_SAVESTATE]);
      dir_set(RARCH_DIR_SAVESTATE, intermediate_savestate_dir);
   }
#ifdef HAVE_CLOUDSYNC
   runloop_save_base_check();
#endif

   /* Get content directory name, if per-content-directory
    * saves/states are enabled */
   if (     (sort_savefiles_by_content || sort_savestates_by_content)
         && *runloop_st->runtime_content_path_basename)
   {
      fill_pathname_parent_dir_name(content_dir_name,
            runloop_st->runtime_content_path_basename,
            sizeof(content_dir_name));
      if (runloop_save_dir_name_reserved(content_dir_name))
         content_dir_name[0] = '\0';
   }

   /* Set savefile directory if empty to content directory */
   if (     !*intermediate_savefile_dir
         || savefiles_in_content_dir)
   {
      savefiles_in_content_dir = true;
      fill_pathname_basedir(
            intermediate_savefile_dir,
            runloop_st->runtime_content_path_basename,
            sizeof(intermediate_savefile_dir));

      if (!*intermediate_savefile_dir)
         RARCH_LOG("[Override] Cannot resolve save file path.\n");
   }

   /* Set savestate directory if empty based on content directory */
   if (     !*intermediate_savestate_dir
         || savestates_in_content_dir)
   {
      savestates_in_content_dir = true;
      fill_pathname_basedir(intermediate_savestate_dir,
            runloop_st->runtime_content_path_basename,
            sizeof(intermediate_savestate_dir));

      if (!*intermediate_savestate_dir)
         RARCH_LOG("[Override] Cannot resolve save state file path.\n");
   }

   /* A member's folder kept in its name is made beside the archive */
   if (runloop_archive_kept)
   {
      if (savefiles_in_content_dir)
         path_mkdir(intermediate_savefile_dir);
      if (savestates_in_content_dir)
         path_mkdir(intermediate_savestate_dir);
   }

   strlcpy(new_savefile_dir, intermediate_savefile_dir,
         sizeof(new_savefile_dir));
   strlcpy(new_savestate_dir, intermediate_savestate_dir,
         sizeof(new_savestate_dir));

   if (sysinfo && (sysinfo->library_name && *sysinfo->library_name))
   {
#ifdef HAVE_MENU
      if (!string_is_equal(sysinfo->library_name,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE)))
#endif
      {
         /* A core folder right under a root takes no name the root
          * keeps for itself, as a content folder does not */
         bool core_reserved = runloop_save_dir_name_reserved(
               sysinfo->library_name);
         bool saves_by_core = sort_savefiles && (!core_reserved
               || (sort_savefiles_by_content && *content_dir_name));
         bool states_by_core = sort_savestates && (!core_reserved
               || (sort_savestates_by_content && *content_dir_name));

         runloop_save_name_get(&of);

         /* Per-core and/or per-content-directory saves, only
          * under a root that is there */
         if (     (sort_savefiles || sort_savefiles_by_content)
               && *new_savefile_dir
               && runloop_save_roots[0] != RUNLOOP_SAVE_ROOT_NONE)
         {
            runloop_save_layout_dir(new_savefile_dir,
                  sizeof(new_savefile_dir), intermediate_savefile_dir,
                  content_dir_name, sysinfo->library_name,
                  sort_savefiles_by_content, saves_by_core);

            runloop_save_dir_old(new_savefile_dir,
                  sizeof(new_savefile_dir), &of, intermediate_savefile_dir,
                  savefiles_in_content_dir, sort_savefiles_by_content,
                  saves_by_core ? sysinfo->library_name : NULL, false);

            /* If path doesn't exist, try to create it,
             * if everything fails revert to the original path. */
            if (     !path_is_directory(new_savefile_dir)
                  && !path_mkdir(new_savefile_dir))
            {
               RARCH_LOG("[Override] %s %s\n",
                     msg_hash_to_str(MSG_REVERTING_SAVEFILE_DIRECTORY_TO),
                     intermediate_savefile_dir);
               strlcpy(new_savefile_dir,
                     intermediate_savefile_dir,
                     sizeof(new_savefile_dir));
            }
         }
         else if (!sort_savefiles && !sort_savefiles_by_content)
            runloop_save_dir_old(new_savefile_dir,
                  sizeof(new_savefile_dir), &of, intermediate_savefile_dir,
                  savefiles_in_content_dir, false, NULL, false);

         /* Per-core and/or per-content-directory savestates */
         if (     (sort_savestates || sort_savestates_by_content)
               && *new_savestate_dir
               && runloop_save_roots[1] != RUNLOOP_SAVE_ROOT_NONE)
         {
            runloop_save_layout_dir(new_savestate_dir,
                  sizeof(new_savestate_dir), intermediate_savestate_dir,
                  content_dir_name, sysinfo->library_name,
                  sort_savestates_by_content, states_by_core);

            runloop_save_dir_old(new_savestate_dir,
                  sizeof(new_savestate_dir), &of, intermediate_savestate_dir,
                  savestates_in_content_dir, sort_savestates_by_content,
                  states_by_core ? sysinfo->library_name : NULL, true);

            /* If path doesn't exist, try to create it.
             * If everything fails, revert to the original path. */
            if (     !path_is_directory(new_savestate_dir)
                  && !path_mkdir(new_savestate_dir))
            {
               RARCH_LOG("[Override] %s %s\n",
                     msg_hash_to_str(MSG_REVERTING_SAVESTATE_DIRECTORY_TO),
                     intermediate_savestate_dir);
               strlcpy(new_savestate_dir,
                     intermediate_savestate_dir,
                     sizeof(new_savestate_dir));
            }
         }
         else if (!sort_savestates && !sort_savestates_by_content)
            runloop_save_dir_old(new_savestate_dir,
                  sizeof(new_savestate_dir), &of, intermediate_savestate_dir,
                  savestates_in_content_dir, false, NULL, true);
      }
   }


#ifdef HAVE_NETWORKING
   /* A netplay client's save RAM is the host's: no recovery files */
   if (runloop_save_folder_off && runloop_netplay_client())
   {
      runloop_save_folder_off   = false;
      runloop_save_folder_seed  = false;
      runloop_netplay_saves_off = true;
   }

   /* Special save directory for netplay clients. */
   if (     runloop_save_roots[0] != RUNLOOP_SAVE_ROOT_NONE
         && runloop_netplay_client())
   {
      fill_pathname_join(new_savefile_dir,
            new_savefile_dir, ".netplay",
            sizeof(new_savefile_dir));

      if (     !path_is_directory(new_savefile_dir)
            && !path_mkdir(new_savefile_dir))
      {
         path_basedir(new_savefile_dir);
         /* The client's saves would land on the user's own: none are
          * written this session. */
         if (!(runloop_st->flags & RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED))
         {
            runloop_netplay_saves_off  = true;
            runloop_st->flags         |= RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
         }
      }
      else
         runloop_netplay_dir = true;
   }
#endif

   if (sysinfo && (sysinfo->library_name && *sysinfo->library_name))
   {
      bool savefile_is_dir  = path_is_directory(new_savefile_dir);
      bool savestate_is_dir = path_is_directory(new_savestate_dir);
      /* A root that can't be used keeps the names in it, so
       * nothing lands beside the content instead */
      if (runloop_save_roots[0] == RUNLOOP_SAVE_ROOT_NONE)
         savefile_is_dir  = true;
      if (runloop_save_roots[1] == RUNLOOP_SAVE_ROOT_NONE)
         savestate_is_dir = true;
      if (savefile_is_dir)
         strlcpy(runloop_st->name.savefile, new_savefile_dir,
                 sizeof(runloop_st->name.savefile));
      else
         savefile_is_dir = path_is_directory(runloop_st->name.savefile);

      if (savestate_is_dir)
      {
         strlcpy(runloop_st->name.savestate, new_savestate_dir,
                 sizeof(runloop_st->name.savestate));
         strlcpy(runloop_st->name.replay, new_savestate_dir,
                 sizeof(runloop_st->name.replay));
      }
      else
         savestate_is_dir = path_is_directory(runloop_st->name.savestate);

      if (savefile_is_dir)
      {
         fill_pathname_dir(runloop_st->name.savefile,
                           (*runloop_st->runtime_content_path_basename)
                           ? runloop_st->runtime_content_path_basename
                           : sysinfo->library_name,
                           FILE_PATH_SRM_EXTENSION,
                           sizeof(runloop_st->name.savefile));
         RARCH_LOG("[Override] %s \"%s\".\n",
                   msg_hash_to_str(MSG_REDIRECTING_SAVEFILE_TO),
                   runloop_st->name.savefile);
      }

      if (savestate_is_dir)
      {
         fill_pathname_dir(runloop_st->name.savestate,
                           (*runloop_st->runtime_content_path_basename)
                           ? runloop_st->runtime_content_path_basename
                           : sysinfo->library_name,
                           FILE_PATH_STATE_EXTENSION,
                           sizeof(runloop_st->name.savestate));
         fill_pathname_dir(runloop_st->name.replay,
                           (*runloop_st->runtime_content_path_basename)
                           ? runloop_st->runtime_content_path_basename
                           : sysinfo->library_name,
                           FILE_PATH_BSV_EXTENSION,
                           sizeof(runloop_st->name.replay));
         RARCH_LOG("[Override] %s \"%s\".\n",
                   msg_hash_to_str(MSG_REDIRECTING_SAVESTATE_TO),
                   runloop_st->name.savestate);
      }

#ifdef HAVE_CHEATS
      if (path_is_directory(runloop_st->name.cheatfile))
      {
         fill_pathname_dir(runloop_st->name.cheatfile,
               (*runloop_st->runtime_content_path_basename)
               ? runloop_st->runtime_content_path_basename
               : sysinfo->library_name,
               FILE_PATH_CHT_EXTENSION,
               sizeof(runloop_st->name.cheatfile));
         RARCH_LOG("[Override] %s \"%s\".\n",
               msg_hash_to_str(MSG_REDIRECTING_CHEATFILE_TO),
               runloop_st->name.cheatfile);
      }
#endif

#ifdef CORE_INSTANCE_HAVE_CONSOLES
      if (core_session_pending() >= 2)
         runloop_path_console_saves(
               savefiles_in_content_dir ? NULL : intermediate_savefile_dir,
               sort_savefiles_by_content, sort_savefiles);
#endif
   }

   dir_set(RARCH_DIR_CURRENT_SAVEFILE, new_savefile_dir);
   dir_set(RARCH_DIR_CURRENT_SAVESTATE, new_savestate_dir);
}

void runloop_path_deinit_subsystem(void)
{
   runloop_state_t *runloop_st  = &runloop_state;
   if (runloop_st->subsystem_fullpaths)
      free(runloop_st->subsystem_fullpaths);
   runloop_st->subsystem_fullpaths = NULL;
}

/* The basenames of @paths, without extensions, joined with " + " */
static void runloop_path_join_names(char *s, size_t len,
      const char *const *paths, unsigned count)
{
   unsigned i;
   size_t used = 0;

   if (!len)
      return;
   for (i = 0; i < count && used < len - 1; i++)
   {
      const char *base, *dot;
      size_t n;
      if (i)
      {
         n = strlcpy(s + used, " + ", len - used);
         if (n >= len - used - 1)
            return;
         used += n;
      }

      base = path_basename(paths[i]);
      dot  = strrchr(base, '.');
      n    = dot ? (size_t)(dot - base) : strlen(base);
      if (n > len - used - 1)
         n = len - used - 1;
      memcpy(s + used, base, n);
      used += n;
   }
   s[used] = '\0';
}

/* The source paths can be cleared before unload. Keep the fixed list
 * and its own copies together until runloop_path_deinit_subsystem(). */
static struct subsystem_paths *runloop_subsystem_paths(
      const char *const *paths, size_t count)
{
   struct subsystem_paths *list;
   uint32_t *offsets;
   char *strings;
   size_t bytes = 0;
   size_t header;
   unsigned i;
   if (count > (SIZE_MAX - sizeof(*list)) / sizeof(uint32_t))
      return NULL;
   header = sizeof(*list) + count * sizeof(uint32_t);
   for (i = 0; i < count; i++)
   {
      size_t len = strlen(paths[i]);
      if (len >= UINT32_MAX - bytes || len >= SIZE_MAX - header - bytes)
         return NULL;
      bytes += len + 1;
   }
   list = (struct subsystem_paths*)malloc(header + bytes);
   if (!list)
      return NULL;
   list->size  = (uint32_t)count;
   list->bytes = (uint32_t)bytes;
   offsets = (uint32_t*)(list + 1);
   strings = (char*)(offsets + count);
   bytes = 0;
   for (i = 0; i < count; i++)
   {
      size_t len = strlen(paths[i]) + 1;
      offsets[i] = (uint32_t)bytes;
      memcpy(strings + bytes, paths[i], len);
      bytes += len;
   }
   return list;
}

void runloop_path_set_special(const char *const *argv, unsigned num_content)
{
   char str[PATH_MAX_LENGTH];
   bool is_dir                         = false;
   runloop_state_t         *runloop_st = &runloop_state;
   const char *savestate_dir           = runloop_st->savestate_dir;

   /* First content file is the significant one. */
   runloop_path_set_basename(argv[0]);

   runloop_st->subsystem_fullpaths = runloop_subsystem_paths(
         argv, num_content);

   runloop_path_join_names(str, sizeof(str), argv,
         num_content);

   /* We defer SRAM path updates until we can resolve it.
    * It is more complicated for special content types. */
   is_dir = path_is_directory(savestate_dir);

   if (is_dir)
   {
      strlcpy(runloop_st->name.savestate, savestate_dir,
              sizeof(runloop_st->name.savestate));
      strlcpy(runloop_st->name.replay, savestate_dir,
              sizeof(runloop_st->name.replay));
   }
   else
      is_dir   = path_is_directory(runloop_st->name.savestate);

   if (is_dir)
   {
      fill_pathname_dir(runloop_st->name.savestate,
            str,
            ".state",
            sizeof(runloop_st->name.savestate));
      fill_pathname_dir(runloop_st->name.replay,
            str,
            ".replay",
            sizeof(runloop_st->name.replay));
      RARCH_LOG("[Override] %s \"%s\".\n",
            msg_hash_to_str(MSG_REDIRECTING_SAVESTATE_TO),
            runloop_st->name.savestate);
   }
}

/* A session's state and replay, named after every ROM in console 0's
 * state folder: never a single game's */
void runloop_path_set_session_names(const char *const *roms,
      unsigned count)
{
   char str[PATH_MAX_LENGTH];
   runloop_state_t *runloop_st = &runloop_state;

   if (!*runloop_st->name.savestate)
      return;
   runloop_path_join_names(str, sizeof(str), roms, count);
   /* the folder, or a state in it */
   if (!path_is_directory(runloop_st->name.savestate))
      path_basedir(runloop_st->name.savestate);
   fill_pathname_dir(runloop_st->name.savestate, str,
         FILE_PATH_STATE_EXTENSION, sizeof(runloop_st->name.savestate));
   fill_pathname(runloop_st->name.replay, runloop_st->name.savestate,
         FILE_PATH_BSV_EXTENSION, sizeof(runloop_st->name.replay));
}
