/* Save Backups in the menu: the Quick Menu entry, its list, Use This
 * Save, Start Fresh and Search Another Folder.
 *
 * Links the shipping RetroArch objects with only main() replaced and
 * boots the frontend on the null drivers from a config in the run dir,
 * with save_e2e_core and an "Other Core" of the same system installed.
 * Each lane keeps its content in a folder of its own, under names no
 * other lane uses. Every file call the main thread makes through the
 * VFS is counted.
 *
 * Usage: save_backups_menu_test <empty run dir> [--lane <name>]
 * Prints "[ok] <lane>" or "[FAIL] <lane>"; exits non-zero on a failure.
 *
 *   ./configure --disable-qt && make
 *   samples/menu/save_backups/build.sh
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <boolean.h>
#include <compat/strl.h>
#include <encodings/crc32.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <retro_dirent.h>
#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#endif

#include "../../../configuration.h"
#include "../../../command.h"
#include "../../../content.h"
#include "../../../core_session.h"
#include "../../../paths.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../save_backups.h"
#include "../../../save_find.h"
#include "../../../verbosity.h"
#include "../../../frontend/frontend.h"
#include "../../../frontend/frontend_driver.h"
#include "../../../input/input_driver.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_displaylist.h"
#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_entries.h"
#include "../../../menu/menu_rows.h"
#ifdef HAVE_NETWORKING
#include "../../../network/netplay/netplay.h"
#endif
#include "../../../tasks/task_content.h"
#ifdef HAVE_CLOUDSYNC
#include "../../../tasks/tasks_internal.h"
#endif
#include "../../../msg_hash.h"

#if defined(_WIN32)
#define CORE_EXT ".dll"
#elif defined(__APPLE__)
#define CORE_EXT ".dylib"
#else
#define CORE_EXT ".so"
#endif

/* save_e2e_core's save RAM */
#define SRM_SIZE 8192
/* The Quick Menu entry's label, spelled out */
#define ENTRY_LABEL "save_backups"
/* Start Fresh's */
#define START_FRESH_LABEL "save_backups_start_fresh"
/* Search Another Folder...'s */
#define SEARCH_LABEL "save_backups_search"

static unsigned failures;
static unsigned char pattern[SRM_SIZE];
/* Other bytes: a copy of the same bytes as the newest is not made */
static unsigned char changed[SRM_SIZE];
static char run_dir[PATH_MAX_LENGTH];
static char core_path[PATH_MAX_LENGTH];
/* The saves of save_e2e and of Other Core, and Other Core's states */
static char saves_dir[PATH_MAX_LENGTH];
static char other_saves[PATH_MAX_LENGTH];
static char other_states[PATH_MAX_LENGTH];
/* The running lane's folder */
static char lane_dir[PATH_MAX_LENGTH];

/* Counts a failure, with its line and message, when @ok is false */
static void check(bool ok, int line, const char *fmt, ...)
{
   va_list ap;
   if (ok)
      return;
   failures++;
   fprintf(stderr, "FAIL %s:%d: ", __FILE__, line);
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
   fputc('\n', stderr);
}

/* setenv() is not in the Windows CRT */
static void env_set(const char *name, const char *value)
{
#ifdef _WIN32
   _putenv_s(name, value);
#else
   setenv(name, value, 1);
#endif
}

/* -Wl,--wrap=runloop_msg_queue_push (build.sh): notices counted */
static unsigned notices;
static unsigned use_failed;
static unsigned found_told;
/* The last Use This Save failure's text */
static char use_notice[1024];
/* MSG_SAVE_USE_CUT and MSG_SAVE_CHANGED_ELSEWHERE notices */
static unsigned use_cut_told;
static unsigned changed_told;
/* MSG_SAVE_SEARCH_NONE notices */
static unsigned none_told;

/* @msg is MSG_SAVE_USE_FAILED_STATE_MOVED's, its folder copied to @dir */
static bool use_notice_moved(const char *msg, char *dir, size_t len)
{
   const char *fmt = msg_hash_to_str(MSG_SAVE_USE_FAILED_STATE_MOVED);
   const char *s   = strstr(fmt, "%s");
   size_t pre      = s ? (size_t)(s - fmt) : 0;
   size_t post     = s ? strlen(s + 2) : 0;
   size_t _len     = strlen(msg);
   if (     !s || _len <= pre + post || strncmp(msg, fmt, pre)
         || !string_is_equal(msg + _len - post, s + 2))
      return false;
   strlcpy(dir, msg + pre, MIN(len, _len - pre - post + 1));
   return true;
}

void __real_runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category);

void __wrap_runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   char dir[PATH_MAX_LENGTH];
   notices++;
   if (msg && (   string_is_equal(msg, msg_hash_to_str(MSG_SAVE_USE_FAILED))
               || use_notice_moved(msg, dir, sizeof(dir))))
   {
      use_failed++;
      strlcpy(use_notice, msg, sizeof(use_notice));
   }
   if (msg && string_is_equal(msg, msg_hash_to_str(MSG_SAVE_USE_CUT)))
   {
      use_failed++;
      use_cut_told++;
   }
   /* "%s changed ...", the name first */
   if (msg && string_ends_with(msg,
            msg_hash_to_str(MSG_SAVE_CHANGED_ELSEWHERE) + 2))
      changed_told++;
   if (msg && string_is_equal(msg,
            msg_hash_to_str(MSG_SAVES_FOUND_ELSEWHERE)))
      found_told++;
   if (msg && string_is_equal(msg, msg_hash_to_str(MSG_SAVE_SEARCH_NONE)))
      none_told++;
   __real_runloop_msg_queue_push(msg, len, prio, duration, flush, title,
         icon, category);
}

/* -Wl,--wrap=task_push_load_content_with_new_core_from_menu: refused
 * while set */
static bool relaunch_refused;

bool __real_task_push_load_content_with_new_core_from_menu(
      const char *core_path, const char *fullpath,
      content_ctx_info_t *content_info, enum rarch_core_type type,
      retro_task_callback_t cb, void *user_data);

bool __wrap_task_push_load_content_with_new_core_from_menu(
      const char *core_path, const char *fullpath,
      content_ctx_info_t *content_info, enum rarch_core_type type,
      retro_task_callback_t cb, void *user_data)
{
   if (relaunch_refused)
      return false;
   return __real_task_push_load_content_with_new_core_from_menu(core_path,
         fullpath, content_info, type, cb, user_data);
}

/* -Wl,--wrap=save_find_use_select: rows chosen */
static unsigned use_selects;

void __real_save_find_use_select(const char *path);

void __wrap_save_find_use_select(const char *path)
{
   use_selects++;
   __real_save_find_use_select(path);
}

#ifdef HAVE_CLOUDSYNC
/* -Wl,--wrap=task_cloud_sync_held: held_value while held_set */
static bool held_set;
static unsigned held_value;

unsigned __real_task_cloud_sync_held(void);

unsigned __wrap_task_cloud_sync_held(void)
{
   if (held_set)
      return held_value;
   return __real_task_cloud_sync_held();
}
#endif

/* File calls the main thread made since the count was zeroed */
static unsigned vfs_calls;
static struct retro_vfs_interface vfs_iface;
#ifdef HAVE_THREADS
static uintptr_t vfs_main;
#endif

/* While vfs_refuse_on, write opens of paths starting with one of these
 * fail, on any thread; written only while it is off */
static char vfs_refuse[3][PATH_MAX_LENGTH];
static retro_atomic_int_t vfs_refuse_on = RETRO_ATOMIC_INT_INITIALIZER(0);
/* While vfs_slow_on, the first open off the main thread of a path
 * starting with vfs_slow, for writing with vfs_slow_write, else for
 * reading, sets vfs_slow_entered and waits, 10 s at most, for
 * vfs_slow_release. Both relaxed: they order nothing for TSan that the
 * code under test does not order itself. */
static char vfs_slow[PATH_MAX_LENGTH];
static bool vfs_slow_write;
static retro_atomic_int_t vfs_slow_on      = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_slow_entered = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_slow_release = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Once on, write opens of paths starting with vfs_watch (the file and
 * its temporaries) are counted, on any thread */
static char vfs_watch[PATH_MAX_LENGTH];
static retro_atomic_int_t vfs_watch_on = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_watch_writes = RETRO_ATOMIC_INT_INITIALIZER(0);
/* and renames onto vfs_watch itself, counted once they landed */
static retro_atomic_int_t vfs_watch_renames = RETRO_ATOMIC_INT_INITIALIZER(0);
/* While set, the rename that puts changed in vfs_watch turns
 * vfs_watch_on on */
static retro_atomic_int_t vfs_watch_armed = RETRO_ATOMIC_INT_INITIALIZER(0);
/* While vfs_busy_on, a rename of the vfs_busy_len bytes at vfs_busy_data
 * onto vfs_busy fails, on any thread, as Windows refuses one over a file
 * another program has open, and so does moving that file; the refused
 * writes are counted */
static char vfs_busy[PATH_MAX_LENGTH];
static unsigned char vfs_busy_data[SRM_SIZE];
static size_t vfs_busy_len;
static retro_atomic_int_t vfs_busy_on   = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_busy_hits = RETRO_ATOMIC_INT_INITIALIZER(0);
/* While vfs_state_on, each write open under vfs_watch records whether
 * vfs_state was on the disk: 1 there, 2 not */
static char vfs_state[PATH_MAX_LENGTH];
static retro_atomic_int_t vfs_state_on   = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_state_seen = RETRO_ATOMIC_INT_INITIALIZER(0);

static struct
{
   char bin[PATH_MAX_LENGTH];
   char expected[PATH_MAX_LENGTH];
   char candidate[PATH_MAX_LENGTH];
} discovery;

/* The expected document reports an unknown length during discovery.
 * In the race case it appears during the candidate lookup. */
static retro_atomic_int_t vfs_document_on =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t vfs_document_late =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static bool vfs_document_read_fails;

/* When the discovery copy closes its temporary, put progress at its
 * destination, or retire the discovery if no bytes are requested. */
static char vfs_publish_temp[PATH_MAX_LENGTH];
static char vfs_publish_destination[PATH_MAX_LENGTH];
static size_t vfs_publish_size;
static retro_atomic_int_t vfs_publish_arrival = RETRO_ATOMIC_INT_INITIALIZER(0);
#ifndef _WIN32
static bool discovery_fifo;
#endif

void __real_runloop_save_load_release(uint8_t bit);

void __wrap_runloop_save_load_release(uint8_t bit)
{
   if (bit == SAVE_LOAD_HOLD_DISCOVERY)
   {
      retro_atomic_store_release_int(&vfs_document_on, 0);
#ifndef _WIN32
      /* The test exercises discovery, before the ordinary SRAM load. */
      if (discovery_fifo)
      {
         struct stat st;
         check(   stat(discovery.expected, &st) == 0 && S_ISFIFO(st.st_mode),
               __LINE__, "discovery replaced the FIFO");
         filestream_delete(discovery.expected);
         discovery_fifo = false;
      }
#endif
   }
   __real_runloop_save_load_release(bit);
}

static bool vfs_under(const char *path, const char *prefix)
{
   return *prefix && !strncmp(path, prefix, strlen(prefix));
}

static void vfs_count(void)
{
#ifdef HAVE_THREADS
   if (sthread_get_current_thread_id() != vfs_main)
      return;
#endif
   vfs_calls++;
}

/* "smb://" paths are folders under the run dir's share */
static const char *vfs_local(const char *path, char *s)
{
   if (strncmp(path, "smb://", 6))
      return path;
   snprintf(s, PATH_MAX_LENGTH, "%s/share/%s", run_dir, path + 6);
   return s;
}

#ifdef HAVE_THREADS
/* The server of the "smb://" paths, for calls off the main thread:
 * gone from the next call for vfs_away_path on, until that is opened
 * for writing; or that open alone fails, another device having just
 * written the file when vfs_away_other */
enum
{
   VFS_AWAY_NO = 0,
   VFS_AWAY_NEXT,
   VFS_AWAY_NOW,
   VFS_AWAY_WRITE
};
static retro_atomic_int_t vfs_away = RETRO_ATOMIC_INT_INITIALIZER(0);
static char vfs_away_path[PATH_MAX_LENGTH];
static bool vfs_away_write_fails;
static bool vfs_away_other;

static bool vfs_is_away(const char *path, bool write)
{
   int away = retro_atomic_load_acquire_int(&vfs_away);
   if (     !away || strncmp(path, "smb://", 6)
         || sthread_get_current_thread_id() == vfs_main)
      return false;
   if (string_is_equal(path, vfs_away_path))
   {
      if (write)
      {
         retro_atomic_store_release_int(&vfs_away, VFS_AWAY_NO);
         if (vfs_away_other)
            filestream_write_file(path, "else", 4);
         return vfs_away_write_fails;
      }
      if (away == VFS_AWAY_NEXT)
         retro_atomic_store_release_int(&vfs_away, away = VFS_AWAY_NOW);
   }
   return away == VFS_AWAY_NOW;
}
#else
#define vfs_is_away(path, write) false
#endif

static struct retro_vfs_file_handle *RETRO_CALLCONV vfs_open(
      const char *path, unsigned mode, unsigned hints)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   if (vfs_is_away(path, (mode & RETRO_VFS_FILE_ACCESS_WRITE) != 0))
      return NULL;
#ifdef HAVE_THREADS
   if (     retro_atomic_load_acquire_int(&vfs_slow_on)
         && !(mode & RETRO_VFS_FILE_ACCESS_WRITE) == !vfs_slow_write
         && sthread_get_current_thread_id() != vfs_main
         && vfs_under(path, vfs_slow)
         && retro_atomic_cas_int(&vfs_slow_on, 1, 0))
   {
      unsigned i;
      retro_atomic_store_relaxed_int(&vfs_slow_entered, 1);
      for (i = 0; i < 10000
            && !retro_atomic_load_relaxed_int(&vfs_slow_release); i++)
         retro_sleep(1);
   }
#endif
   if (mode & RETRO_VFS_FILE_ACCESS_WRITE)
   {
      unsigned i;
      for (i = 0; retro_atomic_load_acquire_int(&vfs_refuse_on) && i < 3;
            i++)
         if (vfs_under(path, vfs_refuse[i]))
            return NULL;
      if (     retro_atomic_load_acquire_int(&vfs_watch_on)
            && vfs_under(path, vfs_watch))
         retro_atomic_fetch_add_int(&vfs_watch_writes, 1);
      if (     retro_atomic_load_acquire_int(&vfs_state_on)
            && vfs_under(path, vfs_watch))
         retro_atomic_store_release_int(&vfs_state_seen,
               (retro_vfs_stat_impl(vfs_state, NULL)
                & RETRO_VFS_STAT_IS_VALID) ? 1 : 2);
   }
   return retro_vfs_file_open_impl(vfs_local(path, local), mode, hints);
}

/* While set, a write of vfs_cut, a path on disk, ends half-way and
 * fails; with 2 its removal fails too */
static retro_atomic_int_t vfs_cut_on = RETRO_ATOMIC_INT_INITIALIZER(0);
static char vfs_cut[PATH_MAX_LENGTH];

static int RETRO_CALLCONV vfs_remove(const char *path)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   path = vfs_local(path, local);
   if (     retro_atomic_load_acquire_int(&vfs_cut_on) == 2
         && string_is_equal(path, vfs_cut))
      return -1;
   return retro_vfs_file_remove_impl(path);
}

static int RETRO_CALLCONV vfs_close(struct retro_vfs_file_handle *file)
{
   bool arrival =
         retro_atomic_load_acquire_int(&vfs_publish_arrival)
      && string_is_equal(retro_vfs_file_get_path_impl(file), vfs_publish_temp)
      && retro_atomic_cas_int(&vfs_publish_arrival, 1, 0);
   int ret = retro_vfs_file_close_impl(file);
   if (!ret && arrival)
   {
      if (vfs_publish_size)
         filestream_write_file(vfs_publish_destination, changed, vfs_publish_size);
      else if (!task_queue_is_threaded())
         save_find_clear();
   }
   return ret;
}

static bool file_is(const char *path, const void *data, int64_t len);

static int RETRO_CALLCONV vfs_rename(const char *old_path,
      const char *new_path)
{
   int ret;
   bool puts_b;
   char local[2][PATH_MAX_LENGTH];
   vfs_count();
   if (     retro_atomic_load_acquire_int(&vfs_busy_on)
         && string_is_equal(old_path, vfs_busy))
      return -1;
   if (     retro_atomic_load_acquire_int(&vfs_busy_on)
         && string_is_equal(new_path, vfs_busy)
         && file_is(old_path, vfs_busy_data, (int64_t)vfs_busy_len))
   {
      retro_atomic_fetch_add_int(&vfs_busy_hits, 1);
      return -1;
   }
   puts_b = retro_atomic_load_acquire_int(&vfs_watch_armed)
      && string_is_equal(new_path, vfs_watch)
      && file_is(old_path, changed, SRM_SIZE);
   ret = retro_vfs_file_rename_impl(vfs_local(old_path, local[0]),
         vfs_local(new_path, local[1]));
   if (     !ret && puts_b
         && retro_atomic_cas_int(&vfs_watch_armed, 1, 0))
      retro_atomic_store_release_int(&vfs_watch_on, 1);
   if (     !ret && retro_atomic_load_acquire_int(&vfs_watch_on)
         && string_is_equal(new_path, vfs_watch))
      retro_atomic_fetch_add_int(&vfs_watch_renames, 1);
   return ret;
}

static int RETRO_CALLCONV vfs_stat(const char *path, int32_t *size)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   if (vfs_is_away(path, false))
      return 0;
   return retro_vfs_stat_impl(vfs_local(path, local), size);
}

static int RETRO_CALLCONV vfs_stat_64(const char *path, int64_t *size)
{
   int ret;
   char local[PATH_MAX_LENGTH];
   vfs_count();
   if (vfs_is_away(path, false))
      return 0;
   ret = retro_vfs_stat_64_impl(vfs_local(path, local), size);
   if (     (ret & RETRO_VFS_STAT_IS_VALID)
         && retro_atomic_load_acquire_int(&vfs_document_on))
   {
      if (size && string_is_equal(path, discovery.expected))
         *size = 0;
      if (     string_is_equal(path, discovery.candidate)
            && retro_atomic_cas_int(&vfs_document_late, 1, 0))
         filestream_write_file(discovery.expected, changed, SRM_SIZE);
   }
   return ret;
}

static int64_t RETRO_CALLCONV vfs_size(struct retro_vfs_file_handle *file)
{
   if (     retro_atomic_load_acquire_int(&vfs_document_on)
         && string_is_equal(retro_vfs_file_get_path_impl(file),
               discovery.expected))
      return 0;
   return retro_vfs_file_size_impl(file);
}

static int RETRO_CALLCONV vfs_stat_identity(const char *path,
      struct retro_vfs_file_identity *id)
{
   char local[PATH_MAX_LENGTH];
   if (     retro_atomic_load_acquire_int(&vfs_document_on)
         && string_is_equal(path, discovery.expected))
      return -1;
   return retro_vfs_stat_identity_impl(vfs_local(path, local), id);
}

static int64_t RETRO_CALLCONV vfs_read(struct retro_vfs_file_handle *file,
      void *data, uint64_t len)
{
   if (     retro_atomic_load_acquire_int(&vfs_document_on)
         && vfs_document_read_fails
         && string_is_equal(retro_vfs_file_get_path_impl(file),
               discovery.expected))
      return -1;
   return retro_vfs_file_read_impl(file, data, len);
}

static int64_t RETRO_CALLCONV vfs_write(struct retro_vfs_file_handle *file,
      const void *data, uint64_t len)
{
   if (     retro_atomic_load_acquire_int(&vfs_cut_on)
         && string_is_equal(retro_vfs_file_get_path_impl(file), vfs_cut))
   {
      retro_vfs_file_write_impl(file, data, len / 2);
      return -1;
   }
   return retro_vfs_file_write_impl(file, data, len);
}

static int RETRO_CALLCONV vfs_mkdir(const char *dir)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   return retro_vfs_mkdir_impl(vfs_local(dir, local));
}

static int RETRO_CALLCONV vfs_get_mtime(const char *path, int64_t *mtime)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   return retro_vfs_get_mtime_impl(vfs_local(path, local), mtime);
}

static int RETRO_CALLCONV vfs_set_mtime(const char *path, int64_t mtime)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   return retro_vfs_set_mtime_impl(vfs_local(path, local), mtime);
}

static struct retro_vfs_dir_handle *RETRO_CALLCONV vfs_opendir(
      const char *dir, bool include_hidden)
{
   char local[PATH_MAX_LENGTH];
   vfs_count();
   return retro_vfs_opendir_impl(vfs_local(dir, local), include_hidden);
}

