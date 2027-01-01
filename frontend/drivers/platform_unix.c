/* RetroArch - A frontend for libretro.
 * Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 * Copyright (C) 2011-2017 - Daniel De Matteis
 * Copyright (C) 2012-2015 - Jason Fetters
 * Copyright (C) 2012-2015 - Michael Lelli
 * Copyright (C) 2016-2019 - Andrés Suárez
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 * * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/utsname.h>
#include <sys/resource.h>
#include <sys/wait.h>

#ifdef __linux__
#include <sys/prctl.h>
#ifndef PR_SET_TIMERSLACK
#define PR_SET_TIMERSLACK 29
#endif
#include <linux/version.h>
#endif

#include <signal.h>
#include <rthreads/rthreads.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

/* Builds without config.h keep Game Mode; configure builds follow
 * --enable/--disable-gamemode. */
#include "gamemode_linux.h"
#if defined(RARCH_HAVE_GAMEMODE_LINUX) \
      && (!defined(HAVE_CONFIG_H) || defined(HAVE_GAMEMODE))
#define UNIX_GAMEMODE
#endif

#ifdef ANDROID
#include <android/log.h>
#include <android/native_window_jni.h>
#include <sys/system_properties.h>
#include <sys/stat.h>
#include "../../audio/device_list.h"
#include "../../audio/common/android_audio.h"
#ifdef HAVE_AAUDIO
#include "../../audio/audio_driver.h"
#endif
#ifdef HAVE_SAF
#include <vfs/vfs_implementation_saf.h>
#include "../../menu/menu_cbs.h"
#endif
#endif

#if defined(DINGUX)
#include "../../os/dingux/dingux_utils.h"
#endif

#include <boolean.h>
#include <retro_atomic.h>
#include <libretro.h>
#include <retro_dirent.h>
#include <retro_inline.h>
#include <compat/strl.h>
#include <compat/fopen_utf8.h>
#include "../../menu/menu_rows.h"
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <streams/file_stream.h>
/* Configure builds for desktop systems; a device firmware's bundle can
 * be older than the built-in one, so its makefiles leave this off. */
#if defined(HAVE_RETROSSL) && defined(HAVE_SYSTEM_CA) && !defined(ANDROID)
#define UNIX_SYSTEM_CA
#include <net/net_socket_ssl.h>
#endif
#include <string/stdstring.h>
#include <queues/task_queue.h>
#include <retro_timers.h>
#include <features/features_cpu.h>

#include "../frontend.h"
#include "../frontend_driver.h"
#include "../../defaults.h"
#include "../../msg_hash.h"
#include "../../paths.h"
#include "../../msg_hash_lbl_str.h"
#include "../../retroarch.h"
#include "../../configuration.h"
#include "../../verbosity.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#include "../../menu/menu_entries.h"
#else
#include "../../command.h"
#endif

#include "platform_unix.h"

#if defined(__linux__) && !defined(ANDROID)
#include "../../gfx/common/dbus_runtime.h"
#endif


#ifdef WEBOS
#include <formats/rjson.h>
#endif

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
#include "../../gfx/common/vulkan_custom_driver.h"
#endif

#ifdef ANDROID
static void frontend_unix_set_sustained_performance_mode(bool on);

enum
{
   /* Internal SDCARD writable */
   INTERNAL_STORAGE_WRITABLE = 1,
   /* Internal SDCARD not writable but the private app dir is */
   INTERNAL_STORAGE_APPDIR_WRITABLE,
   /* Internal SDCARD not writable at all */
   INTERNAL_STORAGE_NOT_WRITABLE
};

enum platform_android_flags
{
   PLAT_ANDROID_FLAG_GAME_CONSOLE_DEVICE = (1 << 0),
   PLAT_ANDROID_FLAG_ANDROID_TV_DEVICE   = (1 << 1),
   PLAT_ANDROID_FLAG_XPERIA_PLAY_DEVICE  = (1 << 2),
   /* A device quirk above picked the audio latency; the first-run
    * defaults leave it alone. */
   PLAT_ANDROID_FLAG_LATENCY_QUIRK       = (1 << 3)
};

static char app_dir[DIR_MAX_LENGTH];
static char apk_dir[DIR_MAX_LENGTH];
/* Where cores may load from: dataDir and nativeLibraryDir, realpath'd */
static char android_core_dirs[2][DIR_MAX_LENGTH];
/* dataDir by device and inode: it can be mounted at a second path that
 * realpath doesn't map to the first (/data/data beside /data/user/0 on
 * some devices) */
static struct stat android_data_dir_stat;
/* And any "<package>-" code folder of ours in the install folder:
 * Play installs move the code folder mid-session. */
static char android_install_dir[DIR_MAX_LENGTH];
static char android_code_prefix[NAME_MAX_LENGTH];
/* <dataDir>/cores, whatever DATADIR says */
static char android_cores_dir[PATH_MAX_LENGTH];
static char android_config_path[PATH_MAX_LENGTH];
/* Set in android_app_create on the UI thread, so the
 * permissionsResolved upcall can reach the app state before the
 * native thread has published g_android. */
static struct android_app *g_android_early = NULL;
unsigned storage_permissions             = 0;
struct android_app *g_android            = NULL;
static uint8_t g_platform_android_flags  = 0;

#ifdef HAVE_SAF
static struct retro_vfs_authorized_location *android_vfs_authorized_locations = NULL;
static size_t android_vfs_authorized_locations_count = 0;
/* A successful empty permission query has no array to mark it cached. */
static bool android_vfs_authorized_locations_valid = false;
#endif
#else
#define PROC_APM_PATH                    "/proc/apm"
#define PROC_ACPI_BATTERY_PATH           "/proc/acpi/battery"
#define PROC_ACPI_SYSFS_AC_ADAPTER_PATH  "/sys/class/power_supply/ACAD"
#define PROC_ACPI_SYSFS_BATTERY_PATH     "/sys/class/power_supply"
#define PROC_ACPI_AC_ADAPTER_PATH        "/proc/acpi/ac_adapter"
static char unix_cpu_model_name[64]      = {0};
static bool unix_cpu_model_read          = false;
#endif


#if (defined(__linux__) || defined(__HAIKU__) || defined(__unix__)) && !defined(ANDROID)
/* The narrator is a direct child, reaped with waitpid(WNOHANG): SIGCHLD
 * keeps its default action, so every other child stays waitable. */
static pid_t speak_pid                   = 0;
/* Narrators sent SIGTERM that had not exited yet: reaped on later calls. */
#define NARRATOR_STOPPING_MAX 4
static pid_t speak_stopping[NARRATOR_STOPPING_MAX];
#endif

/* Counts SIGINT/SIGTERM. Written by the signal handler and read by
 * the main thread and, through x11_alive(), the threaded video worker:
 * an atomic rather than a volatile sig_atomic_t, which is only safe
 * between a handler and the thread it interrupted. Lock-free for int,
 * so usable in the handler. */
static retro_atomic_int_t unix_sighandler_quit = RETRO_ATOMIC_INT_INITIALIZER(0);
/* The signals alone: the window system's own quit requests also land in
 * unix_sighandler_quit, and a video driver coming up clears those, but
 * never a signal that arrived meanwhile. */
static retro_atomic_int_t unix_sighandler_signals = RETRO_ATOMIC_INT_INITIALIZER(0);

#ifndef ANDROID
static enum frontend_fork unix_fork_mode = FRONTEND_FORK_NONE;
#endif

bool test_permissions(const char *path)
{
   char buf[PATH_MAX_LENGTH];
   bool ret                  = false;

   fill_pathname_join_special(buf, path, ".retroarch", sizeof(buf));
   ret = path_mkdir(buf);

   if (ret)
      rmdir(buf);

   return ret;
}

#ifdef ANDROID
/* forward declaration */
bool android_run_events(void *data);

/* Returns false when the command could not be queued. No
 * acknowledgement for it will ever arrive in that case, so a caller
 * that blocks on one must not take a ticket for it. */
bool android_app_write_cmd_arg(struct android_app *android_app,
      int8_t cmd, void *arg)
{
   struct android_app_msg msg;
   ssize_t ret;

   if (!android_app)
      return false;

   memset(&msg, 0, sizeof(msg));
   msg.cmd = cmd;
   msg.arg = arg;

   /* ART suspends threads with a signal, and the handler is not
    * guaranteed to carry SA_RESTART, so a write can come back short.
    * It cannot come back partial: PIPE_BUF-sized writes are atomic. */
   do
   {
      ret = write(android_app->msgwrite, &msg, sizeof(msg));
   } while (ret < 0 && errno == EINTR);

   if (ret == (ssize_t)sizeof(msg))
      return true;

   RARCH_ERR("[Android] Failed to queue app command %d.\n", (int)cmd);
   return false;
}

bool android_app_write_cmd(struct android_app *android_app, int8_t cmd)
{
   return android_app_write_cmd_arg(android_app, cmd, NULL);
}

static bool android_app_thread_gone(struct android_app *android_app)
{
   return (android_lifecycle_flags(&android_app->lc)
         & ANDROID_LC_EXITED) != 0;
}

static void android_app_set_input(struct android_app *android_app,
      AInputQueue* inputQueue)
{
   unsigned ticket;

   if (!android_app)
      return;

   ticket = android_lifecycle_last_ticket(&android_app->lc);
   if (     !android_app_thread_gone(android_app)
         && android_app_write_cmd_arg(android_app, APP_CMD_INPUT_CHANGED,
            inputQueue))
      ticket = android_lifecycle_ticket(&android_app->lc);

   android_lifecycle_wait(&android_app->lc, ANDROID_LC_UNTIL_DONE,
         (int)ticket, true, -1);
}

/* Replacing a live window posts two commands, so wait on the ticket of
 * the last one: the surface is only safe to hand back to the framework
 * once the app thread has worked through both. Posting neither leaves
 * 'ticket' at the last one answered and the wait falls through. */
static void android_app_set_window(struct android_app *android_app,
      ANativeWindow* window)
{
   unsigned ticket;

   if (!android_app)
      return;

   ticket = android_lifecycle_last_ticket(&android_app->lc);

   if (     !android_app_thread_gone(android_app)
         && android_app->posted_window
         && android_app_write_cmd(android_app, APP_CMD_TERM_WINDOW))
      ticket = android_lifecycle_ticket(&android_app->lc);

   android_app->posted_window = window;

   if (     !android_app_thread_gone(android_app)
         && window
         && android_app_write_cmd_arg(android_app, APP_CMD_INIT_WINDOW,
            window))
      ticket = android_lifecycle_ticket(&android_app->lc);

   android_lifecycle_wait(&android_app->lc, ANDROID_LC_UNTIL_DONE,
         (int)ticket, true, -1);
}

void android_second_surface_free(struct android_second_surface *node)
{
   ANativeWindow_release(node->window);
   free(node);
}

void android_second_display_request(unsigned ordinal, bool given_up)
{
   JNIEnv *env;
   unsigned number;
   struct android_app *android_app = (struct android_app*)g_android;
   struct android_second_display *second;

   if (!android_app || !android_app->setSecondDisplay)
      return;
   if (!(env = jni_thread_getenv()))
      return;
   second = &android_app->second_display;
   number = (unsigned)retro_atomic_fetch_add_int(&second->requests, 1) + 1;
   /* Before Java can act on the hide */
   if (given_up && !ordinal)
      retro_atomic_store_release_int(&second->released, (int)number);
   CALL_VOID_METHOD_PARAM(env, android_app->activity->clazz,
         android_app->setSecondDisplay, (jint)ordinal, (jint)number);
}

bool android_second_surface_renew(int generation)
{
   JNIEnv *env;
   struct android_app *android_app = (struct android_app*)g_android;

   if (     !android_app || !android_app->renewSecondSurface
         || !(env = jni_thread_getenv()))
      return false;
   CALL_VOID_METHOD_PARAM(env, android_app->activity->clazz,
         android_app->renewSecondSurface, (jint)generation);
   return true;
}

void android_blank_displays_request(const int *ids, unsigned count)
{
   JNIEnv *env;
   jintArray array;
   struct android_app *android_app = (struct android_app*)g_android;

   if (!android_app || !android_app->setBlankDisplays)
      return;
   if (!(env = jni_thread_getenv()))
      return;
   /* Java keeps the array, so every call makes its own */
   if (!(array = (*env)->NewIntArray(env, (jsize)count)))
   {
      JNI_EXCEPTION(env);
      return;
   }
   if (count)
      (*env)->SetIntArrayRegion(env, array, 0, (jsize)count,
            (const jint*)ids);
   CALL_VOID_METHOD_PARAM(env, android_app->activity->clazz,
         android_app->setBlankDisplays, array);
   (*env)->DeleteLocalRef(env, array);
}

void android_activity_move_request(int display_id, unsigned move)
{
   JNIEnv *env;
   struct android_app *android_app = (struct android_app*)g_android;

   if (!android_app)
      return;
   /* Not asked is a failure placement hears of on the next frame */
   if (     !android_app->moveToDisplay
         || display_id < 0
         || !(env = jni_thread_getenv()))
   {
      retro_atomic_store_release_int(
            &android_app->second_display.move_failed, (int)move);
      return;
   }
   CALL_VOID_METHOD_PARAM(env, android_app->activity->clazz,
         android_app->moveToDisplay, (jint)display_id, (jint)move);
}

unsigned android_activity_move_failed(void)
{
   struct android_app *android_app = (struct android_app*)g_android;
   return android_app ? (unsigned)retro_atomic_exchange_int(
         &android_app->second_display.move_failed, 0) : 0;
}

/* UI thread: the second display's window goes. Never waits for the
 * renderer: its own references keep the window alive, a frame still
 * drawing into it gets an error from the abandoned queue, and the
 * next frame lets it go (android_windows_poll()). */
static void android_second_surface_term(struct android_app *android_app)
{
   struct android_second_display *second = &android_app->second_display;
   struct android_second_surface *node   = (struct android_second_surface*)
      retro_atomic_exchange_ptr(&second->surface, NULL);

   if (node)
      android_second_surface_free(node);
   retro_atomic_store_release_int(&second->surface_gone,
         retro_atomic_load_acquire_int(&second->surface_generation));
   android_app->posted_second_window = NULL;
   android_app->posted_second_dims   = 0;
   /* A failure the going surface caused is not held against the next */
   if (!android_app_thread_gone(android_app))
      android_app_write_cmd(android_app, APP_CMD_SECOND_WINDOW_CHANGED);
}

/* Filled by SecondDisplayController on the UI thread just before the
 * native call that names it and read in place during that call, so
 * what it holds crosses JNI with nothing copied. The Java class's
 * SHARED_ sizes follow this layout. */
typedef struct android_second_shared
{
   /* For each pointer: VIDEO_POS_PACK, then id << 1 | down */
   int32_t touches[MAX_TOUCH * 2];
   /* For each display: id, connection, ANDROID_DISPLAY_ flags, and
    * VIDEO_SCALE_PACK of its size, 0 where unknown */
   int32_t displays[VIDEO_WINDOW_DISPLAYS_MAX * 4];
} android_second_shared_t;

static android_second_shared_t *android_second_shared = NULL;

/* Element @i of @strings into @s, "" for none */
static void android_jni_string_at(JNIEnv *env, jobjectArray strings,
      jsize i, char *s, size_t len)
{
   jstring str = (jstring)(*env)->GetObjectArrayElement(env, strings, i);
   s[0]        = '\0';
   if (!str)
      return;
   {
      const char *utf = (*env)->GetStringUTFChars(env, str, NULL);
      if (utf)
      {
         strlcpy(s, utf, len);
         (*env)->ReleaseStringUTFChars(env, str, utf);
      }
      else
         JNI_EXCEPTION(env);
   }
   (*env)->DeleteLocalRef(env, str);
}

JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeDisplaysChanged(
      JNIEnv *env, jclass clazz, jint count, jobjectArray names,
      jobjectArray models)
{
   jint i;
   video_window_display_t *list;
   struct android_app *android_app = g_android_early;
   const android_second_shared_t *shared = android_second_shared;

   if (!android_app || !shared || !names || !models)
      return;
   if (count > VIDEO_WINDOW_DISPLAYS_MAX)
      count = VIDEO_WINDOW_DISPLAYS_MAX;

   list = video_driver_lend_window_displays();
   for (i = 0; i < count; i++)
   {
      video_window_display_t *d = &list[i];
      const int32_t *fields     = &shared->displays[i * 4];
      int32_t bits              = fields[2];
      memset(d, 0, sizeof(*d));
      d->ordinal    = (unsigned)i + 1;
      d->id         = fields[0];
      d->connection = (fields[1] >= 0
            && fields[1] <= VIDEO_WINDOW_CONNECTION_TRANSITIVE)
         ? (unsigned)fields[1] : VIDEO_WINDOW_CONNECTION_UNKNOWN;
      d->own        = (bits & ANDROID_DISPLAY_OWN)      != 0;
      d->valid      = (bits & ANDROID_DISPLAY_VALID)    != 0;
      d->on         = (bits & ANDROID_DISPLAY_ON)       != 0;
      d->is_private = (bits & ANDROID_DISPLAY_PRIVATE)  != 0;
      d->physical   = (bits & ANDROID_DISPLAY_PHYSICAL) != 0;
      d->is_default = (bits & ANDROID_DISPLAY_DEFAULT)  != 0;
      /* Android never takes a Presentation on its default display. */
      d->refused    = d->is_default || (bits & ANDROID_DISPLAY_REFUSED) != 0;
      d->hdr        = (bits & ANDROID_DISPLAY_HDR)      != 0;
      d->hdr_known  = (bits & ANDROID_DISPLAY_HDR_KNOWN) != 0;
      d->type       = (bits & ANDROID_DISPLAY_EXTERNAL)
         ? VIDEO_WINDOW_TYPE_EXTERNAL
         : (bits & ANDROID_DISPLAY_INTERNAL)
         ? VIDEO_WINDOW_TYPE_INTERNAL : VIDEO_WINDOW_TYPE_UNKNOWN;
      d->dims       = (unsigned)fields[3];
      android_jni_string_at(env, names, i, d->name, sizeof(d->name));
      android_jni_string_at(env, models, i, d->model, sizeof(d->model));
   }

   video_driver_publish_lent_window_displays(count < 0 ? 0 : (unsigned)count,
         false);
   android_app_write_cmd(android_app, APP_CMD_SECOND_WINDOW_CHANGED);
}

JNIEXPORT jint JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeSurfaceChanged(
      JNIEnv *env, jclass clazz, jobject surface, jint width, jint height,
      jint request, jfloat peak_nits)
{
   ANativeWindow *window;
   struct android_second_surface *node;
   struct android_second_surface *stale;
   unsigned dims;
   int generation;
   struct android_app *android_app = g_android_early;
   struct android_second_display *second;

   if (!android_app || !surface || width <= 0 || height <= 0)
      return 0;
   if (!(window = ANativeWindow_fromSurface(env, surface)))
   {
      RARCH_ERR("[Android] Second display: its surface has no window.\n");
      return 0;
   }
   second     = &android_app->second_display;
   dims       = VIDEO_SCALE_PACK(width, height);
   generation = retro_atomic_load_acquire_int(&second->surface_generation);

   if (window == android_app->posted_second_window)
   {
      if (dims == android_app->posted_second_dims)
      {
         ANativeWindow_release(window);
         return generation;
      }
   }
   else
   {
      if (android_app->posted_second_window)
         android_second_surface_term(android_app);
      if (++generation <= 0)
         generation = 1;
      retro_atomic_store_release_int(&second->surface_generation,
            generation);
   }

   if (!(node = (struct android_second_surface*)malloc(sizeof(*node))))
   {
      ANativeWindow_release(window);
      return 0;
   }
   node->window                       = window;
   node->dims                         = dims;
   node->peak_nits                    = (float)peak_nits;
   node->generation                   = generation;
   node->request                      = (int)request;
   android_app->posted_second_window  = window;
   android_app->posted_second_dims    = dims;

   if ((stale = (struct android_second_surface*)retro_atomic_exchange_ptr(
               &second->surface, node)))
      android_second_surface_free(stale);
   android_app_write_cmd(android_app, APP_CMD_SECOND_WINDOW_CHANGED);
   return generation;
}

JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeSurfaceDestroyed(
      JNIEnv *env, jclass clazz)
{
   struct android_app *android_app = g_android_early;

   if (android_app && android_app->posted_second_window)
      android_second_surface_term(android_app);
}

/* UI thread: an app thread asleep in its looper while paused reads the
 * second display's rings only once woken */
static void android_second_wake(struct android_app *android_app)
{
   ALooper *looper = (ALooper*)retro_atomic_load_acquire_ptr(
         &android_app->looper_to_wake);
   if (looper)
      ALooper_wake(looper);
}

/* Whole records must divide the power-of-two ring at every wrap. */
typedef char android_second_touch_size_check[
      (sizeof(android_second_touch_t) == 16) ? 1 : -1];

/* A MotionEvent's pointers, read where Java wrote them: one crossing
 * and one wake for the event, whatever its finger count. Downs and
 * moves keep room in the ring for every finger's up. */
JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeTouches(
      JNIEnv *env, jclass clazz, jint count, jint generation)
{
   /* Ids whose last record written was a down; UI thread only */
   static uint32_t down_ids        = 0;
   retro_spsc_t *queue;
   size_t room;
   android_second_touch_t *span    = NULL;
   size_t available                = 0;
   size_t used                     = 0;
   jint i;
   bool wrote                      = false;
   struct android_app *android_app = g_android_early;
   const android_second_shared_t *shared = android_second_shared;

   if (!android_app || !shared)
      return;
   queue = &android_app->second_display.touches;
   if (!queue->buffer)
      return;
   if (count > MAX_TOUCH)
      count = MAX_TOUCH;
   room = retro_spsc_write_avail(queue) / sizeof(android_second_touch_t);
   for (i = 0; i < count; i++)
   {
      android_second_touch_t *touch;
      uint32_t bit;
      int32_t word     = shared->touches[i * 2 + 1];
      int32_t id       = word >> 1;
      bool down        = (word & 1) != 0;
#ifdef DEBUG_ANDROID_INPUT
      RARCH_LOG("[RA Input] Second display touch id=%d pos=%08x down=%d"
            " surface=%d\n", (int)id, (unsigned)shared->touches[i * 2],
            (int)down, (int)generation);
#endif
      /* MotionEvent ids are 0-31 */
      if (id < 0 || id > 31)
         continue;
      bit = (uint32_t)1 << id;
      if (down ? room <= MAX_TOUCH : (!room || !(down_ids & bit)))
         continue;

      /* Publish the event together unless the ring wraps. Only accepted
       * fingers occupy slots, so a skipped move leaves room for an up. */
      if (used == available)
      {
         void *slot;
         if (used)
            retro_spsc_write_end(queue, used * sizeof(*span));
         used      = 0;
         available = retro_spsc_write_begin(queue, &slot) / sizeof(*span);
         if (!available)
            break;
         span = (android_second_touch_t*)slot;
      }
      touch             = &span[used++];
      touch->pointer_id = id;
      touch->pos        = (uint32_t)shared->touches[i * 2];
      touch->generation = generation;
      touch->down       = down;
      if (down)
         down_ids |= bit;
      else
         down_ids &= ~bit;
      room--;
      wrote = true;
   }
   if (used)
      retro_spsc_write_end(queue, used * sizeof(*span));
   if (wrote)
      android_second_wake(android_app);
}

