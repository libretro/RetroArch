/* Stubs for get_list_refresh_flags_test: the shipping objects are
 * linked; only the frontend singletons the task reaches are replaced.
 * menu_state_get_ptr() hands out one static menu_state whose flags
 * word the test inspects; config_get_ptr() hands out one static
 * settings_t whose buildbot URL the test aims at its loopback
 * server. */

#include <string.h>
#include <boolean.h>
#include <retro_atomic.h>
#include <queues/task_queue.h>

#include "../../../configuration.h"
#include "../../../config.def.h"
#include "../../../msg_hash.h"
#include "../../../menu/menu_driver.h"
#include "../../../verbosity.h"

static settings_t stub_settings;

settings_t *config_get_ptr(void)
{
   /* The shipping defaults the harnesses rely on */
   static bool init = false;
   if (!init)
   {
      init = true;
      stub_settings.bools.core_updater_auto_backup_compress =
            DEFAULT_CORE_UPDATER_AUTO_BACKUP_COMPRESS;
   }
   return &stub_settings;
}

void get_list_test_set_buildbot_url(const char *url)
{
   strlcpy(stub_settings.paths.network_buildbot_url, url,
         sizeof(stub_settings.paths.network_buildbot_url));
   strlcpy(stub_settings.paths.directory_libretro, "/tmp",
         sizeof(stub_settings.paths.directory_libretro));
   strlcpy(stub_settings.paths.path_libretro_info, "/tmp",
         sizeof(stub_settings.paths.path_libretro_info));
}

static struct menu_state stub_menu_state;

/* How often a companion was told the cached core list landed. */
unsigned stub_core_updater_list_notified = 0;

void ui_companion_driver_notify_core_updater_list(void)
{
   stub_core_updater_list_notified++;
}

struct menu_state *menu_state_get_ptr(void)
{
   return &stub_menu_state;
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   /* The updater's refusals and failure, which signed_install_test
    * tells apart */
   switch (msg)
   {
      case MSG_CORE_INSTALL_FAILED:
         return "Failed to install core: ";
      case MSG_CORE_SIGNATURE_DOWNLOAD_FAILED:
         return "failed the signature check";
      case MSG_CORE_SIGNATURE_DOWNLOAD_OLDER:
         return "older than one already used";
      default:
         break;
   }
   return "stub";
}

void task_window_progress_cb(retro_task_t *task)
{
   (void)task;
}

/* Logging, message queue and the neighbouring subsystems the other
 * tasks in task_core_updater.c reach; the get-list lanes never call
 * them, they only have to link. */

#include <stdarg.h>
#include <stdio.h>

#include "../../../command.h"
#include "../../../core_info.h"
#include "../../../runloop.h"
#include "../../../tasks/tasks_internal.h"

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }

/* Set by a harness around a lane whose errors are expected */
bool stub_err_expected = false;

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   if (stub_err_expected)
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_DBG(const char *fmt, ...) { (void)fmt; }

/* Forced core info rescans, for the harnesses that count them */
int stub_core_info_inits = 0;

bool command_event(enum event_command cmd, void *data)
{
   (void)data;
   if (cmd == CMD_EVENT_CORE_INFO_INIT)
      stub_core_info_inits++;
   return true;
}

/* What was last shown, for the harnesses that look */
int  stub_osd_count = 0;
char stub_osd_last[256];

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration,
      bool flush, char *title,
      enum message_queue_icon icon,
      enum message_queue_category category)
{
   (void)len; (void)prio; (void)duration;
   (void)flush; (void)title; (void)icon; (void)category;
   stub_osd_count++;
   strlcpy(stub_osd_last, msg ? msg : "", sizeof(stub_osd_last));
}

bool core_info_get_core_updater_info(const char *info_path,
      core_updater_info_t *info)
{
   (void)info_path;
   memset(info, 0, sizeof(*info));
   return false;
}

void core_info_clear_core_updater_info(core_updater_info_t *info)
{
   (void)info;
}

bool core_info_get_core_lock(const char *core_path, bool validate_path)
{
   (void)core_path;
   (void)validate_path;
   return false;
}

#ifndef STUBS_REAL_CORE_BACKUP
/* A stand-in backup task with the shipping contract: a real task on
 * the real queue, which finishes once stub_backup_hold is clear and
 * whose callback reaches @cb with @user_data at retirement.  The
 * pushed task is published in stub_backup_task for the thread that
 * pushed it, and counted in stub_backup_pushes for any other. */
retro_atomic_int_t stub_backup_hold;
retro_atomic_int_t stub_backup_pushes;
retro_task_t *volatile stub_backup_task = NULL;

static void stub_backup_handler(retro_task_t *task)
{
   if (retro_atomic_load_acquire_int(&stub_backup_hold))
      return;
   task_set_progress(task, 100);
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

void *task_push_core_backup(
      const char *core_path, const char *core_display_name,
      uint32_t crc, enum core_backup_mode backup_mode,
      size_t auto_backup_history_size,
      const char *dir_core_assets, bool mute,
      retro_task_callback_t cb, void *user_data)
{
   retro_task_t *task = task_init();
   (void)core_path; (void)core_display_name; (void)crc;
   (void)backup_mode; (void)auto_backup_history_size;
   (void)dir_core_assets; (void)mute;
   if (!task)
      return NULL;
   task->handler    = stub_backup_handler;
   task->callback   = cb;
   task->user_data  = user_data;
   task->flags     |= RETRO_TASK_FLG_MUTE;
   stub_backup_task = task;
   retro_atomic_fetch_add_int(&stub_backup_pushes, 1);
   task_queue_push(task);
   return task;
}

/* Install mode, as the stand-in above: the staged core is not moved,
 * the harnesses using these stubs never stage one */
void *task_push_core_backup_install(
      const char *core_path, const char *staged_path,
      const char *core_display_name, uint32_t crc,
      size_t auto_backup_history_size,
      const char *dir_core_assets, bool mute,
      retro_task_callback_t cb, void *user_data)
{
   (void)staged_path;
   return task_push_core_backup(core_path, core_display_name, crc,
         CORE_BACKUP_MODE_AUTO, auto_backup_history_size,
         dir_core_assets, mute, cb, user_data);
}
#endif

int stub_contentless_frees = 0;

void menu_contentless_cores_free(void)
{
   stub_contentless_frees++;
}