/* The counting VFS, from the calling thread on */
static void vfs_install(void)
{
   struct retro_vfs_interface_info info;
   vfs_iface.get_path        = retro_vfs_file_get_path_impl;
   vfs_iface.open            = vfs_open;
   vfs_iface.close           = vfs_close;
   vfs_iface.size            = vfs_size;
   vfs_iface.tell            = retro_vfs_file_tell_impl;
   vfs_iface.seek            = retro_vfs_file_seek_impl;
   vfs_iface.read            = vfs_read;
   vfs_iface.write           = vfs_write;
   vfs_iface.flush           = retro_vfs_file_flush_impl;
   vfs_iface.remove          = vfs_remove;
   vfs_iface.rename          = vfs_rename;
   vfs_iface.truncate        = retro_vfs_file_truncate_impl;
   vfs_iface.stat            = vfs_stat;
   vfs_iface.mkdir           = vfs_mkdir;
   vfs_iface.opendir         = vfs_opendir;
   vfs_iface.readdir         = retro_vfs_readdir_impl;
   vfs_iface.dirent_get_name = retro_vfs_dirent_get_name_impl;
   vfs_iface.dirent_is_dir   = retro_vfs_dirent_is_dir_impl;
   vfs_iface.closedir        = retro_vfs_closedir_impl;
   vfs_iface.stat_64         = vfs_stat_64;
   vfs_iface.set_readonly    = retro_vfs_set_readonly_impl;
   vfs_iface.get_mtime       = vfs_get_mtime;
   vfs_iface.set_mtime       = vfs_set_mtime;
   vfs_iface.dirent_stat     = retro_vfs_dirent_stat_impl;
   vfs_iface.stat_identity   = vfs_stat_identity;
#ifdef HAVE_THREADS
   vfs_main = sthread_get_current_thread_id();
#endif
   info.required_interface_version = 7;
   info.iface                      = &vfs_iface;
   filestream_vfs_init(&info);
   path_vfs_init(&info);
   dirent_vfs_init(&info);
}

static bool task_any(retro_task_t *task, void *data)
{
   (void)task;
   (void)data;
   return true;
}

static bool queue_empty(void)
{
   task_finder_data_t find;
   find.func     = task_any;
   find.userdata = NULL;
   return !task_queue_find(&find);
}

static void iterate_once(void)
{
   runloop_iterate();
   task_queue_check();
}

/* Main loop passes until @done: 600 at most, not counting those that
 * wait on a task (a worker runs when it is scheduled), 10 s of those */
static bool run_until(bool (*done)(void))
{
   unsigned passes = 0;
   unsigned waits  = 0;
   while (!done() && passes < 600)
   {
      iterate_once();
      if (!queue_empty() && waits < 10000)
      {
         retro_sleep(1);
         waits++;
      }
      else
         passes++;
   }
   return done();
}

static void queue_wait(void)
{
   run_until(queue_empty);
}

static bool content_running(void)
{
   return (content_get_flags() & CONTENT_ST_FLAG_IS_INITED)
      && runloop_state_get_ptr()->current_core_type != CORE_TYPE_DUMMY;
}

/* The content runs with its saves loaded */
static bool session_ready(void)
{
   uint8_t hold = runloop_state_get_ptr()->save_load_hold;
   return content_running()
      && !(hold & (SAVE_LOAD_HOLD_DISCOVERY | SAVE_LOAD_HOLD_USE_JOB))
      && hold != SAVE_LOAD_HOLD_PENDING;
}

static bool closed(void)
{
   return !content_running() && !runloop_state_get_ptr()->content_switching;
}

static void menu_on(void)
{
   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
   iterate_once();
}

/* <lane dir>/<stem>.bin loaded, as @bin; its saves loaded, its tasks
 * done, the menu up */
static void session_start(const char *stem, char *bin)
{
   content_ctx_info_t info;
   char text[128];
   path_mkdir(lane_dir);
   snprintf(text, sizeof(text), "%s.bin", stem);
   fill_pathname_join(bin, lane_dir, text, PATH_MAX_LENGTH);
   snprintf(text, sizeof(text), "game %s", stem);
   filestream_write_file(bin, text, (int64_t)strlen(text));
   memset(&info, 0, sizeof(info));
   /* A close leaves no core */
   path_set(RARCH_PATH_CORE, core_path);
   check(task_push_load_content_with_core(bin, &info, CORE_TYPE_PLAIN,
         NULL, NULL), __LINE__, "%s did not start", bin);
   run_until(session_ready);
   check(session_ready(), __LINE__, "%s did not load", bin);
   queue_wait();
   menu_on();
}

static void session_close(void)
{
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   check(closed(), __LINE__, "the content did not close");
   queue_wait();
}

/* <@folder>/<@stem>.<@ext> holding the pattern, in @s */
static void file_put(char *s, const char *folder, const char *stem,
      const char *ext)
{
   char name[128];
   path_mkdir(folder);
   snprintf(name, sizeof(name), "%s.%s", stem, ext);
   fill_pathname_join(s, folder, name, PATH_MAX_LENGTH);
   filestream_write_file(s, pattern, SRM_SIZE);
}

/* A copy of @path */
static void copy_make(const char *path, enum save_backup_reason reason)
{
   check(save_backups_copy_file_at(path, reason, true, NULL, NULL)
         == SAVE_BACKUP_MADE, __LINE__, "no %s copy of %s",
         save_backups_reason_name(reason), path);
}

/* An unsaved recovery file of @exp in <config>/recovery, in @s */
static void unsaved_put(char *s, const char *exp, const char *stem)
{
   char name[256];
   check(save_backups_place_dir(s, PATH_MAX_LENGTH, exp,
         SAVE_BACKUPS_PLACE_CONFIG, false) > 0, __LINE__,
         "no recovery folder for %s", exp);
   path_mkdir(s);
   snprintf(name, sizeof(name),
         "%s - 2026-11-03 15-00-00 - 0001-kqmz - save_e2e - unsaved.srm",
         stem);
   fill_pathname_join(s, s, name, PATH_MAX_LENGTH);
   filestream_write_file(s, pattern, SRM_SIZE);
}

/* The menu list a displaylist type builds, as the menu builds it */
static menu_rows_t *build(enum menu_displaylist_ctl_state type,
      const char *label)
{
   menu_displaylist_info_t info;
   menu_rows_t *list = (menu_rows_t*)calloc(1, sizeof(*list));
   if (!list)
      return NULL;
   menu_displaylist_info_init(&info);
   info.list  = list;
   info.label = strdup(label);
   info.path  = strdup("");
   menu_displaylist_ctl(type, &info, config_get_ptr());
   menu_displaylist_info_free(&info);
   return list;
}

/* The Quick Menu; the main thread's file calls in its build in @calls */
static menu_rows_t *quick_menu(unsigned *calls)
{
   menu_rows_t *list;
   vfs_calls = 0;
   list      = build(DISPLAYLIST_CONTENT_SETTINGS,
         msg_hash_to_str(MENU_ENUM_LABEL_CONTENT_SETTINGS));
   *calls    = vfs_calls;
   return list;
}

/* @list's row labelled @label, -1 when none */
static int row_of(const menu_rows_t *list, const char *label)
{
   size_t i;
   for (i = 0; list && i < list->size; i++)
      if (string_is_equal(list->list[i].label, label))
         return (int)i;
   return -1;
}

/* The Quick Menu lists Save Backups; its build made no file call */
static bool entry_shown(const char *lane)
{
   unsigned calls;
   menu_rows_t *list = quick_menu(&calls);
   bool shown        = row_of(list, ENTRY_LABEL) >= 0;
   check(list && list->size > 0, __LINE__, "%s: no Quick Menu", lane);
   check(calls == 0, __LINE__, "%s: %u file calls in the Quick Menu build",
         lane, calls);
   menu_rows_free(list);
   return shown;
}

/* One session per case: the entry only where there is something */
static void lane_entry_shown_when_needed(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char found[PATH_MAX_LENGTH];
   unsigned before = failures;

   /* The save alone, checked before anything writes it */
   file_put(exp, saves_dir, "shown", "srm");
   session_start("shown", bin);
   check(!entry_shown("entry_shown_when_needed"), __LINE__,
         "entry_shown_when_needed: a Save Backups row for a save alone");
   session_close();

   file_put(exp, saves_dir, "shown_copy", "srm");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   session_start("shown_copy", bin);
   check(entry_shown("entry_shown_when_needed"), __LINE__,
         "entry_shown_when_needed: no Save Backups row for a copy (count %u)",
         (unsigned)save_find_count());
   session_close();

   file_put(exp, saves_dir, "shown_unsaved", "srm");
   unsaved_put(rec, exp, "shown_unsaved");
   session_start("shown_unsaved", bin);
   check(entry_shown("entry_shown_when_needed"), __LINE__,
         "entry_shown_when_needed: no Save Backups row for a recovery file "
         "(count %u)", (unsigned)save_find_count());
   session_close();
   filestream_delete(rec);

   file_put(found, other_saves, "shown_found", "srm");
   session_start("shown_found", bin);
   check(entry_shown("entry_shown_when_needed"), __LINE__,
         "entry_shown_when_needed: no Save Backups row for a save found "
         "elsewhere (count %u)", (unsigned)save_find_count());
   session_close();

   printf("[%s] entry_shown_when_needed\n",
         failures == before ? "ok" : "FAIL");
}

/* A copy made while the content runs: the entry within 60 frames */
static void lane_entry_after_copy(void)
{
   unsigned i;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   bool shown      = false;
   unsigned before = failures;

   file_put(exp, saves_dir, "after", "srm");
   session_start("after", bin);
   check(!entry_shown("entry_after_copy"), __LINE__,
         "entry_after_copy: a Save Backups row before the copy");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   for (i = 0; i < 60 && !(shown = entry_shown("entry_after_copy")); i++)
   {
      iterate_once();
      queue_wait();
   }
   check(shown, __LINE__, "entry_after_copy: no Save Backups row after %u "
         "frames", i);
   session_close();
   printf("[%s] entry_after_copy\n", failures == before ? "ok" : "FAIL");
}

/* Save Backups' list */
static menu_rows_t *backups_list(void)
{
   return build(DISPLAYLIST_SAVE_BACKUPS, "deferred_save_backups_list");
}

/* Row @i's sublabel, as the menu asks for it, in @s */
static void sublabel_of(menu_rows_t *list, size_t i, char *s, size_t len)
{
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[i].actiondata;
   s[0] = '\0';
   if (cbs && cbs->action_sublabel)
      cbs->action_sublabel(list, list->list[i].type, (unsigned)i,
            list->list[i].label, list->list[i].path, s, len);
}

/* Row @i is the section header @text, with no sublabel */
static void check_header(menu_rows_t *list, size_t i, enum msg_hash_enums text)
{
   char sub[1024];
   sublabel_of(list, i, sub, sizeof(sub));
   check(   string_is_equal(list->list[i].path, msg_hash_to_str(text))
         && list->list[i].type == MENU_INFO_MESSAGE && !*sub,
         __LINE__, "sections_and_rows: row %u is \"%s\", type %u, "
         "sublabel \"%s\"; want the header \"%s\"", (unsigned)i,
         list->list[i].path, list->list[i].type, sub, msg_hash_to_str(text));
}

/* The first @n chars of @a and @b name one path: a listing joins with
 * '/' on Windows too (dir_list) */
static bool same_path_n(const char *a, const char *b, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
#ifdef _WIN32
      bool slash_a = a[i] == '/' || a[i] == '\\';
      bool slash_b = b[i] == '/' || b[i] == '\\';
#else
      bool slash_a = a[i] == '/';
      bool slash_b = b[i] == '/';
#endif
      if (slash_a != slash_b || (!slash_a && a[i] != b[i]))
         return false;
      if (!a[i])
         break;
   }
   return true;
}

/* Row @i names @path in its label slot and on the sublabel's first
 * line, @line2 on its second unless NULL; its shown label ends with
 * @end */
static void check_row(menu_rows_t *list, size_t i, const char *path,
      const char *line2, const char *end)
{
   char sub[1024];
   const char *shown = list->list[i].path;
   size_t len        = strlen(path);
   size_t end_len    = strlen(end);
   sublabel_of(list, i, sub, sizeof(sub));
   check(   list->list[i].label && strlen(list->list[i].label) == len
         && same_path_n(list->list[i].label, path, len)
         && same_path_n(sub, path, len) && sub[len] == '\n'
         && (!line2 || string_is_equal(sub + len + 1, line2))
         && strlen(shown) >= end_len
         && string_is_equal(shown + strlen(shown) - end_len, end),
         __LINE__, "sections_and_rows: row %u \"%s\" (%s), sublabel "
         "\"%s\"; want %s%s%s, ending \"%s\"", (unsigned)i, shown,
         list->list[i].label, sub, path, line2 ? "\\n" : "",
         line2 ? line2 : "", end);
}

/* A candidate and a state found elsewhere, two copies and a recovery
 * file: three sections in order, Start Fresh after the found rows;
 * with copies alone, one */
static void lane_sections_and_rows(void)
{
   size_t i;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char cand[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char sub[1024];
   char size[32];
   menu_rows_t *list;
   unsigned before = failures;

   /* Two seconds apart: a copy's name has its time in seconds */
   file_put(exp, saves_dir, "rows", "srm");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   retro_sleep(2000);
   filestream_write_file(exp, changed, SRM_SIZE);
   copy_make(exp, SAVE_BACKUP_REPLACED);
   filestream_delete(exp);
   file_put(cand, other_saves, "rows", "srm");
   file_put(state, other_states, "rows", "state");
   unsaved_put(rec, exp, "rows");
   session_start("rows", bin);
   list = backups_list();
   check(list && list->size == 10, __LINE__,
         "sections_and_rows: %u rows, want 10",
         list ? (unsigned)list->size : 0);
   if (list && list->size == 10)
   {
      const struct save_listed_list *l = save_find_listed();
      check_header(list, 0, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_FOUND);
      check_row(list, 1, cand, NULL, "Other Core");
      check(string_is_equal(list->list[1].path, "Other Core")
            && list->list[1].type == MENU_SETTING_ITEM_SAVE_BACKUP,
            __LINE__, "sections_and_rows: the candidate shown as \"%s\", "
            "type %u", list->list[1].path, list->list[1].type);
      sublabel_of(list, 1, sub, sizeof(sub));
      snprintf(size, sizeof(size), "%u B", (unsigned)SRM_SIZE);
      check(strstr(strchr(sub, '\n') ? strchr(sub, '\n') : "", size) != NULL,
            __LINE__, "sections_and_rows: no size in \"%s\"", sub);
      check_row(list, 2, state, NULL, "Other Core");
      check(list->list[2].type == 0, __LINE__,
            "sections_and_rows: the state row has type %u",
            list->list[2].type);
      sublabel_of(list, 3, sub, sizeof(sub));
      check(   string_is_equal(list->list[3].label, START_FRESH_LABEL)
            && string_is_equal(list->list[3].path, "Start Fresh")
            && string_is_equal(sub, "Don't offer these saves again."),
            __LINE__, "sections_and_rows: row 3 is \"%s\" (%s), sublabel "
            "\"%s\"; want Start Fresh", list->list[3].path,
            list->list[3].label, sub);
      check(   string_is_equal(list->list[4].label, SEARCH_LABEL)
            && string_is_equal(list->list[4].path,
               "Search Another Folder..."),
            __LINE__, "sections_and_rows: row 4 is \"%s\" (%s); want the "
            "Search row", list->list[4].path, list->list[4].label);
      check_header(list, 5, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_BACKUPS);
      check(l && l->num_backups == 2, __LINE__,
            "sections_and_rows: %u backups listed",
            l ? (unsigned)l->num_backups : 0);
      if (l && l->num_backups == 2)
      {
         /* A backup's or a recovery file's sublabel: its path, size and
          * core */
         check_row(list, 6, l->rows[0].path, "8192 B, save_e2e",
               " - replaced");
         check_row(list, 7, l->rows[1].path, "8192 B, save_e2e",
               " - core-changed");
      }
      check_header(list, 8, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_UNSAVED);
      check_row(list, 9, rec, "8192 B, save_e2e", "");
      for (i = 0; i < list->size; i++)
         check(   !strchr(list->list[i].path, '/')
               && !strchr(list->list[i].path, '\\'), __LINE__,
               "sections_and_rows: row %u shows a path: %s", (unsigned)i,
               list->list[i].path);
   }
   menu_rows_free(list);
   session_close();
   filestream_delete(rec);

   /* Copies alone: no Found Elsewhere */
   file_put(exp, saves_dir, "copies", "srm");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   session_start("copies", bin);
   list = backups_list();
   check(list && list->size == 2, __LINE__,
         "sections_and_rows: copies alone: %u rows, want 2",
         list ? (unsigned)list->size : 0);
   if (list && list->size == 2)
      check_header(list, 0, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_BACKUPS);
   /* Nothing missing at the load: nothing to search for */
   check(row_of(list, SEARCH_LABEL) < 0, __LINE__,
         "sections_and_rows: copies alone: a Search row with nothing "
         "missing");
   menu_rows_free(list);
   session_close();

   printf("[%s] sections_and_rows\n", failures == before ? "ok" : "FAIL");
}

/* Recovery files of two saves of one name, by two cores, in the one
 * recovery folder: each Unsaved row names its core */
static void lane_unsaved_rows_name_core(void)
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char mine[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   menu_rows_t *list;
   unsigned before = failures;

   file_put(exp, saves_dir, "two_cores", "srm");
   unsaved_put(mine, exp, "two_cores");
   fill_pathname_basedir(other, mine, sizeof(other));
   fill_pathname_join(other, other, "two_cores - 2026-11-03 15-00-01 - "
         "0002-kqmz - Other Core - unsaved.srm", sizeof(other));
   filestream_write_file(other, pattern, SRM_SIZE);
   session_start("two_cores", bin);
   list = backups_list();
   check(list && list->size == 3, __LINE__,
         "unsaved_rows_name_core: %u rows, want 3",
         list ? (unsigned)list->size : 0);
   if (list && list->size == 3)
   {
      check_header(list, 0, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_UNSAVED);
      check_row(list, 1, other, "8192 B, Other Core", "");
      check_row(list, 2, mine, "8192 B, save_e2e", "");
   }
   menu_rows_free(list);
   session_close();
   filestream_delete(mine);
   filestream_delete(other);
   printf("[%s] unsaved_rows_name_core\n",
         failures == before ? "ok" : "FAIL");
}

/* The menu shows Save Backups' list, built */
static bool list_open(void)
{
   const char *label            = NULL;
   struct menu_state *menu_st   = menu_state_get_ptr();
   menu_rows_t *selection       = MENU_LIST_GET_SELECTION(
         menu_st->entries.list, 0);
   menu_file_list_cbs_t *cbs    = selection && selection->size
      ? (menu_file_list_cbs_t*)selection->list[0].actiondata : NULL;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return string_is_equal(label, "deferred_save_backups_list")
      && cbs && cbs->enum_idx == MENU_ENUM_LABEL_SAVE_BACKUP_ENTRY;
}

/* Left on the Quick Menu entry scrolls. Opened from it, its last row
 * selected: a refresh that changes nothing keeps the selection, and
 * deleting the newest copy takes a row away within 60 frames and puts
 * the selection on the new last row. */
static void lane_list_shrinks_while_open(void)
{
   int at;
   unsigned i, calls;
   size_t size = 0;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char newest[PATH_MAX_LENGTH];
   menu_file_list_cbs_t cbs;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *quick;
   menu_rows_t *selection;
   const struct save_listed_list *l;
   const struct save_listed *rows;
   unsigned before = failures;

   file_put(exp, saves_dir, "shrink", "srm");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   retro_sleep(2000);
   filestream_write_file(exp, changed, SRM_SIZE);
   copy_make(exp, SAVE_BACKUP_REPLACED);
   session_start("shrink", bin);
   quick = quick_menu(&calls);
   at    = row_of(quick, ENTRY_LABEL);
   check(at >= 0, __LINE__, "list_shrinks_while_open: no Save Backups row");
   if (at >= 0)
   {
      const char *label = quick->list[at].label;
      memset(&cbs, 0, sizeof(cbs));
      /* The Quick Menu is no main menu, playlist or core list */
      menu_cbs_init_bind_left(&cbs, quick->list[at].type,
            MENU_CBS_PARENT_OTHER, MENU_CBS_NAV_DEFAULT);
      menu_st->selection_ptr = 1;
      if (cbs.action_left)
         cbs.action_left(quick->list[at].type, label, false);
      check(menu_st->selection_ptr == 0, __LINE__,
            "list_shrinks_while_open: Left on the entry left the "
            "selection on %u", (unsigned)menu_st->selection_ptr);
      memset(&cbs, 0, sizeof(cbs));
      menu_cbs_init_bind_ok(&cbs, quick->list[at].path, label,
            quick->list[at].type, (size_t)at, "", 0);
      check(cbs.action_ok != NULL, __LINE__,
            "list_shrinks_while_open: the entry has no OK");
      if (cbs.action_ok)
         cbs.action_ok(quick->list[at].path, label, quick->list[at].type,
               (size_t)at, 0);
      run_until(list_open);
      check(list_open(), __LINE__, "list_shrinks_while_open: not opened");
   }
   menu_rows_free(quick);
   selection = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   l         = save_find_listed();
   if (list_open() && l && l->num_backups == 2)
   {
      size                   = selection->size;
      menu_st->selection_ptr = size - 1;
      /* Listed again, the same rows */
      rows                   = l->rows;
      save_backups_changed();
      for (i = 0; i < 60 && l->rows == rows; i++)
      {
         iterate_once();
         queue_wait();
      }
      for (i = 0; i < 5; i++)
         iterate_once();
      selection = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      check(   l->rows != rows && selection->size == size
            && menu_st->selection_ptr == size - 1, __LINE__,
            "list_shrinks_while_open: listed again: %u rows (want %u), "
            "selection %u (want %u)", (unsigned)selection->size,
            (unsigned)size, (unsigned)menu_st->selection_ptr,
            (unsigned)size - 1);
      strlcpy(newest, l->rows[0].path, sizeof(newest));
      check(filestream_delete(newest) == 0, __LINE__,
            "list_shrinks_while_open: %s not deleted", newest);
      save_backups_changed();
      for (i = 0; i < 60 && selection->size == size; i++)
      {
         iterate_once();
         queue_wait();
         selection = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      }
      check(   selection->size == size - 1
            && menu_st->selection_ptr == size - 2, __LINE__,
            "list_shrinks_while_open: %u rows after %u frames (want %u), "
            "selection %u (want %u)", (unsigned)selection->size, i,
            (unsigned)size - 1, (unsigned)menu_st->selection_ptr,
            (unsigned)size - 2);
   }
   else
      check(false, __LINE__, "list_shrinks_while_open: %u backups listed",
            l ? (unsigned)l->num_backups : 0);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   printf("[%s] list_shrinks_while_open\n",
         failures == before ? "ok" : "FAIL");
}

#ifdef HAVE_CLOUDSYNC
/* With cloud sync on: no Resolve Kept Files row at a count of 0; at 20
 * the row, valued "20", whose OK with confirms off still asks */
static void lane_apply_held_deletions(void)
{
   int at;
   unsigned w;
   char value[64];
   char path[64];
   menu_rows_t *list;
   menu_file_list_cbs_t *cbs  = NULL;
   unsigned before            = failures;
   settings_t *settings       = config_get_ptr();
   bool enable                = settings->bools.cloud_sync_enable;
   bool confirm               = settings->bools.menu_show_confirm;
   struct menu_state *menu_st = menu_state_get_ptr();
   const char *label          = msg_hash_to_str(
         MENU_ENUM_LABEL_CLOUD_SYNC_DELETE_MISSING);
   const char *list_label     = msg_hash_to_str(
         MENU_ENUM_LABEL_DEFERRED_CLOUD_SYNC_SETTINGS_LIST);

   settings->bools.cloud_sync_enable = true;
   held_set   = true;
   held_value = 0;
   list       = build(DISPLAYLIST_CLOUD_SYNC_SETTINGS_LIST, list_label);
   check(list && list->size > 0 && row_of(list, label) < 0, __LINE__,
         "apply_held_deletions: at 0 the row is %s",
         row_of(list, label) < 0 ? "missing, as is the list" : "there");
   menu_rows_free(list);

   held_value = 20;
   list       = build(DISPLAYLIST_CLOUD_SYNC_SETTINGS_LIST, list_label);
   at         = row_of(list, label);
   check(at >= 0, __LINE__, "apply_held_deletions: at 20 no row");
   if (at >= 0)
      cbs = (menu_file_list_cbs_t*)list->list[at].actiondata;
   value[0] = '\0';
   if (cbs && cbs->action_get_value)
      cbs->action_get_value(list, &w, list->list[at].type, (unsigned)at,
            label, value, sizeof(value), list->list[at].path, path,
            sizeof(path));
   check(string_is_equal(value, "20"), __LINE__,
         "apply_held_deletions: the value is \"%s\"", value);
   settings->bools.menu_show_confirm = false;
   if (cbs && cbs->action_ok)
      cbs->action_ok(list->list[at].path, label, list->list[at].type,
            (size_t)at, list->list[at].entry_idx);
   settings->bools.menu_show_confirm = confirm;
   check(   menu_st->dialog_st.confirm_cmd
               == CMD_EVENT_CLOUD_SYNC_DELETE_MISSING
         && !task_cloud_sync_in_progress(), __LINE__,
         "apply_held_deletions: confirm_cmd %u, sync %s",
         (unsigned)menu_st->dialog_st.confirm_cmd,
         task_cloud_sync_in_progress() ? "pushed" : "not pushed");
   menu_dialog_confirm_clear(menu_st);
   menu_rows_free(list);
   held_set                          = false;
   settings->bools.cloud_sync_enable = enable;
   printf("[%s] apply_held_deletions\n", failures == before ? "ok" : "FAIL");
}
#endif

/* Use This Save's lanes */
static struct
{
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];    /* E: the pattern, A */
   char chosen[PATH_MAX_LENGTH]; /* C: a copy of E holding changed, B */
   char state[PATH_MAX_LENGTH];  /* the session's .state.auto */
   char calls[PATH_MAX_LENGTH];  /* SAVE_E2E_CALLS */
   unsigned loads;               /* the core's calls before the command */
   unsigned unserializes;
   unsigned frames;              /* core_frames at the command */
   unsigned frames_seen;         /* and at the last pass before the unload */
} use;
/* Names and sizes in the folders a lane refuses writes in */
static char use_sigs[2][3][4096];