/* The memory the two sides share, once per Activity; its new controller
 * covers nothing yet */
JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeShare(
      JNIEnv *env, jclass clazz, jobject buffer)
{
   if ((*env)->GetDirectBufferCapacity(env, buffer)
         >= (jlong)sizeof(android_second_shared_t))
      android_second_shared = (android_second_shared_t*)
         (*env)->GetDirectBufferAddress(env, buffer);
   video_driver_blank_unused_resend();
}

/* Java could not start move @move, which
 * android_activity_move_request() asked for */
JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_SecondDisplayController_nativeMoveFailed(
      JNIEnv *env, jclass clazz, jint move)
{
   struct android_app *android_app = g_android_early;

   if (android_app)
      retro_atomic_store_release_int(
            &android_app->second_display.move_failed, (int)move);
}

/* Upper bound on how long a lifecycle callback will block waiting for the
 * app thread to pick the command up. The app thread only reads the command
 * pipe between frames, so anything that keeps it out of the looper - a core
 * load, a shader build - holds the UI thread here, and five seconds of that
 * is an ANR. */
#define ANDROID_ACTIVITY_STATE_TIMEOUT_US (3 * 1000 * 1000)

/* START/RESUME/PAUSE/STOP are notifications: the acknowledged state is
 * the app thread's and nothing acts on it but the waiter, so giving up on the
 * acknowledgement costs the caller nothing beyond returning before the app
 * thread has caught up. PAUSE and STOP are acknowledged once SRAM, core
 * options and the config have been written (see
 * android_input_flush_pending_state()), so while the wait lasts the
 * process cannot be killed with those unsaved.
 *
 * This does not generalise to android_app_set_window() or
 * android_app_set_input(), where returning early hands the framework an
 * ANativeWindow or AInputQueue the app thread still holds a reference to.
 * Those two must stay synchronous. */
static void android_app_set_activity_state(
      struct android_app *android_app, int8_t cmd)
{
   bool acked;

   if (!android_app)
      return;

   android_app_write_cmd(android_app, cmd);
   acked = android_lifecycle_wait(&android_app->lc, ANDROID_LC_UNTIL_STATE,
         cmd, true, ANDROID_ACTIVITY_STATE_TIMEOUT_US);

   if (!acked)
      RARCH_ERR("[Android] App thread did not acknowledge activity state"
            " %d.\n", (int)cmd);
}

/* Upper bound on how long onDestroy() will block waiting for the app
 * thread to unwind. ActivityManager gives a destroying activity on the
 * order of ten seconds before it stops waiting, so stay well inside
 * that: overrunning it buys nothing and turns a slow exit into an ANR. */
#define ANDROID_DESTROY_TIMEOUT_US (5 * 1000 * 1000)

/* App thread that onDestroy() gave up waiting for. It is still running
 * rarch_main() against the process-wide statics (task queue, drivers,
 * runloop), so a second app thread must not start until it has left. */
static sthread_t *android_app_orphan_thread = NULL;

static void android_app_free(struct android_app* android_app)
{
   bool acked;

   /* onDestroy() hands this whatever android_app_create() returned, and
    * that is NULL when the create failed.  The other four callbacks
    * that take the struct already tolerate it; this one dereferenced
    * it. */
   if (!android_app)
      return;

   /* Ask the thread to shut down, then wait for android_app_destroy()
    * to say it has finished. destroy_from_framework reaches the app
    * thread with the command: the pipe orders the two. */
   android_app->destroy_from_framework = 1;
   android_app_write_cmd(android_app, APP_CMD_DESTROY);

   acked = android_lifecycle_wait(&android_app->lc, ANDROID_LC_UNTIL_FLAGS,
         ANDROID_LC_DESTROYED, false, ANDROID_DESTROY_TIMEOUT_US);

   /* If the thread did not acknowledge it may still be running and still
    * holding references into this struct. Returning without joining lets
    * the framework proceed instead of blocking the UI thread forever;
    * leaking the allocation is the right trade against freeing memory a
    * live thread is using, and the process is being torn down anyway. */
   if (!acked)
   {
      RARCH_ERR("[Android] App thread did not acknowledge destroy; "
            "skipping teardown.\n");
      android_app_orphan_thread = android_app->thread;
      return;
   }

   sthread_join(android_app->thread);

   {
      ALooper *looper = (ALooper*)retro_atomic_exchange_ptr(
            &android_app->looper_to_wake, NULL);
      if (looper)
         ALooper_release(looper);
   }

   close(android_app->msgread);
   close(android_app->msgwrite);
   android_lifecycle_free(&android_app->lc);
   {
      struct android_second_surface *node = (struct android_second_surface*)
         retro_atomic_exchange_ptr(&android_app->second_display.surface,
               NULL);
      if (node)
         android_second_surface_free(node);
   }
   retro_spsc_free(&android_app->second_display.touches);
   retro_spsc_free(&android_app->input_reader.events);
   retro_eventcount_free(&android_app->input_reader.room);

   /* A re-created activity's create may have replaced it already */
   if (g_android_early == android_app)
      g_android_early = NULL;
   free(android_app);
}

static void onDestroy(ANativeActivity* activity)
{
   android_app_free((struct android_app*)activity->instance);
}

#ifdef HAVE_ANDROID_LIFECYCLE_HOOKS
/* Developer hooks: a script named 'switch' run when the activity starts,
 * and one named 'reset' run at teardown, for swapping builds and clearing
 * state on a development device. Absent scripts are not an error.
 *
 * The scripts live in the app's private data directory, which is 0700 and
 * therefore writable only by this app: a hook in shared storage would let
 * anything holding all-files access choose what runs here, with this
 * process's uid and permissions. There is no way to check that after the
 * fact - the FUSE layer over shared storage synthesises ownership, so a
 * stat() of a file another app wrote still reports this app as its owner.
 *
 * The script is handed to the shell to interpret rather than executed:
 * the data directory is exec-blocked for targetSdk 29 and above.
 *
 * Both call sites run on the app thread, so a script holds up the frame
 * loop for as long as it takes rather than a lifecycle callback, and the
 * 'reset' hook spends the teardown budget android_app_free() is waiting
 * out. Build with -DHAVE_ANDROID_LIFECYCLE_HOOKS; release packages do not
 * define it. */
void android_run_lifecycle_hook(struct android_app *android_app,
      const char *name)
{
   /* One buffer holds both the path and the command line: the path is
    * written past a fixed 'sh ' prefix, so the existence check reads
    * cmd + 3 and system() reads cmd. Quoting is unnecessary because the
    * path is the internal data directory, whose only variable component
    * is the package name - a Java identifier, so no whitespace and no
    * shell metacharacters. */
   char cmd[DIR_MAX_LENGTH];
   const char *base;

   if (!android_app || !android_app->activity)
      return;

   base = android_app->activity->internalDataPath;

   if (string_is_empty(base))
      return;

   strlcpy_lit(cmd, "sh ", sizeof(cmd));
   fill_pathname_join_special(cmd + 3, base, name, sizeof(cmd) - 3);

   if (!path_is_valid(cmd + 3))
      return;

   RARCH_LOG("[Android] Running lifecycle hook: %s.\n", cmd + 3);

   if (system(cmd) == -1)
      RARCH_ERR("[Android] Lifecycle hook failed to run: %s.\n", cmd + 3);
}
#endif

static void onStart(ANativeActivity* activity)
{
   android_app_set_activity_state((struct android_app*)
         activity->instance, APP_CMD_START);
}

static void onResume(ANativeActivity* activity)
{
   android_app_set_activity_state((struct android_app*)
         activity->instance, APP_CMD_RESUME);
}

static void* onSaveInstanceState(
      ANativeActivity* activity, size_t* outLen)
{
   /* RetroArch does not use the Android saved-instance-state blob.
    * android_app->savedState is only ever populated from the blob handed
    * to ANativeActivity_onCreate; nothing produces a new one, and the
    * APP_CMD_SAVE_STATE handler on the app thread did nothing but set
    * the acknowledgement flag.
    *
    * The upstream glue rendezvous here - write the command, wake the app
    * thread, block the UI thread on the condvar until it acknowledges -
    * therefore synchronised a field with no producer, once per
    * backgrounding and once per configuration change (so on every screen
    * rotation). Returning nothing skips the round trip entirely.
    *
    * Handing back the create-time blob, as the previous code did on the
    * first call, would only have re-saved state that was already
    * restored and is never consulted. */
   *outLen = 0;
   return NULL;
}

static void onPause(ANativeActivity* activity)
{
   android_app_set_activity_state((struct android_app*)
         activity->instance, APP_CMD_PAUSE);
}

static void onStop(ANativeActivity* activity)
{
   android_app_set_activity_state((struct android_app*)
         activity->instance, APP_CMD_STOP);
}

static void onConfigurationChanged(ANativeActivity *activity)
{
   android_app_write_cmd((struct android_app*)
         activity->instance, APP_CMD_CONFIG_CHANGED);
}

static void onLowMemory(ANativeActivity* activity)
{
   android_app_write_cmd((struct android_app*)
         activity->instance, APP_CMD_LOW_MEMORY);
}

static void onWindowFocusChanged(ANativeActivity* activity, int focused)
{
   android_app_write_cmd((struct android_app*)activity->instance,
         focused ? APP_CMD_GAINED_FOCUS : APP_CMD_LOST_FOCUS);
}

static void onNativeWindowCreated(ANativeActivity* activity,
      ANativeWindow* window)
{
   android_app_set_window((struct android_app*)activity->instance, window);
}

static void onNativeWindowDestroyed(ANativeActivity* activity,
      ANativeWindow* window)
{
   android_app_set_window((struct android_app*)activity->instance, NULL);
}

static void onInputQueueCreated(ANativeActivity* activity, AInputQueue* queue)
{
   android_app_set_input((struct android_app*)activity->instance, queue);
}

static void onInputQueueDestroyed(ANativeActivity* activity,
      AInputQueue* queue)
{
   android_app_set_input((struct android_app*)activity->instance, NULL);
}

static void onContentRectChanged(ANativeActivity *activity,
      const ARect *rect)
{
   struct android_app *instance = (struct android_app*)activity->instance;
   int width                    = rect->right  - rect->left;
   int height                   = rect->bottom - rect->top;

   /* The size before the flag, so a reader that observes @changed
    * cannot still see the previous size and build a swapchain at the
    * wrong resolution. */
   retro_atomic_store_release_int(&instance->content_rect.dims,
         (int)VIDEO_SCALE_PACK(width, height));
   retro_atomic_store_release_int(&instance->content_rect.changed, 1);
}

/* Kept as the tree-wide entry point name; the caching, the attach and
 * the detach-at-thread-exit all live in libretro-common's rjni now. */
JNIEnv *jni_thread_getenv(void)
{
   return rjni_env();
}

static void android_app_entry(void *data)
{
   struct android_app *android_app = (struct android_app*)data;
   char arguments[]  = "retroarch";
   char      *argv[] = {arguments,   NULL};
   int          argc = 1;

   sthread_setname("ra-main");

   rarch_main(argc, argv, data);

   /* Only two paths return here rather than exiting the process: an
    * init failure inside rarch_main() before its own shutdown
    * machinery runs, and the framework-destroy unwind (which
    * android_app_free() is already waiting out). This thread is the
    * sole consumer of the command pipe, so from here on no posted
    * command can ever be acknowledged: retire every outstanding
    * ticket by marking the consumer gone, or the next synchronous
    * lifecycle callback - surfaceDestroyed() into
    * android_app_set_window(NULL) - parks the Java UI thread on the
    * wait until ActivityManager declares an ANR. The struct outlives
    * this thread on every path: android_app_free() joins before
    * freeing and deliberately leaks it when it orphans the thread
    * instead. */
   android_lifecycle_set_flags(&android_app->lc, ANDROID_LC_EXITED);
}

static struct android_app* android_app_create(ANativeActivity* activity,
        void* savedState, size_t savedStateSize)
{
   int msgpipe[2];
   bool started;
   struct android_app *android_app;

   /* The activity can be recreated in the same process while the app
    * thread of the previous one is still unwinding. Two rarch_main()
    * instances share every static in the process, and the second one
    * to run task_queue_deinit() joins a worker the first has already
    * joined and freed, which bionic reports as an invalid pthread_t
    * and aborts on. Nothing on the app thread ever waits for the UI
    * thread, so the orphan always finishes on its own; waiting for it
    * here is the only ordering under which the new instance starts
    * from quiescent statics. */
   if (android_app_orphan_thread)
   {
      RARCH_WARN("[Android] Waiting for the previous app thread "
            "to exit before starting a new one.\n");
      sthread_join(android_app_orphan_thread);
      android_app_orphan_thread = NULL;
   }

   android_app = (struct android_app*)calloc(1, sizeof(*android_app));

   if (!android_app)
   {
      RARCH_ERR("Failed to initialize android_app.\n");
      return NULL;
   }
   android_app->activity = activity;
   g_android_early       = android_app;

   if (!android_lifecycle_init(&android_app->lc))
   {
      free(android_app);
      g_android_early = NULL;
      RARCH_ERR("Failed to initialize android_app lifecycle state.\n");
      return NULL;
   }

   if (savedState)
   {
      android_app->savedState     = malloc(savedStateSize);
      /* NULL-check before memcpy on the next line.  Android app
       * start with saved state is common (screen rotation,
       * backgrounding/restoration), so this is a realistic OOM
       * path on low-RAM devices.  On failure skip the saved-state
       * copy; android_app_entry will start cleanly without it.
       * We can't fail the whole android_app construction here
       * because the app-glue thread already expects to exist. */
      if (android_app->savedState)
      {
         android_app->savedStateSize = savedStateSize;
         memcpy(android_app->savedState, savedState, savedStateSize);
      }
   }

   if (pipe(msgpipe))
   {
      if (android_app->savedState)
        free(android_app->savedState);
      android_lifecycle_free(&android_app->lc);
      free(android_app);
      g_android_early = NULL;
      return NULL;
   }

   android_app->msgread  = msgpipe[0];
   android_app->msgwrite = msgpipe[1];

   /* A ring that cannot be made drops the second display's touches;
    * nothing else depends on them */
   retro_spsc_init(&android_app->second_display.touches,
         64 * sizeof(android_second_touch_t));

   android_app->thread   = sthread_create(android_app_entry, android_app);
   /* NULL-check sthread_create: on OOM the thread won't be
    * spawned and nothing will set ANDROID_LC_RUNNING, so the wait
    * below would block indefinitely.
    * Tear down the partially-constructed android_app (including
    * the just-created pipe fds) and bail. */
   if (!android_app->thread)
   {
      close(msgpipe[0]);
      close(msgpipe[1]);
      if (android_app->savedState)
         free(android_app->savedState);
      retro_spsc_free(&android_app->second_display.touches);
      android_lifecycle_free(&android_app->lc);
      free(android_app);
      g_android_early = NULL;
      RARCH_ERR("Failed to spawn android_app thread.\n");
      return NULL;
   }

   /* Wait for the thread to start, or to leave without ever having
    * started.  RUNNING is set in frontend_unix_init(), a long way
    * into rarch_main(); an init failure before that point returns from
    * android_app_entry() with it still clear, so EXITED is the other
    * way this wait ends.
    *
    * RUNNING is what decides the outcome: a thread that started and
    * then exited quickly can set both before the wait is even
    * entered, and that is a successful create. */
   android_lifecycle_wait(&android_app->lc, ANDROID_LC_UNTIL_FLAGS,
         ANDROID_LC_RUNNING | ANDROID_LC_EXITED, false, -1);
   started = (android_lifecycle_flags(&android_app->lc)
         & ANDROID_LC_RUNNING) != 0;

   if (!started)
   {
      /* Nothing was initialised, so there is no teardown to
       * orchestrate - and no reason to hand the framework an
       * android_app it would keep delivering lifecycle callbacks to.
       * The thread touches nothing after setting EXITED, so the join
       * completes and the struct is ours to free. */
      RARCH_ERR("[Android] App thread exited before it started.\n");
      sthread_join(android_app->thread);
      close(android_app->msgread);
      close(android_app->msgwrite);
      if (android_app->savedState)
         free(android_app->savedState);
      retro_spsc_free(&android_app->second_display.touches);
      android_lifecycle_free(&android_app->lc);
      free(android_app);
      g_android_early = NULL;
      return NULL;
   }

   return android_app;
}

/*
 * Native activity interaction (called from main thread)
 **/

void ANativeActivity_onCreate(ANativeActivity* activity,
      void* savedState, size_t savedStateSize)
{
   activity->callbacks->onDestroy               = onDestroy;
   activity->callbacks->onStart                 = onStart;
   activity->callbacks->onResume                = onResume;
   activity->callbacks->onSaveInstanceState     = onSaveInstanceState;
   activity->callbacks->onPause                 = onPause;
   activity->callbacks->onStop                  = onStop;
   activity->callbacks->onConfigurationChanged  = onConfigurationChanged;
   activity->callbacks->onLowMemory             = onLowMemory;
   activity->callbacks->onWindowFocusChanged    = onWindowFocusChanged;
   activity->callbacks->onNativeWindowCreated   = onNativeWindowCreated;
   activity->callbacks->onNativeWindowDestroyed = onNativeWindowDestroyed;
   activity->callbacks->onInputQueueCreated     = onInputQueueCreated;
   activity->callbacks->onInputQueueDestroyed   = onInputQueueDestroyed;
   activity->callbacks->onContentRectChanged    = onContentRectChanged;

   /* These are set only for the native activity,
    * and are reset when it ends. */
   ANativeActivity_setWindowFlags(activity, AWINDOW_FLAG_KEEP_SCREEN_ON
         | AWINDOW_FLAG_FULLSCREEN, 0);

   rjni_set_vm(activity->vm);

   activity->instance = android_app_create(activity,
         savedState, savedStateSize);
}

void frontend_android_get_manufacturer_model(char *s, size_t len)
{
   size_t _len;

   if (!s || len == 0)
      return;

   s[0] = '\0';
   /* Both properties are read in place, PROP_VALUE_MAX bytes each */
   if (len < PROP_VALUE_MAX * 2)
      return;

   __system_property_get("ro.product.manufacturer", s);
   s[0]      = (char)toupper((unsigned char)s[0]);
   _len      = strlen(s);
   s[_len++] = ' ';
   s[_len]   = '\0';
   __system_property_get("ro.product.model", s + _len);
}

void frontend_android_get_name(char *s, size_t len)
{
   char model[PROP_VALUE_MAX] = {0};

   if (!s || len == 0)
      return;

   /* In place where the caller has room for any property */
   if (len >= PROP_VALUE_MAX)
   {
      s[0] = '\0';
      __system_property_get("ro.product.model", s);
      return;
   }

   __system_property_get("ro.product.model", model);
   strlcpy(s, model, len);
}

void frontend_android_get_version(int32_t *major,
      int32_t *minor, int32_t *rel)
{
   char os_version_str[PROP_VALUE_MAX] = {0};
   __system_property_get("ro.build.version.release",
         os_version_str);
   *major  = 0;
   *minor  = 0;
   *rel    = 0;

   if (os_version_str[0])
   {
      int32_t *components[] = { major, minor, rel };
      const char *ptr = os_version_str;
      int i;

      for (i = 0; i < 3 && *ptr; i++)
      {
         char *end;
         long val = strtol(ptr, &end, 10);
         if (end == ptr)
            break;
         *components[i] = (int32_t)val;
         if (*end == '.')
            end++;
         ptr = end;
      }
   }
}

void frontend_android_get_version_sdk(int32_t *sdk)
{
   /* Read the property in-process, not by running getprop through
    * popen(), a fork and exec of a shell for one number: this is asked
    * on the startup path. */
   char os_version_str[PROP_VALUE_MAX] = {0};
   __system_property_get("ro.build.version.sdk", os_version_str);
   *sdk = 0;
   if (os_version_str[0])
      *sdk = (int32_t)strtol(os_version_str, NULL, 10);
}

static const char *android_audio_device_type(jint type)
{
   switch (type)
   {
      case 1:  return "earpiece";
      case 2:  return "speaker";
      case 3:  return "wired headset";
      case 4:  return "wired headphones";
      case 5:  return "analog line";
      case 6:  return "digital line";
      case 7:  return "Bluetooth SCO";
      case 8:  return "Bluetooth A2DP";
      case 9:  return "HDMI";
      case 10: return "HDMI ARC";
      case 11: return "USB device";
      case 12: return "USB accessory";
      case 13: return "dock";
      case 21: return "bus";
      case 22: return "USB headset";
      case 23: return "hearing aid";
      case 26: return "BLE headset";
      case 27: return "BLE speaker";
      case 29: return "HDMI eARC";
      case 30: return "BLE broadcast";
      default: break;
   }
   return NULL;
}

/* The product name is borrowed until ReleaseStringUTFChars. */
static void android_audio_append_output(struct audio_device_list *list,
      jint id, jint type, const char *name)
{
   const char *kind = android_audio_device_type(type);
   const char *label = name && *name ? name : "Unknown";
   size_t len = strlen(label) + 4; /* first digit, space and parentheses */
   jint remaining;
   char *entry;

   for (remaining = id / 10; remaining; remaining /= 10)
      len++;
   if (kind)
      len += 2 + strlen(kind);
   if (len > 255)
      len = 255;

   if (!(entry = audio_device_list_append_alloc(list, len, 0)))
      return;
   if (kind)
      snprintf(entry, len + 1, "%d (%s, %s)", (int)id, label, kind);
   else
      snprintf(entry, len + 1, "%d (%s)", (int)id, label);
}

static void android_audio_devices_list(struct audio_device_list *list, bool capture)
{
   jobjectArray devices;
   jobject activity;
   jsize i, count;
   JNIEnv *env = jni_thread_getenv();

   if (!env || !g_android || !g_android->activity || !(capture ? g_android->getAudioInputs : g_android->getAudioOutputs)
         || !g_android->getAudioOutputInfo || !g_android->getAudioOutputName)
      return;

   activity = g_android->activity->clazz;
   CALL_OBJ_METHOD(env, devices, activity, (capture ? g_android->getAudioInputs : g_android->getAudioOutputs));
   if (!devices)
      return;

   count = (*env)->GetArrayLength(env, devices);
   for (i = 0; i < count; i++)
   {
      jlong info;
      jint id, type;
      jobject dev = (*env)->GetObjectArrayElement(env, devices, i);
      if (!dev)
      {
         JNI_EXCEPTION(env);
         continue;
      }

      info = (*env)->CallLongMethod(env, activity, g_android->getAudioOutputInfo, dev);
      if ((*env)->ExceptionCheck(env))
      {
         (*env)->ExceptionDescribe(env);
         (*env)->ExceptionClear(env);
         (*env)->DeleteLocalRef(env, dev);
         continue;
      }
      id   = (jint)(info >> 32);
      type = (jint)info;

      /* Telephony and remote submix are not places to play to. */
      if (id > 0 && type != 18 && type != 25)
      {
         const char *name = NULL;
         jstring str = (jstring)(*env)->CallObjectMethod(env, activity,
               g_android->getAudioOutputName, dev);
         if ((*env)->ExceptionCheck(env))
         {
            (*env)->ExceptionDescribe(env);
            (*env)->ExceptionClear(env);
            str = NULL;
         }
         if (str)
         {
            name = (*env)->GetStringUTFChars(env, str, NULL);
            if (!name)
               JNI_EXCEPTION(env);
         }
         android_audio_append_output(list, id, type, name);
         if (name)
            (*env)->ReleaseStringUTFChars(env, str, name);
         if (str)
            (*env)->DeleteLocalRef(env, str);
      }
      (*env)->DeleteLocalRef(env, dev);
   }

   (*env)->DeleteLocalRef(env, devices);
}

struct audio_device_list *frontend_android_audio_outputs_new(void)
{
   struct audio_device_list *list = audio_device_list_new();
   if (list)
      android_audio_devices_list(list, false);
   return list;
}

struct audio_device_list *frontend_android_audio_inputs_new(void)
{
   struct audio_device_list *list = audio_device_list_new();
   if (list)
      android_audio_devices_list(list, true);
   return list;
}

bool frontend_android_microphone_permission(void)
{
   JNIEnv *env = jni_thread_getenv();
   jboolean granted;
   if (!env || !g_android || !g_android->activity || !g_android->ensureMicrophonePermission)
      return false;
   granted = (*env)->CallBooleanMethod(env, g_android->activity->clazz, g_android->ensureMicrophonePermission);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionClear(env);
      return false;
   }
   return granted == JNI_TRUE;
}

bool frontend_android_audio_device_caps(int32_t id,
      unsigned *max_channels, bool *ac3)
{
   JNIEnv *env;
   jlong caps;

   *max_channels = 0;
   *ac3          = false;
   if (id <= 0 || !g_android || !g_android->activity ||
       !g_android->getAudioDeviceCaps || !(env = jni_thread_getenv()))
      return false;

   caps = (*env)->CallLongMethod(env, g_android->activity->clazz,
         g_android->getAudioDeviceCaps, (jint)id);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionDescribe(env);
      (*env)->ExceptionClear(env);
      return false;
   }
   if (caps < 0)
      return false;

   *max_channels = (unsigned)(caps >> 1);
   *ac3          = (caps & 1) != 0;
   return true;
}

static bool device_is_xperia_play(const char *name)
{
   if (
            strstr(name, "R800x")
         || strstr(name, "R800at")
         || strstr(name, "R800i")
         || strstr(name, "R800a")
         || strstr(name, "R800")
         || strstr(name, "Xperia Play")
         || strstr(name, "SO-01D")
      )
      return true;

   return false;
}

/* TODO/FIXME - unfinished */
static bool device_is_game_console(const char *name)
{
   if (
            device_is_xperia_play(name)
         || strstr(name, "OUYA Console")
         || strstr(name, "GAMEMID_BT")
         || strstr(name, "S7800")
         || strstr(name, "XD\n")
         || strstr(name, "ARCHOS GAMEPAD")
         || strstr(name, "SHIELD Android TV")
         || strstr(name, "SHIELD\n")
      )
      return true;

   return false;
}

/* ---------------------------------------------------------------------
 * Derivation of launch parameters from the application context.
 *
 * Every device- and installation-derived value the Java launcher passes
 * as an intent extra can also be read here directly, so a launch of the
 * native activity without those extras behaves the same as one through
 * the launcher.  Extras always win; these run only for values still
 * unset after the intent has been read.
 * ------------------------------------------------------------------- */

/* Clear and report pending Java exceptions before continuing with JNI. */
static bool android_env_exception(JNIEnv *env, const char *what)
{
   if (!(*env)->ExceptionCheck(env))
      return false;
   (*env)->ExceptionClear(env);
   __android_log_print(ANDROID_LOG_WARN,
      "RetroArch", "[ENV] Derivation failed: %s.\n", what);
   return true;
}

/* A non-null element is a local reference owned by the caller.
 * Only a null result needs distinguishing from an array access error. */
static jstring android_env_string_element(JNIEnv *env, jobjectArray array,
      jsize index, const char *what)
{
   jstring value = (jstring)(*env)->GetObjectArrayElement(env, array, index);
   if (!value)
      android_env_exception(env, what);
   return value;
}

/* Consume the local reference. An empty string preserves the default. */
static bool android_env_jstring_copy(JNIEnv *env, jstring jstr,
      char *buf, size_t len, const char *what)
{
   const char *utf;
   if (!jstr)
   {
      android_env_exception(env, what);
      return false;
   }
   utf = (*env)->GetStringUTFChars(env, jstr, NULL);
   if (!utf)
   {
      android_env_exception(env, what);
      (*env)->DeleteLocalRef(env, jstr);
      return false;
   }
   if (*utf)
      strlcpy(buf, utf, len);
   (*env)->ReleaseStringUTFChars(env, jstr, utf);
   (*env)->DeleteLocalRef(env, jstr);
   return (*buf != '\0');
}

/* Always read core locations from ApplicationInfo, never launch extras. */
static bool android_env_appinfo_string(JNIEnv *env, jobject appinfo,
      jclass appinfo_class, const char *name, char *buf, size_t len)
{
   jfieldID fid = (*env)->GetFieldID(env, appinfo_class, name, "Ljava/lang/String;");
   *buf = '\0';
   if (!fid)
   {
      android_env_exception(env, name);
      return false;
   }
   return android_env_jstring_copy(env,
         (jstring)(*env)->GetObjectField(env, appinfo, fid), buf, len, name);
}

/* sourceDir is <install dir>/[~~X/]<package>-Y/base.apk. */
static bool android_env_derive_install_dir(JNIEnv *env,
      jobject appinfo, jclass appinfo_class)
{
   char *s;
   size_t _len;
   if (!android_env_appinfo_string(env, appinfo, appinfo_class,
            "sourceDir", android_install_dir, sizeof(android_install_dir)))
      return false;
   if (!*apk_dir)
      strlcpy(apk_dir, android_install_dir, sizeof(apk_dir));
   if (!android_env_appinfo_string(env, appinfo, appinfo_class,
            "packageName", android_code_prefix, sizeof(android_code_prefix)))
      return false;
   _len = strlcat(android_code_prefix, "-", sizeof(android_code_prefix));
   if (_len >= sizeof(android_code_prefix))
      return false;
   if (     !path_resolve_realpath(android_install_dir,
               sizeof(android_install_dir), true)
         || !(s = strrchr(android_install_dir, '/')))
      return false;
   *s = '\0';
   if (     !(s = strrchr(android_install_dir, '/'))
         || strncmp(s + 1, android_code_prefix, _len))
      return false;
   *s = '\0';
   if ((s = strrchr(android_install_dir, '/')) && s[1] == '~' && s[2] == '~')
      *s = '\0';
   return (*android_install_dir != '\0');
}

/* getApplicationInfo().dataDir / .sourceDir for absent DATADIR / APK,
 * and the core folders, which no extra may move. */
static void android_env_derive_application_info(JNIEnv *env, jobject activity,
      jclass activity_class)
{
   static const char *core_dir_fields[] = { "dataDir", "nativeLibraryDir" };
   size_t i;
   jclass appinfo_class;
   jmethodID get_application_info;
   jobject appinfo;

   get_application_info = (*env)->GetMethodID(env, activity_class,
         "getApplicationInfo", "()Landroid/content/pm/ApplicationInfo;");
   if (!get_application_info)
   {
      android_env_exception(env, "getApplicationInfo lookup");
      return;
   }
   appinfo = (*env)->CallObjectMethod(env, activity, get_application_info);
   if (android_env_exception(env, "getApplicationInfo") || !appinfo)
      return;
   appinfo_class = (*env)->GetObjectClass(env, appinfo);
   if (!appinfo_class)
   {
      android_env_exception(env, "ApplicationInfo class");
      (*env)->DeleteLocalRef(env, appinfo);
      return;
   }

   for (i = 0; i < ARRAY_SIZE(android_core_dirs); i++)
   {
      bool found = android_env_appinfo_string(env, appinfo, appinfo_class,
            core_dir_fields[i], android_core_dirs[i], sizeof(android_core_dirs[i]));
      /* Keep the original dataDir before resolving the core location. */
      if (!i && found && !*app_dir)
         strlcpy(app_dir, android_core_dirs[i], sizeof(app_dir));
      if (     !found
            || !path_resolve_realpath(android_core_dirs[i],
                  sizeof(android_core_dirs[i]), true)
            || (!i && stat(android_core_dirs[i], &android_data_dir_stat)))
         *android_core_dirs[i] = '\0';
      __android_log_print(ANDROID_LOG_INFO,
         "RetroArch", "[ENV] Core folder: \"%s\".\n", android_core_dirs[i]);
   }
   *android_cores_dir = '\0';
   if (*android_core_dirs[0])
      fill_pathname_join_special(android_cores_dir, android_core_dirs[0],
            "cores", sizeof(android_cores_dir));
   if (!android_env_derive_install_dir(env, appinfo, appinfo_class))
   {
      *android_install_dir = '\0';
      *android_code_prefix = '\0';
      __android_log_print(ANDROID_LOG_INFO, "RetroArch",
         "[ENV] Core folder: no install folder found.\n");
   }
   else
      __android_log_print(ANDROID_LOG_INFO, "RetroArch",
         "[ENV] Core folder: \"%s\" (%s*).\n",
         android_install_dir, android_code_prefix);
   (*env)->DeleteLocalRef(env, appinfo_class);
   (*env)->DeleteLocalRef(env, appinfo);
}

static bool android_core_real_path_allowed(char *real_path, size_t len)
{
   struct stat st;
   const char *s;
   char *slash;
   size_t _len;
   size_t i;

   for (i = 0; i < ARRAY_SIZE(android_core_dirs); i++)
   {
      _len = strlen(android_core_dirs[i]);
      if (     _len
            && !strncmp(real_path, android_core_dirs[i], _len)
            && real_path[_len] == '/')
         return true;
   }
   /* Or under dataDir mounted elsewhere: rewritten to dataDir's own
    * path, so the open doesn't go back through folders another app may
    * swap. The rest is inside dataDir, which only the app writes. */
   _len = strlen(android_core_dirs[0]);
   for (slash = real_path + 1; _len && (slash = strchr(slash, '/')); slash++)
   {
      int ret;
      *slash = '\0';
      ret    = lstat(real_path, &st);
      *slash = '/';
      if (     !ret
            && st.st_dev == android_data_dir_stat.st_dev
            && st.st_ino == android_data_dir_stat.st_ino)
      {
         size_t rest = strlen(slash) + 1;
         if (_len + rest > len)
            return false;
         memmove(real_path + _len, slash, rest);
         memcpy(real_path, android_core_dirs[0], _len);
         return true;
      }
   }
   /* <install dir>/[~~X/]<package>-Y/... */
   _len = strlen(android_install_dir);
   if (     !_len
         || strncmp(real_path, android_install_dir, _len)
         || real_path[_len] != '/')
      return false;
   s = real_path + _len + 1;
   if (s[0] == '~' && s[1] == '~')
   {
      if (!(s = strchr(s, '/')))
         return false;
      s++;
   }
   _len = strlen(android_code_prefix);
   return (!strncmp(s, android_code_prefix, _len)
         && s[_len] != '/'
         && strchr(s + _len, '/'));
}

bool android_core_path_resolve(const char *path, char *s, size_t len)
{
   if (     !path || !*path
         || strlcpy(s, path, len) >= len
         || !path_resolve_realpath(s, len, true)
         || !android_core_real_path_allowed(s, len))
   {
      if (len)
         *s = '\0';
      return false;
   }
   return true;
}

const char *android_app_cores_dir(void)
{
   return *android_cores_dir ? android_cores_dir : NULL;
}

/* Individual lookup for older activities and the optional safe-start key. */
static jstring android_env_string_extra(JNIEnv *env, struct android_app *app,
      jobject intent, const char *name)
{
   jstring key, value;
   if (!intent || !app->getStringExtra)
      return NULL;
   key = (*env)->NewStringUTF(env, name);
   if (!key)
   {
      android_env_exception(env, name);
      return NULL;
   }
   value = (jstring)(*env)->CallObjectMethod(env, intent, app->getStringExtra, key);
   (*env)->DeleteLocalRef(env, key);
   return android_env_exception(env, name) ? NULL : value;
}

static void android_env_launch_paths(JNIEnv *env, struct android_app *app,
      jobject intent, struct rarch_main_wrap *args)
{
   static char core_path[PATH_MAX_LENGTH];
   static char content_path[PATH_MAX_LENGTH];
   /* Order matches RetroActivityCommon.getLaunchPaths(). */
   static const struct
   {
      const char *key;
      char *buf;
      size_t size;
   } paths[] = {
      { "CONFIGFILE", android_config_path, sizeof(android_config_path) },
      { "LIBRETRO",   core_path, sizeof(core_path) },
      { "ROM",        content_path, sizeof(content_path) },
      { "SDCARD",     internal_storage_path, sizeof(internal_storage_path) },
      { "APK",        apk_dir, sizeof(apk_dir) },
      { "EXTERNAL",   internal_storage_app_path, sizeof(internal_storage_app_path) },
      { "DATADIR",    app_dir, sizeof(app_dir) }
   };
   jobjectArray values = NULL;
   unsigned i;

   if (!intent)
      return;
   if (app->getLaunchPaths)
   {
      values = (jobjectArray)(*env)->CallObjectMethod(env,
            app->activity->clazz, app->getLaunchPaths, intent);
      if (android_env_exception(env, "getLaunchPaths"))
         values = NULL;
      else if (!values)
         return;
      else if ((*env)->GetArrayLength(env, values) != (jsize)ARRAY_SIZE(paths))
      {
         (*env)->DeleteLocalRef(env, values);
         values = NULL;
      }
   }

   for (i = 0; i < ARRAY_SIZE(paths); i++)
   {
      char *buf = paths[i].buf;
      jstring value;
      if (values)
         value = android_env_string_element(env, values, (jsize)i, paths[i].key);
      else
         value = android_env_string_extra(env, app, intent, paths[i].key);
      if (!value)
         continue;

      /* An empty config extra leaves the current config path intact. */
      if (buf != android_config_path)
         *buf = '\0';
      if (!android_env_jstring_copy(env, value, buf, paths[i].size, paths[i].key))
         continue;
      __android_log_print(ANDROID_LOG_INFO,
            "RetroArch", "[ENV] %s: \"%s\".\n", paths[i].key, buf);
      if (!args)
         continue;
      if (buf == android_config_path)
         args->config_path = buf;
      else if (buf == core_path)
         args->libretro_path = buf;
      else if (buf == content_path)
         args->content_path = buf;
   }
   if (values)
      (*env)->DeleteLocalRef(env, values);
}

/* Keep strtoul semantics for launcher overrides, including decimal prefixes. */
static unsigned android_env_version_code(JNIEnv *env,
      struct android_app *app, jobject intent)
{
   unsigned version = 0;

   if (intent && app->getVersionCodeExtra)
   {
      jstring extra = (jstring)(*env)->CallObjectMethod(env,
            app->activity->clazz, app->getVersionCodeExtra, intent);
      if (!android_env_exception(env, "getVersionCodeExtra") && extra)
      {
         const char *text = (*env)->GetStringUTFChars(env, extra, NULL);
         if (text)
         {
            version = (unsigned)strtoul(text, NULL, 10);
            (*env)->ReleaseStringUTFChars(env, extra, text);
         }
         else
            android_env_exception(env, "VERSIONCODE value");
         (*env)->DeleteLocalRef(env, extra);
      }
   }
   if (!version && app->getInstalledVersionCode)
   {
      jint code = (*env)->CallIntMethod(env, app->activity->clazz,
            app->getInstalledVersionCode);
      if (!android_env_exception(env, "getInstalledVersionCode"))
         version = (unsigned)code;
   }
   return version;
}

/* Launch extras override existing defaults, then device properties fill gaps. */
static void android_env_audio_defaults(JNIEnv *env,
      struct android_app *app, jobject intent)
{
   jlong audio;

   if (!app->getAudioDefaults)
      return;

   audio = (*env)->CallLongMethod(env, app->activity->clazz,
         app->getAudioDefaults, intent,
         (jint)g_defaults.settings_out_sample_rate,
         (jint)g_defaults.settings_out_block_frames);
   if (android_env_exception(env, "getAudioDefaults"))
      return;

   g_defaults.settings_out_sample_rate  = (int32_t)((uint64_t)audio >> 32);
   g_defaults.settings_out_block_frames = (int32_t)(uint32_t)audio;
}

/* Resolve only paths needed for this launch. Java keeps the File objects. */
static bool android_env_storage_path(JNIEnv *env, jobject activity,
      jclass activity_class, const char *name, char *buf, size_t len)
{
   jmethodID method;
   jstring path;

   method = (*env)->GetMethodID(env, activity_class, name, "()Ljava/lang/String;");
   if (!method)
   {
      android_env_exception(env, name);
      return false;
   }

   path = (jstring)(*env)->CallObjectMethod(env, activity, method);
   if (android_env_exception(env, name) || !path)
      return false;
   return android_env_jstring_copy(env, path, buf, len, name);
}

/* Only lend the framework's files directory to config discovery. Neither
 * an EXTERNAL override nor the shared fallback identifies that directory. */
static const char *android_env_derive_storage(JNIEnv *env, jobject activity,
      jclass activity_class)
{
   if (!*internal_storage_path)
      android_env_storage_path(env, activity, activity_class, "getSharedStoragePath",
            internal_storage_path, sizeof(internal_storage_path));
   if (*internal_storage_app_path)
      return NULL;
   if (android_env_storage_path(env, activity, activity_class, "getExternalFilesPath",
            internal_storage_app_path, sizeof(internal_storage_app_path)))
      return internal_storage_app_path;
   if (*internal_storage_path)
      strlcpy(internal_storage_app_path, internal_storage_path,
            sizeof(internal_storage_app_path));
   return NULL;
}

/* Prefer an existing external config, then an existing internal config.
 * For a new config prefer the app-external directory when available. */
static void android_env_derive_config_path(JNIEnv *env, jobject activity,
      jclass activity_class, const char *external)
{
   static char external_buf[DIR_MAX_LENGTH];
   static char internal[DIR_MAX_LENGTH];

   if (!external)
   {
      *external_buf = '\0';
      if (android_env_storage_path(env, activity, activity_class, "getExternalFilesPath",
               external_buf, sizeof(external_buf)))
         external = external_buf;
   }
   else if (strlen(external) >= sizeof(external_buf))
   {
      /* Keep the same directory limit as an independent lookup. */
      strlcpy(external_buf, external, sizeof(external_buf));
      external = external_buf;
   }

   if (external)
   {
      fill_pathname_join(android_config_path, external, "retroarch.cfg",
            sizeof(android_config_path));
      if (path_is_valid(android_config_path))
         return;
   }

   *internal = '\0';
   if (!android_env_storage_path(env, activity, activity_class, "getInternalFilesPath",
            internal, sizeof(internal)))
      return;

   fill_pathname_join(android_config_path, internal, "retroarch.cfg",
         sizeof(android_config_path));
   if (external && !path_is_valid(android_config_path))
      fill_pathname_join(android_config_path, external, "retroarch.cfg",
            sizeof(android_config_path));
}

bool test_permissions_android(const char *path)
{
   char buf[PATH_MAX_LENGTH];
   bool ret                  = false;

   __android_log_print(ANDROID_LOG_INFO,
      "RetroArch", "Testing permissions for %s\n",path);

   fill_pathname_join_special(buf, path, ".retroarch", sizeof(buf));
   ret = path_mkdir(buf);

   __android_log_print(ANDROID_LOG_INFO,
      "RetroArch", "Create %s in %s %s\n", buf, path,
      ret ? "true" : "false");

   if (ret)
      rmdir(buf);

   return ret;
}

static void frontend_android_shutdown(bool unused)
{
   (void)unused;
   /* Cleaner approaches don't work sadly. */
   exit(0);
}

#ifdef HAVE_SAF
static void android_vfs_authorized_locations_free(void)
{
   size_t i;

   android_vfs_authorized_locations_valid = false;
   if (!android_vfs_authorized_locations)
      return;

   for (i = 0; i < android_vfs_authorized_locations_count; i++)
      free((void*)android_vfs_authorized_locations[i].path);

   free(android_vfs_authorized_locations);
   android_vfs_authorized_locations       = NULL;
   android_vfs_authorized_locations_count = 0;
}

static jobjectArray android_saf_persisted_trees(JNIEnv *env)
{
   jobjectArray trees;

   if (!g_android->activity || !g_android->getPersistedSafTrees)
      return NULL;
   trees = (jobjectArray)(*env)->CallObjectMethod(env,
         g_android->activity->clazz, g_android->getPersistedSafTrees);
   return android_env_exception(env, "getPersistedSafTrees") ? NULL : trees;
}

/* The serialized path owns its bytes. Release the URI before calling
 * into the menu or handing the path to the VFS. */
static char *android_saf_serialize_tree(JNIEnv *env, jstring tree)
{
   const char *uri;
   char *path;

   if (!tree)
      return NULL;
   uri = (*env)->GetStringUTFChars(env, tree, NULL);
   if (!uri)
   {
      android_env_exception(env, "SAF tree URI");
      return NULL;
   }
   path = retro_vfs_path_join_saf(uri, "");
   (*env)->ReleaseStringUTFChars(env, tree, uri);
   return path;
}

static char *android_saf_tree_path(JNIEnv *env, jobjectArray trees, jsize i)
{
   jstring tree = android_env_string_element(env, trees, i, "SAF tree");
   char *path;

   if (!tree)
      return NULL;
   path = android_saf_serialize_tree(env, tree);
   (*env)->DeleteLocalRef(env, tree);
   return path;
}

static bool android_vfs_authorized_locations_refresh(void)
{
   JNIEnv *env;
   jobjectArray trees;
   jsize count;
   jsize i;

   android_vfs_authorized_locations_free();

   if (!g_android || !g_android->have_saf || !(env = jni_thread_getenv()))
      return false;
   if (!(trees = android_saf_persisted_trees(env)))
      return false;

   count = (*env)->GetArrayLength(env, trees);
   if (count > 0)
   {
      const char *label = msg_hash_to_str(MSG_REMOVABLE_STORAGE);
      android_vfs_authorized_locations =
         (struct retro_vfs_authorized_location*)calloc(
               (size_t)count, sizeof(*android_vfs_authorized_locations));
      if (!android_vfs_authorized_locations)
      {
         (*env)->DeleteLocalRef(env, trees);
         return false;
      }

      for (i = 0; i < count; ++i)
      {
         struct retro_vfs_authorized_location *location;
         char *path = android_saf_tree_path(env, trees, i);
         if (!path)
            continue;
         location = &android_vfs_authorized_locations[android_vfs_authorized_locations_count++];
         location->path  = path;
         /* All entries borrow the same static translation or literal. */
         location->label = label ? label : "Storage";
      }
   }
   (*env)->DeleteLocalRef(env, trees);
   android_vfs_authorized_locations_valid = true;
   return true;
}

bool android_get_vfs_authorized_locations(
      struct retro_vfs_authorized_locations *locations)
{
   if (!g_android || !g_android->have_saf)
      return false;

   if (!locations)
      return true;

   if (!android_vfs_authorized_locations_valid && !android_vfs_authorized_locations_refresh())
      return false;

   locations->locations = android_vfs_authorized_locations;
   locations->count     = android_vfs_authorized_locations_count;

   return true;
}

void android_show_saf_tree_picker(void)
{
   JNIEnv *env;

   if (!g_android || !g_android->have_saf)
      return;

   env = jni_thread_getenv();
   if (!env)
      return;

   CALL_VOID_METHOD(env, g_android->activity->clazz, g_android->requestOpenDocumentTree);
}
#endif