/* @path holds the @len bytes at @data */
static bool file_is(const char *path, const void *data, int64_t len)
{
   int64_t got = 0;
   void *buf   = NULL;
   bool same;
   if (!filestream_read_file(path, &buf, &got))
      return false;
   same = got == len && !memcmp(buf, data, (size_t)len);
   free(buf);
   return same;
}

static bool file_holds(const char *path, const unsigned char *want)
{
   return file_is(path, want, SRM_SIZE);
}

/* @path has the @len bytes at @want somewhere in it */
static bool file_has(const char *path, const void *want, int64_t len)
{
   int64_t i;
   int64_t got = 0;
   void *buf   = NULL;
   bool found  = false;
   if (!filestream_read_file(path, &buf, &got))
      return false;
   for (i = 0; !found && i + len <= got; i++)
      found = !memcmp((const unsigned char*)buf + i, want, (size_t)len);
   free(buf);
   return found;
}

/* Lines @what in the core's calls file */
static unsigned calls_of(const char *what)
{
   unsigned n  = 0;
   int64_t len = 0;
   void *buf   = NULL;
   char *line, *next;
   if (!filestream_read_file(use.calls, &buf, &len))
      return 0;
   for (line = (char*)buf; line && *line; line = next)
   {
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      if (string_is_equal(line, what))
         n++;
   }
   free(buf);
   return n;
}

/* @exp's copies for @reason in its copy folder; those holding @want
 * into *@holding */
static unsigned copies_of(const char *exp, const char *reason,
      const unsigned char *want, unsigned *holding)
{
   char dir[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char head[256];
   char tail[64];
   unsigned n = 0;
   struct RDIR *d;
   *holding = 0;
   fill_pathname_base(head, exp, sizeof(head));
   path_remove_extension(head);
   strlcat(head, " - ", sizeof(head));
   snprintf(tail, sizeof(tail), " - %s.%s", reason, path_get_extension(exp));
   if (     !save_backups_place_dir(dir, sizeof(dir), exp,
               SAVE_BACKUPS_PLACE_COPIES, true)
         || !(d = retro_opendir(dir)))
      return 0;
   while (retro_readdir(d))
   {
      const char *name = retro_dirent_get_name(d);
      size_t len       = strlen(name);
      if (     strncmp(name, head, strlen(head)) || len < strlen(tail)
            || !string_is_equal(name + len - strlen(tail), tail))
         continue;
      n++;
      fill_pathname_join(file, dir, name, sizeof(file));
      if (file_holds(file, want))
         (*holding)++;
   }
   retro_closedir(d);
   return n;
}

/* Names and sizes of the files in @dir */
static void folder_sig(const char *dir, char *s, size_t len)
{
   char file[PATH_MAX_LENGTH];
   char item[512];
   struct RDIR *d = *dir ? retro_opendir(dir) : NULL;
   s[0]           = '\0';
   if (!d)
      return;
   while (retro_readdir(d))
   {
      const char *name = retro_dirent_get_name(d);
      fill_pathname_join(file, dir, name, sizeof(file));
      snprintf(item, sizeof(item), "%s:%d;", name, (int)path_get_size(file));
      strlcat(s, item, len);
   }
   retro_closedir(d);
}

/* The job's next open of @path (or a temporary of it), for writing with
 * @write, waits for vfs_slow_release */
static void vfs_slow_arm(const char *path, bool write)
{
   strlcpy(vfs_slow, path, sizeof(vfs_slow));
   vfs_slow_write = write;
   retro_atomic_store_relaxed_int(&vfs_slow_entered, 0);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 0);
   retro_atomic_store_release_int(&vfs_slow_on, 1);
}

/* A load waits for a Use This Save job */
static bool load_waits(void)
{
   return (runloop_state_get_ptr()->save_load_hold
         & SAVE_LOAD_HOLD_USE_JOB) != 0;
}

/* The job reached the armed open; true at once without a task thread */
static bool vfs_slow_wait(void)
{
   unsigned i;
   if (!task_queue_is_threaded())
      return true;
   for (i = 0; i < 2000
         && !retro_atomic_load_relaxed_int(&vfs_slow_entered); i++)
      retro_sleep(1);
   return retro_atomic_load_relaxed_int(&vfs_slow_entered) != 0;
}

/* Write opens refused under @a, @b and @c ("" for none) from here */
static void vfs_refuse_set(const char *a, const char *b, const char *c)
{
   strlcpy(vfs_refuse[0], a, sizeof(vfs_refuse[0]));
   strlcpy(vfs_refuse[1], b, sizeof(vfs_refuse[1]));
   strlcpy(vfs_refuse[2], c, sizeof(vfs_refuse[2]));
   retro_atomic_store_release_int(&vfs_refuse_on, 1);
}

/* Renames of the @len bytes at @data onto @path refused from here */
static void vfs_busy_set(const char *path, const void *data, size_t len)
{
   strlcpy(vfs_busy, path, sizeof(vfs_busy));
   memcpy(vfs_busy_data, data, len);
   vfs_busy_len = len;
   retro_atomic_store_release_int(&vfs_busy_hits, 0);
   retro_atomic_store_release_int(&vfs_busy_on, 1);
}

/* The core runs frames with the menu off */
static void menu_off(void)
{
   if (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
      command_event(CMD_EVENT_MENU_TOGGLE, NULL);
}

/* The task queue threaded or not from here, through the setting each
 * load applies; what the setting was */
static bool tasks_threaded(bool on)
{
   settings_t *settings = config_get_ptr();
   bool was             = settings->bools.threaded_data_runloop_enable;
   queue_wait();
   settings->bools.threaded_data_runloop_enable = on;
   retroarch_task_queue_configure();
   task_queue_check();
   return was;
}

static void use_command(void)
{
   use.frames      = runloop_state_get_ptr()->core_frames;
   use.frames_seen = use.frames;
   command_event(CMD_EVENT_SAVE_USE, NULL);
}

/* E holding A, its copy C for @reason holding B made before the load,
 * a .state.auto from a first session; then the session, the auto-load
 * on, the core's calls counted and @every (SAVE_E2E_TOUCH_EVERY) */
static void use_start(const char *stem, enum save_backup_reason reason,
      const char *every)
{
   size_t i;
   settings_t *settings             = config_get_ptr();
   const struct save_listed_list *l = NULL;
   use.chosen[0]                    = '\0';
   file_put(use.exp, saves_dir, stem, "srm");
   filestream_write_file(use.exp, changed, SRM_SIZE);
   copy_make(use.exp, reason);
   filestream_write_file(use.exp, pattern, SRM_SIZE);
   settings->bools.savestate_auto_save = true;
   settings->bools.savestate_auto_load = false;
   session_start(stem, use.bin);
   session_close();
   settings->bools.savestate_auto_load = true;
   fill_pathname_join(use.calls, lane_dir, "calls", sizeof(use.calls));
   env_set("SAVE_E2E_CALLS", use.calls);
   if (every)
      env_set("SAVE_E2E_TOUCH_EVERY", every);
   session_start(stem, use.bin);
   strlcpy(use.state, runloop_state_get_ptr()->name.savestate,
         sizeof(use.state));
   strlcat(use.state, ".auto", sizeof(use.state));
   l = save_find_listed();
   for (i = 0; l && i < l->num && !*use.chosen; i++)
      if (     l->rows[i].kind == SAVE_LISTED_BACKUP
            && l->rows[i].reason == (int)reason
            && file_holds(l->rows[i].path, changed))
         strlcpy(use.chosen, l->rows[i].path, sizeof(use.chosen));
   use.loads        = calls_of("load");
   use.unserializes = calls_of("unserialize");
   check(*use.chosen != '\0', __LINE__, "%s: no %s copy listed", stem,
         save_backups_reason_name(reason));
   /* A core touching save RAM each frame has it written at the menu */
   check(   (every || file_holds(use.exp, pattern)) && path_is_valid(use.state)
         && use.loads == 1 && use.unserializes == 1, __LINE__,
         "%s: setup: E %s, %s %s, %u loads, %u state loads", stem,
         file_holds(use.exp, pattern) ? "holds A" : "changed", use.state,
         path_is_valid(use.state) ? "made" : "missing", use.loads,
         use.unserializes);
   strlcpy(vfs_watch, use.exp, sizeof(vfs_watch));
   strlcpy(vfs_state, use.state, sizeof(vfs_state));
   retro_atomic_store_release_int(&vfs_state_seen, 0);
   retro_atomic_store_release_int(&vfs_watch_on, 0);
   retro_atomic_store_release_int(&vfs_watch_writes, 0);
   retro_atomic_store_release_int(&vfs_watch_armed, 1);
   use_failed = 0;
}

static void use_end(void)
{
   settings_t *settings = config_get_ptr();
   retro_atomic_store_release_int(&vfs_refuse_on, 0);
   retro_atomic_store_release_int(&vfs_slow_on, 0);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   retro_atomic_store_release_int(&vfs_watch_armed, 0);
   retro_atomic_store_release_int(&vfs_watch_on, 0);
   retro_atomic_store_release_int(&vfs_busy_on, 0);
   retro_atomic_store_release_int(&vfs_state_on, 0);
   if (content_running())
      session_close();
   env_set("SAVE_E2E_CALLS", "");
   env_set("SAVE_E2E_TOUCH_EVERY", "");
   settings->bools.savestate_auto_save = false;
   settings->bools.savestate_auto_load = false;
   command_event(CMD_EVENT_SAVE_BACKUP_RETENTION_APPLY, NULL);
}

/* Passes until the core loaded @loads times in all or a Use This Save
 * failed: 600 at most, not counting those that wait on a task or on
 * the hold (10 s of those); core frames counted until the unload. E is
 * never opened here: Windows refuses a rename over an open file */
static void use_run(unsigned loads)
{
   unsigned passes             = 0;
   unsigned waits              = 0;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   while (calls_of("load") < loads && !use_failed && passes < 600)
   {
      /* Only a task callback unloads */
      bool unloaded = calls_of("unload") > 0;
      runloop_iterate();
      if (!unloaded)
         use.frames_seen = runloop_st->core_frames;
      task_queue_check();
      /* Held, the job may wait for an autosave writer's interval */
      if (     (   !queue_empty()
                || (runloop_st->save_load_hold & SAVE_LOAD_HOLD_REPLACED))
            && waits < 10000)
      {
         retro_sleep(1);
         waits++;
      }
      else
         passes++;
   }
   if (calls_of("load") >= loads)
   {
      run_until(session_ready);
      queue_wait();
   }
}

/* E holds B; one more replaced copy, holding @was; the core unloaded
 * once and loaded again, no reset, no state load in the reload; no
 * write open of E once it held B */
static void use_done_check(const char *lane, unsigned copies_before,
      const unsigned char *was)
{
   unsigned holding;
   unsigned copies = copies_of(use.exp, "replaced", was, &holding);
   check(file_holds(use.exp, changed), __LINE__, "%s: E does not hold B",
         lane);
   check(copies == copies_before + 1 && holding == 1, __LINE__,
         "%s: %u replaced copies (%u before), %u holding the old save",
         lane, copies, copies_before, holding);
   check(   calls_of("load") == use.loads + 1 && calls_of("unload") == 1
         && calls_of("reset") == 0
         && calls_of("unserialize") == use.unserializes, __LINE__,
         "%s: load %u, unload %u, reset %u, unserialize %u (%u before)",
         lane, calls_of("load"), calls_of("unload"), calls_of("reset"),
         calls_of("unserialize"), use.unserializes);
   check(use.frames_seen == use.frames, __LINE__,
         "%s: %u core frames ran between the command and the unload", lane,
         use.frames_seen - use.frames);
   check(   retro_atomic_load_acquire_int(&vfs_watch_on)
         && !retro_atomic_load_acquire_int(&vfs_watch_writes), __LINE__,
         "%s: E written %d times once it held B (watched: %d)", lane,
         retro_atomic_load_acquire_int(&vfs_watch_writes),
         retro_atomic_load_acquire_int(&vfs_watch_on));
}

/* A Use This Save refused or failed: one notice, E as it was (the @len
 * bytes at @want; NULL: missing), nothing unloaded, no hold, and with
 * the menu off the core runs again */
static void use_failed_check(const char *lane, const void *want,
      int64_t len)
{
   unsigned i, frames;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   queue_wait();
   menu_off();
   frames = runloop_st->core_frames;
   for (i = 0; i < 30; i++)
      iterate_once();
   check(use_failed == 1, __LINE__, "%s: %u Use This Save notices", lane,
         use_failed);
   check(want ? file_is(use.exp, want, len) : !path_is_valid(use.exp),
         __LINE__, "%s: E changed", lane);
   check(calls_of("load") == use.loads && calls_of("unload") == 0,
         __LINE__, "%s: load %u, unload %u", lane, calls_of("load"),
         calls_of("unload"));
   check(!runloop_state_get_ptr()->save_load_hold, __LINE__,
         "%s: hold %u", lane, runloop_state_get_ptr()->save_load_hold);
   check(runloop_st->core_frames > frames, __LINE__,
         "%s: no core frame ran after it", lane);
}

/* Save Backups opened from the Quick Menu, its row @path selected and
 * OK on it as the menu bound it; false when the row is not listed */
static bool row_ok(const char *lane, const char *path)
{
   int at;
   unsigned calls;
   menu_file_list_cbs_t cbs;
   menu_file_list_cbs_t *row;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *quick         = quick_menu(&calls);
   menu_rows_t *list;
   if ((at = row_of(quick, ENTRY_LABEL)) >= 0)
   {
      const char *label = quick->list[at].label;
      memset(&cbs, 0, sizeof(cbs));
      menu_cbs_init_bind_ok(&cbs, quick->list[at].path, label,
            quick->list[at].type, (size_t)at, "", 0);
      if (cbs.action_ok)
         cbs.action_ok(quick->list[at].path, label, quick->list[at].type,
               (size_t)at, 0);
      run_until(list_open);
   }
   menu_rows_free(quick);
   list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
   at   = list_open() ? row_of(list, path) : -1;
   check(at >= 0, __LINE__, "%s: no row for %s", lane, path);
   if (at < 0)
      return false;
   menu_st->selection_ptr = (size_t)at;
   row = (menu_file_list_cbs_t*)list->list[at].actiondata;
   /* The OK may run the command */
   use.frames      = runloop_state_get_ptr()->core_frames;
   use.frames_seen = use.frames;
   if (row && row->action_ok)
      row->action_ok(list->list[at].path, path, list->list[at].type,
            (size_t)at, list->list[at].entry_idx);
   return true;
}

/* @state's "replaced" copies in its backups folder; those holding the
 * @len bytes at @want (@within: somewhere in them) into *@holding */
static unsigned state_copies(const char *state, const void *want,
      int64_t len, bool within, unsigned *holding)
{
   size_t i;
   char dir[PATH_MAX_LENGTH];
   struct save_backup_name name;
   struct dir_listing *l = NULL;
   unsigned n            = 0;
   *holding              = 0;
   if (     save_backups_place_dir(dir, sizeof(dir), state,
               SAVE_BACKUPS_PLACE_COPIES, true)
         && (l = dir_paths_new(dir, NULL, false, true, false, false)))
      for (i = 0; i < l->size; i++)
      {
         const char *base = path_basename(l->entries[i].name);
         if (     !string_ends_with(base, ".state.auto")
               || !save_backups_parse(base, &name)
               || name.reason != SAVE_BACKUP_REPLACED
               || !save_backups_copy_of(base, state))
            continue;
         n++;
         if (     want
               && (within ? file_has(l->entries[i].name, want, len)
                  : file_is(l->entries[i].name, want, len)))
            (*holding)++;
      }
   dir_listing_free(l);
   return n;
}

/* Use This Save from C's row: it asks first and nothing runs while it
 * asks (a listing refresh meanwhile); confirmed, it runs. The old
 * .state.auto is in its backups, as it was, and gone from its slot
 * before the chosen save was written; not a Save Backups row */
static void lane_use_this_save(void)
{
   size_t k;
   unsigned i, n, copies, holding, kept;
   const struct save_listed_list *l = NULL;
   int64_t len                = 0;
   void *state                = NULL;
   unsigned before            = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   use_start("use", SAVE_BACKUP_CORE_CHANGED, NULL);
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   filestream_read_file(use.state, &state, &len);
   retro_atomic_store_release_int(&vfs_state_on, 1);
   row_ok("use_this_save", use.chosen);
   if (menu_st->dialog_st.confirm_cmd == CMD_EVENT_SAVE_USE)
   {
      save_backups_changed();
      for (i = 0; i < 30; i++)
         iterate_once();
      queue_wait();
      check(file_holds(use.exp, pattern) && calls_of("load") == use.loads,
            __LINE__, "use_this_save: ran while it asked: E %s, load %u",
            file_holds(use.exp, pattern) ? "holds A" : "changed",
            calls_of("load"));
      use.frames      = runloop_state_get_ptr()->core_frames;
      use.frames_seen = use.frames;
      menu_dialog_confirm(menu_st);
      use_run(use.loads + 1);
      use_done_check("use_this_save", copies, pattern);
      n = state_copies(use.state, state, len, false, &kept);
      check(state && !path_is_valid(use.state) && n == 1 && kept == 1,
            __LINE__, "use_this_save: .state.auto %s, %u replaced copies "
            "of it, %u hold it", path_is_valid(use.state) ? "still there"
            : "gone", n, kept);
      check(retro_atomic_load_acquire_int(&vfs_state_seen) == 2, __LINE__,
            "use_this_save: the old .state.auto was there when E was "
            "written (%d)", retro_atomic_load_acquire_int(&vfs_state_seen));
      l = save_find_listed();
      for (k = 0; l && k < l->num; k++)
         check(!string_ends_with(l->rows[k].path, ".state.auto"), __LINE__,
               "use_this_save: %s listed", l->rows[k].path);
      check(!use_failed, __LINE__, "use_this_save: %u notices", use_failed);
   }
   else
      check(false, __LINE__, "use_this_save: no confirm dialog");
   free(state);
   menu_entries_flush_stack(NULL, 0);
   use_end();
   printf("[%s] use_this_save\n", failures == before ? "ok" : "FAIL");
}

#ifndef _WIN32
static void use_dangling_link(const char *stem, bool pending)
{
   static char original[PATH_MAX_LENGTH];
   static char missing[PATH_MAX_LENGTH];
   void *state = NULL;
   int64_t state_len = 0;
   unsigned holding;
   settings_t *settings = config_get_ptr();
   int slot = settings->ints.state_slot;

   use_start(stem, SAVE_BACKUP_CORE_CHANGED, NULL);
   fill_pathname_join(original, lane_dir, "original", sizeof(original));
   fill_pathname_join(missing, lane_dir, "missing", sizeof(missing));
   if (filestream_rename(use.exp, original) != 0 || symlink(missing, use.exp))
   {
      check(false, __LINE__, "%s: could not make dangling link", stem);
      use_end();
      return;
   }
   check(filestream_read_file(use.state, &state, &state_len), __LINE__,
         "%s: no old Auto state", stem);
   if (pending)
   {
      settings->ints.state_slot = -1;
      command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL);
      check(content_ram_state_pending(), __LINE__, "%s: no RAM state", stem);
   }
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_failed_check(stem, NULL, 0);
   check(   retro_vfs_path_is_link_impl(use.exp) && !path_is_valid(missing)
         && file_holds(original, pattern) && file_holds(use.chosen, changed),
         __LINE__, "%s: the link, target, original or chosen save changed", stem);
   check(state && file_is(use.state, state, state_len), __LINE__,
         "%s: the old Auto state changed", stem);
   check(!pending || content_ram_state_pending(), __LINE__,
         "%s: the pending state was flushed", stem);
   check(!copies_of(use.exp, "replaced", pattern, &holding), __LINE__,
         "%s: a replaced backup was made", stem);
   free(state);
   filestream_delete(use.exp);
   filestream_rename(original, use.exp);
   use_end();
   filestream_delete(use.calls);
   settings->ints.state_slot = slot;
}