/*
 * Class:     com_retroarch_browser_retroactivity_RetroActivityCommon
 * Method:    safTreeAdded
 * Signature: (Ljava/lang/String;)V
 */
/* Signals from the Java UI thread that the startup storage-permission
 * flow has finished, releasing the gate in frontend_unix_init.  The
 * wake is sticky, so a signal that lands before the native thread has
 * reached the gate is not lost; a signal before the looper exists is
 * covered by the gate re-checking the state before every poll. */
JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_RetroActivityCommon_permissionsResolved
      (JNIEnv *env, jobject this_obj, jboolean granted)
{
   struct android_app *android_app = g_android_early;
   ALooper *looper                 = NULL;

   if (!android_app)
      return;

   android_lifecycle_set_flags(&android_app->lc, ANDROID_LC_PERM_RESOLVED
         | (granted ? ANDROID_LC_PERM_GRANTED : 0));
   /* Against the app thread's store of the looper and its re-check of
    * the flag: one side or the other sees the other's write. */
   retro_atomic_thread_fence_seq_cst();
   looper = (ALooper*)retro_atomic_load_acquire_ptr(
         &android_app->looper_to_wake);

   if (looper)
      ALooper_wake(looper);

   __android_log_print(ANDROID_LOG_INFO,
      "RetroArch", "[ENV] Storage permission resolved (granted: %d).\n",
      granted ? 1 : 0);
}

JNIEXPORT void JNICALL Java_com_retroarch_browser_retroactivity_RetroActivityCommon_safTreeAdded
      (JNIEnv *env, jobject this_obj, jstring tree_obj)
{
#ifdef HAVE_SAF
#ifdef HAVE_MENU
   char *serialized_path = android_saf_serialize_tree(env, tree_obj);
   if (serialized_path)
   {
      generic_action_ok_displaylist_push(
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILE_BROWSER_OPEN_PICKER),
            serialized_path,
            MENU_ENUM_LABEL_FAVORITES_STR,
            MENU_SETTING_ACTION,
            0,
            0,
            ACTION_OK_DL_CONTENT_LIST);
      free(serialized_path);
   }
#endif
   android_vfs_authorized_locations_refresh();
#endif
}

#elif !defined(DINGUX)
static bool make_proc_acpi_key_val(char **_ptr, char **_key, char **_val)
{
    char *ptr = *_ptr;

    while (*ptr == ' ')
        ptr++;  /* skip whitespace. */

    if (*ptr == '\0')
        return false;  /* EOF. */

    *_key = ptr;

    while ((*ptr != ':') && (*ptr != '\0'))
        ptr++;

    if (*ptr == '\0')
        return false;  /* (unexpected) EOF. */

    *(ptr++) = '\0';  /* terminate the key. */

    while (*ptr == ' ')
        ptr++;  /* skip whitespace. */

    if (*ptr == '\0')
        return false;  /* (unexpected) EOF. */

    *_val = ptr;

    while ((*ptr != '\n') && (*ptr != '\0'))
        ptr++;

    if (*ptr != '\0')
        *(ptr++) = '\0';  /* terminate the value. */

    *_ptr = ptr;  /* store for next time. */
    return true;
}

static void check_proc_acpi_battery(const char * node, bool * have_battery,
      bool * charging, int *seconds, int *percent)
{
   char basenode[512];
   char path[PATH_MAX_LENGTH];
   int64_t length    = 0;
   char         *ptr = NULL;
   char  *buf        = NULL;
   char  *buf_info   = NULL;
   char         *key = NULL;
   char         *val = NULL;
   bool       charge = false;
   bool       choose = false;
   int       maximum = -1;
   int     remaining = -1;
   int          secs = -1;
   int           pct = -1;

   fill_pathname_join_special(basenode, PROC_ACPI_BATTERY_PATH,
         node, sizeof(basenode));
   fill_pathname_join_special(path, basenode, "state", sizeof(path));

   if (!filestream_exists(path))
      goto end;

   if (!filestream_read_file(path, (void**)&buf, &length))
      goto end;

   fill_pathname_join_special(path, basenode, "info", sizeof(path));
   if (!filestream_read_file(path, (void**)&buf_info, &length))
      goto end;

   ptr = &buf[0];

   while (make_proc_acpi_key_val(&ptr, &key, &val))
   {
      if (string_is_equal(key, "present"))
      {
         if (string_is_equal(val, "yes"))
            *have_battery = true;
      }
      else if (string_is_equal(key, "charging state"))
      {
         if (string_is_equal(val, "charging"))
            charge = true;
         else if (string_is_equal(val, "charging/discharging"))
            charge = true;
      }
      else if (string_is_equal(key, "remaining capacity"))
      {
         /* "<number> mAh": parse, then check what follows */
         char *endptr = NULL;
         long  _val   = strtol(val, &endptr, 10);
         if (endptr != val && *endptr == ' ')
            remaining = (int)_val;
      }
   }

   ptr = &buf_info[0];

   while (make_proc_acpi_key_val(&ptr, &key, &val))
   {
      if (string_is_equal(key, "design capacity"))
      {
         char *endptr = NULL;
         long  _val   = strtol(val, &endptr, 10);
         if (endptr != val && *endptr == ' ')
            maximum = (int)_val;
      }
   }

   /* maximum is the divisor */
   if ((maximum > 0) && (remaining >= 0))
   {
      pct = (int) ((((float) remaining) / ((float) maximum)) * 100.0f);
      if (pct < 0)
         pct = 0;
      if (pct > 100)
         pct = 100;
   }

   /* !!! FIXME: calculate (secs). */

   /*
    * We pick the battery that claims to have the most minutes left.
    *  (failing a report of minutes, we'll take the highest percent.)
    */
   if ((secs < 0) && (*seconds < 0))
   {
      if ((pct < 0) && (*percent < 0))
         choose = true;  /* at least we know there's a battery. */
      if (pct > *percent)
         choose = true;
   }
   else if (secs > *seconds)
      choose = true;

   if (choose)
   {
      *seconds  = secs;
      *percent  = pct;
      *charging = charge;
   }

end:
   if (buf_info)
      free(buf_info);
   if (buf)
      free(buf);
   buf      = NULL;
   buf_info = NULL;
}
static void check_proc_acpi_sysfs_battery(const char *node,
      bool *have_battery, bool *charging, int *seconds,
      int *percent, int *valid_pct_idx)
{
   char basenode[512];
   char path[PATH_MAX_LENGTH];
   char        *buf  = NULL;
   char         *ptr = NULL;
   char         *key = NULL;
   char         *val = NULL;
   bool       charge = false;
   bool       choose = false;
   unsigned capacity = 0;
   int64_t length    = 0;
   int       maximum = -1;
   int     remaining = -1;
   int          secs = -1;
   int           pct = -1;

   /* Stat type. Avoid unknown or device supplies. Missing is considered System. */
   fill_pathname_join_special(basenode, PROC_ACPI_SYSFS_BATTERY_PATH,
         node, sizeof(basenode));
   fill_pathname_join_special(path, basenode, "scope", sizeof(path));

   if (filestream_exists(path) != 0)
   {
      if (filestream_read_file(path, (void**)&buf, &length) == 1 && buf)
      {
         if (strstr((char*)buf, "Unknown"))
            goto end;
         else if (strstr((char*)buf, "Device"))
            goto end;
         free(buf);
         buf = NULL;
      }
   }

   fill_pathname_join_special(path, basenode, "type", sizeof(path));

   if (!filestream_exists(path))
      goto status;

   if (filestream_read_file(path, (void**)&buf, &length) != 1)
      goto status;

    if (buf)
   {
      if (strstr((char*)buf, "Battery"))
      *have_battery = true;
      free(buf);
      buf = NULL;
   }

status:
   fill_pathname_join_special(path, basenode, "status", sizeof(path));

   if (!filestream_exists(path))
      return;

   if (filestream_read_file(path, (void**)&buf, &length) != 1)
      return;

   if (buf)
   {
      if (strstr((char*)buf, "Discharging"))
         *have_battery = true;
      else if (strstr((char*)buf, "Charging"))
      {
         *have_battery = true;
         *charging = true;
      }
      else if (strstr((char*)buf, "Full"))
         *have_battery = true;
      free(buf);
      buf = NULL;
   }

   fill_pathname_join_special(path, basenode, "capacity", sizeof(path));
   if (filestream_read_file(path, (void**)&buf, &length) != 1)
      goto end;

   capacity = atoi(buf);

   /*
    * Keep record of valid capacities for calculating an average
    * on systems with backup battery supplies.
    */
   (*valid_pct_idx)++;
   (*percent) += capacity;

end:
   free(buf);
   buf = NULL;
}

static void check_proc_acpi_ac_adapter(const char * node, bool *have_ac)
{
   char basenode[512];
   char path[PATH_MAX_LENGTH];
   char       *buf  = NULL;
   char        *ptr = NULL;
   char        *key = NULL;
   char        *val = NULL;
   int64_t length   = 0;

   fill_pathname_join_special(basenode, PROC_ACPI_AC_ADAPTER_PATH,
         node, sizeof(basenode));
   fill_pathname_join_special(path, basenode, "state", sizeof(path));
   if (!filestream_exists(path))
      return;

   if (filestream_read_file(path, (void**)&buf, &length) != 1)
      return;

   ptr = &buf[0];
   while (make_proc_acpi_key_val(&ptr, &key, &val))
   {
      if (string_is_equal(key, "state") &&
            string_is_equal(val, "on-line"))
         *have_ac = true;
   }

   if (buf)
      free(buf);
   buf = NULL;
}

static void check_proc_acpi_sysfs_ac_adapter(const char * node, bool *have_ac)
{
   char  path[1024];
   int64_t length   = 0;
   char     *buf    = NULL;
   fill_pathname_join_special(path, PROC_ACPI_SYSFS_AC_ADAPTER_PATH,
         "online", sizeof(path));
   if (!filestream_exists(path))
      return;

   if (filestream_read_file(path, (void**)&buf, &length) != 1)
      return;

   if (strchr((char*)buf, '1'))
      *have_ac = true;

   free(buf);
}

static bool next_string(char **_ptr, char **_str)
{
   char *ptr = *_ptr;

   while (*ptr == ' ')       /* skip any spaces... */
      ptr++;

   if (*ptr == '\0')
      return false;

   while ((*ptr != ' ') && (*ptr != '\n') && (*ptr != '\0'))
      ptr++;

   if (*ptr != '\0')
      *(ptr++) = '\0';

   *_ptr = ptr;
   return true;
}

static bool int_string(char *str, int *val)
{
   char *endptr = NULL;
   if (!str)
      return false;

   *val = (int)strtol(str, &endptr, 0);
   return ((*str != '\0') && (*endptr == '\0'));
}

static bool frontend_unix_powerstate_check_apm(
      enum frontend_powerstate *state,
      int *seconds, int *percent)
{
   size_t str_size     = 0;
   int ac_status       = 0;
   int battery_status  = 0;
   int battery_flag    = 0;
   int battery_percent = 0;
   int battery_time    = 0;
   int64_t length      = 0;
   char *ptr           = NULL;
   char  *buf          = NULL;
   char *str           = NULL;

   if (!filestream_exists(PROC_APM_PATH))
      goto error;

   if (filestream_read_file(PROC_APM_PATH, (void**)&buf, &length) != 1)
      goto error;

   ptr                 = &buf[0];

   if (!next_string(&ptr, &str))     /* driver version */
      goto error;
   if (!next_string(&ptr, &str))     /* BIOS version */
      goto error;
   if (!next_string(&ptr, &str))     /* APM flags */
      goto error;

   if (!next_string(&ptr, &str))     /* AC line status */
      goto error;
   else if (!int_string(str, &ac_status))
      goto error;

   if (!next_string(&ptr, &str))     /* battery status */
      goto error;
   else if (!int_string(str, &battery_status))
      goto error;

   if (!next_string(&ptr, &str))     /* battery flag */
      goto error;
   else if (!int_string(str, &battery_flag))
      goto error;
   if (!next_string(&ptr, &str))    /* remaining battery life percent */
      goto error;
   str_size = strlen(str) - 1;
   if (str[str_size] == '%')
      str[str_size] = '\0';
   if (!int_string(str, &battery_percent))
      goto error;

   if (!next_string(&ptr, &str))     /* remaining battery life time */
      goto error;
   else if (!int_string(str, &battery_time))
      goto error;

   if (!next_string(&ptr, &str))     /* remaining battery life time units */
      goto error;
   else if (string_is_equal(str, "min"))
      battery_time *= 60;

   if (battery_flag == 0xFF) /* unknown state */
      *state = FRONTEND_POWERSTATE_NONE;
   else if (battery_flag & (1 << 7))       /* no battery */
      *state = FRONTEND_POWERSTATE_NO_SOURCE;
   else if (battery_flag & (1 << 3))   /* charging */
      *state = FRONTEND_POWERSTATE_CHARGING;
   else if (ac_status == 1)
      *state = FRONTEND_POWERSTATE_CHARGED;        /* on AC, not charging. */
   else
      *state = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

   if (battery_percent >= 0)         /* -1 == unknown */
      *percent = (battery_percent > 100) ? 100 : battery_percent; /* clamp between 0%, 100% */
   if (battery_time >= 0)            /* -1 == unknown */
      *seconds = battery_time;

   if (buf)
      free(buf);
   buf = NULL;

   return true;

error:
   if (buf)
      free(buf);
   buf = NULL;

   return false;
}

static bool frontend_unix_powerstate_check_acpi(
      enum frontend_powerstate *state,
      int *seconds, int *percent)
{
   bool have_battery   = false;
   bool have_ac        = false;
   bool charging       = false;
   struct RDIR *entry  = retro_opendir(PROC_ACPI_BATTERY_PATH);
   if (!entry)
      return false;

   if (retro_dirent_error(entry))
   {
      retro_closedir(entry);
      return false;
   }

   while (retro_readdir(entry))
      check_proc_acpi_battery(retro_dirent_get_name(entry),
            &have_battery, &charging, seconds, percent);

   retro_closedir(entry);

   entry = retro_opendir(PROC_ACPI_AC_ADAPTER_PATH);
   if (!entry)
      return false;

   while (retro_readdir(entry))
      check_proc_acpi_ac_adapter(
            retro_dirent_get_name(entry), &have_ac);

   retro_closedir(entry);

   if (!have_battery)
      *state = FRONTEND_POWERSTATE_NO_SOURCE;
   else if (charging)
      *state = FRONTEND_POWERSTATE_CHARGING;
   else if (have_ac)
      *state = FRONTEND_POWERSTATE_CHARGED;
   else
      *state = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

   return true;
}

static bool frontend_unix_powerstate_check_acpi_sysfs(
      enum frontend_powerstate *state,
      int *seconds, int *percent)
{
   bool have_battery   = false;
   bool have_ac        = false;
   bool charging       = false;
   int  valid_pct_idx  = 0;
   struct RDIR *entry  = retro_opendir(PROC_ACPI_SYSFS_BATTERY_PATH);
   if (!entry)
      goto error;

   if (retro_dirent_error(entry))
      goto error;

   while (retro_readdir(entry))
   {
      const char *node = retro_dirent_get_name(entry);

      if (node && (strstr(node, "BAT") || strstr(node, "battery")))
         check_proc_acpi_sysfs_battery(node,
               &have_battery, &charging, seconds, percent, &valid_pct_idx);
   }

   /* Get average percentage */
   if (valid_pct_idx)
      (*percent) /= valid_pct_idx;

   retro_closedir(entry);

   if ((entry = retro_opendir(PROC_ACPI_SYSFS_AC_ADAPTER_PATH)))
   {
      check_proc_acpi_sysfs_ac_adapter(retro_dirent_get_name(entry), &have_ac);
      retro_closedir(entry);
   }
   else
      have_ac = false;

   if (!have_battery)
      *state = FRONTEND_POWERSTATE_NO_SOURCE;
   else if (charging)
      *state = FRONTEND_POWERSTATE_CHARGING;
   else if (have_ac)
      *state = FRONTEND_POWERSTATE_CHARGED;
   else
      *state = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

   return true;

error:
   if (entry)
      retro_closedir(entry);

   return false;
}
#endif

static enum frontend_powerstate frontend_unix_get_powerstate(
      int *seconds, int *percent)
{
   enum frontend_powerstate ret = FRONTEND_POWERSTATE_NONE;
#if defined(ANDROID)
   jint battery;
   JNIEnv *env = jni_thread_getenv();

   *percent = 0;
   if (!env || !g_android || !g_android->activity || !g_android->getBatteryStatus)
      return FRONTEND_POWERSTATE_NONE;

   battery = (*env)->CallIntMethod(env, g_android->activity->clazz,
         g_android->getBatteryStatus);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionDescribe(env);
      (*env)->ExceptionClear(env);
      return FRONTEND_POWERSTATE_NONE;
   }

   *percent = battery & 0xff;
   ret      = (enum frontend_powerstate)(battery >> 8);
#elif defined(RETROFW)
   *percent = retrofw_get_battery_level(&ret);

   /* 'Time left' reporting is unsupported */
   *seconds = -1;
#elif defined(DINGUX)
   /* Dingux seems to have limited battery
    * reporting capability - if we get a valid
    * integer here, just assume that state is
    * FRONTEND_POWERSTATE_ON_POWER_SOURCE
    * (since most dingux devices are not meant
    * to be used while charging...) */
   int battery_level = dingux_get_battery_level();

   if (battery_level < 0)
      *percent = -1;
   else
   {
      *percent = battery_level;
      ret      = FRONTEND_POWERSTATE_ON_POWER_SOURCE;
   }

   /* 'Time left' reporting is unsupported */
   *seconds = -1;
#else
   if (frontend_unix_powerstate_check_acpi_sysfs(&ret, seconds, percent))
      return ret;

   ret = FRONTEND_POWERSTATE_NONE;

   if (frontend_unix_powerstate_check_acpi(&ret, seconds, percent))
      return ret;

   if (frontend_unix_powerstate_check_apm(&ret, seconds, percent))
      return ret;
#endif

   return ret;
}

static enum frontend_architecture frontend_unix_get_arch(void)
{
   struct utsname buffer;
   const char *val        = NULL;

   if (uname(&buffer) != 0)
      return FRONTEND_ARCH_NONE;

   val         = buffer.machine;

   if (string_is_equal(val, "aarch64"))
      return FRONTEND_ARCH_ARMV8;
   else if (
         string_is_equal(val, "armv7l") ||
         string_is_equal(val, "armv7b")
      )
      return FRONTEND_ARCH_ARMV7;
   else if (string_starts_with_size(val, "arm", STRLEN_CONST("arm")))
      return FRONTEND_ARCH_ARM;
   else if (string_is_equal(val, "x86_64"))
      return FRONTEND_ARCH_X86_64;
   else if (string_is_equal(val, "x86"))
         return FRONTEND_ARCH_X86;
   else if (string_is_equal(val, "ppc64"))
         return FRONTEND_ARCH_PPC;
   else if (string_is_equal(val, "mips"))
         return FRONTEND_ARCH_MIPS;
   else if (string_is_equal(val, "tile"))
         return FRONTEND_ARCH_TILE;

   return FRONTEND_ARCH_NONE;
}

#ifdef WEBOS
/* name and release are lent from the file's buffer */
static bool webos_os_info_member(void *context,
      const rjson_span_t *name, const rjson_span_t *value)
{
   rjson_span_t *info = (rjson_span_t*)context;
   if (value->type != RJSON_STRING)
      return true;
   if (rjson_string_equal(name->data, name->length, "webos_name"))
      info[0] = *value;
   else if (rjson_string_equal(name->data, name->length, "webos_release"))
      info[1] = *value;
   return true;
}

/* val may start with its quote */
static void webos_parse_version(const char *val, int *major, int *minor)
{
   char *end;
   if (*val == '"' || *val == '\'')
      val++;
   *major = (int)strtol(val, &end, 10);
   *minor = (*end == '.') ? (int)strtol(end + 1, NULL, 10) : 0;
}

static size_t webos_get_version(char *s, size_t len, int *major, int *minor)
{
   char buf[4096];
   size_t n;
   size_t _len = 0;
   FILE *f     = fopen("/usr/lib/os-release", "r");

   if (f)
   {
      while (fgets(buf, sizeof(buf), f))
      {
         if (!strncmp(buf, "PRETTY_NAME=", 12))
         {
            char *val = buf + 12;
            n         = strcspn(val, "\r\n");
            if (n > 1 && (*val == '"' || *val == '\'') && val[n - 1] == *val)
            {
               val++;
               n -= 2;
            }
            val[n] = '\0';
            _len   = strlcpy(s, val, len);
         }
         else if (!strncmp(buf, "VERSION_ID=", 11))
            webos_parse_version(buf + 11, major, minor);
      }
      fclose(f);
   }
   else if ((f = fopen("/var/run/nyx/os_info.json", "r")))
   {
      rjson_span_t root;
      rjson_span_t info[2];

      n      = fread(buf, 1, sizeof(buf) - 1, f);
      buf[n] = '\0';
      fclose(f);
      memset(info, 0, sizeof(info));

      if (rjson_read_span(buf, n, &root, webos_os_info_member, info))
      {
         if (     info[0].data
               && !rjson_decode_string(info[0].data, info[0].length,
                     s, len, &_len))
            _len = 0;
         if (info[1].data)
         {
            webos_parse_version(info[1].data, major, minor);
            if (     _len && _len + 1 < len
                  && rjson_decode_string(info[1].data, info[1].length,
                     s + _len + 1, len - _len - 1, &n))
            {
               s[_len] = ' ';
               _len   += n + 1;
            }
         }
      }
   }

   if (!_len)
      _len = strlcpy_lit(s, "webOS (unknown)", len);
   return _len;
}
#endif

static size_t frontend_unix_get_os(char *s,
      size_t len, int *major, int *minor)
{
   size_t _len = 0;
#ifdef ANDROID
   int rel;
   frontend_android_get_version(major, minor, &rel);
   _len = strlcpy_lit(s, "Android", len);
#else
   char *ptr;
   struct utsname buffer;
   if (uname(&buffer) != 0)
      return _len;
   *major = (int)strtol(buffer.release, &ptr, 10);
   *minor = (int)strtol(++ptr, NULL, 10);
#if defined(__FreeBSD__)
   _len = strlcpy_lit(s, "FreeBSD", len);
#elif defined(__NetBSD__)
   _len = strlcpy_lit(s, "NetBSD", len);
#elif defined(__OpenBSD__)
   _len = strlcpy_lit(s, "OpenBSD", len);
#elif defined(__DragonFly__)
   _len = strlcpy_lit(s, "DragonFly BSD", len);
#elif defined(BSD)
   _len = strlcpy_lit(s, "BSD", len);
#elif defined(__HAIKU__)
   _len = strlcpy_lit(s, "Haiku", len);
#elif defined(WEBOS)
   _len = webos_get_version(s, len, major, minor);
#else
   _len = strlcpy_lit(s, "Linux", len);
#endif
#endif
   return _len;
}

#ifdef HAVE_LAKKA
static void frontend_unix_get_lakka_version(char *s,
      size_t len)
{
   FILE *f;

   if (!len)
      return;
   s[0] = '\0';
   if (!(f = fopen("/etc/release", "r")))
      return;
   if (!fgets(s, (int)len, f))
      s[0] = '\0';
   s[strcspn(s, "\r\n")] = '\0';
   fclose(f);
}

static void frontend_unix_set_screen_brightness(int value)
{
   char *buffer = NULL;
   char svalue[16] = {0};
   unsigned int max_brightness = 100;
   /* Device tree should have 'label = "backlight";' if control is desirable */
   filestream_read_file("/sys/class/backlight/backlight/max_brightness",
         (void **)&buffer, NULL);
   if (buffer)
   {
      max_brightness = (unsigned int)strtoul(buffer, NULL, 10);
      free(buffer);
   }
   /* Calculate the brightness */
   value = (value * max_brightness) / 100;
   snprintf(svalue, sizeof(svalue), "%d\n", value);
   filestream_write_file("/sys/class/backlight/backlight/brightness",
         svalue, strlen(svalue));
}
#endif

#if !defined(ANDROID) && !defined(DINGUX)
/* Distribution packages install the shared libretro data sets under
 * <prefix>/share/libretro/<name> (FreeBSD ports: retroarch-assets,
 * libretro-core-info; Debian and its derivatives use the same layout).
 * Default to those when present so a locally built RetroArch finds the
 * packaged assets, core info, shaders and joypad profiles without any
 * retroarch.cfg edits.  Only what would otherwise fall back to an empty
 * per-user directory is probed here; the per-user directory stays the
 * default for anything writable. */
static bool unix_packaged_file_found(void *ctx, const char *name, int type)
{
   (void)name;
   (void)type;
   *(bool*)ctx = true;
   return false; /* one is enough */
}

/* With @ext, only a directory holding a file of that kind counts */
static bool unix_find_packaged_dir(char *s, size_t len, const char *name,
      const char *ext)
{
   static const char *const prefixes[] = {
      "/usr/local/share/libretro",
      "/usr/share/libretro"
   };
   size_t i;
   for (i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++)
   {
      fill_pathname_join(s, prefixes[i], name, len);
      if (ext)
      {
         bool found            = false;
         dir_list_iter_t *iter = dir_list_iter_new_sink(s, ext,
               false, false, false, unix_packaged_file_found, &found);
         if (iter)
         {
            dir_list_iter_step(iter, NULL, NULL);
            dir_list_iter_free(iter);
         }
         if (found)
            return true;
      }
      else if (path_is_directory(s))
         return true;
   }
   *s = '\0';
   return false;
}
#endif

static void frontend_unix_get_env(int *argc,
      char *argv[], void *data, void *params_data)
{
   unsigned i;
   const char* libretro_directory = getenv("LIBRETRO_DIRECTORY");
   const char* libretro_assets_directory = getenv("LIBRETRO_ASSETS_DIRECTORY");
   const char* libretro_autoconfig_directory = getenv("LIBRETRO_AUTOCONFIG_DIRECTORY");
   const char* libretro_cheats_directory = getenv("LIBRETRO_CHEATS_DIRECTORY");
   const char* libretro_database_directory = getenv("LIBRETRO_DATABASE_DIRECTORY");
   const char* libretro_system_directory = getenv("LIBRETRO_SYSTEM_DIRECTORY");
   const char* libretro_video_filter_directory = getenv("LIBRETRO_VIDEO_FILTER_DIRECTORY");
   const char* libretro_video_shader_directory = getenv("LIBRETRO_VIDEO_SHADER_DIRECTORY");
#ifdef ANDROID
   int32_t major, minor, rel;
   char device_model[PROP_VALUE_MAX]  = {0};
   struct rarch_main_wrap      *args  = NULL;
   JNIEnv                       *env  = NULL;
   jobject                       obj  = NULL;
   struct android_app   *android_app  = (struct android_app*)data;
   char parent_path[PATH_MAX_LENGTH];

   if (!android_app)
      return;

   if (!(env = jni_thread_getenv()))
      return;

   if ((args = (struct rarch_main_wrap*)params_data))
   {
      args->flags     &= ~(RARCH_MAIN_WRAP_FLAG_VERBOSE
                         | RARCH_MAIN_WRAP_FLAG_NO_CONTENT);
      args->flags     |=   RARCH_MAIN_WRAP_FLAG_TOUCHED;
      args->sram_path  = NULL;
      args->state_path = NULL;
   }

   frontend_android_get_version(&major, &minor, &rel);

   __android_log_print(ANDROID_LOG_INFO,
      "RetroArch", "[ENV] Android version (major : %d, minor : %d, rel : %d)\n",
         major, minor, rel);

   CALL_OBJ_METHOD(env, obj, android_app->activity->clazz,
         android_app->getIntent);
   __android_log_print(ANDROID_LOG_INFO,
      "RetroArch", "[ENV] Checking arguments passed from intent ...\n");

   android_env_launch_paths(env, android_app, obj, args);

#ifdef HAVE_VULKAN_CUSTOM_DRIVER
   /* Safe mode, from the "Safe start" launcher shortcut. */
   {
      bool safe_mode = false;
      jstring driver = android_env_string_extra(env, android_app, obj, "VULKAN_DRIVER");
      if (driver)
      {
         const char *value = (*env)->GetStringUTFChars(env, driver, NULL);
         if (value)
         {
            safe_mode = string_is_equal(value, "system");
            (*env)->ReleaseStringUTFChars(env, driver, value);
         }
         else
            android_env_exception(env, "VULKAN_DRIVER");
         (*env)->DeleteLocalRef(env, driver);
      }
      vulkan_custom_driver_set_safe_mode(safe_mode);
   }
#endif

   android_app->controller_ime[0] = '\0';
   if (android_app->getControllerIme)
   {
      jstring ime = (jstring)(*env)->CallObjectMethod(env,
            android_app->activity->clazz, android_app->getControllerIme, obj);
      if (!android_env_exception(env, "getControllerIme") && ime)
         android_env_jstring_copy(env, ime, android_app->controller_ime,
               sizeof(android_app->controller_ime), "controller IME name");
   }

   android_env_audio_defaults(env, android_app, obj);

   /* Anything the intent did not supply is derived from the
    * application context, so a direct launch of the native activity
    * behaves like one through the Java launcher.  Extras always win:
    * a value an extra can set is derived only while it is still unset. */
   {
      jobject activity = android_app->activity->clazz;
      jclass activity_class = (*env)->GetObjectClass(env, activity);
      if (activity_class)
      {
         const char *app_files_dir;
         android_env_derive_application_info(env, activity, activity_class);
         app_files_dir = android_env_derive_storage(env, activity, activity_class);
         if (args && !args->config_path)
            android_env_derive_config_path(env, activity, activity_class, app_files_dir);
         (*env)->DeleteLocalRef(env, activity_class);
      }
      else
         android_env_exception(env, "startup activity");
   }
   if (args && !args->config_path)
   {
      if (*android_config_path)
      {
         __android_log_print(ANDROID_LOG_INFO,
            "RetroArch", "[ENV] Derived config file: \"%s\".\n",
            android_config_path);
         args->config_path = android_config_path;
      }
   }

   {
      /* set paths depending on the ability to write
       * to internal_storage_path */

      if (*internal_storage_path &&
         test_permissions_android(internal_storage_path))
      {
         storage_permissions = INTERNAL_STORAGE_WRITABLE;
      }
      else if (*internal_storage_app_path &&
               test_permissions_android(internal_storage_app_path))
      {
         storage_permissions = INTERNAL_STORAGE_APPDIR_WRITABLE;
      }
      else
      {
         // fallback to private data storage
         // e.g. /data/user/0/com.retroarch.aarch64 then saves/ etc.
         storage_permissions = INTERNAL_STORAGE_NOT_WRITABLE;
      }

      /* code to populate default paths*/
      if (*app_dir)
      {
         __android_log_print(ANDROID_LOG_INFO,
            "RetroArch", "[ENV] Application location: \"%s\".\n", app_dir);
         if (args && *app_dir)
         {

            /* this section populates the paths for the assets that are bundled
               with the APK.
               TODO/FIXME: change the extraction method so it honors the user defined paths instead
            */
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS], app_dir,
                  "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SHADER], app_dir,
                  "shaders", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OVERLAY], app_dir,
                  "overlays", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY], app_dir,
                  "overlays/keyboards", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));

            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE], app_dir,
                  "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
                  app_dir, "info",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
                  app_dir, "autoconfig",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
                  app_dir, "filters/audio",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
                  app_dir, "filters/video",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
            strlcpy(g_defaults.dirs[DEFAULT_DIR_CONTENT_HISTORY],
                  app_dir, sizeof(g_defaults.dirs[DEFAULT_DIR_CONTENT_HISTORY]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_DATABASE],
                  app_dir, "database/rdb",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS],
                  app_dir, "cheats",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS],
                  app_dir, "assets/wallpapers",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS]));

            /* This switch tries to handle the different locations for devices with
               weird write permissions. Should be largelly unnecessary nowadays. Most
               devices I have tested are INTERNAL_STORAGE_WRITABLE but better safe than sorry */

            switch (storage_permissions)
            {
               /* only /sdcard/Android/data/com.retroarch is writable */
               case INTERNAL_STORAGE_APPDIR_WRITABLE:
                  strlcpy(parent_path, internal_storage_app_path, sizeof(parent_path));
                  break;
               /* only the internal app dir is writable, this should never happen but it did
                  a few years ago in some devices  */
               case INTERNAL_STORAGE_NOT_WRITABLE:
                  strlcpy(parent_path, app_dir, sizeof(parent_path));
                  break;
               /* sdcard is writable, this should be the case most of the time*/
               case INTERNAL_STORAGE_WRITABLE:
                  fill_pathname_join(parent_path,
                        internal_storage_path, "RetroArch",
                        sizeof(parent_path));
                  break;
            }

            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SRAM],
                  parent_path, "saves",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SAVESTATE],
                  parent_path, "states",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
                  parent_path, "system",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT],
                  parent_path, "screenshots",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS],
                  parent_path, "downloads",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));

            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_LOGS],
                  parent_path, "logs",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_LOGS]));

            /* remaps is nested in config */
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
                  parent_path, "config",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_REMAP],
                  g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG], "remaps",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS],
                  parent_path, "thumbnails",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_PLAYLIST],
                  parent_path, "playlists",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]));
            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS_USER],
                  parent_path, "cheats",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS_USER]));

            fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CACHE],
                  parent_path, "temp",
                  sizeof(g_defaults.dirs[DEFAULT_DIR_CACHE]));

            __android_log_print(ANDROID_LOG_INFO,
               "RetroArch", "[ENV] Default savefile folder: \"%s\".",
               g_defaults.dirs[DEFAULT_DIR_SRAM]);
            __android_log_print(ANDROID_LOG_INFO,
               "RetroArch", "[ENV] Default savestate folder: \"%s\".",
               g_defaults.dirs[DEFAULT_DIR_SAVESTATE]);
            __android_log_print(ANDROID_LOG_INFO,
               "RetroArch", "[ENV] Default system folder: \"%s\".",
               g_defaults.dirs[DEFAULT_DIR_SYSTEM]);
            __android_log_print(ANDROID_LOG_INFO,
               "RetroArch", "[ENV] Default screenshot folder: \"%s\".",
               g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]);
         }
      }
   }

   /* Bundle asset extraction parameters.  The APK is the source
    * archive, the app data dir the destination, and the version
    * code gates extraction to app upgrades (see menu_driver.c).
    * These settings are intentionally not bound to the config
    * file on Android (see configuration.c). */
   {
      settings_t *settings = config_get_ptr();
      unsigned version     = (settings && *apk_dir && *app_dir)
            ? android_env_version_code(env, android_app, obj) : 0;

      if (obj)
         (*env)->DeleteLocalRef(env, obj);
      if (version)
      {
         configuration_set_string(settings,
               settings->paths.bundle_assets_src, apk_dir);
         configuration_set_string(settings,
               settings->paths.bundle_assets_dst, app_dir);
         configuration_set_string(settings,
               settings->paths.bundle_assets_dst_subdir, "assets");
         configuration_set_uint(settings,
               settings->uints.bundle_assets_extract_version_current,
               version);
         __android_log_print(ANDROID_LOG_INFO,
            "RetroArch", "[ENV] App version code: %u.\n", version);
      }
   }

   __system_property_get("ro.product.model", device_model);

   /* Set automatic default values per device */
   if (g_platform_android_flags & PLAT_ANDROID_FLAG_XPERIA_PLAY_DEVICE)
   {
      g_defaults.settings_out_latency = 128;
      g_platform_android_flags       |= PLAT_ANDROID_FLAG_LATENCY_QUIRK;
   }
   else if (strstr(device_model, "GAMEMID_BT"))
   {
      g_defaults.settings_out_latency = 160;
      g_platform_android_flags       |= PLAT_ANDROID_FLAG_LATENCY_QUIRK;
   }
   else if (strstr(device_model, "SHIELD"))
   {
      g_defaults.settings_video_refresh_rate = 60.0;
#ifdef HAVE_MENU
#ifdef HAVE_MATERIALUI
      g_defaults.menu_materialui_menu_color_theme_enable = true;
      g_defaults.menu_materialui_menu_color_theme        = MATERIALUI_THEME_NVIDIA_SHIELD;
#endif
#endif
   }
   else if (strstr(device_model, "JSS15J"))
      g_defaults.settings_video_refresh_rate = 59.65;

   /* For gamepad-like/console devices:
    *
    * - Explicitly disable input overlay by default
    * - Use Ozone menu driver by default
    *
    * */

   if (     (g_platform_android_flags & PLAT_ANDROID_FLAG_GAME_CONSOLE_DEVICE)
         || (g_platform_android_flags & PLAT_ANDROID_FLAG_ANDROID_TV_DEVICE))
   {
      g_defaults.overlay_set    = true;
      g_defaults.overlay_enable = false;
      strlcpy_lit(g_defaults.settings_menu, "ozone", sizeof(g_defaults.settings_menu));
   }
#else
   char base_path[PATH_MAX_LENGTH] = {0};
#if defined(RARCH_UNIX_CWD_ENV)
   /* The entire path is zero initialized. */
   getcwd(base_path, sizeof(base_path));
#elif defined(DINGUX)
   dingux_get_base_path(base_path, sizeof(base_path));
#else
   const char *xdg          = getenv("XDG_CONFIG_HOME");
   const char *home         = getenv("HOME");

   if (xdg)
   {
      size_t _len = 0;
      strlcpy_append(base_path, sizeof(base_path), &_len, xdg);
      strlcpy_append(base_path, sizeof(base_path), &_len, "/retroarch");
   }
   else if (home)
   {
      size_t _len = 0;
      strlcpy_append(base_path, sizeof(base_path), &_len, home);
      strlcpy_append(base_path, sizeof(base_path), &_len, "/.config/retroarch");
   }
   else
      strlcpy_lit(base_path, "retroarch", sizeof(base_path));
#endif

   if (libretro_directory && *libretro_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_CORE], libretro_directory,
            sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
   else
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE], base_path,
            "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
#if defined(DINGUX)
   /* On platforms that require manual core installation/
    * removal, placing core info files in the same directory
    * as the cores themselves makes file management highly
    * inconvenient. Use a dedicated core info directory instead */
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], base_path,
         "core_info", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
#else
#ifdef CORE_INFO_DIR
   if (path_is_directory(CORE_INFO_DIR "/cores"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], CORE_INFO_DIR,
            "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
   else
#endif
   if (libretro_directory && *libretro_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], libretro_directory,
            sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
   else if (unix_find_packaged_dir(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
            sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]), "info", "info"))
      ;
   else
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], base_path,
            "cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
#endif
   if (libretro_autoconfig_directory && *libretro_autoconfig_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
	    libretro_autoconfig_directory,
            sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
#if !defined(DINGUX)
   else if (unix_find_packaged_dir(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
            sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]), "autoconfig", NULL))
      ;
#endif
   else
       fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG], base_path,
            "autoconfig", sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
#ifdef ASSETS_DIR
   if (path_is_directory(ASSETS_DIR "/assets"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            ASSETS_DIR,
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else
#endif
   if (libretro_assets_directory && *libretro_assets_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_ASSETS], libretro_assets_directory,
	      sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else if (path_is_directory("/usr/local/share/retroarch/assets"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            "/usr/local/share/retroarch",
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else if (path_is_directory("/usr/share/retroarch/assets"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            "/usr/share/retroarch",
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else if (path_is_directory("/usr/local/share/games/retroarch/assets"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            "/usr/local/share/games/retroarch",
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else if (path_is_directory("/usr/share/games/retroarch/assets"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            "/usr/share/games/retroarch",
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
#if !defined(DINGUX)
   else if (unix_find_packaged_dir(g_defaults.dirs[DEFAULT_DIR_ASSETS],
            sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]), "assets", NULL))
      ;
#endif
   else
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_ASSETS], base_path,
            "assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));

#if defined(DINGUX)
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER], base_path,
         "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER], base_path,
         "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
#else
#ifdef FILTERS_DIR
   if (path_is_directory(FILTERS_DIR "/filters/audio"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
            FILTERS_DIR,
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   else
#endif
   if (path_is_directory("/usr/local/share/retroarch/filters/audio"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
            "/usr/local/share/retroarch",
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   else if (path_is_directory("/usr/share/retroarch/filters/audio"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
            "/usr/share/retroarch",
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   else if (path_is_directory("/usr/local/share/games/retroarch/filters/audio"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
            "/usr/local/share/games/retroarch",
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   else if (path_is_directory("/usr/share/games/retroarch/filters/audio"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
            "/usr/share/games/retroarch",
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   else
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER], base_path,
            "filters/audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));

#ifdef FILTERS_DIR
   if (path_is_directory(FILTERS_DIR "/filters/video"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
            FILTERS_DIR,
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else
#endif
   if (libretro_video_filter_directory && *libretro_video_filter_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
	      libretro_video_filter_directory,
	      sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else if (path_is_directory("/usr/local/share/retroarch/filters/video"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
            "/usr/local/share/retroarch",
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else if (path_is_directory("/usr/share/retroarch/filters/video"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
            "/usr/share/retroarch",
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else if (path_is_directory("/usr/local/share/games/retroarch/filters/video"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
            "/usr/local/share/games/retroarch",
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else if (path_is_directory("/usr/share/games/retroarch/filters/video"))
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
            "/usr/share/games/retroarch",
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER], base_path,
            "filters/video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
#endif

   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG], base_path,
         "config", sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_REMAP],
         g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
         "remaps", sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_PLAYLIST], base_path,
         "playlists", sizeof(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG], base_path,
         "records_config", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT], base_path,
         "records", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT]));
   if (libretro_database_directory && *libretro_database_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_DATABASE],
	       libretro_database_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
   else
       fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_DATABASE], base_path,
             "database/rdb", sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
   if (libretro_video_shader_directory && *libretro_video_shader_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_SHADER],
	       libretro_video_shader_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
#if !defined(DINGUX)
   else if (unix_find_packaged_dir(g_defaults.dirs[DEFAULT_DIR_SHADER],
            sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]), "shaders", NULL))
      ;
#endif
   else
       fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SHADER], base_path,
             "shaders", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
   if (libretro_cheats_directory && *libretro_cheats_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_CHEATS],
	       libretro_cheats_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
   else
       fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CHEATS], base_path,
             "cheats", sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OVERLAY], base_path,
         "overlays", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY], base_path,
         "overlays/keyboards", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS], base_path,
         "downloads", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT], base_path,
         "screenshots", sizeof(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS], base_path,
         "thumbnails", sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_LOGS], base_path,
         "logs", sizeof(g_defaults.dirs[DEFAULT_DIR_LOGS]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SRAM], base_path,
         "saves", sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], base_path,
         "states", sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   if (libretro_system_directory && *libretro_system_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
	       libretro_system_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
   else
       fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_SYSTEM], base_path,
             "system", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));

   if (test_permissions("/tmp") && path_mkdir("/tmp/retroarch-tmp"))
   {
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CACHE], "/tmp",
         "retroarch-tmp", sizeof(g_defaults.dirs[DEFAULT_DIR_CACHE]));
   }
   else
   {
      fill_pathname_join(g_defaults.dirs[DEFAULT_DIR_CACHE], base_path,
         "temp", sizeof(g_defaults.dirs[DEFAULT_DIR_CACHE]));
   }

#ifdef WEBOS
   /* Start Load Content on the TV's shared storage, where users put
    * their content. Only a fresh config picks this up; an existing
    * retroarch.cfg keeps its saved rgui_browser_directory. */
   if (path_is_directory("/media/internal"))
      strlcpy(g_defaults.dirs[DEFAULT_DIR_MENU_CONTENT], "/media/internal",
            sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONTENT]));
#endif
#endif

#ifndef IS_SALAMANDER
#if defined(ANDROID)
   dir_check_defaults("host0:app/custom.ini");
#else
   dir_check_defaults("custom.ini");
#endif
#endif
}

#ifdef ANDROID
static void free_saved_state(struct android_app* android_app)
{
    if (android_app->savedState)
    {
        free(android_app->savedState);
        android_app->savedState     = NULL;
        android_app->savedStateSize = 0;
    }
}

static void android_app_destroy(struct android_app *android_app)
{
   JNIEnv *env = NULL;

#ifdef HAVE_ANDROID_LIFECYCLE_HOOKS
   android_run_lifecycle_hook(android_app, "reset");
#endif

   free_saved_state(android_app);

   env = jni_thread_getenv();

   /* onRetroArchExit() calls finish() on the activity. When the destroy
    * originated from the framework we are already inside onDestroy(),
    * so asking it to finish again is at best redundant. */
   if (     env
         && android_app->onRetroArchExit
         && !android_app->destroy_from_framework)
      CALL_VOID_METHOD(env, android_app->activity->clazz,
            android_app->onRetroArchExit);

#ifdef HAVE_SAF
   android_vfs_authorized_locations_free();

   if (android_app->have_saf)
      retro_vfs_deinit_saf();
#endif

   android_input_reader_stop(android_app);

   AConfiguration_delete(android_app->config);
   android_lifecycle_set_flags(&android_app->lc, ANDROID_LC_DESTROYED);
   /* Can't touch android_app object after this. */
}
#endif

#ifdef UNIX_GAMEMODE
static bool frontend_unix_set_gamemode(bool on)
{
   return gamemode_linux_set(on, false);
}
#endif

#if defined(__linux__) && !defined(ANDROID) && defined(RARCH_HAVE_DBUS_RUNTIME)
static bool orca_narrator_init(void);
static void orca_narrator_shutdown(void);
#endif

static void frontend_unix_deinit(void *data)
{
   settings_t *settings = config_get_ptr();
#ifdef ANDROID
   struct android_app *android_app = (struct android_app*)data;

   if (!android_app)
      return;

   android_app_destroy(android_app);
#endif

#ifdef HAVE_LAKKA
   /* Reset brightness to maximum */
   if (settings->uints.screen_brightness != DEFAULT_SCREEN_BRIGHTNESS)
      frontend_unix_set_screen_brightness(DEFAULT_SCREEN_BRIGHTNESS);
#endif

#ifdef UNIX_GAMEMODE
   gamemode_linux_set(false, true);
#endif


#if defined(__linux__) && !defined(ANDROID) && defined(RARCH_HAVE_DBUS_RUNTIME)
   orca_narrator_shutdown();
#endif
}

#ifdef UNIX_SYSTEM_CA
/* The system's CA bundle as the TLS trust store, read before any
 * network task starts: the file SSL_CERT_FILE names when it is set,
 * otherwise the first bundle with usable roots where distributions
 * keep one. With none, the built-in bundle stays. */