static void lane_use_this_save_dangling(void)
{
   unsigned before = failures;
   use_dangling_link("use_dangling", false);
   use_dangling_link("use_dangling_pending", true);
   printf("[%s] use_this_save_dangling\n", failures == before ? "ok" : "FAIL");
}
#endif

/* OK on C's row, then the dialog left as Back leaves it: nothing runs */
static void lane_use_this_save_cancel(void)
{
   unsigned i, holding;
   unsigned before            = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   use_start("use_row_back", SAVE_BACKUP_CORE_CHANGED, NULL);
   row_ok("use_this_save_cancel", use.chosen);
   check(menu_st->dialog_st.confirm_cmd == CMD_EVENT_SAVE_USE, __LINE__,
         "use_this_save_cancel: no confirm dialog");
   menu_dialog_confirm_clear(menu_st);
   for (i = 0; i < 60; i++)
      iterate_once();
   queue_wait();
   check(file_holds(use.exp, pattern), __LINE__,
         "use_this_save_cancel: E changed");
   check(   calls_of("unload") == 0
         && copies_of(use.exp, "replaced", pattern, &holding) == 0
         && !runloop_state_get_ptr()->save_load_hold && !use_failed,
         __LINE__, "use_this_save_cancel: unload %u, %u replaced copies, "
         "hold %u, %u notices", calls_of("unload"),
         copies_of(use.exp, "replaced", pattern, &holding),
         runloop_state_get_ptr()->save_load_hold, use_failed);
   menu_entries_flush_stack(NULL, 0);
   use_end();
   printf("[%s] use_this_save_cancel\n", failures == before ? "ok" : "FAIL");
}

/* menu_show_confirm off: one OK on C's row runs it */
static void lane_use_this_save_no_confirm(void)
{
   unsigned copies, holding;
   unsigned before            = failures;
   settings_t *settings       = config_get_ptr();
   bool was                   = settings->bools.menu_show_confirm;
   struct menu_state *menu_st = menu_state_get_ptr();
   use_start("use_row_once", SAVE_BACKUP_CORE_CHANGED, NULL);
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   settings->bools.menu_show_confirm = false;
   row_ok("use_this_save_no_confirm", use.chosen);
   settings->bools.menu_show_confirm = was;
   check(menu_st->dialog_st.confirm_cmd == CMD_EVENT_NONE, __LINE__,
         "use_this_save_no_confirm: a confirm dialog");
   use_run(use.loads + 1);
   use_done_check("use_this_save_no_confirm", copies, pattern);
   check(!use_failed, __LINE__, "use_this_save_no_confirm: %u notices",
         use_failed);
   menu_entries_flush_stack(NULL, 0);
   use_end();
   printf("[%s] use_this_save_no_confirm\n",
         failures == before ? "ok" : "FAIL");
}

/* E's write refused after the old .state.auto went aside: the notice
 * names the folder it is in */
static void lane_use_this_save_fails(void)
{
   unsigned kept;
   char dir[PATH_MAX_LENGTH];
   char told[PATH_MAX_LENGTH];
   unsigned before = failures;
   use_start("use_fails", SAVE_BACKUP_CORE_CHANGED, NULL);
   vfs_refuse_set(use.exp, "", "");
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_failed_check("use_this_save_fails", pattern, SRM_SIZE);
   save_backups_place_dir(dir, sizeof(dir), use.state,
         SAVE_BACKUPS_PLACE_COPIES, true);
   check(   !path_is_valid(use.state)
         && state_copies(use.state, NULL, 0, false, &kept) == 1
         && use_notice_moved(use_notice, told, sizeof(told))
         && save_files_path_equal(told, dir), __LINE__,
         "use_this_save_fails: .state.auto %s, notice \"%s\"; want it "
         "moved to %s", path_is_valid(use.state) ? "there" : "gone",
         use_notice, dir);
   use_end();
   printf("[%s] use_this_save_fails\n", failures == before ? "ok" : "FAIL");
}

/* Sessions with their saves on a share from here on, or not */
static void share_set(bool on)
{
   static char kept_dir[PATH_MAX_LENGTH];
   static char kept_conf[DIR_MAX_LENGTH];
   char bin[PATH_MAX_LENGTH];
   char local[PATH_MAX_LENGTH];
   char *conf = dir_get_ptr(RARCH_DIR_SAVEFILE_CONFIGURED);
   if (on)
   {
      strlcpy(kept_dir, saves_dir, sizeof(kept_dir));
      strlcpy(kept_conf, conf, sizeof(kept_conf));
      strlcpy(conf, "smb://host/saves", DIR_MAX_LENGTH);
      strlcpy(saves_dir, "smb://host/saves/save_e2e", sizeof(saves_dir));
      path_mkdir(vfs_local(saves_dir, local));
   }
   else
   {
      strlcpy(saves_dir, kept_dir, sizeof(saves_dir));
      strlcpy(conf, kept_conf, DIR_MAX_LENGTH);
   }
   /* The copy folders follow the root a load sets */
   session_start(on ? "share_first" : "share_last", bin);
   session_close();
}

/* Started by use_start(): started again with no E and no memory yet, or
 * the command would write it there */
static void use_start_empty(const char *stem)
{
   session_close();
   filestream_delete(use.exp);
   filestream_delete(use.state);
   env_set("SAVE_E2E_LATE", "1000000");
   session_start(stem, use.bin);
   use.loads = calls_of("load");
}

/* E on a share, written in place: the write fails half-way. Over the
 * old save, the notice says it is in the backups, and the close, which
 * writes the session's save back, takes the rest for no other program's;
 * with no save there, what the write left goes, or the notice says that
 * it was cut. An autosave writer writes the session's save back at its
 * next check. */
static void lane_use_this_save_share_cut(void)
{
   static const char *const stems[] = {
      "share_cut", "share_none", "share_autosave", "share_none_kept" };
   unsigned i, holding;
   char told[PATH_MAX_LENGTH];
   unsigned before = failures;
   share_set(true);
   for (i = 0; i < ARRAY_SIZE(stems); i++)
   {
      bool none = i == 1 || i == 3;
      config_get_ptr()->uints.autosave_interval = i == 2;
      use_start(stems[i], SAVE_BACKUP_CORE_CHANGED, NULL);
      check(   !strncmp(use.exp, "smb://", 6)
            && filestream_atomic_in_place(use.exp), __LINE__,
            "use_this_save_share_cut: E is %s", use.exp);
      if (none)
         use_start_empty(stems[i]);
      use_cut_told  = 0;
      changed_told  = 0;
      use_notice[0] = '\0';
      vfs_local(use.exp, vfs_cut);
      retro_atomic_store_release_int(&vfs_cut_on, i == 3 ? 2 : 1);
      save_find_use_select(use.chosen);
      use_command();
      use_run(use.loads + 1);
      retro_atomic_store_release_int(&vfs_cut_on, 0);
      queue_wait();
      copies_of(use.exp, "replaced", pattern, &holding);
      if (i == 1)
         check(   !path_is_valid(use.exp) && !use_cut_told
               && string_is_equal(use_notice,
                     msg_hash_to_str(MSG_SAVE_USE_FAILED)), __LINE__,
               "use_this_save_share_cut: no old save: E has %d bytes, told "
               "\"%s\", %u cut", (int)path_get_size(use.exp), use_notice,
               use_cut_told);
      else if (i == 3)
         check(   path_get_size(use.exp) == SRM_SIZE / 2
               && use_cut_told == 1 && !*use_notice, __LINE__,
               "use_this_save_share_cut: the rest not removed: E has %d "
               "bytes, told \"%s\", %u cut", (int)path_get_size(use.exp),
               use_notice, use_cut_told);
      else
         check(   holding == 1 && use_cut_told == 1
               && use_notice_moved(use_notice, told, sizeof(told)),
               __LINE__, "use_this_save_share_cut: E has %d bytes, %u "
               "copies of A, told \"%s\", %u cut",
               (int)path_get_size(use.exp), holding, use_notice,
               use_cut_told);
      if (i == 2)
      {
         unsigned n;
         menu_off();
         for (n = 0; n < 1500 && !file_holds(use.exp, pattern); n++)
         {
            iterate_once();
            retro_sleep(10);
         }
         check(file_holds(use.exp, pattern), __LINE__,
               "use_this_save_share_cut: E has %d bytes, not written by "
               "autosave", (int)path_get_size(use.exp));
      }
      use_end();
      env_set("SAVE_E2E_LATE", "");
      filestream_delete(use.calls);
      check(!changed_told && (none || file_holds(use.exp, pattern)),
            __LINE__,
            "use_this_save_share_cut: %u: after the close E has %d bytes, %u "
            "told changed outside", i, (int)path_get_size(use.exp),
            changed_told);
   }
   config_get_ptr()->uints.autosave_interval = 0;
   share_set(false);
   printf("[%s] use_this_save_share_cut\n",
         failures == before ? "ok" : "FAIL");
}

#ifdef HAVE_THREADS
/* E's server goes during the job, or refuses the write: what is at E
 * stays as it is, whenever the server is back, and nobody is told that
 * it was cut */
static void lane_use_this_save_share_away(void)
{
   static const struct
   {
      const char *stem;
      int away;
      bool write_fails;
      bool other;       /* no E, until another device writes one */
   } away[] = {
      { "away_write_fails", VFS_AWAY_NEXT,  true,  false },
      { "away_write_opens", VFS_AWAY_NEXT,  false, false },
      { "away_at_write",    VFS_AWAY_WRITE, true,  false },
      { "away_other_save",  VFS_AWAY_WRITE, true,  true }
   };
   unsigned i;
   unsigned before = failures;
   if (!task_queue_is_threaded())
   {
      printf("[ok] use_this_save_share_away (no task thread: its calls "
            "can't be told apart)\n");
      return;
   }
   share_set(true);
   for (i = 0; i < ARRAY_SIZE(away); i++)
   {
      use_start(away[i].stem, SAVE_BACKUP_CORE_CHANGED, NULL);
      if (away[i].other)
         use_start_empty(away[i].stem);
      use_cut_told         = 0;
      use_notice[0]        = '\0';
      vfs_away_write_fails = away[i].write_fails;
      vfs_away_other       = away[i].other;
      strlcpy(vfs_away_path, use.exp, sizeof(vfs_away_path));
      retro_atomic_store_release_int(&vfs_away, away[i].away);
      save_find_use_select(use.chosen);
      use_command();
      use_run(use.loads + 1);
      queue_wait();
      retro_atomic_store_release_int(&vfs_away, VFS_AWAY_NO);
      check(away[i].other ? file_is(use.exp, "else", 4)
            : file_holds(use.exp, pattern), __LINE__,
            "use_this_save_share_away: %s: E has %d bytes, not what it had",
            away[i].stem, (int)path_get_size(use.exp));
      check(   use_failed == 1 && !use_cut_told
            && calls_of("load") == use.loads, __LINE__,
            "use_this_save_share_away: %s: %u notices, %u say cut, %u loads "
            "(%u before)", away[i].stem, use_failed, use_cut_told,
            calls_of("load"), use.loads);
      if (away[i].away == VFS_AWAY_NEXT)
         check(   path_is_valid(use.state)
               && string_is_equal(use_notice,
                     msg_hash_to_str(MSG_SAVE_USE_FAILED)), __LINE__,
               "use_this_save_share_away: %s: the auto state %s, told "
               "\"%s\"", away[i].stem,
               path_is_valid(use.state) ? "there" : "moved", use_notice);
      use_end();
      env_set("SAVE_E2E_LATE", "");
      filestream_delete(use.calls);
   }
   share_set(false);
   printf("[%s] use_this_save_share_away\n",
         failures == before ? "ok" : "FAIL");
}
#endif

/* Writes refused in E's copy folder and both recovery folders */
static void lane_use_this_save_backup_fails(void)
{
   unsigned i;
   static char dirs[3][PATH_MAX_LENGTH];
   unsigned before = failures;
   use_start("use_backup_fails", SAVE_BACKUP_CORE_CHANGED, NULL);
   save_backups_place_dir(dirs[0], PATH_MAX_LENGTH, use.exp,
         SAVE_BACKUPS_PLACE_COPIES, true);
   save_backups_recovery_folder(dirs[1], PATH_MAX_LENGTH, use.exp, false);
   save_backups_recovery_folder(dirs[2], PATH_MAX_LENGTH, use.exp, true);
   vfs_refuse_set(dirs[0], dirs[1], dirs[2]);
   for (i = 0; i < 3; i++)
      folder_sig(dirs[i], use_sigs[0][i], sizeof(use_sigs[0][i]));
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_failed_check("use_this_save_backup_fails", pattern, SRM_SIZE);
   check(   path_is_valid(use.state)
         && string_is_equal(use_notice, msg_hash_to_str(MSG_SAVE_USE_FAILED)),
         __LINE__, "use_this_save_backup_fails: .state.auto %s, notice "
         "\"%s\"", path_is_valid(use.state) ? "there" : "gone", use_notice);
   for (i = 0; i < 3; i++)
   {
      folder_sig(dirs[i], use_sigs[1][i], sizeof(use_sigs[1][i]));
      check(string_is_equal(use_sigs[0][i], use_sigs[1][i]), __LINE__,
            "use_this_save_backup_fails: %s changed: \"%s\" -> \"%s\"",
            dirs[i], use_sigs[0][i], use_sigs[1][i]);
   }
   use_end();
   printf("[%s] use_this_save_backup_fails\n",
         failures == before ? "ok" : "FAIL");
}