static void frontend_unix_load_system_ca(void)
{
   static const char *const bundles[] = {
      "/etc/ssl/certs/ca-certificates.crt",                /* Debian, Arch, Gentoo, Alpine */
      "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", /* Fedora, RHEL */
      "/etc/pki/tls/certs/ca-bundle.crt",                  /* older Fedora, RHEL */
      "/etc/ssl/ca-bundle.pem",                            /* openSUSE */
      "/etc/ssl/cert.pem",                                 /* OpenBSD, FreeBSD */
      "/usr/local/share/certs/ca-root-nss.crt"             /* FreeBSD ca_root_nss */
   };
   const char *env = getenv("SSL_CERT_FILE");
   size_t count    = ARRAY_SIZE(bundles);
   size_t i;

   if (env && *env)
      count = 1;
   for (i = 0; i < count; i++)
   {
      const char *path = (env && *env) ? env : bundles[i];
      void *pem        = NULL;
      int64_t pem_len  = 0;
      /* the read buffer is handed over, decoded where it lies */
      if (     filestream_read_file(path, &pem, &pem_len)
            && ssl_socket_retro_adopt_trust_pem((char*)pem,
               (size_t)pem_len, path) > 0)
         break;
   }
}
#endif


static void frontend_unix_init(void *data)
{
#if defined(__linux__) && !defined(ANDROID) && defined(RARCH_HAVE_DBUS_RUNTIME)
   orca_narrator_init();
#endif

#ifdef ANDROID
   char device_model[PROP_VALUE_MAX] = {0};
   JNIEnv                     *env   = NULL;
   ALooper                 *looper   = NULL;
   jboolean                  jbool   = JNI_FALSE;
   jclass                    class   = NULL;
   jobject                     obj   = NULL;
   struct android_app* android_app   = (struct android_app*)data;

   if (!android_app)
      return;

#ifdef HAVE_AAUDIO
   /* AAudio is Android 8.0 (API 26) and up. */
   {
      int32_t sdk = 0;
      frontend_android_get_version_sdk(&sdk);
      if (sdk < 26)
         audio_driver_list_remove(&audio_aaudio);
   }
#endif

   android_app->config             = AConfiguration_new();
   AConfiguration_fromAssetManager(android_app->config,
         android_app->activity->assetManager);

   looper = (ALooper*)ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
   ALooper_addFd(looper, android_app->msgread, LOOPER_ID_MAIN,
         ALOOPER_EVENT_INPUT, NULL, NULL);
   android_app->looper = looper;
   /* Held for the UI thread's wakes until android_app_free() */
   ALooper_acquire(looper);
   retro_atomic_store_release_ptr(&android_app->looper_to_wake, looper);
   retro_atomic_thread_fence_seq_cst();
   android_lifecycle_set_flags(&android_app->lc, ANDROID_LC_RUNNING);

   memset(&g_android, 0, sizeof(g_android));
   g_android = (struct android_app*)android_app;

   /* Before the first command is read: it may hand over the input
    * queue, which only the reader reads */
   if (!android_input_reader_start(android_app))
   {
      frontend_unix_deinit(android_app);
      frontend_android_shutdown(android_app);
      return;
   }

   while (!android_app_window(android_app))
   {
      if (!android_run_events(android_app))
      {
         frontend_unix_deinit(android_app);
         frontend_android_shutdown(android_app);
         return;
      }
   }

   /* Storage-permission gate: filesystem-dependent startup - config
    * probing, asset extraction, storage tests - must not run before
    * the Java side has resolved the runtime permission state.  The
    * wait pumps lifecycle commands, so a pause or rotation while a
    * permission dialog is up cannot block the UI thread's
    * synchronized window teardown (ANR).  Settings may remove the
    * window, so wait for its replacement as well.  A launch with the
    * permission already settled signals before this loop is reached
    * and never waits. */
   for (;;)
   {
      bool resolved;

      resolved = (android_lifecycle_flags(&android_app->lc)
            & ANDROID_LC_PERM_RESOLVED) != 0;
      if (resolved && android_app_window(android_app))
         break;

      if (!android_run_events(android_app))
      {
         frontend_unix_deinit(android_app);
         frontend_android_shutdown(android_app);
         return;
      }
   }

   if (!(env = jni_thread_getenv()))
      return;

   GET_OBJECT_CLASS(env, class, android_app->activity->clazz);
   GET_METHOD_ID(env, android_app->getIntent, class,
         "getIntent", "()Landroid/content/Intent;");
   GET_METHOD_ID(env, android_app->onRetroArchExit, class,
         "onRetroArchExit", "()V");
   GET_METHOD_ID(env, android_app->isAndroidTV, class,
         "isAndroidTV", "()Z");
   GET_METHOD_ID(env, android_app->getRefreshRate, class,
         "getRefreshRate", "()F");
   GET_METHOD_ID(env, android_app->getHdrMaxLuminance, class,
         "getHdrMaxLuminance", "()F");
   GET_METHOD_ID(env, android_app->getDisplayModeSnapshot, class,
         "getDisplayModeSnapshot", "()[I");
   GET_METHOD_ID(env, android_app->getCurrentDisplayInfo, class,
         "getCurrentDisplayInfo", "()J");
   GET_METHOD_ID(env, android_app->setDisplayModeId, class,
         "setDisplayModeId", "(I)Z");
   GET_METHOD_ID(env, android_app->getVersionCodeExtra, class,
         "getVersionCodeExtra", "(Landroid/content/Intent;)Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getInstalledVersionCode, class,
         "getInstalledVersionCode", "()I");
   GET_METHOD_ID(env, android_app->isInputDevicePresent, class,
         "isInputDevicePresent", "(I)Z");
   GET_METHOD_ID(env, android_app->lookupInputDevice, class,
         "lookupInputDevice", "(I)Landroid/view/InputDevice;");
   GET_METHOD_ID(env, android_app->keyboardIdsDiffer, class,
         "keyboardIdsDiffer", "(IIII)Z");
   GET_METHOD_ID(env, android_app->lookupInputDeviceName, class,
         "lookupInputDeviceName", "(I)Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getInputDeviceName, class,
         "getInputDeviceName", "(Landroid/view/InputDevice;)Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getGamepadProfiles, class,
         "getGamepadProfiles", "([BII)[[B");
   GET_METHOD_ID(env, android_app->getGamepadLayout, class,
         "getGamepadLayout", "(I)I");
   GET_METHOD_ID(env, android_app->getInputDeviceHardwareIds, class,
         "getInputDeviceHardwareIds", "(Landroid/view/InputDevice;)J");
   GET_METHOD_ID(env, android_app->readClipboardText, class,
         "readClipboardText", "()[B");
   GET_METHOD_ID(env, android_app->readClipboardFile, class,
         "readClipboardFile", "()[B");
   GET_METHOD_ID(env, android_app->readClipboardFiles, class,
         "readClipboardFiles", "()[B");
   GET_METHOD_ID(env, android_app->writeClipboardText, class,
         "writeClipboardText", "([B)V");
   GET_METHOD_ID(env, android_app->readClipboardImage, class,
         "readClipboardImage", "()[I");
#ifdef HAVE_RQR
   GET_METHOD_ID(env, android_app->readClipboardBitmap, class,
         "readClipboardBitmap", "()Landroid/graphics/Bitmap;");
   GET_METHOD_ID(env, android_app->copyQrBitmap, class,
         "copyQrBitmap", "(Landroid/graphics/Bitmap;)[I");
   GET_METHOD_ID(env, android_app->recycleQrBitmap, class,
         "recycleQrBitmap", "(Landroid/graphics/Bitmap;)V");
   GET_METHOD_ID(env, android_app->readClipboardPng, class,
         "readClipboardPng", "()Ljava/nio/ByteBuffer;");
   GET_METHOD_ID(env, android_app->writeQrString, class,
         "writeQrString", "(Ljava/lang/String;)V");
   GET_METHOD_ID(env, android_app->readQrString, class,
         "readQrString", "()Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->acquireQrBuffer, class,
         "acquireQrBuffer", "(I)Ljava/nio/ByteBuffer;");
   GET_METHOD_ID(env, android_app->copyQrPng, class,
         "copyQrPng", "(Ljava/nio/ByteBuffer;)Z");
   if (android_app->activity->sdkVersion >= 24)
   {
      GET_METHOD_ID(env, android_app->startQrDrag, class,
            "startQrDrag", "(Ljava/nio/ByteBuffer;Ljava/lang/String;)V");
   }
#endif
   GET_METHOD_ID(env, android_app->getLaunchPaths, class,
         "getLaunchPaths", "(Landroid/content/Intent;)[Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getControllerIme, class,
         "getControllerIme", "(Landroid/content/Intent;)Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getAudioDefaults, class,
         "getAudioDefaults", "(Landroid/content/Intent;II)J");
   GET_METHOD_ID(env, android_app->getAudioInputs, class,
         "getAudioInputs", "()[Ljava/lang/Object;");
   GET_METHOD_ID(env, android_app->ensureMicrophonePermission, class,
         "ensureMicrophonePermission", "()Z");
   GET_METHOD_ID(env, android_app->getAudioOutputs, class,
         "getAudioOutputs", "()[Ljava/lang/Object;");
   GET_METHOD_ID(env, android_app->getAudioOutputInfo, class,
         "getAudioOutputInfo", "(Ljava/lang/Object;)J");
   GET_METHOD_ID(env, android_app->getAudioOutputName, class,
         "getAudioOutputName", "(Ljava/lang/Object;)Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->getAudioDeviceCaps, class,
         "getAudioDeviceCaps", "(I)J");
   GET_METHOD_ID(env, android_app->getBatteryStatus, class,
         "getBatteryStatus", "()I");
   GET_METHOD_ID(env, android_app->setSustainedPerformanceMode, class,
         "setSustainedPerformanceMode", "(Z)V");
   GET_METHOD_ID(env, android_app->setWindowSettings, class,
         "setWindowSettings", "(ZZ)V");
   GET_METHOD_ID(env, android_app->setScreenOrientation, class,
         "setScreenOrientation", "(I)V");
   GET_METHOD_ID(env, android_app->isAlphabeticKeyboard, class,
         "isAlphabeticKeyboard", "(I)Z");
   GET_METHOD_ID(env, android_app->doVibrate, class,
         "doVibrate", "(IIII)V");
   GET_METHOD_ID(env, android_app->doVibrateJoypad, class,
         "doVibrateJoypad", "(III)V");
   GET_METHOD_ID(env, android_app->doHapticFeedback, class,
         "doHapticFeedback", "(I)V");
   GET_METHOD_ID(env, android_app->getUserLanguageString, class,
         "getUserLanguageString", "()Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->isPlayStoreBuild, class,
         "isPlayStoreBuild", "()Z");
   GET_METHOD_ID(env, android_app->isMetaQuestBuild, class,
         "isMetaQuestBuild", "()Z");
   GET_METHOD_ID(env, android_app->getAvailableCores, class,
         "getAvailableCores", "()[Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->isCoreInstalled, class,
         "isCoreInstalled", "(Ljava/lang/String;)Z");
   GET_METHOD_ID(env, android_app->downloadCore, class,
         "downloadCore", "(Ljava/lang/String;I)V");
   GET_METHOD_ID(env, android_app->deleteCore, class,
         "deleteCore", "(Ljava/lang/String;)V");
   CALL_OBJ_METHOD(env, obj, android_app->activity->clazz,
         android_app->getIntent);
   GET_METHOD_ID(env, android_app->getVolumePaths, class,
         "getVolumePaths", "()[Ljava/lang/String;");
   GET_METHOD_ID(env, android_app->inputGrabMouse, class,
         "inputGrabMouse", "(Z)V");
   GET_METHOD_ID(env, android_app->isScreenReaderEnabled, class,
         "isScreenReaderEnabled", "()Z");
   GET_METHOD_ID(env, android_app->accessibilitySpeak, class,
         "accessibilitySpeak", "(Ljava/lang/String;)V");
   GET_METHOD_ID(env, android_app->showKeyboard, class,
         "showKeyboard", "(Ljava/lang/String;Ljava/lang/String;)V");
   GET_METHOD_ID(env, android_app->hideKeyboard, class,
         "hideKeyboard", "()V");
   GET_METHOD_ID(env, android_app->setSecondDisplay, class,
         "setSecondDisplay", "(II)V");
   GET_METHOD_ID(env, android_app->renewSecondSurface, class,
         "renewSecondSurface", "(I)V");
   GET_METHOD_ID(env, android_app->moveToDisplay, class,
         "moveToDisplay", "(II)V");
   GET_METHOD_ID(env, android_app->setBlankDisplays, class,
         "setBlankDisplays", "([I)V");
#ifdef HAVE_VULKAN_CUSTOM_DRIVER
   GET_METHOD_ID(env, android_app->addSafeStartShortcut, class,
         "addSafeStartShortcut", "()V");
#endif

   CALL_BOOLEAN_METHOD(env, android_app->is_play_store_build,
         android_app->activity->clazz, android_app->isPlayStoreBuild);
   CALL_BOOLEAN_METHOD(env, android_app->is_meta_quest_build,
         android_app->activity->clazz, android_app->isMetaQuestBuild);
#ifdef HAVE_SAF
   GET_METHOD_ID(env, android_app->requestOpenDocumentTree, class,
         "requestOpenDocumentTree", "()V");

   GET_METHOD_ID(env, android_app->getPersistedSafTrees, class,
         "getPersistedSafTrees", "()[Ljava/lang/String;");

   android_app->have_saf = retro_vfs_init_saf(jni_thread_getenv, android_app->activity->clazz);

   if (android_app->have_saf)
      android_vfs_authorized_locations_refresh();
#endif

   GET_OBJECT_CLASS(env, class, obj);
   GET_METHOD_ID(env, android_app->getStringExtra, class,
         "getStringExtra", "(Ljava/lang/String;)Ljava/lang/String;");

   /* Check if we are an Android TV device */
   if (env && android_app->isAndroidTV)
   {
      CALL_BOOLEAN_METHOD(env, jbool,
            android_app->activity->clazz, android_app->isAndroidTV);

      if (jbool != JNI_FALSE)
         g_platform_android_flags |= PLAT_ANDROID_FLAG_ANDROID_TV_DEVICE;
   }

   __system_property_get("ro.product.model", device_model);

   /* Check if we are a game console device */
   if (device_is_game_console(device_model))
      g_platform_android_flags       |= PLAT_ANDROID_FLAG_GAME_CONSOLE_DEVICE;

   /* Set automatic default values per device */
   if (device_is_xperia_play(device_model))
      g_platform_android_flags       |= PLAT_ANDROID_FLAG_XPERIA_PLAY_DEVICE;
#endif
#if defined(__linux__) && !defined(ANDROID)
   /* The runloop's thread, and the threads it makes after this: a timed
    * sleep returns when it was asked to, not up to the default 50 us of
    * timer slack later. The frame limiter spins what its sleep leaves
    * short of the deadline, so the slack was spun every frame. */
   prctl(PR_SET_TIMERSLACK, 1UL, 0UL, 0UL, 0UL);
#endif
#ifdef UNIX_SYSTEM_CA
   frontend_unix_load_system_ca();
#endif
}

/* Whether the drive list offers the filesystem root.  Play Store
 * Android builds cannot read it under scoped storage, and on webOS
 * the jailed root is not user storage - listing it has frozen the
 * file browser - so both offer only their real storage locations. */
#ifdef HAVE_MENU
static bool frontend_unix_root_in_drive_list(void)
{
#if defined(ANDROID)
   return !g_android->is_play_store_build;
#elif defined(WEBOS)
   return false;
#else
   return true;
#endif
}
#endif

static int frontend_unix_parse_drive_list(void *data, bool load_content)
{
#ifdef HAVE_MENU
   menu_rows_t *list = (menu_rows_t*)data;
   enum msg_hash_enums enum_idx = load_content ?
      MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR :
      MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;

#ifdef ANDROID

   JNIEnv *env = jni_thread_getenv();
   /* The shared-storage path already appended below, so the volume
    * loop does not list the primary volume a second time. */
   const char *listed_storage_path = "";

   if (!env || !g_android)
      return 0;

   if (!g_android->is_play_store_build)
   {
      if (*internal_storage_path)
      {
         if (storage_permissions == INTERNAL_STORAGE_WRITABLE)
         {
            char user_data_path[PATH_MAX_LENGTH];
            fill_pathname_join_special(user_data_path,
                  internal_storage_path, "RetroArch",
                  sizeof(user_data_path));

            menu_entries_append(list,
                  user_data_path,
                  msg_hash_to_str(MSG_INTERNAL_STORAGE),
                  enum_idx,
                  FILE_TYPE_DIRECTORY, 0, 0, NULL);
         }

         menu_entries_append(list,
               internal_storage_path,
               msg_hash_to_str(MSG_INTERNAL_STORAGE),
               enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
         listed_storage_path = internal_storage_path;
      }
      else
      {
         menu_entries_append(list,
               "/storage/emulated/0",
               msg_hash_to_str(MSG_REMOVABLE_STORAGE),
               enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
         listed_storage_path = "/storage/emulated/0";
      }
   }

   if (!g_android->is_play_store_build)
      menu_entries_append(list,
            "/storage",
            msg_hash_to_str(MSG_REMOVABLE_STORAGE),
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   if (*internal_storage_app_path)
   {
      if (g_android->is_play_store_build)
      {
         char user_data_app_path[PATH_MAX_LENGTH];
         fill_pathname_join_special(user_data_app_path,
               internal_storage_app_path, "RetroArch",
               sizeof(user_data_app_path));

         menu_entries_append(list,
               user_data_app_path,
               msg_hash_to_str(MSG_EXTERNAL_APPLICATION_DIR),
               enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
      }

      menu_entries_append(list,
            internal_storage_app_path,
            msg_hash_to_str(MSG_EXTERNAL_APPLICATION_DIR),
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   if (*app_dir)
      menu_entries_append(list,
            app_dir,
            msg_hash_to_str(MSG_APPLICATION_DIR),
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   if (!g_android->is_play_store_build && g_android->getVolumePaths)
   {
      jobjectArray paths = (jobjectArray)(*env)->CallObjectMethod(env,
            g_android->activity->clazz, g_android->getVolumePaths);
      if (!android_env_exception(env, "getVolumePaths") && paths)
      {
         jsize i;
         jsize count = (*env)->GetArrayLength(env, paths);
         for (i = 0; i < count; i++)
         {
            jstring path = android_env_string_element(env, paths, i, "volume path");
            const char *str;
            if (!path)
               continue;
            str = (*env)->GetStringUTFChars(env, path, NULL);
            if (str)
            {
               /* The menu copies the path before the borrow ends. */
               if (*str && !string_is_equal(str, listed_storage_path))
                  menu_entries_append(list, str,
                        msg_hash_to_str(MSG_APPLICATION_DIR),
                        enum_idx, FILE_TYPE_DIRECTORY, 0, 0, NULL);
               (*env)->ReleaseStringUTFChars(env, path, str);
            }
            else
               android_env_exception(env, "volume path text");
            (*env)->DeleteLocalRef(env, path);
         }
         (*env)->DeleteLocalRef(env, paths);
      }
   }

#elif defined(WEBOS)
   if (path_is_directory("/media/developer/temp"))
      menu_entries_append(list, "/media/developer/temp",
         MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
         enum_idx,
         FILE_TYPE_DIRECTORY, 0, 0, NULL);

   if (path_is_directory("/media/internal"))
      menu_entries_append(list, "/media/internal",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);

   if (path_is_directory("/tmp/usb"))
      menu_entries_append(list, "/tmp/usb",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
#else
   /* The menu copies each path, so one buffer serves them all */
   char path[PATH_MAX_LENGTH];
   const char *home         = getenv("HOME");
   const char *user         = getenv("USER");
#if !defined(DINGUX)
   const char *xdg          = getenv("XDG_CONFIG_HOME");
#endif

   path[0] = '\0';
#if defined(DINGUX)
   dingux_get_base_path(path, sizeof(path));
#else
   if (xdg && *xdg)
      fill_pathname_join(path, xdg, "retroarch", sizeof(path));
   else if (home && *home)
      fill_pathname_join(path, home, ".config/retroarch", sizeof(path));
#endif

   if (*path)
   {
      menu_entries_append(list, path,
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   if (home && *home)
   {
      menu_entries_append(list, home,
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   if (user && *user)
      fill_pathname_join(path, "/run/media", user, sizeof(path));
   else
      strlcpy_lit(path, "/run/media", sizeof(path));
   if (path_is_directory(path))
   {
      menu_entries_append(list, path,
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   if (path_is_directory("/media"))
   {
      menu_entries_append(list, "/media",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   if (path_is_directory("/mnt"))
   {
      menu_entries_append(list, "/mnt",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
#endif

   if (frontend_unix_root_in_drive_list())
   {
      menu_entries_append(list, "/",
            MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
            enum_idx,
            FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }

#if defined(ANDROID) && defined(HAVE_SAF)
   if (g_android->have_saf)
   {
      jobjectArray trees = android_saf_persisted_trees(env);
      if (trees)
      {
         jsize i;
         jsize count = (*env)->GetArrayLength(env, trees);
         for (i = 0; i < count; ++i)
         {
            char *path = android_saf_tree_path(env, trees, i);
            if (path && !menu_entries_append_owned(list, path,
                     msg_hash_to_str(MSG_REMOVABLE_STORAGE), enum_idx,
                     FILE_TYPE_DIRECTORY, 0, 0, NULL))
               free(path);
         }
         (*env)->DeleteLocalRef(env, trees);
      }

      menu_entries_append(list,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_FILE_BROWSER_OPEN_PICKER),
            msg_hash_to_str(MENU_ENUM_LABEL_FILE_BROWSER_OPEN_PICKER),
            MENU_ENUM_LABEL_FILE_BROWSER_OPEN_PICKER,
            MENU_SETTING_ACTION, 0, 0, NULL);
   }
#endif
#endif

   return 0;
}

#ifndef ANDROID

static bool frontend_unix_set_fork(enum frontend_fork fork_mode)
{
   switch (fork_mode)
   {
      case FRONTEND_FORK_CORE:
         unix_fork_mode  = fork_mode;
         break;
      case FRONTEND_FORK_CORE_WITH_ARGS:
         unix_fork_mode  = fork_mode;
         break;
      case FRONTEND_FORK_RESTART:
         unix_fork_mode  = FRONTEND_FORK_CORE;

         {
            char executable_path[PATH_MAX_LENGTH] = {0};
            fill_pathname_application_path(executable_path,
                  sizeof(executable_path));
            path_set(RARCH_PATH_CORE, executable_path);
         }
         command_event(CMD_EVENT_QUIT, NULL);
         break;
      case FRONTEND_FORK_NONE:
      default:
         return false;
   }

   return true;
}

#if defined(HAVE_VULKAN_CUSTOM_DRIVER) && !defined(ANDROID)
extern char **environ;

/* environ with RETROARCH_VULKAN_DRIVER=system replacing any other value */
static char **frontend_unix_safe_start_env(void)
{
   static char safe[] = "RETROARCH_VULKAN_DRIVER=system";
   static const char key[] = "RETROARCH_VULKAN_DRIVER=";
   size_t n = 0;
   size_t i, j;
   char **envp;

   while (environ[n])
      n++;
   if (!(envp = (char**)malloc((n + 2) * sizeof(*envp))))
      return NULL;
   for (i = 0, j = 0; i < n; i++)
      if (strncmp(environ[i], key, sizeof(key) - 1))
         envp[j++] = environ[i];
   envp[j++] = safe;
   envp[j]   = NULL;
   return envp;
}
#endif

static void frontend_unix_exec(const char *path, bool should_load_content)
{
   char *newargv[]    = { NULL, NULL };
   size_t _len        = strlen(path) + 1;

   newargv[0] = (char*)malloc(_len);

   /* NULL-check malloc: the strlcpy on the next line
    * NULL-derefs on OOM.  Void function called from within
    * an exec/fork flow; logging and returning leaves the
    * caller able to retry or surface an error.  Prior to
    * this patch _len was strlen(path) (not +1), which meant
    * strlcpy silently truncated the last character of the
    * path because strlcpy needs n bytes to write n-1 chars
    * plus a NUL. */
   if (!newargv[0])
   {
      RARCH_ERR("Failed to allocate argv for exec.\n");
      return;
   }

   strlcpy(newargv[0], path, _len);

#if defined(HAVE_VULKAN_CUSTOM_DRIVER) && !defined(ANDROID)
   /* Only argv[0] is passed on: carry safe start in the environment. */
   if (vulkan_custom_driver_safe_mode())
   {
      char **envp = frontend_unix_safe_start_env();
      if (envp)
      {
         execve(path, newargv, envp);
         free(envp);
      }
   }
#endif
   execv(path, newargv);
   RARCH_ERR("Failed to exec \"%s\".\n", path);
   free(newargv[0]);
}

static void frontend_unix_exitspawn(char *s, size_t len, char *args)
{
   bool should_load_content = false;

   if (unix_fork_mode == FRONTEND_FORK_NONE)
      return;

   switch (unix_fork_mode)
   {
      case FRONTEND_FORK_CORE_WITH_ARGS:
         should_load_content = true;
         break;
      case FRONTEND_FORK_NONE:
      default:
         break;
   }

   frontend_unix_exec(s, should_load_content);
}
#endif

/*#include <valgrind/valgrind.h>*/
static void frontend_unix_sighandler(int sig)
{
   int quit;
#ifdef VALGRIND_PRINTF_BACKTRACE
   VALGRIND_PRINTF_BACKTRACE("SIGINT");
#endif
   (void)sig;
   retro_atomic_fetch_add_int(&unix_sighandler_signals, 1);
   quit = retro_atomic_fetch_add_int(&unix_sighandler_quit, 1) + 1;
   if (quit == 1)
   {
#if defined(HAVE_SDL_DINGUX)
      retroarch_ctl(RARCH_CTL_SET_SHUTDOWN, NULL);
#endif
   }
   /* _exit, not exit: exit() runs atexit handlers and frees memory,
    * which deadlocks on the allocator's lock when this signal lands
    * inside free() - as it does during a slow shutdown, the very case
    * a second Ctrl+C is meant to force. */
   if (quit == 2) _exit(1);
   /* in case there's a second deadlock in a C++ destructor or something */
   if (quit >= 3) abort();
}

static void frontend_unix_install_signal_handlers(void)
{
   struct sigaction sa;

   sa.sa_sigaction = NULL;
   sa.sa_handler   = frontend_unix_sighandler;
   sa.sa_flags     = SA_RESTART;
   sigemptyset(&sa.sa_mask);
   sigaction(SIGINT, &sa, NULL);
   sigaction(SIGTERM, &sa, NULL);
}

static int frontend_unix_get_signal_handler_state(void)
{
   return retro_atomic_load_acquire_int(&unix_sighandler_quit);
}

static void frontend_unix_set_signal_handler_state(int value)
{
   retro_atomic_store_release_int(&unix_sighandler_quit, value);
}

static void frontend_unix_destroy_signal_handler_state(void)
{
   int signals;
   /* again if a signal lands between the read and the store */
   do
   {
      signals = retro_atomic_load_acquire_int(&unix_sighandler_signals);
      retro_atomic_store_release_int(&unix_sighandler_quit, signals);
   } while (retro_atomic_load_acquire_int(&unix_sighandler_signals) != signals);
}

#ifdef ANDROID
#ifdef HAVE_VULKAN
/* Only resolve this on a defaults reset or first start. Query the
 * declared version without loading a driver or creating an instance. */
static bool android_has_vulkan_1_1(JNIEnv *env, jobject activity)
{
   jclass activity_class;
   jmethodID method;
   jboolean supported;

   if (!activity)
      return false;
   activity_class = (*env)->GetObjectClass(env, activity);
   if (android_env_exception(env, "Vulkan activity class") || !activity_class)
      return false;
   method = (*env)->GetMethodID(env, activity_class, "hasVulkan11", "()Z");
   (*env)->DeleteLocalRef(env, activity_class);
   if (android_env_exception(env, "hasVulkan11 lookup") || !method)
      return false;

   supported = (*env)->CallBooleanMethod(env, activity, method);
   return !android_env_exception(env, "hasVulkan11") && supported == JNI_TRUE;
}
#endif

/* The drivers and audio latency this device is best served by, set as
 * the settings' own values.  Applied on a fresh install's first start,
 * when no config file exists yet, and on "Reset to Default
 * Configuration"; never to a config that is only being loaded.
 *
 * The built-in defaults stay what they always were (OpenGL ES, OpenSL
 * ES, 128 ms): a config saved with "save minimal" leaves out every key
 * that matches them, so changing them would move those installs to new
 * drivers on update.  Set as values, these are saved with the rest of
 * the config whatever the save mode.
 *
 * - Vulkan when the device declares Vulkan 1.1.  Devices with only a
 *   1.0 driver, or none, keep OpenGL ES, as before.
 * - AAudio from Android 8.1 (API 27).  8.0 has AAudio but with the
 *   bugs that make Oboe use OpenSL ES there; older releases keep
 *   OpenSL ES, as before.  With AAudio the latency drops to 64 ms,
 *   unless a device quirk above chose one. */
void android_apply_device_defaults(settings_t *settings)
{
   int32_t sdk = 0;

   if (!settings)
      return;

   frontend_android_get_version_sdk(&sdk);

#ifdef HAVE_VULKAN
   if (     sdk >= 24
         && g_android && g_android->activity
         && driver_find_index("video_driver", "vulkan") >= 0)
   {
      JNIEnv *env = jni_thread_getenv();

      if (env && android_has_vulkan_1_1(env, g_android->activity->clazz))
      {
         configuration_set_string(settings,
               settings->arrays.video_driver, "vulkan");
         RARCH_LOG("[Config] Device defaults: Vulkan 1.1, "
               "video driver \"vulkan\".\n");
      }
   }
#endif

#ifdef HAVE_AAUDIO
   if (     sdk >= 27
         && driver_find_index("audio_driver", "aaudio") >= 0)
   {
      configuration_set_string(settings,
            settings->arrays.audio_driver, "aaudio");
      if (!(g_platform_android_flags & PLAT_ANDROID_FLAG_LATENCY_QUIRK))
         configuration_set_uint(settings,
               settings->uints.audio_latency, 64);
      RARCH_LOG("[Config] Device defaults: Android API %d, audio driver "
            "\"aaudio\", latency %u ms.\n",
            (int)sdk, settings->uints.audio_latency);
   }
#endif
   (void)sdk;
}
#endif /* ANDROID */

void android_app_set_window_settings(bool notch_write_over,
      bool auto_mouse_grab)
{
#ifdef ANDROID
   JNIEnv *env = jni_thread_getenv();

   if (!env || !g_android)
      return;

   if (g_android->setWindowSettings)
      CALL_VOID_METHOD_PARAM(env, g_android->activity->clazz,
            g_android->setWindowSettings,
            (jboolean)notch_write_over, (jboolean)auto_mouse_grab);
#endif
}

static void frontend_unix_set_sustained_performance_mode(bool on)
{
#ifdef ANDROID
   JNIEnv *env = jni_thread_getenv();

   if (!env || !g_android)
      return;

   if (g_android->setSustainedPerformanceMode)
      CALL_VOID_METHOD_PARAM(env, g_android->activity->clazz,
            g_android->setSustainedPerformanceMode, on);
#endif
}

static const char* frontend_unix_get_cpu_model_name(void)
{
#ifdef ANDROID
   return NULL;
#else
   /* The CPU does not change: read once, then lent to every caller */
   if (!unix_cpu_model_read)
   {
      cpu_features_get_model_name(unix_cpu_model_name,
            sizeof(unix_cpu_model_name));
      unix_cpu_model_read = true;
   }
   return unix_cpu_model_name;
#endif
}

enum retro_language frontend_unix_get_user_language(void)
{
   enum retro_language lang = RETRO_LANGUAGE_ENGLISH;
#ifdef HAVE_LANGEXTRA
#ifdef ANDROID
   jstring jstr = NULL;
   JNIEnv *env = jni_thread_getenv();

   if (!env || !g_android)
      return lang;

   if (g_android->getUserLanguageString)
   {
      CALL_OBJ_METHOD(env, jstr,
            g_android->activity->clazz, g_android->getUserLanguageString);

      if (jstr)
      {
         const char *lang_str = (*env)->GetStringUTFChars(env, jstr, 0);
         if (lang_str)
         {
            lang = retroarch_get_language_from_iso(lang_str);
            (*env)->ReleaseStringUTFChars(env, jstr, lang_str);
         }
         else
            JNI_EXCEPTION(env);
         (*env)->DeleteLocalRef(env, jstr);
      }
   }
#else
   char *envvar = getenv("LANG");
   if (envvar)
      return retroarch_get_language_from_iso(envvar);
#endif
#endif
   return lang;
}

#if (defined(__linux__) || defined(__HAIKU__) || defined(__unix__)) && !defined(ANDROID)
static void narrator_reap_stopping_unix(void)
{
   unsigned i;
   for (i = 0; i < NARRATOR_STOPPING_MAX; i++)
      if (speak_stopping[i] > 0 && waitpid(speak_stopping[i], NULL, WNOHANG) != 0)
         speak_stopping[i] = 0;
}

/* Running while waitpid finds it unfinished; once it has exited it is
 * reaped here, so a finished narrator never reads as running and its
 * pid is never kept past its exit. */
static bool is_narrator_running_unix(void)
{
   narrator_reap_stopping_unix();
   if (speak_pid <= 0)
      return false;
   if (waitpid(speak_pid, NULL, WNOHANG) == 0)
      return true;
   speak_pid = 0;
   return false;
}

/* SIGTERM to the running narrator, reaped now if it has gone, else kept
 * to reap on a later call: nothing here waits. */
static void narrator_stop_unix(void)
{
   unsigned i;
   if (speak_pid <= 0)
      return;
   kill(speak_pid, SIGTERM);
   if (waitpid(speak_pid, NULL, WNOHANG) == 0)
   {
      narrator_reap_stopping_unix();
      for (i = 0; i < NARRATOR_STOPPING_MAX; i++)
         if (speak_stopping[i] <= 0)
         {
            speak_stopping[i] = speak_pid;
            break;
         }
   }
   speak_pid = 0;
}

static const char* accessibility_unix_language_code(const char* language)
{
   if (
         string_is_equal(language, "en") ||
         string_is_equal(language, "it") ||
         string_is_equal(language, "sv") ||
         string_is_equal(language, "fr") ||
         string_is_equal(language, "de") ||
         string_is_equal(language, "he") ||
         string_is_equal(language, "id") ||
         string_is_equal(language, "es") ||
         string_is_equal(language, "nl") ||
         string_is_equal(language, "ro") ||
         string_is_equal(language, "th") ||
         string_is_equal(language, "ja") ||
         string_is_equal(language, "sk") ||
         string_is_equal(language, "hi") ||
         string_is_equal(language, "ar") ||
         string_is_equal(language, "hu") ||
         string_is_equal(language, "el") ||
         string_is_equal(language, "ru") ||
         string_is_equal(language, "nb") ||
         string_is_equal(language, "da") ||
         string_is_equal(language, "fi") ||
         string_is_equal(language, "tr") ||
         string_is_equal(language, "ko") ||
         string_is_equal(language, "pl") ||
         string_is_equal(language, "cs") ||
         string_is_equal(language, "eo") ||
         string_is_equal(language, "vi") ||
         string_is_equal(language, "fa") ||
         string_is_equal(language, "uk") ||
         string_is_equal(language, "be") ||
         string_is_equal(language, "hr") ||
         string_is_equal(language, "bg") ||
         string_is_equal(language, "bn") ||
         string_is_equal(language, "eu") ||
         string_is_equal(language, "az") ||
         string_is_equal(language, "sq") ||
         string_is_equal(language, "af") ||
         string_is_equal(language, "et") ||
         string_is_equal(language, "ka") ||
         string_is_equal(language, "gu") ||
         string_is_equal(language, "ht") ||
         string_is_equal(language, "is") ||
         string_is_equal(language, "ga") ||
         string_is_equal(language, "kn") ||
         string_is_equal(language, "la") ||
         string_is_equal(language, "lv") ||
         string_is_equal(language, "lt") ||
         string_is_equal(language, "mk") ||
         string_is_equal(language, "ms") ||
         string_is_equal(language, "mt") ||
         string_is_equal(language, "sr") ||
         string_is_equal(language, "sl") ||
         string_is_equal(language, "sw") ||
         string_is_equal(language, "ta") ||
         string_is_equal(language, "te") ||
         string_is_equal(language, "ur") ||
         string_is_equal(language, "cy")
      )
      return language;
   else if (
         string_is_equal(language, "no") ||
         string_is_equal(language, "nb")
      )
      return "nb";
   else if (string_is_equal(language, "en_gb"))
      return "en-gb";
   else if (
         string_is_equal(language, "ca") ||
         string_is_equal(language, "ca_ES@valencia")
      )
      return "ca";
   else if (
         string_is_equal(language, "pt_pt") ||
         string_is_equal(language, "pt")
      )
      return "pt";
   else if (string_is_equal(language, "pt_bt"))
      return "pt-br";
   else if (
         string_is_equal(language, "zh") ||
         string_is_equal(language, "zh_cn") ||
         string_is_equal(language, "zh_tw") ||
         string_is_equal(language, "zh-CN") ||
         string_is_equal(language, "zh-TW")
      )
      return "cmn";
   else if (string_is_equal(language, "zh_hk"))
      return "yue";
   /* default voice as fallback */
   return "en";
}


#if defined(__linux__) && !defined(ANDROID) && defined(RARCH_HAVE_DBUS_RUNTIME)

#define ORCA_BUS_NAME "org.gnome.Orca1.Service"
#define ORCA_BUS_PATH "/org/gnome/Orca1/Service"
#define ORCA_SPEECH_PATH "/org/gnome/Orca1/Service/SpeechManager"
#define ORCA_TEXT_MAX 8192

typedef struct orca_narrator
{
   slock_t *lock;
   scond_t *cond;
   char text[ORCA_TEXT_MAX];
   bool pending;
   bool interrupt;
   bool probe;
   bool shutdown;
   sthread_t *thread;
   retro_atomic_int_t available;
} orca_narrator_t;

static orca_narrator_t *orca_narrator;
static bool orca_narrator_stopped;

static bool orca_send_method(const rdbus_t *rd,
      rdbus_connection_t *conn, bool interrupt, const char *text)
{
   rdbus_message_t *msg;
   rdbus_message_t *reply;
   bool ok;

   if (interrupt)
   {
      rdbus_bool_t stop = 1;

      msg = rd->message_new_method_call(
            ORCA_BUS_NAME, ORCA_SPEECH_PATH,
            "org.gnome.Orca1.SpeechManager", "InterruptSpeech");

      if (!msg)
         return false;

      ok = rd->message_append_args(msg,
            RDBUS_TYPE_BOOLEAN, &stop, RDBUS_TYPE_INVALID);

      reply = ok ? rd->connection_send_with_reply_and_block(
            conn, msg, 500, NULL) : NULL;

      rd->message_unref(msg);

      if (!reply)
         return false;

      rd->message_unref(reply);
   }

   msg = rd->message_new_method_call(
         ORCA_BUS_NAME, ORCA_BUS_PATH,
         "org.gnome.Orca1.Service", "SpeakMessage");

   if (!msg)
      return false;

   ok = rd->message_append_args(msg,
         RDBUS_TYPE_STRING, &text, RDBUS_TYPE_INVALID);

   reply = ok ? rd->connection_send_with_reply_and_block(
         conn, msg, 500, NULL) : NULL;

   rd->message_unref(msg);

   if (!reply)
      return false;

   rd->message_unref(reply);
   return true;
}

static void orca_narrator_worker(void *data)
{
   orca_narrator_t *ctl = (orca_narrator_t*)data;
   const rdbus_t *rd = NULL;
   rdbus_connection_t *conn = NULL;

   sthread_setname("ra-orca");

   rd = rdbus_get();

   for (;;)
   {
      char text[ORCA_TEXT_MAX];
      bool pending;
      bool interrupt;
      bool owner = false;

      slock_lock(ctl->lock);

      while (!ctl->shutdown && !ctl->probe && !ctl->pending)
         scond_wait(ctl->cond, ctl->lock);

      if (ctl->shutdown)
      {
         slock_unlock(ctl->lock);
         break;
      }

      pending = ctl->pending;
      interrupt = ctl->interrupt;

      if (pending)
         memcpy(text, ctl->text, sizeof(text));

      ctl->pending = false;
      ctl->probe = false;

      slock_unlock(ctl->lock);

      if (rd)
      {
         rdbus_error_t err;

         if (!conn)
         {
            rd->error_init(&err);
            conn = rd->bus_get_private(RDBUS_BUS_SESSION, &err);
            rd->error_free(&err);

            if (conn)
               rd->connection_set_exit_on_disconnect(conn, 0);
         }

         if (conn)
         {
            rd->error_init(&err);
            owner = rd->bus_name_has_owner(
                  conn, ORCA_BUS_NAME, &err) != 0;
            rd->error_free(&err);
         }
      }

      retro_atomic_store_release_int(
            &ctl->available, owner ? 1 : 0);

      if (pending && owner)
      {
         if (!orca_send_method(rd, conn, interrupt, text))
         {
            retro_atomic_store_release_int(&ctl->available, 0);

            rd->connection_close(conn);
            rd->connection_unref(conn);
            conn = NULL;
         }
      }
   }

   if (conn && rd)
   {
      rd->connection_close(conn);
      rd->connection_unref(conn);
   }
}

static bool orca_narrator_init(void)
{
   orca_narrator_t *ctl = orca_narrator;

   if (orca_narrator_stopped)
      return false;

   if (!ctl)
   {

      ctl = (orca_narrator_t*)calloc(1, sizeof(*ctl));
      if (!ctl)
         return false;

      ctl->lock = slock_new();
      ctl->cond = scond_new();

      if (!ctl->lock || !ctl->cond)
      {
         if (ctl->cond)
            scond_free(ctl->cond);
         if (ctl->lock)
            slock_free(ctl->lock);
         free(ctl);
         return false;
      }

      ctl->probe = true;

      ctl->thread = sthread_create(orca_narrator_worker, ctl);
      if (!ctl->thread)
      {
         scond_free(ctl->cond);
         slock_free(ctl->lock);
         free(ctl);
         return false;
      }

      /* This first version assumes narrator calls are serialized
       * by the frontend. The worker itself never changes this pointer. */
      orca_narrator = ctl;
   }

   return true;
}

static bool orca_narrator_speak(const char *text, int priority)
{
   orca_narrator_t *ctl;

   if (!orca_narrator_init())
      return false;

   ctl = orca_narrator;

   if (!retro_atomic_load_acquire_int(&ctl->available))
   {
      slock_lock(ctl->lock);
      ctl->probe = true;
      scond_signal(ctl->cond);
      slock_unlock(ctl->lock);
      return false;
   }

   slock_lock(ctl->lock);

   snprintf(ctl->text, sizeof(ctl->text), "%s", text);
   ctl->interrupt = priority >= 10;
   ctl->pending = true;

   scond_signal(ctl->cond);
   slock_unlock(ctl->lock);

   return true;
}

static void orca_narrator_shutdown(void)
{
   orca_narrator_t *ctl = orca_narrator;

   orca_narrator_stopped = true;

   if (!ctl)
      return;

   slock_lock(ctl->lock);
   ctl->shutdown = true;
   ctl->pending = false;
   ctl->probe = false;
   scond_signal(ctl->cond);
   slock_unlock(ctl->lock);

   sthread_join(ctl->thread);

   orca_narrator = NULL;
   scond_free(ctl->cond);
   slock_free(ctl->lock);
   free(ctl);
}

#endif

static bool accessibility_speak_unix(int speed,
      const char* speak_text, int priority)
{
#if defined(__linux__) && defined(RARCH_HAVE_DBUS_RUNTIME)
   if (speak_text && orca_narrator_speak(speak_text, priority))
      return true;
#endif

   int pid;
   settings_t *settings   = config_get_ptr();
   unsigned engine        = settings
      ? settings->uints.accessibility_narrator_engine
      : (unsigned)ACCESSIBILITY_NARRATOR_ENGINE_ESPEAK;
   const char* language   = accessibility_unix_language_code(get_user_language_iso639_1(true));
   char* voice_out        = (char*)malloc(3 + strlen(language));
   char* speed_out        = (char*)malloc(3 + 3);
   const char* speeds[10] = {"80", "100", "125", "150", "170", "210", "260", "310", "380", "450"};
   /* speech-dispatcher (spd-say) takes a rate in the range -100..100,
    * mapped here from RetroArch's 1..10 speed ladder. */
   const char* spd_rates[10] = {"-90", "-70", "-50", "-30", "-10", "10", "30", "50", "70", "90"};

   /* NULL-check both mallocs: voice_out[0]='-' and speed_out[0]='-'
    * below NULL-deref on OOM.  The 'end:' label does NULL-tolerant
    * free()s on both pointers, so we can simply skip to it on
    * either failure.  Returning true matches the function's
    * existing always-true return contract and means the
    * accessibility request is silently dropped rather than
    * surfacing a user-visible error for a non-critical feature. */
   if (!voice_out || !speed_out)
      goto end;

   if (speed < 1)
      speed = 1;
   else if (speed > 10)
      speed = 10;

   voice_out[0] = '-';
   voice_out[1] = 'v';
   voice_out[2] = '\0';
   strlcat(voice_out, language, 3 + strlen(language));

   speed_out[0] = '-';
   speed_out[1] = 's';
   speed_out[2] = '\0';
   strlcat(speed_out, speeds[speed-1], 6);

   /* a lower-priority message waits for the running narrator */
   if (priority < 10 && is_narrator_running_unix())
      goto end;

   narrator_stop_unix();

   pid = fork();
   switch (pid)
   {
      case 0:
         if (engine == ACCESSIBILITY_NARRATOR_ENGINE_SPEECH_DISPATCHER)
         {
            /* child process: speech-dispatcher via spd-say.
             *   -l <lang>   language
             *   -r <rate>   rate (-100..100)
             *   -w          wait until finished, so this child stays
             *               alive for is_narrator_running_unix()/SIGTERM
             *               to track and interrupt, matching the espeak
             *               long-lived-child behaviour. */
            char* cmd[] = { (char*) "spd-say",
               (char*) "-l", NULL,
               (char*) "-r", NULL,
               (char*) "-w",
               NULL, NULL };
            cmd[2] = (char*)language;
            cmd[4] = (char*)spd_rates[speed-1];
            cmd[6] = (char*)speak_text;
            execvp("spd-say", cmd);

            /* Speech Dispatcher could not be launched.
             * Fall back to eSpeak-NG, then legacy eSpeak. */
            {
               char *fallback[] = {
                  (char*)"espeak-ng",
                  voice_out,
                  speed_out,
                  (char*)speak_text,
                  NULL
               };

               execvp("espeak-ng", fallback);

               fallback[0] = (char*)"espeak";
               execvp("espeak", fallback);
            }

            RARCH_WARN("Could not execute spd-say, espeak-ng, or espeak.\n");
            _exit(EXIT_FAILURE);
         }
         else
         {
            /* child process: replace process with the espeak command */
            char* cmd[] = { (char*) "espeak", NULL, NULL, NULL, NULL };
            cmd[1] = voice_out;
            cmd[2] = speed_out;
            cmd[3] = (char*)speak_text;
            cmd[0] = (char*)"espeak-ng";
          execvp("espeak-ng", cmd);

          cmd[0] = (char*)"espeak";
          execvp("espeak", cmd);

            RARCH_WARN("Could not execute espeak.\n");
            /* Prevent interfere with the parent process */
            _exit(EXIT_FAILURE);
         }
      case -1:
         RARCH_ERR("Could not fork for narrator.\n");
      default:
         {
            /* parent process: the narrator is reaped by
             * is_narrator_running_unix() and narrator_stop_unix() */
            if (pid > 0)
               speak_pid = pid;
         }
   }

end:
   if (voice_out)
      free(voice_out);
   if (speed_out)
      free(speed_out);
   return true;
}
#endif

#ifdef ANDROID
bool is_screen_reader_enabled(void)
{
   JNIEnv *env = jni_thread_getenv();
   jboolean                  jbool   = JNI_FALSE;

   if (env != NULL)
      CALL_BOOLEAN_METHOD(env, jbool,
            g_android->activity->clazz, g_android->isScreenReaderEnabled);

   return jbool == JNI_TRUE;
}

static bool is_narrator_running_android(void)
{
   /* Screen reader is speaking on Android is controlled by the operating
    * system, so return false to align with the rest of the API. */
   return false;
}

static bool accessibility_speak_android(int speed,
      const char* speak_text, int priority)
{
   JNIEnv *env = jni_thread_getenv();

   if (env != NULL)
      CALL_VOID_METHOD_PARAM(env, g_android->activity->clazz,
            g_android->accessibilitySpeak,
            (*env)->NewStringUTF(env, speak_text));

   return true;
}
#endif

static enum rarch_display_type frontend_unix_get_display_type(void)
{
#if defined(ANDROID)
   return RARCH_DISPLAY_NONE;
#elif defined(HAVE_WAYLAND)
   if (getenv("WAYLAND_DISPLAY"))
      return RARCH_DISPLAY_WAYLAND;
#endif
#if defined(HAVE_X11)
   if (getenv("DISPLAY"))
      return RARCH_DISPLAY_X11;
#endif
   return RARCH_DISPLAY_NONE;
}

#ifndef HAVE_DYNAMIC
static const char *frontend_unix_core_name(bool salamander)
{
#ifdef __linux__
   return salamander ? NULL : "elf";
#else
   return NULL;
#endif
}
#endif

frontend_ctx_driver_t frontend_ctx_unix = {
   frontend_unix_get_env,       /* get_env */
   frontend_unix_init,          /* init */
   frontend_unix_deinit,        /* deinit */
#ifdef ANDROID
   NULL,                         /* exitspawn */
#else
   frontend_unix_exitspawn,     /* exitspawn */
#endif
   NULL,                         /* process_args */
#ifdef ANDROID
   NULL,                         /* exec */
   NULL,                         /* set_fork */
#else
   frontend_unix_exec,          /* exec */
   frontend_unix_set_fork,      /* set_fork */
#endif
#ifdef ANDROID
   frontend_android_shutdown,    /* shutdown */
   frontend_android_get_name,    /* get_name */
#else
   NULL,                         /* shutdown */
   NULL,                         /* get_name */
#endif
   frontend_unix_get_os,
   NULL,                               /* content_loaded */
   frontend_unix_get_arch,             /* get_architecture */
   frontend_unix_get_powerstate,
   frontend_unix_parse_drive_list,
   frontend_unix_install_signal_handlers,
   frontend_unix_get_signal_handler_state,
   frontend_unix_set_signal_handler_state,
   frontend_unix_destroy_signal_handler_state,
   NULL,                               /* attach_console */
   NULL,                               /* detach_console */
#ifdef HAVE_LAKKA
   frontend_unix_get_lakka_version,    /* get_lakka_version */
#else
   NULL,                               /* get_lakka_version */
#endif
#if defined(HAVE_LAKKA_SWITCH) || (defined(HAVE_LAKKA) && defined(HAVE_ODROIDGO2))
   frontend_unix_set_screen_brightness,/* set_screen_brightness */
#else
   NULL,                         /* set_screen_brightness */
#endif
   frontend_unix_set_sustained_performance_mode,
   frontend_unix_get_cpu_model_name,
   frontend_unix_get_user_language,
#if (defined(__linux__) || defined(__HAIKU__) || defined(__unix__)) && !defined(ANDROID)
   is_narrator_running_unix,     /* is_narrator_running */
   accessibility_speak_unix,     /* accessibility_speak */
#else
   is_narrator_running_android,                         /* is_narrator_running */
   accessibility_speak_android,                         /* accessibility_speak */
#endif
#ifdef UNIX_GAMEMODE
   frontend_unix_set_gamemode,
#else
   NULL,
#endif
   frontend_unix_get_display_type,
#ifdef ANDROID
   "android",                    /* ident               */
#else
   "unix",                       /* ident               */
#endif
   NULL,                         /* get_video_driver    */
#ifdef HAVE_MENU
   frontend_unix_root_in_drive_list, /* root_in_drive_list */
#else
   NULL,                          /* root_in_drive_list  */
#endif
   NULL, /* set_power_plan */
#ifndef HAVE_DYNAMIC
   frontend_unix_core_name
#endif
};

#ifdef ANDROID
#include "../clipboard.h"

/* Java supplies standard UTF-8 bytes without a terminator. Only synchronous
 * readers lend a buffer. Owned results always get their own allocation. */
static char *android_clipboard_string(struct android_app *app, jmethodID method,
      char *buf, size_t capacity)
{
   JNIEnv *env;
   jbyteArray bytes;
   jsize len;
   char *result;

   if (!method || !app->activity || !(env = jni_thread_getenv()))
      return NULL;
   bytes = (jbyteArray)(*env)->CallObjectMethod(env, app->activity->clazz, method);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionClear(env);
      return NULL;
   }
   if (!bytes)
      return NULL;

   len    = (*env)->GetArrayLength(env, bytes);
   result = (size_t)len < capacity ? buf : (char*)malloc((size_t)len + 1);
   if (result)
   {
      (*env)->GetByteArrayRegion(env, bytes, 0, len, (jbyte*)result);
      if ((*env)->ExceptionCheck(env))
      {
         (*env)->ExceptionClear(env);
         if (result != buf)
            free(result);
         result = NULL;
      }
      else
         result[len] = '\0';
   }
   (*env)->DeleteLocalRef(env, bytes);
   return result;
}

char *frontend_clipboard_get_text(void)
{
   struct android_app *app = g_android;
   return app ? android_clipboard_string(app, app->readClipboardText, NULL, 0) : NULL;
}

bool frontend_clipboard_read_text(frontend_clipboard_reader_t reader, void *userdata)
{
   struct android_app *app = g_android;
   char buf[512];
   char *text;
   bool ok;

   if (!app || !reader)
      return false;
   text = android_clipboard_string(app, app->readClipboardText, buf, sizeof(buf));
   if (!text)
      return false;
   ok = reader(text, strlen(text), userdata);
   if (text != buf)
      free(text);
   return ok;
}

char *frontend_clipboard_get_files(void)
{
   struct android_app *app = g_android;
   return app ? android_clipboard_string(app, app->readClipboardFiles, NULL, 0) : NULL;
}

char *frontend_clipboard_get_file(void)
{
   struct android_app *app = g_android;
   return app ? android_clipboard_string(app, app->readClipboardFile, NULL, 0) : NULL;
}

#ifdef HAVE_CLIPBOARD_PNG_VISIT
static bool android_visit_png(JNIEnv *env, jobject source, jmethodID read_png,
      bool (*visit)(const void *, size_t))
{
   jobject buffer = (*env)->CallObjectMethod(env, source, read_png);
   if ((*env)->ExceptionCheck(env))
      (*env)->ExceptionClear(env);
   else if (buffer)
   {
      jlong size = (*env)->GetDirectBufferCapacity(env, buffer);
      const void *bytes = (*env)->GetDirectBufferAddress(env, buffer);
      bool ok = bytes && size > 0 && size <= 65536 &&
            visit(bytes, (size_t)size);
      (*env)->DeleteLocalRef(env, buffer);
      return ok;
   }
   return false;
}

#include <android/bitmap.h>
#include <formats/rqr.h>

/* A locked bitmap is valid only for the synchronous scan. Always unlock
 * before recycling it or completing the menu loan. */
static bool android_visit_bitmap(JNIEnv *env, jobject source, jmethodID read,
      bool (*scan)(const rqr_image_t *), bool *result)
{
   struct android_app *app = g_android;
   AndroidBitmapInfo info;
   rqr_image_t image;
   jobject bitmap;
   void *pixels = NULL;
   if (!app || !read || !app->recycleQrBitmap)
      return false;
   bitmap = (*env)->CallObjectMethod(env, source, read);
   JNI_EXCEPTION(env);
   if (!bitmap)
      return false;
   *result = false;
   if (AndroidBitmap_getInfo(env, bitmap, &info) == 0 &&
         info.width && info.height &&
         (uint64_t)info.width * info.height <= CLIPBOARD_MAX_PIXELS &&
         info.format == ANDROID_BITMAP_FORMAT_RGBA_8888 &&
         info.stride >= info.width * 4 && info.height <= SIZE_MAX / info.stride &&
         AndroidBitmap_lockPixels(env, bitmap, &pixels) == 0)
   {
      image.pixels = (const uint8_t*)pixels;
      image.width  = info.width;
      image.height = info.height;
      image.pitch  = info.stride;
      image.size   = image.pitch * image.height;
      image.format = RQR_RGBA32;
      *result = pixels && scan(&image);
      AndroidBitmap_unlockPixels(env, bitmap);
   }
   else if (app->copyQrBitmap)
   {
      jintArray array;
      JNI_EXCEPTION(env);
      array = (jintArray)(*env)->CallObjectMethod(env, app->activity->clazz,
            app->copyQrBitmap, bitmap);
      JNI_EXCEPTION(env);
      if (array)
      {
         jsize n = (*env)->GetArrayLength(env, array);
         jint *p = n > 2 && (unsigned)(n-2) <= CLIPBOARD_MAX_PIXELS
               ? (*env)->GetIntArrayElements(env, array, NULL) : NULL;
         if (p)
         {
            if (p[0] > 0 && p[1] > 0 && (uint64_t)p[0]*p[1] == (uint64_t)(n-2))
            {
               image.pixels = (const uint8_t*)(p+2);
               image.width  = p[0];
               image.height = p[1];
               image.pitch  = image.width * 4;
               image.size   = image.pitch * image.height;
               image.format = RQR_BGRA32;
               *result = scan(&image);
            }
            (*env)->ReleaseIntArrayElements(env, array, p, JNI_ABORT);
         }
         (*env)->DeleteLocalRef(env, array);
      }
   }
   JNI_EXCEPTION(env);
   (*env)->CallVoidMethod(env, app->activity->clazz, app->recycleQrBitmap, bitmap);
   JNI_EXCEPTION(env);
   (*env)->DeleteLocalRef(env, bitmap);
   return true;
}

bool frontend_clipboard_visit_qr(bool (*png)(const void *, size_t),
      bool (*scan)(const rqr_image_t *), bool *result)
{
   struct android_app *app = g_android;
   JNIEnv *env;
   if (!app || !app->activity || !(env = jni_thread_getenv()))
      return false;
   if (app->readClipboardPng &&
         android_visit_png(env, app->activity->clazz, app->readClipboardPng, png))
   {
      *result = true;
      return true;
   }
   return android_visit_bitmap(env, app->activity->clazz,
         app->readClipboardBitmap, scan, result);
}
#endif

#if defined(HAVE_MENU) && defined(HAVE_RQR)
#include "../../menu/menu_qr.h"
#include <encodings/utf.h>

/* Allow one terminator beyond the largest byte-mode payload. Only
 * count first when the worst-case UTF-8 expansion would not fit. */
#define ANDROID_QR_MAX_BYTES 2953
static size_t android_qr_utf8(JNIEnv *env, jstring text,
      uint8_t *dst, size_t capacity)
{
   jsize units = (*env)->GetStringLength(env, text);
   const jchar *chars;
   size_t len = 0;
   if (units <= 0 || units > ANDROID_QR_MAX_BYTES || !capacity)
      return 0;
   chars = (*env)->GetStringChars(env, text, NULL);
   if (!chars)
   {
      JNI_EXCEPTION(env);
      return 0;
   }
   if (((size_t)units * 3 >= capacity &&
         (!utf16_conv_utf8(NULL, &len, chars, units) || len >= capacity)) ||
         !utf16_conv_utf8(dst, &len, chars, units) ||
         len > ANDROID_QR_MAX_BYTES || memchr(dst, 0, len))
      len = 0;
   (*env)->ReleaseStringChars(env, text, chars);
   dst[len] = 0;
   return len;
}

size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity)
{
   struct android_app *app = g_android;
   JNIEnv *env;
   jstring text;
   size_t len;
   if (!app || !app->activity || !app->readQrString || !dst ||
         !(env = jni_thread_getenv()))
      return 0;
   text = (jstring)(*env)->CallObjectMethod(env, app->activity->clazz,
         app->readQrString);
   JNI_EXCEPTION(env);
   if (!text)
      return 0;
   len = android_qr_utf8(env, text, dst, capacity);
   (*env)->DeleteLocalRef(env, text);
   return len;
}

/* NewString snapshots the borrowed units before the session loan ends. */
bool frontend_clipboard_copy_qr_text(const uint16_t *text, size_t units)
{
   struct android_app *app = g_android;
   JNIEnv *env;
   jstring value;
   if (!units || !app || !app->activity || !app->writeQrString ||
         !(env = jni_thread_getenv()))
      return false;
   value = (*env)->NewString(env, text, (jsize)units);
   if (value)
   {
      (*env)->CallVoidMethod(env, app->activity->clazz, app->writeQrString, value);
      (*env)->DeleteLocalRef(env, value);
   }
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionClear(env);
      return false;
   }
   return value != NULL;
}

/* Only the immutable payload crosses to the UI thread. The grid loan ends
 * before posting the drag, even if Android dispatches it synchronously. */
void *android_qr_payload(const menu_qr_export_t *view)
{
   JNIEnv *env = jni_thread_getenv();
   unsigned size;
   struct android_app *app = g_android;
   jobject buffer;
   uint8_t *dst;
   if (!env)
      return NULL;
   if (view->text)
      return view->units ? (*env)->NewString(env, view->wide, (jsize)view->units) : NULL;
   size = menu_qr_png_write(NULL, 0, view->grid);
   if (!size || !app || !app->acquireQrBuffer)
      return NULL;
   buffer = (*env)->CallObjectMethod(env, app->activity->clazz,
         app->acquireQrBuffer, (jint)size);
   if ((*env)->ExceptionCheck(env) || !buffer)
      return NULL;
   if ((*env)->GetDirectBufferCapacity(env, buffer) < (jlong)size)
   {
      (*env)->DeleteLocalRef(env, buffer);
      return NULL;
   }
   dst = (uint8_t*)(*env)->GetDirectBufferAddress(env, buffer);
   if (dst && !menu_qr_png_write(dst, size, view->grid))
      dst = NULL;
   if (!dst)
      (*env)->DeleteLocalRef(env, buffer);
   return dst ? buffer : NULL;
}

bool frontend_clipboard_copy_qr(const struct rqr_grid *grid)
{
   struct android_app *app = g_android;
   menu_qr_export_t view = {0};
   jobject buffer;
   JNIEnv *env;
   jboolean ok;
   if (!app || !app->activity || !app->copyQrPng || !(env = jni_thread_getenv()))
      return false;
   view.grid = grid;
   buffer = (jobject)android_qr_payload(&view);
   if (!buffer)
   {
      JNI_EXCEPTION(env);
      return false;
   }
   ok = (*env)->CallBooleanMethod(env, app->activity->clazz, app->copyQrPng, buffer);
   (*env)->DeleteLocalRef(env, buffer);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionClear(env);
      return false;
   }
   return ok != JNI_FALSE;
}

/* Keep the Java item (including its temporary URI grant) alive while
 * pending. Provider reads only happen on the consuming menu thread. */
struct android_qr_drop
{
   struct menu_file_drop drop;
   retro_atomic_int_t busy;
   jobject item;
   jmethodID png, image, release;
   size_t length;
   uint8_t bytes[ANDROID_QR_MAX_BYTES + 1];
};

static void android_qr_release(struct menu_file_drop *drop)
{
   struct android_qr_drop *slot = (struct android_qr_drop*)drop;
   JNIEnv *env;
   if (drop->text)
      memset(slot->bytes, 0, slot->length);
   else if ((env = jni_thread_getenv()) != NULL)
   {
      (*env)->CallVoidMethod(env, slot->item, slot->release);
      JNI_EXCEPTION(env);
      (*env)->DeleteGlobalRef(env, slot->item);
   }
   slot->item = NULL;
   retro_atomic_store_release_int(&slot->busy, 0);
}

static void android_qr_consume(const struct menu_file_drop *drop)
{
   const struct android_qr_drop *slot = (const struct android_qr_drop*)drop;
   JNIEnv *env;
   if (drop->text)
   {
      menu_qr_text((const char*)slot->bytes, slot->length);
      return;
   }
   if ((env = jni_thread_getenv()) != NULL)
   {
      bool ok;
      if (android_visit_png(env, slot->item, slot->png, menu_qr_try_png_drop))
         return;
      if (android_visit_bitmap(env, slot->item, slot->image, menu_qr_scan_drop, &ok))
      {
         menu_qr_finish_drop(ok);
         return;
      }
   }
   menu_qr_image(NULL, 0, 0);
}

JNIEXPORT jboolean JNICALL Java_com_retroarch_browser_retroactivity_RetroActivityCommon_queueQrDrop(
      JNIEnv *env, jobject activity, jstring text, jobject image)
{
   static struct android_qr_drop slots[3];
   unsigned i;
   (void)activity;
   if (!menu_qr_active() || menu_driver_accepts_drop_text() ||
         (!text == !image))
      return JNI_FALSE;
   for (i = 0; i < 3; i++)
   {
      struct android_qr_drop *slot = &slots[i];
      if (!retro_atomic_cas_int(&slot->busy, 0, 1))
         continue;
      if (image)
      {
         jclass cls = (*env)->GetObjectClass(env, image);
         if (!cls)
            goto fail;
         GET_METHOD_ID(env, slot->png, cls, "png", "()Ljava/nio/ByteBuffer;");
         GET_METHOD_ID(env, slot->image, cls, "image", "()Landroid/graphics/Bitmap;");
         GET_METHOD_ID(env, slot->release, cls, "release", "()V");
         (*env)->DeleteLocalRef(env, cls);
         if (!slot->png || !slot->image || !slot->release)
            goto fail;
         slot->item = (*env)->NewGlobalRef(env, image);
         if (!slot->item)
            goto fail;
      }
      else
      {
         slot->length = android_qr_utf8(env, text, slot->bytes, sizeof(slot->bytes));
         if (!slot->length)
            goto fail;
      }
      slot->drop.count = 1;
      slot->drop.qr = true;
      slot->drop.text = text != NULL;
      slot->drop.consume_qr = android_qr_consume;
      slot->drop.release = android_qr_release;
      return menu_driver_drop_files(&slot->drop) ? JNI_TRUE : JNI_FALSE;
fail:
      JNI_EXCEPTION(env);
      retro_atomic_store_release_int(&slot->busy, 0);
      return JNI_FALSE;
   }
   return JNI_FALSE;
}
#endif

JNIEXPORT jboolean JNICALL Java_com_retroarch_browser_retroactivity_RetroActivityCommon_qrDropActive(
      JNIEnv *env, jobject activity, jboolean require_session)
{
   (void)env;
   (void)activity;
#if defined(HAVE_MENU) && defined(HAVE_RQR)
   return (!require_session || (menu_qr_active() && !menu_driver_accepts_drop_text()))
         ? JNI_TRUE : JNI_FALSE;
#else
   (void)require_session;
   return JNI_FALSE;
#endif
}

bool frontend_clipboard_get_image(struct clipboard_image *image)
{
   struct android_app *app = g_android;
   JNIEnv *env;
   jintArray array;
   jint dims[2];
   jsize count;
   uint32_t *pixels;

   if (!image || !app || !app->activity || !app->readClipboardImage
         || !(env = jni_thread_getenv()))
      return false;
   array = (jintArray)(*env)->CallObjectMethod(env, app->activity->clazz,
         app->readClipboardImage);
   if ((*env)->ExceptionCheck(env))
   {
      (*env)->ExceptionClear(env);
      return false;
   }
   if (!array)
      return false;

   /* Java prefixes the pixels with width and height. Bound the payload
    * before multiplying dimensions or allocating the caller's buffer. */
   count = (*env)->GetArrayLength(env, array) - 2;
   if (count <= 0 || (unsigned)count > CLIPBOARD_MAX_PIXELS)
      goto fail;
   (*env)->GetIntArrayRegion(env, array, 0, 2, dims);
   if ((*env)->ExceptionCheck(env) || dims[0] <= 0 || dims[1] <= 0
         || (uint64_t)dims[0] * dims[1] != (uint64_t)count)
      goto fail;

   pixels = (uint32_t*)malloc((size_t)count * sizeof(*pixels));
   if (!pixels)
      goto fail;
   (*env)->GetIntArrayRegion(env, array, 2, count, (jint*)pixels);
   if ((*env)->ExceptionCheck(env))
   {
      free(pixels);
      goto fail;
   }
   (*env)->DeleteLocalRef(env, array);
   image->pixels = pixels;
   image->width  = dims[0];
   image->height = dims[1];
   return true;

fail:
   (*env)->DeleteLocalRef(env, array);
   (*env)->ExceptionClear(env);
   return false;
}

bool frontend_clipboard_set_text(const char *text)
{
   struct android_app *app = g_android;
   JNIEnv *env;
   jbyteArray bytes;
   size_t len;

   if (!text || !app || !app->activity || !app->writeClipboardText
         || !(env = jni_thread_getenv()))
      return false;
   len = strlen(text);
   if (len > INT32_MAX)
      return false;
   bytes = (*env)->NewByteArray(env, (jsize)len);
   if (!bytes)
      goto fail;
   (*env)->SetByteArrayRegion(env, bytes, 0, (jsize)len, (const jbyte*)text);
   if (!(*env)->ExceptionCheck(env))
      (*env)->CallVoidMethod(env, app->activity->clazz,
            app->writeClipboardText, bytes);
   (*env)->DeleteLocalRef(env, bytes);
   if (!(*env)->ExceptionCheck(env))
      return true;

fail:
   (*env)->ExceptionClear(env);
   return false;
}
#endif