static void lane_use_this_save_chosen_gone(void)
{
   unsigned before = failures;
   use_start("use_gone", SAVE_BACKUP_CORE_CHANGED, NULL);
   save_find_use_select(use.chosen);
   filestream_delete(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_failed_check("use_this_save_chosen_gone", pattern, SRM_SIZE);
   use_end();
   printf("[%s] use_this_save_chosen_gone\n",
         failures == before ? "ok" : "FAIL");
}

/* Keep Newest 1: the replaced copy prunes nothing, C included */
static void lane_use_this_save_chosen_kept(void)
{
   unsigned before = failures;
   use_start("use_kept", SAVE_BACKUP_PREVIOUS_SESSION, NULL);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   check(   calls_of("load") == use.loads + 1 && file_holds(use.exp, changed)
         && path_is_valid(use.chosen), __LINE__,
         "use_this_save_chosen_kept: %u loads, E %s B, C %s",
         calls_of("load"), file_holds(use.exp, changed) ? "holds" : "is not",
         path_is_valid(use.chosen) ? "kept" : "gone");
   use_end();
   printf("[%s] use_this_save_chosen_kept\n",
         failures == before ? "ok" : "FAIL");
}

/* Keep Newest 1 and E's writes refused: B kept in a recovery file */
static void lane_use_this_save_pruned_write_fails(void)
{
   char rec[PATH_MAX_LENGTH];
   unsigned before = failures;
   use_start("use_pruned_fails", SAVE_BACKUP_PREVIOUS_SESSION, NULL);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   vfs_refuse_set(use.exp, "", "");
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_failed_check("use_this_save_pruned_write_fails", pattern, SRM_SIZE);
   check(   save_backups_find_mine(rec, sizeof(rec), use.exp, INT64_MIN,
               NULL, NULL)
         && file_holds(rec, changed), __LINE__,
         "use_this_save_pruned_write_fails: no recovery file holds B");
   use_end();
   printf("[%s] use_this_save_pruned_write_fails\n",
         failures == before ? "ok" : "FAIL");
}

/* A state found elsewhere: never written onto a save file */
static void lane_use_this_save_state_refused(void)
{
   size_t i;
   char cand[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   const struct save_found_list *found = NULL;
   void *was                           = NULL;
   int64_t was_len                     = 0;
   bool listed                         = false;
   unsigned before                     = failures;
   fill_pathname_join(use.exp, saves_dir, "use_state.srm", sizeof(use.exp));
   file_put(cand, other_saves, "use_state", "srm");
   file_put(state, other_states, "use_state", "state");
   fill_pathname_join(use.calls, lane_dir, "calls", sizeof(use.calls));
   env_set("SAVE_E2E_CALLS", use.calls);
   session_start("use_state", use.bin);
   filestream_read_file(use.exp, &was, &was_len);
   use.loads  = calls_of("load");
   use_failed = 0;
   found      = save_find_found();
   for (i = 0; found && i < found->num; i++)
      if (     (found->found[i].flags & SAVE_FOUND_STATE)
            && string_is_equal(found->found[i].path, state))
         listed = true;
   check(listed, __LINE__, "use_this_save_state_refused: no state row");
   save_find_use_select(state);
   use_command();
   use_run(use.loads + 1);
   use_failed_check("use_this_save_state_refused", was, was_len);
   free(was);
   use_end();
   printf("[%s] use_this_save_state_refused\n",
         failures == before ? "ok" : "FAIL");
}

/* OK on a found state's row: no dialog, nothing chosen, E as it was */
static void lane_found_state_row_inert(void)
{
   unsigned i;
   char cand[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   void *was                  = NULL;
   int64_t was_len            = 0;
   unsigned before            = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   fill_pathname_join(use.exp, saves_dir, "inert.srm", sizeof(use.exp));
   file_put(cand, other_saves, "inert", "srm");
   file_put(state, other_states, "inert", "state");
   fill_pathname_join(use.calls, lane_dir, "calls", sizeof(use.calls));
   env_set("SAVE_E2E_CALLS", use.calls);
   session_start("inert", use.bin);
   filestream_read_file(use.exp, &was, &was_len);
   use_failed  = 0;
   use_selects = 0;
   if (row_ok("found_state_row_inert", state))
   {
      check(   menu_st->dialog_st.confirm_cmd == CMD_EVENT_NONE
            && menu_st->dialog_st.pending_cmd == CMD_EVENT_NONE, __LINE__,
            "found_state_row_inert: a confirm dialog");
      check(!use_selects, __LINE__, "found_state_row_inert: chosen");
      for (i = 0; i < 30; i++)
         iterate_once();
      queue_wait();
      check(was ? file_is(use.exp, was, was_len) : !path_is_valid(use.exp),
            __LINE__, "found_state_row_inert: E changed");
      check(   calls_of("unload") == 0 && !use_failed
            && !runloop_state_get_ptr()->save_load_hold, __LINE__,
            "found_state_row_inert: unload %u, %u notices, hold %u",
            calls_of("unload"), use_failed,
            runloop_state_get_ptr()->save_load_hold);
   }
   free(was);
   menu_entries_flush_stack(NULL, 0);
   use_end();
   printf("[%s] found_state_row_inert\n",
         failures == before ? "ok" : "FAIL");
}

/* No content to relaunch, as with a core started without any: OK on a
 * listed row shows no dialog and chooses nothing */
static void lane_no_content_rows_inert(void)
{
   int at;
   unsigned i;
   char content[PATH_MAX_LENGTH];
   unsigned before            = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   use_start("no_content", SAVE_BACKUP_CORE_CHANGED, NULL);
   strlcpy(content, path_get(RARCH_PATH_CONTENT), sizeof(content));
   path_clear(RARCH_PATH_CONTENT);
   use_selects = 0;
   if (row_ok("no_content_rows_inert", use.chosen))
   {
      menu_rows_t *list = MENU_LIST_GET_SELECTION(menu_st->entries.list, 0);
      at                = row_of(list, use.chosen);
      check(at >= 0 && list->list[at].type != MENU_SETTING_ITEM_SAVE_BACKUP,
            __LINE__, "no_content_rows_inert: the row offers Use This Save");
      check(   menu_st->dialog_st.confirm_cmd == CMD_EVENT_NONE
            && menu_st->dialog_st.pending_cmd == CMD_EVENT_NONE, __LINE__,
            "no_content_rows_inert: a confirm dialog");
      check(!use_selects, __LINE__, "no_content_rows_inert: chosen");
      for (i = 0; i < 30; i++)
         iterate_once();
      queue_wait();
      check(   file_holds(use.exp, pattern) && calls_of("unload") == 0
            && !use_failed && !runloop_state_get_ptr()->save_load_hold,
            __LINE__, "no_content_rows_inert: E %s A, unload %u, %u "
            "notices, hold %u", file_holds(use.exp, pattern) ? "holds"
            : "is not", calls_of("unload"), use_failed,
            runloop_state_get_ptr()->save_load_hold);
   }
   path_set(RARCH_PATH_CONTENT, content);
   menu_entries_flush_stack(NULL, 0);
   use_end();
   printf("[%s] no_content_rows_inert\n",
         failures == before ? "ok" : "FAIL");
}

/* Two commands in one frame: the second refused */
static void lane_use_this_save_twice(void)
{
   unsigned copies, holding;
   unsigned before = failures;
   use_start("use_twice", SAVE_BACKUP_CORE_CHANGED, NULL);
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   save_find_use_select(use.chosen);
   use_command();
   /* Refused by the hold, not by a missing selection */
   save_find_use_select(use.chosen);
   use_command();
   check(use_failed == 1, __LINE__, "use_this_save_twice: %u notices",
         use_failed);
   use_failed = 0;
   use_run(use.loads + 1);
   use_done_check("use_this_save_twice", copies, pattern);
   check(!use_failed, __LINE__, "use_this_save_twice: the first failed");
   use_end();
   printf("[%s] use_this_save_twice\n", failures == before ? "ok" : "FAIL");
}

/* The core touches save RAM every frame until the command: the replaced
 * copy holds its image at the command. With @interval, autosave writers
 * of E run too */
static void use_unpaused(const char *lane, const char *stem,
      unsigned interval)
{
   unsigned i, copies, holding;
   const unsigned char *sram = NULL;
   static unsigned char image[SRM_SIZE];
   unsigned before = failures;
   config_get_ptr()->uints.autosave_interval = interval;
   use_start(stem, SAVE_BACKUP_CORE_CHANGED, "1");
   menu_off();
   for (i = 0; i < 30; i++)
      iterate_once();
   /* The reload reads it again: it touches nothing */
   env_set("SAVE_E2E_TOUCH_EVERY", "");
   sram = (const unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   if (sram)
      memcpy(image, sram, SRM_SIZE);
   check(   sram && memcmp(image, pattern, SRM_SIZE)
         && memcmp(image, changed, SRM_SIZE), __LINE__,
         "%s: the core did not touch its save RAM", lane);
   copies = copies_of(use.exp, "replaced", image, &holding);
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_done_check(lane, copies, image);
   use_end();
   config_get_ptr()->uints.autosave_interval = 0;
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", lane);
}

static void lane_use_this_save_unpaused(void)
{
   use_unpaused("use_this_save_unpaused", "use_unpaused", 0);
}

/* Use This Save waits for E's autosave writer */
static void lane_use_this_save_autosave(void)
{
   use_unpaused("use_this_save_autosave", "use_autosave", 1);
}

/* The memory of @type, the game's progress, in @data; its size */
static size_t use_progress(unsigned type, unsigned char *data)
{
   size_t i;
   struct retro_core_t *core = &runloop_state_get_ptr()->current_core;
   unsigned char *mem        =
      (unsigned char*)core->retro_get_memory_data(type);
   size_t len                = mem ? core->retro_get_memory_size(type) : 0;
   if (len > SRM_SIZE)
      return 0;
   for (i = 0; i < len; i++)
      data[i] = mem[i] = (unsigned char)(i ^ 0x3c);
   return len;
}

/* The flush before the job can't put the progress of @type in its file
 * @ext: nothing is replaced, the game keeps its memory, and the close
 * writes it. With @mended the file is free again after the first write
 * failed: the job runs, and the progress is in its "replaced" copy. */
static void use_flush_fails(const char *lane, const char *stem,
      unsigned interval, unsigned type, const char *ext, bool mended)
{
   unsigned i, copies, holding;
   char path[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   static unsigned char progress[SRM_SIZE];
   size_t len                = 0;
   const unsigned char *mem  = NULL;
   config_get_ptr()->uints.autosave_interval = interval;
   env_set("SAVE_E2E_RTC", "16");
   use_start(stem, SAVE_BACKUP_CORE_CHANGED, NULL);
   strlcpy(path, use.exp, sizeof(path));
   path_remove_extension(path);
   strlcat(path, ext, sizeof(path));
   copies        = copies_of(use.exp, "replaced", progress, &holding);
   use_notice[0] = '\0';
   len           = use_progress(type, progress);
   check(len > 0, __LINE__, "%s: no memory of type %u", lane, type);
   vfs_busy_set(path, progress, len);
   if (mended)
   {
      runloop_flush_save_files();
      for (i = 0; i < 2000
            && !retro_atomic_load_acquire_int(&vfs_busy_hits); i++)
      {
         iterate_once();
         retro_sleep(1);
      }
      retro_atomic_store_release_int(&vfs_busy_on, 0);
   }
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   check(retro_atomic_load_acquire_int(&vfs_busy_hits) > 0, __LINE__,
         "%s: no write of %s was refused", lane, path);
   if (mended)
   {
      check(!use_failed, __LINE__, "%s: %u Use This Save notices", lane,
            use_failed);
      use_done_check(lane, copies, progress);
   }
   else
   {
      mem = (const unsigned char*)runloop_state_get_ptr()->current_core
         .retro_get_memory_data(type);
      use_failed_check(lane, pattern, SRM_SIZE);
      check(string_is_equal(use_notice,
               msg_hash_to_str(MSG_SAVE_USE_FAILED)), __LINE__,
            "%s: told \"%s\"", lane, use_notice);
      check(mem && !memcmp(mem, progress, len), __LINE__,
            "%s: the game lost its progress", lane);
      check(   copies_of(use.exp, "replaced", pattern, &holding) == copies
            && file_holds(use.chosen, changed), __LINE__,
            "%s: a replaced copy was made, or the chosen save changed",
            lane);
      retro_atomic_store_release_int(&vfs_busy_on, 0);
      if (content_running())
         session_close();
      check(file_is(path, progress, (int64_t)len), __LINE__,
            "%s: the progress is not in %s after the close", lane, path);
      check(!save_backups_find_mine(rec, sizeof(rec), path, INT64_MIN,
               NULL, NULL), __LINE__, "%s: %s was left", lane, rec);
   }
   use_end();
   env_set("SAVE_E2E_RTC", "");
   filestream_delete(use.calls);
   config_get_ptr()->uints.autosave_interval = 0;
}

/* The flush's write fails in a writer and on the main thread, the job
 * on a thread of its own or not */
static void lane_use_this_save_flush_fails(void)
{
   static const char *const stems[] = {
      "flush_main", "flush_main_tasks", "flush_writer",
      "flush_writer_tasks" };
   unsigned i;
   unsigned before = failures;
   bool was        = tasks_threaded(false);
   for (i = 0; i < ARRAY_SIZE(stems); i++)
   {
      tasks_threaded((i & 1) != 0);
      use_flush_fails("use_this_save_flush_fails", stems[i],
            (i & 2) ? 60 : 0, RETRO_MEMORY_SAVE_RAM, ".srm", false);
   }
   tasks_threaded(was);
   printf("[%s] use_this_save_flush_fails\n",
         failures == before ? "ok" : "FAIL");
}

/* The same of the game's other file, which the relaunch reads again */
static void lane_use_this_save_rtc_flush_fails(void)
{
   unsigned before = failures;
   use_flush_fails("use_this_save_rtc_flush_fails", "flush_rtc_main", 0,
         RETRO_MEMORY_RTC, ".rtc", false);
   use_flush_fails("use_this_save_rtc_flush_fails", "flush_rtc_writer", 60,
         RETRO_MEMORY_RTC, ".rtc", false);
   printf("[%s] use_this_save_rtc_flush_fails\n",
         failures == before ? "ok" : "FAIL");
}

#ifdef HAVE_THREADS
/* The write vfs_slow_arm() holds goes on 300 ms from now */
static void vfs_slow_release_later(void *data)
{
   (void)data;
   retro_sleep(300);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
}

/* Closed while the flush is still being written, which then fails: the
 * close saves the progress, in a recovery file as E stays refused */
static void lane_use_this_save_close_while_flush(void)
{
   char rec[PATH_MAX_LENGTH];
   static unsigned char progress[SRM_SIZE];
   size_t len         = 0;
   sthread_t *release = NULL;
   unsigned before    = failures;
   config_get_ptr()->uints.autosave_interval = 60;
   use_start("flush_close", SAVE_BACKUP_CORE_CHANGED, NULL);
   len = use_progress(RETRO_MEMORY_SAVE_RAM, progress);
   vfs_busy_set(use.exp, progress, len);
   vfs_slow_arm(use.exp, true);
   save_find_use_select(use.chosen);
   use_command();
   check(!save_find_use_running(), __LINE__,
         "use_this_save_close_while_flush: the job started with the flush "
         "out");
   release = sthread_create(vfs_slow_release_later, NULL);
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   sthread_join(release);
   queue_wait();
   check(retro_atomic_load_acquire_int(&vfs_busy_hits) > 0, __LINE__,
         "use_this_save_close_while_flush: no write of E was refused");
   check(   save_backups_find_mine(rec, sizeof(rec), use.exp, INT64_MIN,
               NULL, NULL)
         && file_is(rec, progress, (int64_t)len), __LINE__,
         "use_this_save_close_while_flush: the progress is in no file");
   check(   file_holds(use.exp, pattern) && file_holds(use.chosen, changed)
         && calls_of("load") == use.loads
         && !runloop_state_get_ptr()->save_load_hold, __LINE__,
         "use_this_save_close_while_flush: E %s A, %u loads, hold %u",
         file_holds(use.exp, pattern) ? "holds" : "is not",
         calls_of("load"), runloop_state_get_ptr()->save_load_hold);
   use_end();
   config_get_ptr()->uints.autosave_interval = 0;
   printf("[%s] use_this_save_close_while_flush\n",
         failures == before ? "ok" : "FAIL");
}
#endif

/* A write that failed and was tried again since does not refuse it */
static void lane_use_this_save_flush_mended(void)
{
   unsigned before = failures;
   use_flush_fails("use_this_save_flush_mended", "flush_mended_main", 0,
         RETRO_MEMORY_SAVE_RAM, ".srm", true);
   use_flush_fails("use_this_save_flush_mended", "flush_mended_writer", 60,
         RETRO_MEMORY_SAVE_RAM, ".srm", true);
   printf("[%s] use_this_save_flush_mended\n",
         failures == before ? "ok" : "FAIL");
}

/* Closed in the frame after the command: no relaunch, no hold; opened
 * again, no state loads over B when the job wrote it, else the auto
 * state loads */
static void lane_use_this_save_close_while_job(void)
{
   unsigned i, holding;
   bool is_b;
   unsigned before = failures;
   use_start("use_close", SAVE_BACKUP_CORE_CHANGED, NULL);
   save_find_use_select(use.chosen);
   use_command();
   runloop_iterate();
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   queue_wait();
   for (i = 0; i < 100; i++)
      iterate_once();
   queue_wait();
   is_b = file_holds(use.exp, changed);
   copies_of(use.exp, "replaced", pattern, &holding);
   check(calls_of("load") == use.loads, __LINE__,
         "use_this_save_close_while_job: %u loads", calls_of("load"));
   check(!runloop_state_get_ptr()->save_load_hold, __LINE__,
         "use_this_save_close_while_job: hold %u",
         runloop_state_get_ptr()->save_load_hold);
   check(is_b || file_holds(use.exp, pattern), __LINE__,
         "use_this_save_close_while_job: E is neither A nor B");
   check(is_b == (holding > 0), __LINE__, "use_this_save_close_while_job: "
         "E %s B, %u replaced copies hold A", is_b ? "holds" : "is not",
         holding);
   session_start("use_close", use.bin);
   check(calls_of("unserialize") == use.unserializes + (is_b ? 0 : 1),
         __LINE__,
         "use_this_save_close_while_job: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   use_end();
   printf("[%s] use_this_save_close_while_job\n",
         failures == before ? "ok" : "FAIL");
}

/* Closed during the job, which then ends; the same content opened
 * again: no old .state.auto over B, and its close keeps B */
static void lane_use_this_save_reopen_after_job(void)
{
   const unsigned char *sram = NULL;
   unsigned before           = failures;
   use_start("use_reopen", SAVE_BACKUP_CORE_CHANGED, NULL);
   vfs_slow_arm(use.exp, false);
   save_find_use_select(use.chosen);
   use_command();
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_reopen_after_job: the job never read E");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   queue_wait();
   check(file_holds(use.exp, changed) && calls_of("load") == use.loads,
         __LINE__, "use_this_save_reopen_after_job: E %s B, %u loads",
         file_holds(use.exp, changed) ? "holds" : "is not", calls_of("load"));
   session_start("use_reopen", use.bin);
   sram = (const unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   check(calls_of("unserialize") == use.unserializes, __LINE__,
         "use_this_save_reopen_after_job: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   check(sram && !memcmp(sram, changed, SRM_SIZE), __LINE__,
         "use_this_save_reopen_after_job: the session did not load B");
   session_close();
   check(file_holds(use.exp, changed), __LINE__,
         "use_this_save_reopen_after_job: E does not hold B after its close");
   use_end();
   printf("[%s] use_this_save_reopen_after_job\n",
         failures == before ? "ok" : "FAIL");
}

/* Closed during the job, which then ends; other content loaded and
 * closed, then this content again: no old .state.auto over B */
static void lane_use_this_save_other_content(void)
{
   char other[PATH_MAX_LENGTH];
   const unsigned char *sram = NULL;
   unsigned before           = failures;
   use_start("use_other", SAVE_BACKUP_CORE_CHANGED, NULL);
   vfs_slow_arm(use.exp, false);
   save_find_use_select(use.chosen);
   use_command();
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_other_content: the job never read E");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   queue_wait();
   session_start("use_other_b", other);
   session_close();
   session_start("use_other", use.bin);
   sram = (const unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   check(calls_of("unserialize") == use.unserializes, __LINE__,
         "use_this_save_other_content: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   check(sram && !memcmp(sram, changed, SRM_SIZE), __LINE__,
         "use_this_save_other_content: the session did not load B");
   use_end();
   printf("[%s] use_this_save_other_content\n",
         failures == before ? "ok" : "FAIL");
}

/* Closed during the job, whose write of E then fails after the old
 * .state.auto went aside: still one notice, naming its folder */
static void lane_use_this_save_fails_after_close(void)
{
   unsigned kept;
   char dir[PATH_MAX_LENGTH];
   char told[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   unsigned before = failures;
   rec[0]          = '\0';
   use_start("use_fails_closed", SAVE_BACKUP_CORE_CHANGED, NULL);
   if (!task_queue_is_threaded())
   {
      use_end();
      printf("[ok] use_this_save_fails_after_close (no task thread: the "
            "job ends before a close)\n");
      return;
   }
   vfs_refuse_set(use.exp, "", "");
   vfs_slow_arm(use.exp, false);
   save_find_use_select(use.chosen);
   use_command();
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_fails_after_close: the job never read E");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   queue_wait();
   save_backups_place_dir(dir, sizeof(dir), use.state,
         SAVE_BACKUPS_PLACE_COPIES, true);
   check(   file_holds(use.exp, pattern) && calls_of("load") == use.loads
         && save_backups_find_mine(rec, sizeof(rec), use.exp, INT64_MIN,
               NULL, NULL)
         && file_holds(rec, changed), __LINE__,
         "use_this_save_fails_after_close: E %s A, %u loads, B %s kept",
         file_holds(use.exp, pattern) ? "holds" : "is not",
         calls_of("load"), *rec ? "is" : "is not");
   check(   use_failed == 1 && !path_is_valid(use.state)
         && state_copies(use.state, NULL, 0, false, &kept) == 1
         && use_notice_moved(use_notice, told, sizeof(told))
         && save_files_path_equal(told, dir), __LINE__,
         "use_this_save_fails_after_close: %u notices, .state.auto %s, "
         "notice \"%s\"; want it moved to %s", use_failed,
         path_is_valid(use.state) ? "there" : "gone", use_notice, dir);
   check(!runloop_state_get_ptr()->save_load_hold, __LINE__,
         "use_this_save_fails_after_close: hold %u",
         runloop_state_get_ptr()->save_load_hold);
   use_end();
   printf("[%s] use_this_save_fails_after_close\n",
         failures == before ? "ok" : "FAIL");
}

/* Auto-load on, auto-save off: after the relaunch's close the next
 * launch loads B, no old state over it */
static void lane_use_this_save_load_only(void)
{
   const unsigned char *sram = NULL;
   unsigned before           = failures;
   use_start("use_load_only", SAVE_BACKUP_CORE_CHANGED, NULL);
   config_get_ptr()->bools.savestate_auto_save = false;
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   check(calls_of("load") == use.loads + 1 && file_holds(use.exp, changed),
         __LINE__, "use_this_save_load_only: no reload onto B");
   session_close();
   session_start("use_load_only", use.bin);
   sram = (const unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   check(calls_of("unserialize") == use.unserializes, __LINE__,
         "use_this_save_load_only: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   check(sram && !memcmp(sram, changed, SRM_SIZE), __LINE__,
         "use_this_save_load_only: the session did not load B");
   use_end();
   printf("[%s] use_this_save_load_only\n",
         failures == before ? "ok" : "FAIL");
}

/* After a .state.auto (not a state) was replaced by a Save State of
 * the session's save RAM A: the relaunch loaded B and no state, and
 * that state is the one copy set aside */
static void use_state_aside_check(const char *lane)
{
   unsigned n, kept;
   const unsigned char *sram = (const unsigned char*)
      runloop_state_get_ptr()->current_core.retro_get_memory_data(
            RETRO_MEMORY_SAVE_RAM);
   check(   calls_of("load") == use.loads + 1
         && calls_of("unserialize") == use.unserializes
         && sram && !memcmp(sram, changed, SRM_SIZE), __LINE__,
         "%s: load %u, %u state loads (%u before), the session %s B",
         lane, calls_of("load"), calls_of("unserialize"), use.unserializes,
         sram && !memcmp(sram, changed, SRM_SIZE) ? "loaded" : "did not load");
   n = state_copies(use.state, pattern, SRM_SIZE, true, &kept);
   check(!path_is_valid(use.state) && n == 1 && kept == 1, __LINE__,
         "%s: .state.auto %s, %u replaced copies of it, %u of the session's "
         "state", lane, path_is_valid(use.state) ? "still there" : "gone", n,
         kept);
   check(!use_failed, __LINE__, "%s: %u notices", lane, use_failed);
}

/* A Save State to the Auto slot pushed before the command, held behind
 * one to slot 1 still writing: the job starts once both are through */
static void lane_use_this_save_state_in_flight(void)
{
   unsigned i;
   char slot[PATH_MAX_LENGTH];
   unsigned before      = failures;
   settings_t *settings = config_get_ptr();
   bool compress        = settings->bools.savestate_file_compression;
   use_start("use_in_flight", SAVE_BACKUP_CORE_CHANGED, NULL);
   filestream_write_file(use.state, "old", 3);
   settings->bools.savestate_file_compression = false;
   settings->ints.state_slot                  = 1;
   runloop_get_current_savestate_path(slot, sizeof(slot));
   vfs_slow_arm(slot, true);
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_state_in_flight: the slot 1 save never wrote");
   settings->ints.state_slot = -1;
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   save_find_use_select(use.chosen);
   use_command();
   check(!save_find_use_running(), __LINE__,
         "use_this_save_state_in_flight: the job started with two state "
         "saves pending");
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   /* No callback runs here, so the Auto one stays held */
   for (i = 0; i < 2000 && task_queue_is_threaded()
         && save_find_use_running() && !file_holds(use.exp, changed); i++)
      retro_sleep(1);
   use_run(use.loads + 1);
   use_state_aside_check("use_this_save_state_in_flight");
   settings->ints.state_slot                  = 0;
   settings->bools.savestate_file_compression = compress;
   use_end();
   printf("[%s] use_this_save_state_in_flight\n",
         failures == before ? "ok" : "FAIL");
}

/* A state saved to RAM for the Auto slot, which the close writes to its
 * file: on the disk before the job, set aside with it */
static void lane_use_this_save_ram_state(void)
{
   unsigned before      = failures;
   settings_t *settings = config_get_ptr();
   bool compress        = settings->bools.savestate_file_compression;
   use_start("use_ram_state", SAVE_BACKUP_CORE_CHANGED, NULL);
   filestream_write_file(use.state, "old", 3);
   settings->bools.savestate_file_compression = false;
   settings->ints.state_slot                  = -1;
   command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL);
   check(content_ram_state_pending(), __LINE__,
         "use_this_save_ram_state: no state kept in RAM");
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_state_aside_check("use_this_save_ram_state");
   settings->ints.state_slot                  = 0;
   settings->bools.savestate_file_compression = compress;
   use_end();
   printf("[%s] use_this_save_ram_state\n",
         failures == before ? "ok" : "FAIL");
}

static void use_with_pending_state(bool unwritable)
{
   char *state_name = runloop_state_get_ptr()->name.savestate;
   char first;
   use_start("use_pending", SAVE_BACKUP_CORE_CHANGED, NULL);
   first = *state_name;
   filestream_write_file(use.state, "old", 3);
   config_get_ptr()->ints.state_slot = -1;
   command_event(CMD_EVENT_SAVE_STATE_TO_RAM, NULL);
   check(content_ram_state_pending(), __LINE__, "no pending RAM state");
   if (unwritable)
      vfs_refuse_set(use.state, "", "");
   else
      *state_name = '\0';
   save_find_use_select(use.chosen);
   use_command();
   *state_name = first;
   check(!save_find_use_running() && !runloop_state_get_ptr()->save_load_hold,
         __LINE__, "restore started despite the pending state");
   use_failed_check("pending RAM state", pattern, SRM_SIZE);
   check(   content_ram_state_pending() && file_is(use.state, "old", 3)
         && file_holds(use.chosen, changed), __LINE__,
         "restore changed the pending state, old state file or chosen save");
   use_end();
   config_get_ptr()->ints.state_slot = 0;
}

static void lane_use_this_save_ram_flush_failed(void)
{
   unsigned before = failures;
   use_with_pending_state(true);
   printf("[%s] use_this_save_ram_flush_failed\n",
         failures == before ? "ok" : "FAIL");
}

static void lane_use_this_save_ram_path_missing(void)
{
   unsigned before = failures;
   use_with_pending_state(false);
   printf("[%s] use_this_save_ram_path_missing\n",
         failures == before ? "ok" : "FAIL");
}

static void lane_use_this_save_disabled(void)
{
   unsigned before = failures;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   use_start("use_disabled", SAVE_BACKUP_CORE_CHANGED, NULL);
   runloop_st->flags |= RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   save_find_use_select(use.chosen);
   use_command();
   check(!save_find_use_running(), __LINE__, "write-disabled restore started");
   use_failed_check("write-disabled restore", pattern, SRM_SIZE);
   check(file_holds(use.chosen, changed) && path_is_valid(use.state),
         __LINE__, "write-disabled restore changed its source or Auto state");
   use_end();
   runloop_st->flags &= ~RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   printf("[%s] use_this_save_disabled\n", failures == before ? "ok" : "FAIL");
}

/* The reloaded session's own .state.auto: the next launch keeps B */
static void lane_use_this_save_next_launch(void)
{
   unsigned before = failures;
   use_start("use_next", SAVE_BACKUP_CORE_CHANGED, NULL);
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   check(calls_of("load") == use.loads + 1 && file_holds(use.exp, changed),
         __LINE__, "use_this_save_next_launch: no reload onto B");
   session_close();
   session_start("use_next", use.bin);
   check(calls_of("unserialize") == use.unserializes + 1, __LINE__,
         "use_this_save_next_launch: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   session_close();
   check(file_holds(use.exp, changed), __LINE__,
         "use_this_save_next_launch: E does not hold B after the next close");
   use_end();
   printf("[%s] use_this_save_next_launch\n",
         failures == before ? "ok" : "FAIL");
}

/* Under the hold, cloud sync sees E as live: it does not write it */
static void lane_use_this_save_sync_held(void)
{
   unsigned before = failures;
   use_start("use_sync", SAVE_BACKUP_CORE_CHANGED, NULL);
   save_find_use_select(use.chosen);
   use_command();
   check(content_savefile_is_live(use.exp), __LINE__,
         "use_this_save_sync_held: E not live under the hold");
   use_run(use.loads + 1);
   check(file_holds(use.exp, changed), __LINE__,
         "use_this_save_sync_held: E does not hold B");
   use_end();
   printf("[%s] use_this_save_sync_held\n", failures == before ? "ok" : "FAIL");
}

/* Cancelled once its replaced copy is made (a quit's drain), under Keep
 * Newest 1: C is kept, and B is in E or in a recovery file */
static void lane_use_this_save_cancelled(void)
{
   bool was;
   char rec[PATH_MAX_LENGTH];
   unsigned i;
   unsigned holding = 0;
   unsigned before  = failures;
   use_start("use_cancel", SAVE_BACKUP_PREVIOUS_SESSION, NULL);
   was = tasks_threaded(false);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   save_find_use_select(use.chosen);
   use_command();
   /* One step a check on the unthreaded queue */
   for (i = 0; i < 20
         && !copies_of(use.exp, "replaced", pattern, &holding); i++)
      task_queue_check();
   check(holding == 1 && path_is_valid(use.chosen), __LINE__,
         "use_this_save_cancelled: %u replaced copies hold A, C %s", holding,
         path_is_valid(use.chosen) ? "kept" : "pruned");
   task_queue_reset();
   for (i = 0; i < 20 && !queue_empty(); i++)
      task_queue_check();
   check(   file_holds(use.exp, changed)
         || (   save_backups_find_mine(rec, sizeof(rec), use.exp,
                  INT64_MIN, NULL, NULL)
             && file_holds(rec, changed)), __LINE__,
         "use_this_save_cancelled: B is nowhere");
   tasks_threaded(was);
   use_end();
   printf("[%s] use_this_save_cancelled\n",
         failures == before ? "ok" : "FAIL");
}

/* The content closed and loaded again while the job reads E: the new
 * session's saves wait for the job, so it loads B with no state over
 * it; the job reads nothing the load frees (run under ASan and TSan) */
static void lane_use_this_save_reload_during_job(void)
{
   content_ctx_info_t info;
   const unsigned char *sram = NULL;
   unsigned before           = failures;
   use_start("use_reload", SAVE_BACKUP_CORE_CHANGED, NULL);
   /* Without threads the close's task checks also run the job to its end */
   if (!task_queue_is_threaded())
   {
      use_end();
      printf("[ok] use_this_save_reload_during_job (no task thread: the job "
            "ends before a reload)\n");
      return;
   }
   vfs_slow_arm(use.exp, false);
   save_find_use_select(use.chosen);
   use_command();
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_reload_during_job: the job never read E");
   command_event(CMD_EVENT_UNLOAD_CORE, NULL);
   run_until(closed);
   memset(&info, 0, sizeof(info));
   path_set(RARCH_PATH_CORE, core_path);
   check(task_push_load_content_with_core(use.bin, &info, CORE_TYPE_PLAIN,
         NULL, NULL), __LINE__, "use_this_save_reload_during_job: no load");
   run_until(load_waits);
   check(load_waits() && runloop_state_get_ptr()->save_find_due, __LINE__,
         "use_this_save_reload_during_job: the load does not wait (hold %u, "
         "discovery due %d)", runloop_state_get_ptr()->save_load_hold,
         runloop_state_get_ptr()->save_find_due);
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   run_until(session_ready);
   queue_wait();
   sram = (const unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   check(calls_of("load") == use.loads + 1, __LINE__,
         "use_this_save_reload_during_job: %u loads (%u before)",
         calls_of("load"), use.loads);
   check(   file_holds(use.exp, changed) && sram
         && !memcmp(sram, changed, SRM_SIZE), __LINE__,
         "use_this_save_reload_during_job: E %s B, the session %s it",
         file_holds(use.exp, changed) ? "holds" : "is not",
         sram && !memcmp(sram, changed, SRM_SIZE) ? "loaded" : "did not load");
   check(calls_of("unserialize") == use.unserializes, __LINE__,
         "use_this_save_reload_during_job: %u state loads (%u before)",
         calls_of("unserialize"), use.unserializes);
   use_end();
   printf("[%s] use_this_save_reload_during_job\n",
         failures == before ? "ok" : "FAIL");
}

/* A quit's cancel landing while the job writes: it writes, and nothing
 * is launched after */
static void lane_use_this_save_cancel_in_write(void)
{
   unsigned before = failures;
   use_start("use_cancel_write", SAVE_BACKUP_CORE_CHANGED, NULL);
   if (!task_queue_is_threaded())
   {
      use_end();
      printf("[ok] use_this_save_cancel_in_write (no task thread: "
            "nothing to race)\n");
      return;
   }
   vfs_slow_arm(use.exp, true);
   save_find_use_select(use.chosen);
   use_command();
   check(vfs_slow_wait(), __LINE__,
         "use_this_save_cancel_in_write: the job never wrote E");
   task_queue_reset();
   retro_atomic_store_relaxed_int(&vfs_slow_release, 1);
   queue_wait();
   run_until(queue_empty);
   check(calls_of("load") == use.loads && calls_of("unload") == 0, __LINE__,
         "use_this_save_cancel_in_write: load %u, unload %u after the cancel",
         calls_of("load"), calls_of("unload"));
   check(file_holds(use.exp, changed), __LINE__,
         "use_this_save_cancel_in_write: E does not hold B");
   /* What a launch after the quit finds */
   check(!path_is_valid(use.state), __LINE__,
         "use_this_save_cancel_in_write: the old .state.auto is still there");
   use_end();
   printf("[%s] use_this_save_cancel_in_write\n",
         failures == before ? "ok" : "FAIL");
}

/* A state slot asked for the relaunch's load is not loaded over B */
static void lane_use_this_save_entry_state(void)
{
   char slot[PATH_MAX_LENGTH];
   unsigned copies, holding;
   settings_t *settings = config_get_ptr();
   menu_handle_t *menu  = NULL;
   unsigned before      = failures;
   use_start("use_entry", SAVE_BACKUP_CORE_CHANGED, NULL);
   settings->ints.state_slot = 1;
   command_event(CMD_EVENT_SAVE_STATE, NULL);
   queue_wait();
   settings->ints.state_slot = 0;
   strlcpy(slot, runloop_state_get_ptr()->name.savestate, sizeof(slot));
   strlcat(slot, "1", sizeof(slot));
   check(path_is_valid(slot), __LINE__,
         "use_this_save_entry_state: no state in slot 1");
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   menu   = (menu_handle_t*)menu_state_get_ptr()->driver_data;
   if (menu)
   {
      menu->state_slot_run         = 1;
      menu->state_slot_run_pending = true;
   }
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   use_done_check("use_this_save_entry_state", copies, pattern);
   if (menu)
      menu->state_slot_run_pending = false;
   use_end();
   printf("[%s] use_this_save_entry_state\n",
         failures == before ? "ok" : "FAIL");
}

/* @set(true) around the command: refused, the session as it was */
static void use_refused(const char *lane, const char *stem,
      void (*set)(bool on))
{
   unsigned before = failures;
   use_start(stem, SAVE_BACKUP_CORE_CHANGED, NULL);
   save_find_use_select(use.chosen);
   set(true);
   use_command();
   set(false);
   use_run(use.loads + 1);
   use_failed_check(lane, pattern, SRM_SIZE);
   use_end();
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", lane);
}

static void subsystem_set(bool on)
{
   if (on)
      path_set(RARCH_PATH_SUBSYSTEM, "two");
   else
      path_clear(RARCH_PATH_SUBSYSTEM);
}

static void lane_use_this_save_subsystem(void)
{
   use_refused("use_this_save_subsystem", "use_subsystem", subsystem_set);
}

/* A core that only offers a subsystem: an ordinary game's row has Use
 * This Save, and it works */
static void lane_use_this_save_subsystem_offered(void)
{
   unsigned copies, holding;
   unsigned before            = failures;
   struct menu_state *menu_st = menu_state_get_ptr();
   env_set("SAVE_E2E_SUBSYSTEM", "1");
   use_start("use_offered", SAVE_BACKUP_CORE_CHANGED, NULL);
   check(   runloop_state_get_ptr()->subsystem_current_count == 1
         && path_is_empty(RARCH_PATH_SUBSYSTEM), __LINE__,
         "use_this_save_subsystem_offered: %u subsystems, \"%s\" runs",
         runloop_state_get_ptr()->subsystem_current_count,
         path_get(RARCH_PATH_SUBSYSTEM));
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   row_ok("use_this_save_subsystem_offered", use.chosen);
   if (menu_st->dialog_st.confirm_cmd == CMD_EVENT_SAVE_USE)
   {
      use.frames      = runloop_state_get_ptr()->core_frames;
      use.frames_seen = use.frames;
      menu_dialog_confirm(menu_st);
      use_run(use.loads + 1);
      use_done_check("use_this_save_subsystem_offered", copies, pattern);
      check(!use_failed, __LINE__, "use_this_save_subsystem_offered: %u "
            "notices", use_failed);
   }
   else
      check(false, __LINE__, "use_this_save_subsystem_offered: the row "
            "does not offer it");
   menu_entries_flush_stack(NULL, 0);
   use_end();
   env_set("SAVE_E2E_SUBSYSTEM", "");
   printf("[%s] use_this_save_subsystem_offered\n",
         failures == before ? "ok" : "FAIL");
}

#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
/* Its relaunch would start the first console's game alone */
static void session_set(bool on)
{
   core_session_count = on ? 2 : 0;
}

static void lane_use_this_save_session(void)
{
   use_refused("use_this_save_session", "use_session", session_set);
}
#endif

#ifdef HAVE_BSV_MOVIE
static void replay_set(bool on)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   if (on)
      input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_RECORDING;
   else
      input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_RECORDING;
}

static void lane_use_this_save_replay(void)
{
   use_refused("use_this_save_replay", "use_replay", replay_set);
}
#endif

#ifdef HAVE_NETWORKING
static void netplay_set(bool on)
{
   net_driver_state_t *net_st = networking_state_get_ptr();
   if (on)
      net_st->flags |= NET_DRIVER_ST_FLAG_NETPLAY_ENABLED;
   else
      net_st->flags &= ~NET_DRIVER_ST_FLAG_NETPLAY_ENABLED;
}

static void lane_use_this_save_netplay(void)
{
   use_refused("use_this_save_netplay", "use_netplay", netplay_set);
}
#endif

/* The relaunch not pushed: the content closes, E keeps B and the hold
 * goes with the close */
static void lane_use_this_save_relaunch_fails(void)
{
   unsigned copies, holding;
   unsigned before = failures;
   use_start("use_relaunch", SAVE_BACKUP_CORE_CHANGED, NULL);
   copies           = copies_of(use.exp, "replaced", pattern, &holding);
   relaunch_refused = true;
   save_find_use_select(use.chosen);
   use_command();
   run_until(closed);
   queue_wait();
   relaunch_refused = false;
   check(   closed() && calls_of("load") == use.loads
         && calls_of("unload") == 1, __LINE__,
         "use_this_save_relaunch_fails: closed %d, load %u, unload %u",
         closed(), calls_of("load"), calls_of("unload"));
   check(file_holds(use.exp, changed), __LINE__,
         "use_this_save_relaunch_fails: E does not hold B");
   check(   copies_of(use.exp, "replaced", pattern, &holding) == copies + 1
         && holding == 1, __LINE__,
         "use_this_save_relaunch_fails: no replaced copy holding A");
   check(!runloop_state_get_ptr()->save_load_hold, __LINE__,
         "use_this_save_relaunch_fails: hold %u",
         runloop_state_get_ptr()->save_load_hold);
   use_end();
   printf("[%s] use_this_save_relaunch_fails\n",
         failures == before ? "ok" : "FAIL");
}

/* The game runs without a required file: the relaunch does not ask
 * about it again, as a Cancel would leave the game held */
static void lane_use_this_save_firmware(void)
{
   unsigned copies, holding;
   core_info_t *core        = NULL;
   core_info_firmware_t *fw = NULL;
   unsigned before          = failures;
   use_start("use_firmware", SAVE_BACKUP_CORE_CHANGED, NULL);
   copies = copies_of(use.exp, "replaced", pattern, &holding);
   if (     core_info_find(core_path, &core) && core
         && !core->firmware_count
         && (fw = (core_info_firmware_t*)calloc(1, sizeof(*fw))))
   {
      fw->path             = strdup("no_such_bios.bin");
      fw->desc             = strdup("BIOS");
      core->firmware       = fw;
      core->firmware_count = 1;
   }
   check(fw != NULL, __LINE__, "use_this_save_firmware: no core info");
   save_find_use_select(use.chosen);
   use_command();
   use_run(use.loads + 1);
   check(menu_state_get_ptr()->dialog_st.confirm_cmd
         != CMD_EVENT_CORE_FIRMWARE_DOWNLOAD, __LINE__,
         "use_this_save_firmware: the relaunch asks about the firmware");
   use_done_check("use_this_save_firmware", copies, pattern);
   menu_dialog_confirm_clear(menu_state_get_ptr());
   /* Its list may be a new one by now */
   if (core_info_find(core_path, &core) && core && core->firmware == fw)
   {
      free(fw->path);
      free(fw->desc);
      free(fw);
      core->firmware       = NULL;
      core->firmware_count = 0;
   }
   use_end();
   printf("[%s] use_this_save_firmware\n", failures == before ? "ok" : "FAIL");
}

/* The found saves offered at Start Fresh, the first FRESH_MAX */
#define FRESH_MAX 4
static struct
{
   char path[FRESH_MAX][PATH_MAX_LENGTH];
   int64_t size[FRESH_MAX];
   int64_t mtime[FRESH_MAX];
   size_t num;
} fresh;

/* The offered rows now, kept in fresh */
static size_t fresh_offered(void)
{
   size_t i;
   const struct save_found_list *found = save_find_found();
   fresh.num                           = 0;
   for (i = 0; found && i < found->num; i++)
   {
      const struct save_found *row = &found->found[i];
      if (row->flags & SAVE_FOUND_COPIED)
         continue;
      if (fresh.num < FRESH_MAX)
      {
         strlcpy(fresh.path[fresh.num], row->path, PATH_MAX_LENGTH);
         fresh.size[fresh.num]  = row->size;
         fresh.mtime[fresh.num] = row->mtime;
      }
      fresh.num++;
   }
   return fresh.num;
}

/* Record @rec on disk declines fresh's rows and no other; its number
 * of declined entries in *@num */
static bool fresh_declined(const char *rec, unsigned *num)
{
   size_t i, j;
   struct save_record r;
   bool all = fresh.num <= FRESH_MAX;
   *num     = 0;
   if (!save_backups_record_read(rec, &r))
      return false;
   *num = (unsigned)r.num_declined;
   for (i = 0; i < fresh.num && i < FRESH_MAX; i++)
   {
      for (j = 0; j < r.num_declined; j++)
         if (     r.declined[j].path
               && string_is_equal(r.declined[j].path, fresh.path[i])
               && r.declined[j].size  == fresh.size[i]
               && r.declined[j].mtime == fresh.mtime[i])
            break;
      if (j == r.num_declined)
         all = false;
   }
   save_backups_record_free(&r);
   return all && *num == fresh.num;
}

/* Start Fresh's row right after the @rows found rows, with its
 * sublabel; OK on it as the menu bound it, then passes to rebuild the
 * list. False when it is not listed. */
static bool start_fresh_ok(const char *lane, size_t rows)
{
   unsigned i;
   char sub[1024];
   menu_rows_t *list = backups_list();
   int at            = row_of(list, START_FRESH_LABEL);
   sub[0]            = '\0';
   if (at >= 0)
      sublabel_of(list, (size_t)at, sub, sizeof(sub));
   check(   at == (int)rows + 1
         && string_is_equal(list->list[at].path, "Start Fresh")
         && string_is_equal(sub, "Don't offer these saves again."),
         __LINE__, "%s: no Start Fresh row after the %u found rows (at %d, "
         "sublabel \"%s\")", lane, (unsigned)rows, at, sub);
   menu_rows_free(list);
   if (at < 0 || !row_ok(lane, START_FRESH_LABEL))
      return false;
   for (i = 0; i < 5; i++)
      iterate_once();
   return true;
}

/* After Start Fresh, the open list: no Start Fresh, Found Elsewhere
 * the header and the Search row alone, nothing offered; fresh's rows
 * gone, or with @listed still shown, under Backups */
static void fresh_gone_check(const char *lane, bool listed)
{
   size_t i, j;
   const char *label          = NULL;
   struct menu_state *menu_st = menu_state_get_ptr();
   menu_rows_t *list          = MENU_LIST_GET_SELECTION(
         menu_st->entries.list, 0);
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   check(string_is_equal(label, "deferred_save_backups_list"), __LINE__,
         "%s: Save Backups closed (%s)", lane, label ? label : "");
   check(   list && list->size >= 2
         && string_is_equal(list->list[0].path,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_FOUND))
         && string_is_equal(list->list[1].label, SEARCH_LABEL), __LINE__,
         "%s: Found Elsewhere is not its header and the Search row", lane);
   for (i = 2; list && i < list->size; i++)
   {
      bool found = string_is_equal(list->list[i].label, START_FRESH_LABEL)
         || string_is_equal(list->list[i].path,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_FOUND));
      for (j = 0; !listed && j < fresh.num && j < FRESH_MAX; j++)
         if (string_is_equal(list->list[i].label, fresh.path[j]))
            found = true;
      check(!found, __LINE__, "%s: row %u \"%s\" (%s) still listed", lane,
            (unsigned)i, list->list[i].path, list->list[i].label);
   }
   for (j = 0; listed && j < fresh.num && j < FRESH_MAX; j++)
      check(row_of(list, fresh.path[j]) >= 0, __LINE__,
            "%s: %s no longer listed", lane, fresh.path[j]);
   check(!save_find_found() && (listed || !save_find_count()), __LINE__,
         "%s: %u found, %u rows counted", lane,
         save_find_found() ? (unsigned)save_find_found()->num : 0,
         (unsigned)save_find_count());
}

/* Saves in another core's folder and beside the content, E missing:
 * Start Fresh declines both in E's record; the next launch offers
 * none, and one changed is offered again */
static void lane_start_fresh_row(void)
{
   bool declined;
   unsigned num = 0;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char cand[2][PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(exp, saves_dir, "fresh.srm", sizeof(exp));
   file_put(cand[0], other_saves, "fresh", "srm");
   file_put(cand[1], lane_dir, "fresh", "srm");
   session_start("fresh", bin);
   check(save_backups_record_path(rec, sizeof(rec), exp) > 0, __LINE__,
         "start_fresh_row: no record path for %s", exp);
   check(fresh_offered() == 2, __LINE__, "start_fresh_row: %u offered",
         (unsigned)fresh.num);
   if (start_fresh_ok("start_fresh_row", 2))
      fresh_gone_check("start_fresh_row", false);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   declined = fresh_declined(rec, &num);
   check(declined, __LINE__,
         "start_fresh_row: the record declines %u, want the 2 rows", num);
   /* The close wrote E; missing, the next launch searches */
   filestream_delete(exp);

   session_start("fresh", bin);
   check(!save_find_found(), __LINE__, "start_fresh_row: %u found again",
         save_find_found() ? (unsigned)save_find_found()->num : 0);
   session_close();
   filestream_delete(exp);

   filestream_write_file(cand[1], pattern, SRM_SIZE - 1);
   session_start("fresh", bin);
   check(fresh_offered() == 1, __LINE__,
         "start_fresh_row: %u offered after one changed, want 1",
         (unsigned)fresh.num);
   session_close();
   printf("[%s] start_fresh_row\n", failures == before ? "ok" : "FAIL");
}

/* Only a state found, the session writing no save: Start Fresh writes
 * E's record all the same, and the next launch offers nothing */
static void lane_start_fresh_no_save_file(void)
{
   bool declined;
   unsigned num = 0;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char state[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(exp, saves_dir, "fresh_none.srm", sizeof(exp));
   file_put(state, other_states, "fresh_none", "state");
   session_start("fresh_none", bin);
   check(save_backups_record_path(rec, sizeof(rec), exp) > 0, __LINE__,
         "start_fresh_no_save_file: no record path for %s", exp);
   check(   fresh_offered() == 1
         && string_is_equal(fresh.path[0], state), __LINE__,
         "start_fresh_no_save_file: %u offered", (unsigned)fresh.num);
   if (start_fresh_ok("start_fresh_no_save_file", 1))
      fresh_gone_check("start_fresh_no_save_file", false);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   declined = fresh_declined(rec, &num);
   check(declined, __LINE__,
         "start_fresh_no_save_file: the record declines %u, want the state",
         num);
   /* The close wrote E; missing, the next launch searches */
   filestream_delete(exp);

   found_told = 0;
   session_start("fresh_none", bin);
   check(!save_find_found() && !found_told, __LINE__,
         "start_fresh_no_save_file: %u found, %u notices",
         save_find_found() ? (unsigned)save_find_found()->num : 0,
         found_told);
   session_close();
   printf("[%s] start_fresh_no_save_file\n",
         failures == before ? "ok" : "FAIL");
}

/* E blank, so missing to the search, and unchanged at the close, which
 * writes no save then: Start Fresh's record is written all the same */
static void lane_start_fresh_blank_save(void)
{
   bool declined;
   unsigned num = 0;
   static unsigned char blank[SRM_SIZE];
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char cand[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(exp, saves_dir, "fresh_blank.srm", sizeof(exp));
   filestream_write_file(exp, blank, SRM_SIZE);
   file_put(cand, other_saves, "fresh_blank", "srm");
   session_start("fresh_blank", bin);
   check(save_backups_record_path(rec, sizeof(rec), exp) > 0, __LINE__,
         "start_fresh_blank_save: no record path for %s", exp);
   check(fresh_offered() == 1, __LINE__,
         "start_fresh_blank_save: %u offered", (unsigned)fresh.num);
   if (start_fresh_ok("start_fresh_blank_save", 1))
      fresh_gone_check("start_fresh_blank_save", false);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   declined = fresh_declined(rec, &num);
   check(declined && file_is(exp, blank, SRM_SIZE), __LINE__,
         "start_fresh_blank_save: the record declines %u, want 1; E %s",
         num, file_is(exp, blank, SRM_SIZE) ? "blank" : "changed");
   printf("[%s] start_fresh_blank_save\n",
         failures == before ? "ok" : "FAIL");
}

/* E missing with only its copies, in its backups folder: they are
 * found, so the notice, and shown under Backups; Start Fresh alone
 * under Found Elsewhere. Declined, the next launch tells nothing and
 * Backups still lists them. */
static void lane_start_fresh_copies_only(void)
{
   size_t j;
   bool declined;
   unsigned num = 0;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   menu_rows_t *list;
   unsigned before = failures;

   file_put(exp, saves_dir, "fresh_copies", "srm");
   copy_make(exp, SAVE_BACKUP_CORE_CHANGED);
   filestream_delete(exp);
   found_told = 0;
   session_start("fresh_copies", bin);
   check(save_backups_record_path(rec, sizeof(rec), exp) > 0, __LINE__,
         "start_fresh_copies_only: no record path for %s", exp);
   check(fresh_offered() == 1 && found_told == 1, __LINE__,
         "start_fresh_copies_only: %u offered, %u notices",
         (unsigned)fresh.num, found_told);
   if (start_fresh_ok("start_fresh_copies_only", 0))
      fresh_gone_check("start_fresh_copies_only", true);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   declined = fresh_declined(rec, &num);
   check(declined, __LINE__,
         "start_fresh_copies_only: the record declines %u, want 1", num);
   /* The close wrote E; missing, the next launch searches */
   filestream_delete(exp);

   found_told = 0;
   session_start("fresh_copies", bin);
   check(!save_find_found() && !found_told, __LINE__,
         "start_fresh_copies_only: %u found, %u notices",
         save_find_found() ? (unsigned)save_find_found()->num : 0,
         found_told);
   list = backups_list();
   for (j = 0; j < fresh.num && j < FRESH_MAX; j++)
      check(row_of(list, fresh.path[j]) >= 0, __LINE__,
            "start_fresh_copies_only: %s not under Backups", fresh.path[j]);
   menu_rows_free(list);
   session_close();
   printf("[%s] start_fresh_copies_only\n",
         failures == before ? "ok" : "FAIL");
}

/* Start Fresh, then a save write, by E's autosave writer with threads:
 * its record write keeps the declined rows, on disk and at the close */
static void lane_start_fresh_survives_record_write(void)
{
   bool declined;
   unsigned num = 0;
   unsigned char *sram;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   char cand[2][PATH_MAX_LENGTH];
   unsigned before = failures;

   config_get_ptr()->uints.autosave_interval = 1;
   fill_pathname_join(exp, saves_dir, "fresh_write.srm", sizeof(exp));
   file_put(cand[0], other_saves, "fresh_write", "srm");
   file_put(cand[1], lane_dir, "fresh_write", "srm");
   session_start("fresh_write", bin);
   check(save_backups_record_path(rec, sizeof(rec), exp) > 0, __LINE__,
         "start_fresh_survives_record_write: no record path for %s", exp);
   check(fresh_offered() == 2, __LINE__,
         "start_fresh_survives_record_write: %u offered",
         (unsigned)fresh.num);
   if (start_fresh_ok("start_fresh_survives_record_write", 2))
   {
#ifdef HAVE_THREADS
      strlcpy(vfs_watch, rec, sizeof(vfs_watch));
      retro_atomic_store_release_int(&vfs_watch_renames, 0);
      retro_atomic_store_release_int(&vfs_watch_on, 1);
#endif
      sram = (unsigned char*)runloop_state_get_ptr()->current_core
         .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
      if (sram)
         memcpy(sram, changed, SRM_SIZE);
      command_event(CMD_EVENT_SAVE_FILES, NULL);
#ifdef HAVE_THREADS
      {
         /* Read once the first record write since landed */
         unsigned i;
         int writes = 0;
         for (i = 0; i < 10000
               && !(writes = retro_atomic_load_acquire_int(
                     &vfs_watch_renames)); i++)
         {
            iterate_once();
            retro_sleep(1);
         }
         declined = fresh_declined(rec, &num);
         check(writes && declined && file_holds(exp, changed), __LINE__,
               "start_fresh_survives_record_write: %d record writes, the "
               "record declines %u (want 2), E %s", writes, num,
               file_holds(exp, changed) ? "written" : "not written");
         retro_atomic_store_release_int(&vfs_watch_on, 0);
      }
#endif
   }
   menu_entries_flush_stack(NULL, 0);
   session_close();
   config_get_ptr()->uints.autosave_interval = 0;
   declined = fresh_declined(rec, &num);
   check(declined, __LINE__,
         "start_fresh_survives_record_write: after the close the record "
         "declines %u, want 2", num);
#ifdef HAVE_THREADS
   printf("[%s] start_fresh_survives_record_write\n",
         failures == before ? "ok" : "FAIL");
#else
   printf("[%s] start_fresh_survives_record_write (no threads: the close "
         "writes the record)\n", failures == before ? "ok" : "FAIL");
#endif
}

/* Search Another Folder... */

/* The menu's list */
static menu_rows_t *menu_list_now(void)
{
   return MENU_LIST_GET_SELECTION(menu_state_get_ptr()->entries.list, 0);
}

/* The menu's row of type @type, shown as @shown unless NULL; -1 */
static int menu_row(unsigned type, const char *shown)
{
   size_t i;
   menu_rows_t *list = menu_list_now();
   for (i = 0; list && i < list->size; i++)
      if (     list->list[i].type == type
            && (!shown || string_is_equal(list->list[i].path, shown)))
         return (int)i;
   return -1;
}

/* OK on the menu's row @at, as the menu runs it */
static void menu_ok(int at)
{
   menu_rows_t *list         = menu_list_now();
   menu_file_list_cbs_t *cbs = (menu_file_list_cbs_t*)
      list->list[at].actiondata;
   menu_state_get_ptr()->selection_ptr = (size_t)at;
   if (cbs && cbs->action_ok)
      cbs->action_ok(list->list[at].path, list->list[at].label,
            list->list[at].type, (size_t)at, list->list[at].entry_idx);
}

/* The folder search_run() enters */
static char search_name[64];

/* The browser lists search_name */
static bool search_listed(void)
{
   const char *label = NULL;
   menu_entries_get_last_stack(NULL, &label, NULL, NULL, NULL);
   return    string_is_equal(label, SEARCH_LABEL)
          && menu_row(FILE_TYPE_DIRECTORY, search_name) >= 0;
}

/* The browser is inside search_name */
static bool search_inside(void)
{
   const char *path  = NULL;
   const char *label = NULL;
   menu_entries_get_last_stack(&path, &label, NULL, NULL, NULL);
   return    string_is_equal(label, SEARCH_LABEL) && path
          && strstr(path, search_name)
          && menu_row(FILE_TYPE_SAVE_SEARCH_DIRECTORY, NULL) >= 0;
}

/* Save Backups' Search row, then the folder @name in the content's
 * folder the browser opens at, then Use This Directory there; frames
 * until Save Backups is back with @cand's row and the search is done.
 * Frames with a save load hold into *@held, notices into *@told. */
static bool search_run(const char *lane, const char *name, const char *cand,
      unsigned *held, unsigned *told)
{
   int at;
   unsigned i;
   unsigned before = notices;
   *held           = 0;
   *told           = 0;
   if (!row_ok(lane, SEARCH_LABEL))
      return false;
   strlcpy(search_name, name, sizeof(search_name));
   run_until(search_listed);
   at = menu_row(FILE_TYPE_DIRECTORY, name);
   check(at >= 0, __LINE__, "%s: the browser lists no %s", lane, name);
   if (at < 0)
      return false;
   menu_ok(at);
   run_until(search_inside);
   at = menu_row(FILE_TYPE_SAVE_SEARCH_DIRECTORY, NULL);
   check(at >= 0 && search_inside(), __LINE__,
         "%s: no Use This Directory in %s", lane, name);
   if (at < 0)
      return false;
   menu_ok(at);
   for (i = 0; i < 10000 && !(list_open() && queue_empty()
            && row_of(menu_list_now(), cand) >= 0); i++)
   {
      iterate_once();
      if (runloop_state_get_ptr()->save_load_hold)
         (*held)++;
      retro_sleep(1);
   }
   /* The callback and the rebuild after the task left the queue */
   for (i = 0; i < 5; i++)
   {
      iterate_once();
      if (runloop_state_get_ptr()->save_load_hold)
         (*held)++;
   }
   *told = notices - before;
   check(list_open() && row_of(menu_list_now(), cand) >= 0, __LINE__,
         "%s: Save Backups is not back with %s", lane, cand);
   return list_open();
}

/* The open list's found rows: one, @cand, offered as searched */
static void search_found_check(const char *lane, const char *cand)
{
   size_t i;
   unsigned rows                       = 0;
   menu_rows_t *list                   = menu_list_now();
   const struct save_found_list *found = save_find_found();
   for (i = 0; list && i < list->size; i++)
      if (list->list[i].type == MENU_SETTING_ITEM_SAVE_BACKUP)
         rows++;
   check(rows == 1 && row_of(list, cand) >= 0, __LINE__,
         "%s: %u rows, want 1 for %s", lane, rows, cand);
   check(   found && found->num == 1
         && string_is_equal(found->found[0].path, cand)
         && (found->found[0].flags & SAVE_FOUND_SEARCHED), __LINE__,
         "%s: %u found (%s, flags %u), want %s searched", lane,
         found ? (unsigned)found->num : 0,
         found && found->num ? found->found[0].path : "",
         found && found->num ? found->found[0].flags : 0, cand);
}

/* The save missing, nothing found: the entry, and in its list Found
 * Elsewhere's header and the Search row alone */
static void lane_search_entry_when_missing(void)
{
   char bin[PATH_MAX_LENGTH];
   menu_rows_t *list;
   unsigned before = failures;

   session_start("search_entry", bin);
   check(!save_find_count(), __LINE__,
         "search_entry_when_missing: %u rows counted",
         (unsigned)save_find_count());
   check(entry_shown("search_entry_when_missing"), __LINE__,
         "search_entry_when_missing: no Save Backups row with the save "
         "missing");
   list = backups_list();
   check(list && list->size == 2, __LINE__,
         "search_entry_when_missing: %u rows, want 2",
         list ? (unsigned)list->size : 0);
   if (list && list->size == 2)
   {
      check_header(list, 0, MENU_ENUM_LABEL_VALUE_SAVE_BACKUPS_FOUND);
      check(   string_is_equal(list->list[1].label, SEARCH_LABEL)
            && string_is_equal(list->list[1].path,
               "Search Another Folder..."), __LINE__,
            "search_entry_when_missing: row 1 is \"%s\" (%s); want the "
            "Search row", list->list[1].path, list->list[1].label);
   }
   menu_rows_free(list);
   session_close();
   printf("[%s] search_entry_when_missing\n",
         failures == before ? "ok" : "FAIL");
}

/* The save missing at the load; X/<stem>.srm found by searching X:
 * one row, offered; nothing copied, told or held, E (the fresh image the
 * load wrote) and X's file as they were */
static void lane_search_another_folder(void)
{
   unsigned held, told;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   char cand[PATH_MAX_LENGTH];
   int64_t exp_size;
   int64_t mtime         = 0;
   int64_t mtime_now     = 0;
   int64_t exp_mtime     = 0;
   int64_t exp_mtime_now = 0;
   unsigned found        = found_told;
   unsigned before       = failures;

   fill_pathname_join(exp, saves_dir, "search.srm", sizeof(exp));
   fill_pathname_join(dir, lane_dir, "picked", sizeof(dir));
   file_put(cand, dir, "search", "srm");
   path_get_mtime(cand, &mtime);
   session_start("search", bin);
   check(!save_find_found(), __LINE__,
         "search_another_folder: %s found at the load", cand);
   exp_size = path_get_size(exp);
   path_get_mtime(exp, &exp_mtime);
   if (search_run("search_another_folder", "picked", cand, &held, &told))
      search_found_check("search_another_folder", cand);
   path_get_mtime(cand, &mtime_now);
   path_get_mtime(exp, &exp_mtime_now);
   check(   path_get_size(exp) == exp_size && exp_mtime_now == exp_mtime
         && !file_holds(exp, pattern), __LINE__,
         "search_another_folder: %s was written", exp);
   check(file_holds(cand, pattern) && mtime_now == mtime, __LINE__,
         "search_another_folder: %s changed", cand);
   check(!held && !told && found_told == found, __LINE__,
         "search_another_folder: %u frames held, %u notices", held, told);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   printf("[%s] search_another_folder\n",
         failures == before ? "ok" : "FAIL");
}

/* As search_another_folder, the save written before the search: still
 * searched for, left as written */
static void lane_search_after_progress(void)
{
   unsigned i, held, told;
   unsigned char *sram;
   char bin[PATH_MAX_LENGTH];
   char exp[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   char cand[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(exp, saves_dir, "progress.srm", sizeof(exp));
   fill_pathname_join(dir, lane_dir, "picked", sizeof(dir));
   file_put(cand, dir, "progress", "srm");
   session_start("progress", bin);
   sram = (unsigned char*)runloop_state_get_ptr()->current_core
      .retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
   if (sram)
      memcpy(sram, changed, SRM_SIZE);
   command_event(CMD_EVENT_SAVE_FILES, NULL);
   for (i = 0; i < 10000 && !file_holds(exp, changed); i++)
   {
      iterate_once();
      retro_sleep(1);
   }
   check(file_holds(exp, changed), __LINE__,
         "search_after_progress: %s not written", exp);
   if (search_run("search_after_progress", "picked", cand, &held, &told))
      search_found_check("search_after_progress", cand);
   /* Its own folder: E is no candidate of itself */
   check(runloop_save_find_extra(saves_dir), __LINE__,
         "search_after_progress: no search of %s", saves_dir);
   queue_wait();
   for (i = 0; i < 5; i++)
      iterate_once();
   search_found_check("search_after_progress", cand);
   check(file_holds(exp, changed) && file_holds(cand, pattern), __LINE__,
         "search_after_progress: %s or %s changed", exp, cand);
   check(!held && !told, __LINE__,
         "search_after_progress: %u frames held, %u notices", held, told);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   printf("[%s] search_after_progress\n",
         failures == before ? "ok" : "FAIL");
}

/* X searched twice: one row; the second search finds no other save
 * and says so */
static void lane_search_twice(void)
{
   unsigned i, held, told, none;
   char bin[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   char cand[PATH_MAX_LENGTH];
   unsigned before = failures;

   fill_pathname_join(dir, lane_dir, "picked", sizeof(dir));
   file_put(cand, dir, "twice", "srm");
   session_start("twice", bin);
   none = none_told;
   if (search_run("search_twice", "picked", cand, &held, &told))
   {
      check(none_told == none, __LINE__,
            "search_twice: the first search said it found none");
      if (search_run("search_twice", "picked", cand, &held, &told))
         search_found_check("search_twice", cand);
   }
   queue_wait();
   for (i = 0; i < 5; i++)
      iterate_once();
   check(none_told == none + 1, __LINE__,
         "search_twice: %u notices that it found none, want 1",
         none_told - none);
   menu_entries_flush_stack(NULL, 0);
   session_close();
   printf("[%s] search_twice\n", failures == before ? "ok" : "FAIL");
}

#define LANE(name) { #name, lane_##name }

/* Another core's save has a record of the same content, so it qualifies
 * for automatic adoption. Its RTC accompanies it when the core has one. */
static void discovery_candidate(char *cand, const char *stem, bool rtc)
{
   char path[PATH_MAX_LENGTH];
   char text[128];
   struct save_record r;
   memset(&r, 0, sizeof(r));
   file_put(cand, other_saves, stem, "srm");
   if (rtc)
      file_put(path, other_saves, stem, "rtc");
   snprintf(text, sizeof(text), "game %s", stem);
   r.save         = cand;
   r.system       = (char*)"Save Test";
   r.core_name    = (char*)"other_core";
   r.core_version = (char*)"1";
   r.content_size = (int64_t)strlen(text);
   r.crc          = encoding_crc32(0, (const uint8_t*)text, strlen(text));
   r.has_crc      = true;
   check(   save_backups_record_path_in(path, sizeof(path),
               dir_get_ptr(RARCH_DIR_SAVEFILE_BASE), cand)
         && save_backups_record_write(path, &r, NULL, false),
         __LINE__, "could not record %s", cand);
}

static void discovery_zero_size(const char *stem, bool empty,
      bool unreadable, bool late)
{
   unsigned before = failures;
   discovery_candidate(discovery.candidate, stem, false);
   file_put(discovery.expected, saves_dir, stem, "srm");
   if (late)
      filestream_delete(discovery.expected);
   else
      filestream_write_file(discovery.expected, changed, empty ? 0 : SRM_SIZE);
   vfs_document_read_fails = unreadable;
   retro_atomic_store_relaxed_int(&vfs_document_late, late);
   retro_atomic_store_release_int(&vfs_document_on, 1);
   session_start(stem, discovery.bin);
   check(file_holds(discovery.expected, empty ? pattern : changed), __LINE__,
         "%s: expected save %s", stem,
         empty ? "was not adopted" : "was replaced");
   if (late)
   {
      const struct save_found_list *found = save_find_found();
      check(   found && found->num == 1
            && !(found->found[0].flags & SAVE_FOUND_COPIED), __LINE__,
            "%s: candidate not offered after destination appeared", stem);
   }
   check(file_holds(discovery.candidate, pattern), __LINE__,
         "%s: candidate changed", stem);
   session_close();
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", stem);
}

static void lane_discovery_zero_size(void)
{
   env_set("SAVE_E2E_IN_MEMORY", "1");
   discovery_zero_size("zero_size_nonempty", false, false, false);
   discovery_zero_size("zero_size_unreadable", false, true, false);
   discovery_zero_size("zero_size_empty", true, false, false);
   discovery_zero_size("zero_size_late", false, false, true);
   env_set("SAVE_E2E_IN_MEMORY", "");
}

static void discovery_arrival(const char *stem, bool rtc)
{
   char name[128];
   const struct save_found_list *found;
   unsigned before = failures;
   bool offered = false;
   size_t i;
   discovery_candidate(discovery.candidate, stem, rtc);
   snprintf(name, sizeof(name), "%s.srm", stem);
   fill_pathname_join(discovery.expected, saves_dir, name,
         sizeof(discovery.expected));
   fill_pathname(vfs_publish_destination, discovery.expected,
         rtc ? ".rtc" : ".srm", sizeof(vfs_publish_destination));
   check(filestream_atomic_temp_name(vfs_publish_temp, sizeof(vfs_publish_temp),
         vfs_publish_destination), __LINE__, "%s: no temporary name", stem);
   vfs_publish_size = rtc ? 16 : SRM_SIZE;
   retro_atomic_store_release_int(&vfs_publish_arrival, 1);
   env_set("SAVE_E2E_RTC", rtc ? "16" : "");
   session_start(stem, discovery.bin);
   check(!retro_atomic_load_acquire_int(&vfs_publish_arrival), __LINE__,
         "%s: discovery did not stage the copy", stem);
   retro_atomic_store_release_int(&vfs_publish_arrival, 0);
   check(file_is(vfs_publish_destination, changed, vfs_publish_size),
         __LINE__, "%s: discovery overwrote the arriving save", stem);
   check(!path_is_valid(vfs_publish_temp), __LINE__,
         "%s: discovery left the staged copy", stem);
   check(file_holds(discovery.candidate, pattern), __LINE__,
         "%s: discovery changed the candidate", stem);
   if (rtc)
   {
      check(file_holds(discovery.expected, pattern), __LINE__,
            "%s: the SRAM was not adopted", stem);
      snprintf(name, sizeof(name), "%s.rtc", stem);
      fill_pathname_join(discovery.candidate, other_saves, name,
            sizeof(discovery.candidate));
      check(file_holds(discovery.candidate, pattern), __LINE__,
            "%s: discovery changed the RTC candidate", stem);
   }
   found = save_find_found();
   for (i = 0; found && i < found->num; i++)
      if (     string_is_equal(found->found[i].path, discovery.candidate)
            && !(found->found[i].flags & SAVE_FOUND_COPIED))
         offered = true;
   check(offered, __LINE__, "%s: candidate was not offered", stem);
   session_close();
   env_set("SAVE_E2E_RTC", "");
   printf("[%s] %s\n", failures == before ? "ok" : "FAIL", stem);
}

static void lane_discovery_arrival(void)
{
   env_set("SAVE_E2E_IN_MEMORY", "1");
   discovery_arrival("arrival_during_sram", false);
   discovery_arrival("arrival_during_rtc", true);
   env_set("SAVE_E2E_IN_MEMORY", "");
}

static void lane_discovery_retired_before_publish(void)
{
   unsigned before = failures;
   bool threaded = tasks_threaded(false);
   discovery_candidate(discovery.candidate, "discovery_retired", false);
   fill_pathname_join(discovery.expected, saves_dir, "discovery_retired.srm",
         sizeof(discovery.expected));
   check(filestream_atomic_temp_name(vfs_publish_temp, sizeof(vfs_publish_temp),
         discovery.expected), __LINE__, "no temporary name");
   vfs_publish_size = 0;
   retro_atomic_store_release_int(&vfs_publish_arrival, 1);
   env_set("SAVE_E2E_IN_MEMORY", "1");
   session_start("discovery_retired", discovery.bin);
   check(!retro_atomic_load_acquire_int(&vfs_publish_arrival), __LINE__,
         "discovery did not stage the copy");
   retro_atomic_store_release_int(&vfs_publish_arrival, 0);
   check(!file_holds(discovery.expected, pattern), __LINE__,
         "retired discovery published the staged copy");
   check(!path_is_valid(vfs_publish_temp), __LINE__,
         "retired discovery left its temporary file");
   session_close();
   tasks_threaded(threaded);
   env_set("SAVE_E2E_IN_MEMORY", "");
   printf("[%s] discovery_retired_before_publish\n",
         failures == before ? "ok" : "FAIL");
}

#ifndef _WIN32
static void lane_discovery_fifo(void)
{
   unsigned before = failures;
   discovery_candidate(discovery.candidate, "discovery_fifo", false);
   fill_pathname_join(discovery.expected, saves_dir, "discovery_fifo.srm",
         sizeof(discovery.expected));
   if (mkfifo(discovery.expected, 0600) != 0)
   {
      check(false, __LINE__, "could not create the FIFO");
      return;
   }
   discovery_fifo = true;
   env_set("SAVE_E2E_IN_MEMORY", "1");
   alarm(10);
   session_start("discovery_fifo", discovery.bin);
   alarm(0);
   check(!discovery_fifo && !save_find_found(), __LINE__,
         "the FIFO was treated as a missing save");
   session_close();
   env_set("SAVE_E2E_IN_MEMORY", "");
   printf("[%s] discovery_fifo\n", failures == before ? "ok" : "FAIL");
}
#endif

static void lane_discovery_save_disabled(void)
{
   char rtc[PATH_MAX_LENGTH];
   const struct save_found_list *found;
   unsigned before = failures;
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   discovery_candidate(discovery.candidate, "save_disabled", true);
   fill_pathname_join(discovery.expected, saves_dir, "save_disabled.srm",
         sizeof(discovery.expected));
   fill_pathname_join(rtc, saves_dir, "save_disabled.rtc", sizeof(rtc));
   env_set("SAVE_E2E_IN_MEMORY", "1");
   env_set("SAVE_E2E_RTC", "16");
   runloop_st->flags |= RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   session_start("save_disabled", discovery.bin);
   found = save_find_found();
   check(   found && found->num == 2
         && !(found->found[0].flags & SAVE_FOUND_COPIED)
         && !(found->found[1].flags & SAVE_FOUND_COPIED), __LINE__,
         "write-disabled discovery did not offer both files without copying");
   check(!path_is_valid(discovery.expected) && !path_is_valid(rtc), __LINE__,
         "write-disabled discovery wrote a save or RTC");

   session_close();
   runloop_st->flags &= ~RUNLOOP_FLAG_IS_SRAM_SAVE_DISABLED;
   env_set("SAVE_E2E_IN_MEMORY", "");
   env_set("SAVE_E2E_RTC", "");
   printf("[%s] discovery_save_disabled\n", failures == before ? "ok" : "FAIL");
}

static const struct
{
   const char *name;
   void (*run)(void);
} lanes[] = {
   LANE(entry_shown_when_needed),
   LANE(entry_after_copy),
   LANE(sections_and_rows),
   LANE(unsaved_rows_name_core),
   LANE(list_shrinks_while_open),
#ifdef HAVE_CLOUDSYNC
   LANE(apply_held_deletions),
#endif
   LANE(use_this_save),
#ifndef _WIN32
   LANE(use_this_save_dangling),
#endif
   LANE(use_this_save_cancel),
   LANE(use_this_save_no_confirm),
   LANE(use_this_save_fails),
   LANE(use_this_save_share_cut),
#ifdef HAVE_THREADS
   LANE(use_this_save_share_away),
#endif
   LANE(use_this_save_backup_fails),
   LANE(use_this_save_chosen_gone),
   LANE(use_this_save_chosen_kept),
   LANE(use_this_save_pruned_write_fails),
   LANE(use_this_save_state_refused),
   LANE(found_state_row_inert),
   LANE(no_content_rows_inert),
   LANE(use_this_save_twice),
   LANE(use_this_save_unpaused),
   LANE(use_this_save_autosave),
   LANE(use_this_save_flush_fails),
   LANE(use_this_save_rtc_flush_fails),
   LANE(use_this_save_flush_mended),
#ifdef HAVE_THREADS
   LANE(use_this_save_close_while_flush),
#endif
   LANE(use_this_save_close_while_job),
   LANE(use_this_save_reopen_after_job),
   LANE(use_this_save_next_launch),
   LANE(use_this_save_other_content),
   LANE(use_this_save_fails_after_close),
   LANE(use_this_save_load_only),
   LANE(use_this_save_state_in_flight),
   LANE(use_this_save_ram_state),
   LANE(use_this_save_ram_flush_failed),
   LANE(use_this_save_ram_path_missing),
   LANE(use_this_save_disabled),
   LANE(use_this_save_sync_held),
   LANE(use_this_save_cancelled),
   LANE(use_this_save_reload_during_job),
   LANE(use_this_save_entry_state),
   LANE(use_this_save_subsystem),
   LANE(use_this_save_subsystem_offered),
#if defined(CORE_INSTANCE_HAVE_CONSOLES) && defined(HAVE_DYNAMIC)
   LANE(use_this_save_session),
#endif
#ifdef HAVE_BSV_MOVIE
   LANE(use_this_save_replay),
#endif
#ifdef HAVE_NETWORKING
   LANE(use_this_save_netplay),
#endif
   LANE(use_this_save_cancel_in_write),
   LANE(use_this_save_relaunch_fails),
   LANE(use_this_save_firmware),
   LANE(start_fresh_row),
   LANE(start_fresh_no_save_file),
   LANE(start_fresh_blank_save),
   LANE(start_fresh_copies_only),
   LANE(start_fresh_survives_record_write),
   LANE(discovery_zero_size),
   LANE(discovery_arrival),
   LANE(discovery_retired_before_publish),
#ifndef _WIN32
   LANE(discovery_fifo),
#endif
   LANE(discovery_save_disabled),
   LANE(search_entry_when_missing),
   LANE(search_another_folder),
   LANE(search_after_progress),
   LANE(search_twice)
};

/* @path's file copied to @to */
static bool file_copy(const char *path, const char *to)
{
   int64_t len = 0;
   void *buf   = NULL;
   bool ok     = filestream_read_file(path, &buf, &len)
      && filestream_write_file(to, buf, len);
   free(buf);
   return ok;
}

/* An installed core of system "Save Test": @name_libretro, from @from
 * (an empty file when NULL), and its info file naming @corename */
static bool core_install(const char *cores, const char *infos,
      const char *name, const char *corename, const char *from, char *s)
{
   char file[PATH_MAX_LENGTH];
   char text[256];
   snprintf(text, sizeof(text), "%s_libretro%s", name, CORE_EXT);
   fill_pathname_join(s, cores, text, PATH_MAX_LENGTH);
   if (from ? !file_copy(from, s) : !filestream_write_file(s, "", 0))
      return false;
   snprintf(text, sizeof(text), "%s_libretro.info", name);
   fill_pathname_join(file, infos, text, sizeof(file));
   snprintf(text, sizeof(text),
         "corename = \"%s\"\nsystemname = \"Save Test\"\n"
         "supported_extensions = \"bin\"\n", corename);
   return filestream_write_file(file, text, (int64_t)strlen(text));
}

int main(int argc, char *argv[])
{
   size_t i;
   char path[PATH_MAX_LENGTH];
   char cores[PATH_MAX_LENGTH];
   char infos[PATH_MAX_LENGTH];
   char saves[PATH_MAX_LENGTH];
   char states[PATH_MAX_LENGTH];
   char cfg_path[PATH_MAX_LENGTH];
   char bin[PATH_MAX_LENGTH];
   char *rarch_argv[8] = {0};
   int rarch_argc      = 0;
   const char *only    = NULL;
   bool ran            = false;
   FILE *f;

   if (argc < 2)
   {
      fprintf(stderr, "usage: %s <empty run dir> [--lane <name>]\n",
            argv[0]);
      return 2;
   }
   for (i = 2; i + 1 < (size_t)argc; i++)
      if (string_is_equal(argv[i], "--lane"))
         only = argv[++i];
   strlcpy(run_dir, argv[1], sizeof(run_dir));
   path_mkdir(run_dir);
   path_resolve_realpath(run_dir, sizeof(run_dir), true);
   fill_pathname_join(saves, run_dir, "saves", sizeof(saves));
   if (path_is_directory(saves))
   {
      fprintf(stderr, "FAIL: %s is not empty\n", run_dir);
      return 2;
   }
   for (i = 0; i < SRM_SIZE; i++)
   {
      pattern[i] = (unsigned char)(i ^ 0x5c);
      changed[i] = (unsigned char)(i ^ 0xa3);
   }

   fill_pathname_join(cores, run_dir, "cores", sizeof(cores));
   fill_pathname_join(infos, run_dir, "info", sizeof(infos));
   fill_pathname_join(states, run_dir, "states", sizeof(states));
   path_mkdir(cores);
   path_mkdir(infos);
   fill_pathname_join(saves_dir, saves, "save_e2e", sizeof(saves_dir));
   fill_pathname_join(other_saves, saves, "Other Core", sizeof(other_saves));
   fill_pathname_join(other_states, states, "Other Core",
         sizeof(other_states));
   path_mkdir(saves_dir);

   /* The core built next to this binary */
   fill_pathname_basedir(path, argv[0], sizeof(path));
   fill_pathname_join(path, path, "save_e2e_core.so", sizeof(path));
   if (     !core_install(cores, infos, "save_e2e", "save_e2e", path,
               core_path)
         || !core_install(cores, infos, "other_core", "Other Core", NULL,
               bin))
   {
      fprintf(stderr, "FAIL: could not install the cores from %s\n", path);
      return 1;
   }

   fill_pathname_join(cfg_path, run_dir, "harness.cfg", sizeof(cfg_path));
   if (!(f = fopen(cfg_path, "wb")))
      return 1;
   fprintf(f, "video_driver = \"null\"\n");
   fprintf(f, "audio_driver = \"null\"\n");
   fprintf(f, "audio_enable = \"false\"\n");
   fprintf(f, "input_driver = \"null\"\n");
   fprintf(f, "input_joypad_driver = \"test\"\n");
   fprintf(f, "midi_driver = \"null\"\n");
   fprintf(f, "microphone_driver = \"null\"\n");
   fprintf(f, "menu_driver = \"rgui\"\n");
   fprintf(f, "video_threaded = \"false\"\n");
   fprintf(f, "pause_nonactive = \"false\"\n");
   fprintf(f, "menu_pause_libretro = \"false\"\n");
   fprintf(f, "config_save_on_exit = \"false\"\n");
   fprintf(f, "libretro_directory = \"%s\"\n", cores);
   fprintf(f, "libretro_info_path = \"%s\"\n", infos);
   fprintf(f, "core_info_cache_enable = \"false\"\n");
   fprintf(f, "savefile_directory = \"%s\"\n", saves);
   fprintf(f, "savestate_directory = \"%s\"\n", states);
   fprintf(f, "sort_savefiles_enable = \"true\"\n");
   fprintf(f, "sort_savestates_enable = \"true\"\n");
   fprintf(f, "sort_savefiles_by_content_enable = \"false\"\n");
   fprintf(f, "sort_savestates_by_content_enable = \"false\"\n");
   fprintf(f, "savestate_auto_save = \"false\"\n");
   fprintf(f, "savestate_auto_load = \"false\"\n");
   fprintf(f, "autosave_interval = \"0\"\n");
   fprintf(f, "core_assets_directory = \"%s/assets\"\n", run_dir);
   fill_pathname_join(path, run_dir, "config", sizeof(path));
   fprintf(f, "rgui_config_directory = \"%s\"\n", path);
   fclose(f);
   /* The recovery folders under the run dir, not the user's:
    * <config> by the setting above, <app data> by these */
   env_set("XDG_CONFIG_HOME", path);
   env_set("APPDATA", path);

   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);
   runloop_msg_queue_init();

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;
   if (getenv("HARNESS_VERBOSE"))
      rarch_argv[rarch_argc++] = (char*)"-v";

   /* No playlist folder in the current directory, and no history */
   retroarch_user_dirs_hold();
   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }
   run_until(queue_empty);
   vfs_install();
   vfs_calls = 0;
   path_is_valid(cfg_path);
   check(vfs_calls == 1, __LINE__, "the file call counter saw %u calls of 1",
         vfs_calls);

   /* A first load sets the copy folders the lanes' copies go to */
   fill_pathname_join(lane_dir, run_dir, "first", sizeof(lane_dir));
   session_start("first", bin);
   session_close();

   for (i = 0; i < sizeof(lanes) / sizeof(lanes[0]); i++)
   {
      if (only && !string_is_equal(only, lanes[i].name))
         continue;
      fill_pathname_join(lane_dir, run_dir, lanes[i].name, sizeof(lane_dir));
      lanes[i].run();
      ran = true;
   }
   check(ran, __LINE__, "no lane named %s", only ? only : "");

   main_exit(NULL);
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("all lanes pass\n");
   return 0;
}
