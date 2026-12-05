/* save.c's autosave worker and close-time write over real files, the
 * worker's through a test VFS that can cut a write short or refuse a
 * rename.  Build with function sections and --gc-sections: only what
 * the lanes reach of save.c is linked. */

/* The *_impl functions and the VFS callbacks share a handle type only
 * under VFS_FRONTEND. */
#define VFS_FRONTEND

#include <stdio.h>
#include <stdarg.h>
#include <retro_timers.h>
#include <lists/dir_list.h>
#include <vfs/vfs_implementation.h>

#define filestream_write_file_atomic_synced test_write_atomic_synced
#define filestream_atomic_in_place test_atomic_in_place
#ifdef HAVE_THREADS
/* save.c's owing goes through these, so a worker can stop just before
 * it owes a copy: see stall_owing(). */
#include <retro_atomic.h>
static int real_fetch_or(retro_atomic_int_t *p, int v)
{
   return retro_atomic_fetch_or_int(p, v);
}
static int real_cas(retro_atomic_int_t *p, int expected, int desired)
{
   return retro_atomic_cas_int(p, expected, desired);
}
static int test_fetch_or(retro_atomic_int_t *p, int v);
static int test_cas(retro_atomic_int_t *p, int expected, int desired);
#undef retro_atomic_fetch_or_int
#undef retro_atomic_cas_int
#define retro_atomic_fetch_or_int(p, v) test_fetch_or((p), (v))
#define retro_atomic_cas_int(p, e, d) test_cas((p), (e), (d))
#define sthread_create test_sthread_create
#define sthread_join test_sthread_join
#define cpu_features_get_time_usec test_time_usec
#define retro_eventcount_commit_wait test_commit_wait
#define retro_eventcount_commit_wait_timeout test_commit_wait_timeout
/* The busy cap's 60 s, set per lane: 0 (writes whenever the image
 * differs, as the lanes before the cadence expect) unless a lane sets
 * it before it starts a worker. */
static long long test_busy_usec = 0;
#define AUTOSAVE_BUSY_USEC test_busy_usec
#endif
#include "../../../save.c"
#undef filestream_write_file_atomic_synced
#undef filestream_atomic_in_place
bool filestream_write_file_atomic_synced(const char *path, const void *data,
      int64_t size);
bool filestream_atomic_in_place(const char *path);
#ifdef HAVE_THREADS
#undef sthread_create
#undef sthread_join
#undef cpu_features_get_time_usec
#undef retro_eventcount_commit_wait
#undef retro_eventcount_commit_wait_timeout
sthread_t *sthread_create(void (*thread_func)(void*), void *userdata);
void sthread_join(sthread_t *thread);
void retro_eventcount_commit_wait(retro_eventcount_t *ec, int key);
bool retro_eventcount_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us);
retro_time_t cpu_features_get_time_usec(void);
#endif

#define SAVE        "game.srm"
#define WORKER_TEMP SAVE ".auto.tmp"
#define CLOSE_TEMP  SAVE ".tmp"
/* A save name with room for ".tmp" in a name's 255 bytes, and none
 * for ".auto.tmp" */
#define LONG_SAVE_LEN 250
#define NAME_LEN_MAX  255
#define BIG         8192

static int failures;
/* Main thread only, between lanes */
static const char *lane_now = "start-up";
static const char *lane_only;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s: %s\n", __FILE__, __LINE__, \
               lane_now, msg); \
         failures++; \
      } \
   } while (0)

/* With an argument, only the lanes whose name has it in */
#define LANE(fn) \
   do { \
      if (!lane_only || strstr(#fn, lane_only)) \
      { \
         lane_now = #fn; \
         fn(); \
      } \
   } while (0)

/* What the core reports for RETRO_MEMORY_SAVE_RAM and RETRO_MEMORY_RTC */
static void  *core_data;
static size_t core_size;
static void  *rtc_data;
static size_t rtc_size;
/* And a session's console 1 for its save RAM; NULL while it is not up */
static void  *console1_data;
/* Main thread only */
static unsigned memory_reads;

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   memory_reads++;
   if (RUNLOOP_MEMORY_CONSOLE(info->id))
   {
      info->data = RUNLOOP_MEMORY_TYPE(info->id) == RETRO_MEMORY_SAVE_RAM
         ? console1_data : NULL;
      info->size = info->data ? BIG : 0;
      return true;
   }
   info->data = info->id == RETRO_MEMORY_SAVE_RAM ? core_data
      : info->id == RETRO_MEMORY_RTC ? rtc_data : NULL;
   info->size = info->id == RETRO_MEMORY_SAVE_RAM ? core_size
      : info->id == RETRO_MEMORY_RTC ? rtc_size : 0;
   return true;
}

/* Log lines, each led by its level: I, W or E.  Workers log too. */
#define MAX_LOG 128
static char log_lines[MAX_LOG][320];
static unsigned log_num;
#ifdef HAVE_THREADS
static slock_t *log_lock;
#define LOG_LOCK()   slock_lock(log_lock)
#define LOG_UNLOCK() slock_unlock(log_lock)
#else
#define LOG_LOCK()
#define LOG_UNLOCK()
#endif

static void log_line(char level, const char *fmt, va_list ap)
{
   LOG_LOCK();
   if (log_num < MAX_LOG)
   {
      log_lines[log_num][0] = level;
      vsnprintf(log_lines[log_num] + 1, sizeof(log_lines[0]) - 1, fmt, ap);
      log_num++;
   }
   LOG_UNLOCK();
}

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('I', fmt, ap);
   va_end(ap);
}

static void notice_log_check(const char *line);

void RARCH_WARN(const char *fmt, ...)
{
   size_t len = 3 * PATH_MAX_LENGTH;
   char *line = (char*)malloc(len);
   va_list ap;
   va_start(ap, fmt);
   log_line('W', fmt, ap);
   va_end(ap);
   if (!line)
      return;
   va_start(ap, fmt);
   vsnprintf(line, len, fmt, ap);
   va_end(ap);
   notice_log_check(line);
   free(line);
}

void RARCH_ERR(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('E', fmt, ap);
   va_end(ap);
}

/* Lines logged at @level that hold @text. */
static unsigned logged(char level, const char *text)
{
   unsigned i, n = 0;
   LOG_LOCK();
   CHECK(log_num < MAX_LOG, "the log filled up");
   for (i = 0; i < log_num; i++)
      if (log_lines[i][0] == level && strstr(log_lines[i] + 1, text))
         n++;
   LOG_UNLOCK();
   return n;
}

/* The notices that tell where their file's copy is: in Save Backups
 * on screen, the folder in the log */
static bool notice_names_dir(int msg)
{
   return msg == MSG_SAVE_WRITE_RECOVERED || msg == MSG_SAVES_WRITE_RECOVERED
      || msg == MSG_SAVE_RECOVERY_NEWER
      || msg == MSG_SAVE_CHANGED_ELSEWHERE;
}

/* Each message is "msg<n> %s", so a notice tells which it was */
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   static char ring[8][32];
   static unsigned next;
   char *s = ring[next++ & 7];
   snprintf(s, sizeof(ring[0]), "msg%d %%s", (int)msg);
   return s;
}

#define MAX_NOTICES 32
static int notice_ids[MAX_NOTICES];
static unsigned notice_num;
/* Notices naming a folder without their file in it */
static unsigned notice_dir_wrong;
/* The last notice; with notice_dir_unchecked its folder isn't checked */
static char notice_last[64];
static bool notice_dir_unchecked;
static unsigned copies(const char *dir, enum save_backup_reason reason,
      char *newest, size_t len);

static unsigned state_changes;
void runloop_savestate_files_changed(void) { state_changes++; }

/* runloop.c's notice of a left-out save item */
void runloop_save_items_notice(const char *name)
{
   (void)name;
}

/* A copy of the file named @name for @reason below @dir, in a backups
 * or recovery folder (@in: @dir is in one) */
static bool copy_below(const char *dir, const char *name,
      enum save_backup_reason reason, bool in)
{
   size_t i;
   bool found               = false;
   struct dir_listing *list = dir_paths_new(dir, NULL, true, true, false,
         false);
   for (i = 0; list && !found && i < list->size; i++)
   {
      struct save_backup_name parsed;
      const char *p = list->entries[i].name;
      if (list->entries[i].type == RARCH_DIRECTORY)
         found = copy_below(p, name, reason, in
               || string_is_equal(path_basename(p), SAVE_BACKUPS_DIR)
               || string_is_equal(path_basename(p),
                  SAVE_BACKUPS_RECOVERY_DIR));
      else
         found =    in
                 && save_backups_parse(path_basename(p), &parsed)
                 && parsed.reason == reason
                 && save_backups_copy_of(path_basename(p), name);
   }
   dir_listing_free(list);
   return found;
}

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   int id = atoi(msg + 3);
   (void)len;
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
   if (notice_num < MAX_NOTICES)
      notice_ids[notice_num++] = id;
   strlcpy(notice_last, msg, sizeof(notice_last));
   /* Logged or not, a copy of its file is there to be listed */
   if (     notice_names_dir(id) && !notice_dir_unchecked
         && !copy_below(".", strchr(msg, ' ') + 1,
               id == MSG_SAVE_CHANGED_ELSEWHERE
               ? SAVE_BACKUP_CHANGED_ELSEWHERE : SAVE_BACKUP_UNSAVED,
               false))
   {
      fprintf(stderr, "notice without its copy: %s: %s\n", lane_now, msg);
      notice_dir_wrong++;
   }
}

/* A notice's log line, "[SRAM] msg<n> <name> ("<path>" -> "<folder>")":
 * one naming its folder has its file there */
static void notice_log_check(const char *line)
{
   char dir[PATH_MAX_LENGTH];
   const char *at, *end;
   int msg;
   if (strncmp(line, "[SRAM] msg", 10) || notice_dir_unchecked)
      return;
   msg = atoi(line + 10);
   if (!notice_names_dir(msg))
      return;
   at  = strstr(line, "\" -> \"");
   end = at ? strrchr(at + 6, '"') : NULL;
   if (end && end > at + 6 && (size_t)(end - at - 6) < sizeof(dir))
   {
      memcpy(dir, at + 6, end - at - 6);
      dir[end - at - 6] = '\0';
      if (copies(dir, msg == MSG_SAVE_CHANGED_ELSEWHERE
               ? SAVE_BACKUP_CHANGED_ELSEWHERE : SAVE_BACKUP_UNSAVED,
               NULL, 0))
         return;
   }
   fprintf(stderr, "notice names the wrong folder: %s: %s", lane_now, line);
   notice_dir_wrong++;
}

static unsigned notices(enum msg_hash_enums msg)
{
   unsigned i, n = 0;
   for (i = 0; i < notice_num; i++)
      if (notice_ids[i] == (int)msg)
         n++;
   return n;
}

/* Lines logged as a warning that are the notice @msg. */
static unsigned logged_msg(enum msg_hash_enums msg)
{
   char text[32];
   snprintf(text, sizeof(text), "msg%d ", (int)msg);
   return logged('W', text);
}

static runloop_state_t runloop_st;

runloop_state_t *runloop_state_get_ptr(void)
{
   return &runloop_st;
}

static video_driver_state_t video_st;

video_driver_state_t *video_state_get_ptr(void)
{
   return &video_st;
}

static unsigned synced_writes;

/* As task_save.c's, counting synced writes */
bool content_finish_tmp(const char *path, bool ok, bool sync)
{
   int  ret;
   char tmp_path[PATH_MAX_LENGTH];
   if (sync)
      synced_writes++;
   if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
      return (sync
            ? filestream_finish_atomic_synced(path, ok)
            : filestream_finish_atomic(path, ok)) == 0;
   ret = sync
      ? filestream_finish_atomic_synced(path, ok)
      : filestream_finish_atomic_temp(path, tmp_path, ok);
   if (ret == 1 && path_is_valid(path))
      filestream_delete(tmp_path);
   return ret == 0;
}

/* As task_save.c's: a link's target */
size_t content_write_target(char *s, size_t len, const char *path)
{
   const char *url = strstr(path, "://");
   size_t _len     = strlcpy(s, path, len);
   if (_len >= len)
      return 0;
   if (     url && url - path > 1
         && strcspn(path, "/\\") == (size_t)(url - path) + 1)
      return _len;
   /* A resolved name cut to fit names another file: the path as given */
   if (     path_resolve_realpath(s, len, true)
         && (_len = strlen(s)) + 1 >= len)
      _len = strlcpy(s, path, len);
   return _len;
}

/* The save stands in for one on smb:// or nfs:// (no rename): written
 * in place, as file_stream.c writes those (filestream_atomic_test). */
static bool in_place_saves;

bool test_atomic_in_place(const char *path)
{
   return   (in_place_saves && string_is_equal(path_basename(path), SAVE))
         || filestream_atomic_in_place(path);
}

/* A recovery file already made can't be written again: set only while
 * the worker waits for its next image. */
static bool refuse_recovery_rewrite;

bool test_write_atomic_synced(const char *path, const void *data,
      int64_t size)
{
   synced_writes++;
   if (refuse_recovery_rewrite && strstr(path, "recovery"))
      return false;
   if (in_place_saves && test_atomic_in_place(path))
   {
      RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      bool ok  = f && filestream_write(f, data, size) == size;
      if (f && filestream_close(f) != 0)
         ok = false;
      return ok;
   }
   return filestream_write_file_atomic_synced(path, data, size);
}

/* The test VFS: the built-in one, counting opens of the save's own
 * files for writing and cutting each at cut_at bytes, or refusing
 * their renames, and with fat_mtime reporting mtimes in 2 s steps as
 * FAT does. Copies and recovery files are written as usual. */
#define MAX_OPEN 8
#ifdef HAVE_THREADS
static slock_t *vfs_lock;
#define VFS_LOCK()   slock_lock(vfs_lock)
#define VFS_UNLOCK() slock_unlock(vfs_lock)
#else
#define VFS_LOCK()
#define VFS_UNLOCK()
#endif
static struct retro_vfs_file_handle *open_files[MAX_OPEN];
static int64_t open_written[MAX_OPEN];
static int64_t cut_at;
static bool refuse_rename;
/* Every open of the save's files for writing refused, as in a folder
 * that takes no writes; the main thread's still counted */
static bool unwritable;
/* The save the test VFS watches and its temporaries: SAVE's, or a
 * long-named lane's (long_save()) */
static char save_name[NAME_LEN_MAX + 1]    = SAVE;
static char worker_temp[NAME_LEN_MAX + 16] = WORKER_TEMP;
static char close_temp[NAME_LEN_MAX + 16]  = CLOSE_TEMP;
static unsigned write_opens;
/* Handles open for writing on the save itself; a second one opened
 * while one is open sets save_overlap. */
static struct retro_vfs_file_handle *save_writers[MAX_OPEN];
static bool save_overlap;
/* What reached the save, in order: each image's first byte. */
static char put_log[16];
static unsigned put_num;
#ifdef HAVE_THREADS
static uintptr_t main_thread;
static unsigned main_write_opens;
static unsigned worker_save_opens;

/* The worker stops in its stat of the save (1), in opening its
 * temporary (2), after renaming it (3), after its first open of the
 * save itself for writing (6) or a later one (7), just before it
 * owes the first save its cut (8) or blanked (9) copy, before it
 * opens the save to read it (10), just before it claims the first
 * save's cut copy (11), before it opens a recovery file to write it
 * (12), or just before it owes the first save its changed-elsewhere
 * copy (13), until stall_mode changes; the main thread never stops. */
static retro_atomic_int_t stall_mode;
static retro_atomic_int_t stalled;

static void stall_here(int mode)
{
   if (     sthread_get_current_thread_id() == main_thread
         || retro_atomic_load_acquire_int(&stall_mode) != mode)
      return;
   retro_atomic_store_release_int(&stalled, 1);
   while (retro_atomic_load_acquire_int(&stall_mode) == mode)
      retro_sleep(1);
}

/* The owed word stall modes 8 and 9 watch */
static retro_atomic_int_t *stall_owed;

static void stall_owing(retro_atomic_int_t *p, int bits)
{
   int mode = retro_atomic_load_acquire_int(&stall_mode);
   if (     (     (mode == 8 && (bits & (1 << SAVE_BACKUP_CUT)))
               || (mode == 9 && (bits & (1 << SAVE_BACKUP_BLANKED)))
               || (mode == 11 && (bits
                  & (1 << (SAVE_BACKUP_CUT + SAVE_FILE_PAYING))))
               || (mode == 13 && (bits
                  & (1 << SAVE_BACKUP_CHANGED_ELSEWHERE))))
         && p == stall_owed)
      stall_here(mode);
}

static int test_fetch_or(retro_atomic_int_t *p, int v)
{
   stall_owing(p, v);
   return real_fetch_or(p, v);
}

/* Run once on the main thread just after it claims the changed-elsewhere
 * copy of the save stall_owed watches, while it makes that copy */
static void (*claimed_ce)(void);

static int test_cas(retro_atomic_int_t *p, int expected, int desired)
{
   int ret;
   stall_owing(p, desired & ~expected);
   ret = real_cas(p, expected, desired);
   if (     sthread_get_current_thread_id() == main_thread
         && ret && claimed_ce && p == stall_owed
         && ((desired & ~expected)
            & (1 << (SAVE_BACKUP_CHANGED_ELSEWHERE + SAVE_FILE_PAYING))))
   {
      void (*fn)(void) = claimed_ce;
      claimed_ce       = NULL;
      fn();
   }
   return ret;
}
#endif

static bool save_own(const char *path)
{
   return !strncmp(path_basename(path), save_name, strlen(save_name));
}

static struct retro_vfs_file_handle *RETRO_CALLCONV test_open(
      const char *path, unsigned mode, unsigned hints)
{
   unsigned i;
   struct retro_vfs_file_handle *h;
#ifdef HAVE_THREADS
   if (     (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && string_is_equal(path_basename(path), worker_temp))
      stall_here(2);
   if (     !(mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && string_is_equal(path_basename(path), save_name))
      stall_here(10);
   if (     (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && strstr(path, "recovery"))
      stall_here(12);
#endif
   if ((mode & RETRO_VFS_FILE_ACCESS_WRITE) && save_own(path))
   {
      bool refuse;
      VFS_LOCK();
      refuse = unwritable;
#ifdef HAVE_THREADS
      if (refuse && sthread_get_current_thread_id() == main_thread)
         main_write_opens++;
#endif
      VFS_UNLOCK();
      if (refuse)
         return NULL;
   }
   h = retro_vfs_file_open_impl(path, mode, hints);
   if (!h || !(mode & RETRO_VFS_FILE_ACCESS_WRITE) || !save_own(path))
      return h;
   VFS_LOCK();
   write_opens++;
#ifdef HAVE_THREADS
   if (sthread_get_current_thread_id() == main_thread)
      main_write_opens++;
#endif
   for (i = 0; i < MAX_OPEN; i++)
      if (!open_files[i])
      {
         open_files[i]   = h;
         open_written[i] = 0;
         break;
      }
   if (string_is_equal(path_basename(path), save_name))
   {
      unsigned free_at = MAX_OPEN;
      for (i = 0; i < MAX_OPEN; i++)
      {
         if (save_writers[i])
            save_overlap = true;
         else if (free_at == MAX_OPEN)
            free_at = i;
      }
      if (free_at < MAX_OPEN)
         save_writers[free_at] = h;
   }
   VFS_UNLOCK();
#ifdef HAVE_THREADS
   if (     string_is_equal(path_basename(path), save_name)
         && sthread_get_current_thread_id() != main_thread)
   {
      unsigned n;
      VFS_LOCK();
      n = ++worker_save_opens;
      VFS_UNLOCK();
      stall_here(n > 1 ? 7 : 6);
   }
#endif
   return h;
}

static int RETRO_CALLCONV test_close(struct retro_vfs_file_handle *h)
{
   unsigned i;
   VFS_LOCK();
   for (i = 0; i < MAX_OPEN; i++)
   {
      if (open_files[i] == h)
         open_files[i] = NULL;
      if (save_writers[i] == h)
         save_writers[i] = NULL;
   }
   VFS_UNLOCK();
   return retro_vfs_file_close_impl(h);
}

static int64_t RETRO_CALLCONV test_write(struct retro_vfs_file_handle *h,
      const void *s, uint64_t len)
{
   unsigned i;
   int64_t room = -1;
   VFS_LOCK();
   for (i = 0; i < MAX_OPEN; i++)
      if (open_files[i] == h)
      {
         if (cut_at)
         {
            room = cut_at - open_written[i];
            if (room > (int64_t)len)
               room = (int64_t)len;
            if (room < 0)
               room = 0;
         }
         open_written[i] += cut_at ? room : (int64_t)len;
         break;
      }
   VFS_UNLOCK();
   if (room < 0)
      return retro_vfs_file_write_impl(
            h, s, len);
   /* A full disk: what fits is written, then the write fails. */
   if (room)
      retro_vfs_file_write_impl(h,
            s, (uint64_t)room);
   return room == (int64_t)len ? room : -1;
}

#ifdef HAVE_THREADS
/* The main thread's renames of the save land 30 s back, as a write in
 * another second than the worker's would */
static bool age_main_renames;
/* Run once on the main thread just after its rename of the save */
static void (*main_renamed)(void);
#endif

static int RETRO_CALLCONV test_rename(const char *old_path,
      const char *new_path)
{
   bool refuse;
   int ret;
   int first = EOF;
   FILE *f   = NULL;
   VFS_LOCK();
   refuse = refuse_rename;
   VFS_UNLOCK();
   if (!save_own(new_path))
      return retro_vfs_file_rename_impl(old_path, new_path);
   if (refuse)
      return -1;
   if ((f = fopen(old_path, "rb")))
   {
      first = fgetc(f);
      fclose(f);
   }
   ret = retro_vfs_file_rename_impl(old_path, new_path);
   VFS_LOCK();
   if (!ret && first != EOF && put_num < sizeof(put_log) - 1)
      put_log[put_num++] = (char)first;
   VFS_UNLOCK();
#ifdef HAVE_THREADS
   if (string_is_equal(path_basename(old_path), worker_temp))
      stall_here(3);
   if (     !ret && age_main_renames
         && sthread_get_current_thread_id() == main_thread)
   {
      int64_t mtime = 0;
      if (retro_vfs_get_mtime_impl(new_path, &mtime) == 0)
         retro_vfs_set_mtime_impl(new_path, mtime - 30);
   }
   if (     sthread_get_current_thread_id() == main_thread
         && !ret && main_renamed)
   {
      void (*fn)(void) = main_renamed;
      main_renamed     = NULL;
      fn();
   }
#endif
   return ret;
}

static bool fat_mtime;
/* Every recovery file in one second: the newest is the last named */
static bool recovery_one_second;

static int RETRO_CALLCONV fat_get_mtime(const char *path, int64_t *mtime)
{
   int ret;
#ifdef HAVE_THREADS
   if (string_is_equal(path_basename(path), save_name))
      stall_here(1);
#endif
   ret = retro_vfs_get_mtime_impl(path, mtime);
   if (!ret && fat_mtime)
      *mtime &= ~(int64_t)1;
   if (!ret && recovery_one_second && strstr(path_basename(path), "unsaved"))
      *mtime = 1;
   return ret;
}

static struct retro_vfs_interface test_iface;

static void use_test_vfs(bool on)
{
   struct retro_vfs_interface_info info;
   memset(&test_iface, 0, sizeof(test_iface));
   test_iface.get_path = retro_vfs_file_get_path_impl;
   test_iface.open     = test_open;
   test_iface.close    = test_close;
   test_iface.size     = retro_vfs_file_size_impl;
   test_iface.tell     = retro_vfs_file_tell_impl;
   test_iface.seek     = retro_vfs_file_seek_impl;
   test_iface.read     = retro_vfs_file_read_impl;
   test_iface.write    = test_write;
   test_iface.flush    = retro_vfs_file_flush_impl;
   test_iface.remove   = retro_vfs_file_remove_impl;
   test_iface.rename   = test_rename;
   test_iface.truncate = retro_vfs_file_truncate_impl;
   test_iface.stat     = retro_vfs_stat_impl;
   test_iface.mkdir    = retro_vfs_mkdir_impl;
   test_iface.stat_64  = retro_vfs_stat_64_impl;
   test_iface.set_readonly = retro_vfs_set_readonly_impl;
   test_iface.get_mtime    = fat_get_mtime;
   test_iface.set_mtime    = retro_vfs_set_mtime_impl;
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface                      = on ? &test_iface : NULL;
   filestream_vfs_init(&info);
   path_vfs_init(&info);
}

static void set_vfs(int64_t cut, bool refuse)
{
   VFS_LOCK();
   cut_at             = cut;
   refuse_rename      = refuse;
   unwritable         = false;
   VFS_UNLOCK();
}

static unsigned get_write_opens(void)
{
   unsigned n;
   VFS_LOCK();
   n = write_opens;
   VFS_UNLOCK();
   return n;
}

#ifdef HAVE_THREADS
static bool written_in_order(const char *order)
{
   bool ok;
   VFS_LOCK();
   put_log[put_num] = '\0';
   ok = !strcmp(put_log, order);
   VFS_UNLOCK();
   return ok;
}
#endif

static void fill(unsigned char *p, size_t len, unsigned seed)
{
   size_t i;
   for (i = 0; i < len; i++)
   {
      seed = seed * 1103515245u + 12345u;
      p[i] = (unsigned char)(seed >> 16);
   }
}

static bool exists(const char *path)
{
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   fclose(f);
   return true;
}

static void put(const char *path, const void *data, size_t len)
{
   FILE *f = fopen(path, "wb");
   if (f)
   {
      fwrite(data, 1, len, f);
      fclose(f);
   }
}

/* The file's raw bytes are exactly data. */
static bool holds(const char *path, const void *data, size_t len)
{
   static unsigned char buf[BIG * 2];
   size_t got;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return got == len && !memcmp(buf, data, len);
}

#ifdef HAVE_THREADS
/* The file reads back (raw or rzip) as data. */
static bool reads_as(const char *path, const void *data, size_t len)
{
   void *buf = NULL;
   int64_t got = 0;
   bool ok;
#if defined(HAVE_COMPRESSION)
   if (!rzipstream_read_file(path, &buf, &got))
#else
   if (!filestream_read_file(path, &buf, &got))
#endif
      return false;
   ok = got == (int64_t)len && !memcmp(buf, data, len);
   free(buf);
   return ok;
}
#endif

/* The save holds no data: 0 raw bytes, or an rzip header for 0. */
static bool emptied(const char *path)
{
   static const unsigned char zero[8];
   unsigned char buf[32];
   size_t got;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return got == 0 || (got == 20 && !memcmp(buf, "#RZIPv", 6)
         && !memcmp(buf + 12, zero, sizeof(zero)));
}

static void clear_dir(const char *dir)
{
   size_t i;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      filestream_delete(list->entries[i].name);
   if (list)
      dir_listing_free(list);
}

/* The save's copies refused: a file where their folder goes. */
static void refuse_copies(bool refuse)
{
   if (refuse)
   {
      clear_dir("backups");
      path_rmdir("backups");
      put("backups", "x", 1);
   }
   else
      filestream_delete("backups");
}

/* The lanes' save from here on: a name of @name_len bytes, or SAVE
 * with 0. False where no such name can be made. */
static bool long_save(size_t name_len)
{
   size_t len = 0;
#ifdef _WIN32
   /* Its path is past MAX_PATH first */
   if (name_len)
      return false;
#endif
   if (name_len)
   {
      len = name_len - STRLEN_CONST(".srm");
      memset(save_name, 'g', len);
   }
   strlcpy(save_name + len, name_len ? ".srm" : SAVE,
         sizeof(save_name) - len);
   strlcpy(worker_temp, save_name, sizeof(worker_temp));
   strlcat(worker_temp, name_len > NAME_LEN_MAX - STRLEN_CONST(".auto.tmp")
         ? ".atm" : ".auto.tmp", sizeof(worker_temp));
   strlcpy(close_temp, save_name, sizeof(close_temp));
   strlcat(close_temp, ".tmp", sizeof(close_temp));
   return true;
}

static void clean(void)
{
   remove(SAVE);
   remove(WORKER_TEMP);
   remove(CLOSE_TEMP);
   remove(save_name);
   remove(worker_temp);
   remove(close_temp);
   remove("game.rtc");
   clear_dir("backups");
   clear_dir("blk");
   clear_dir("cfg/recovery");
   save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
   /* As the content's close: the next load is a content load's own */
   event_save_items_deinit();
   notice_num = 0;
   VFS_LOCK();
   put_num = 0;
   VFS_UNLOCK();
   LOG_LOCK();
   log_num = 0;
   LOG_UNLOCK();
}

/* Copies in @dir with @reason (or any, with SAVE_BACKUP_REASON_LAST);
 * the newest one's path in @newest. */
static unsigned copies(const char *dir, enum save_backup_reason reason,
      char *newest, size_t len)
{
   size_t i;
   unsigned n = 0;
   struct save_backup_name best;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   if (newest)
      newest[0] = '\0';
   for (i = 0; list && i < list->size; i++)
   {
      struct save_backup_name name;
      if (     !save_backups_parse(path_basename(list->entries[i].name), &name)
            || (reason != SAVE_BACKUP_REASON_LAST && name.reason != reason))
         continue;
      /* By number; names with none by time, then their "-<n>" */
      if (newest && (!n
               || (name.seq != best.seq
                  ? name.seq && (!best.seq || name.seq > best.seq)
                  : memcmp(name.time, best.time, sizeof(best.time)) > 0
                  || (!memcmp(name.time, best.time, sizeof(best.time))
                     && name.number > best.number))))
      {
         strlcpy(newest, list->entries[i].name, len);
         best = name;
      }
      n++;
   }
   if (list)
      dir_listing_free(list);
   return n;
}

/* An rzip save of @data with its last 100 bytes cut off */
static void put_cut_rzip(const char *path, const void *data, size_t len,
      void *out, int64_t *out_len)
{
   void *buf = NULL;
   int64_t n = 0;
   rzipstream_write_file(path, data, (int64_t)len);
   filestream_read_file(path, &buf, &n);
   *out_len = n > 100 ? n - 100 : 0;
   memcpy(out, buf, (size_t)*out_len);
   free(buf);
   put(path, out, (size_t)*out_len);
}

/* Another program writes @len bytes of @data over @path, its mtime
 * @ahead seconds after the file's. */
static void put_elsewhere(const char *path, const void *data, size_t len,
      int64_t ahead)
{
   int64_t mtime = 0;
   path_get_mtime(path, &mtime);
   put(path, data, len);
   if (ahead)
      path_set_mtime(path, mtime + ahead);
}

/* With no worker and FAT mtimes: the close write backs up what
 * another program wrote and says so once a session. Its own writes,
 * a flush's included, never do, nor does a save removed meanwhile. */
static void lane_changed_elsewhere_close(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   const enum save_backup_reason ce = SAVE_BACKUP_CHANGED_ELSEWHERE;

   clean();
   fill(disk, BIG, 51);
   put(SAVE, disk, BIG);
   /* Aged: an own write never stats as the load did, so only the stat
    * each write keeps matches the next one. */
   CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
         "changed_close: cannot age the save");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "changed_close: no load");

   fill(ram, BIG, 52);
   event_save_files(true, false, true, true, NULL, NULL);
   fill(ram, BIG, 53);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   fill(ram, BIG, 57);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, BIG), "changed_close: an own write not written");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
         "changed_close: an own write was backed up");
   CHECK(!notice_num, "changed_close: an own write told");

   remove(SAVE);
   fill(ram, BIG, 58);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, BIG)
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "changed_close: a removed save was backed up");
   CHECK(!notice_num, "changed_close: a removed save told");

   /* Same size, later mtime */
   fill(other, BIG, 54);
   put_elsewhere(SAVE, other, BIG, 4);
   fill(ram, BIG, 55);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", ce, newest, sizeof(newest)) == 1
         && holds(newest, other, BIG),
         "changed_close: no copy of the other program's save");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "changed_close: another copy or recovery file");
   CHECK(holds(SAVE, ram, BIG), "changed_close: not written after the copy");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_close: not one notice");
   CHECK(logged_msg(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
         "changed_close: not one log line");

   /* Same mtime step, another size */
   put_elsewhere(SAVE, other, BIG / 2, 0);
   fill(ram, BIG, 56);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", ce, newest, sizeof(newest)) == 2
         && holds(newest, other, BIG / 2),
         "changed_close: a size change was not backed up");
   CHECK(holds(SAVE, ram, BIG), "changed_close: not written after a size change");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_close: a second notice");

   fill(ram, BIG, 59);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, BIG)
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 3,
         "changed_close: an own write after it was backed up");
   CHECK(notice_num == 1 && logged_msg(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
         "changed_close: an own write after it told");
   fat_mtime = false;
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* No save at load; another program renames one in while the game
 * runs: the close write backs it up first and says so. */
static void lane_changed_elsewhere_appeared(void)
{
   static unsigned char ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "appeared: loaded with no file");
   fill(other, BIG, 95);
   put("game.other", other, BIG);
   CHECK(!rename("game.other", SAVE), "appeared: cannot rename one in");
   fill(ram, BIG, 96);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
            sizeof(newest)) == 1 && holds(newest, other, BIG),
         "appeared: the file that appeared was not backed up");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "appeared: another copy");
   CHECK(holds(SAVE, ram, BIG), "appeared: not written after the copy");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "appeared: not one notice");
   path_deinit_savefile();
   remove("game.other");
   clean();
}

#if defined(_WIN32) && !defined(_XBOX)
/* save_backups.c's MAX_PATH, in the full path */
static long deep_save_want(const char *dir, size_t len)
{
   static char full[PATH_MAX_LENGTH];
   strlcpy(full, dir, sizeof(full));
   path_resolve_realpath(full, sizeof(full), false);
   return (long)len + 259 - 29 - (long)strlen(full);
}
#endif

/* A save so deep that no copy name fits beside it, while it and its
 * temporaries do: its copies go to its folder in <config>/recovery. */
static void deep_save(char *path, size_t len)
{
   static char dir[PATH_MAX_LENGTH];
   long want;
   size_t _len = strlcpy(dir, "nr", sizeof(dir));
#if defined(_WIN32) && !defined(_XBOX)
   path_mkdir(dir);
   want = deep_save_want(dir, _len);
#else
   want = PATH_MAX_LENGTH - 60;
#endif
   while ((long)_len + 2 < want)
   {
      size_t k = (size_t)(want - (long)_len - 1);
      if (k > 200)
         k = 200;
      dir[_len++] = '/';
      memset(dir + _len, 'd', k);
      _len += k;
   }
   dir[_len] = '\0';
   path_mkdir(dir);
   fill_pathname_join(path, dir, SAVE, len);
}

static void deep_save_remove(const char *path)
{
   static char dir[PATH_MAX_LENGTH];
   char *slash;
   remove(path);
   save_backups_place_dir(dir, sizeof(dir), path,
         SAVE_BACKUPS_PLACE_CONFIG, true);
   clear_dir(dir);
   path_rmdir(dir);
   save_backups_dir(dir, sizeof(dir), path);
   clear_dir(dir);
   path_rmdir(dir);
   strlcpy(dir, path, sizeof(dir));
   while ((slash = find_last_slash(dir)))
   {
      *slash = '\0';
      path_rmdir(dir);
   }
}

/* Whether an outside change to deep_save()'s @path left one copy in
 * its folder in <config>/recovery, none beside it, and one notice
 * naming that folder. */
static bool no_room_copy_told(const char *path, const void *other,
      unsigned wrong)
{
   static char dir[PATH_MAX_LENGTH], newest[PATH_MAX_LENGTH];
   bool ok;
   save_backups_place_dir(dir, sizeof(dir), path,
         SAVE_BACKUPS_PLACE_CONFIG, true);
   ok = copies(dir, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
         sizeof(newest)) == 1 && holds(newest, other, BIG);
   save_backups_dir(dir, sizeof(dir), path);
   return ok && !copies(dir, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1
         && notice_dir_wrong == wrong;
}

/* Another program's write, with no worker and no copy name fitting
 * beside the save: the close write's notice names the folder its copy
 * went to. */
static void lane_changed_elsewhere_no_room_close(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   static char path[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned wrong = notice_dir_wrong;

   clean();
   deep_save(path, sizeof(path));
   fill(disk, BIG, 71);
   put(path, disk, BIG);
   CHECK(path_get_mtime(path, &mtime) && path_set_mtime(path, mtime - 60),
         "no_room_close: cannot age the save");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(path);
   CHECK(event_load_save_files(false), "no_room_close: no load");

   fill(other, BIG, 72);
   put_elsewhere(path, other, BIG, 4);
   fill(ram, BIG, 73);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(path, ram, BIG), "no_room_close: not written after the copy");
   CHECK(no_room_copy_told(path, other, wrong),
         "no_room_close: the copy or its notice not in its recovery folder");
   fat_mtime = false;
   use_test_vfs(false);
   path_deinit_savefile();
   deep_save_remove(path);
   clean();
}

/* A notice whose folder's full name can't be built names the folder
 * alone: no config folder, or no path. */
static void lane_place_notice_no_name(void)
{
   clean();
   notice_dir_unchecked = true;
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, SAVE,
         SAVE_BACKUPS_PLACE_CONFIG, true, true);
   CHECK(logged('W', "-> \"" SAVE_BACKUPS_RECOVERY_DIR "\")") == 1,
         "place_notice_no_name: recovery folder not named");
   save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, "",
         SAVE_BACKUPS_PLACE_COPIES, true, true);
   CHECK(logged('W', "-> \"" SAVE_BACKUPS_DIR "\")") == 1,
         "place_notice_no_name: backups folder not named");
   CHECK(notice_num == 2, "place_notice_no_name: not two notices");
   notice_dir_unchecked = false;
   clean();
}

/* With no worker: the flush before a state load writes the
 * save here, after the copy it owes; the next write after the load
 * backs up what the flush wrote, once per load. */
static void lane_state_load_copy_sync(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], p1[BIG], l1[BIG], p2[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   unsigned opens;
   const int bsl   = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   fill(p1, BIG, 42);
   fill(l1, BIG, 43);
   fill(p2, BIG, 44);
   put_cut_rzip(SAVE, l1, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "state_load_sync: a cut rzip loaded");
   use_test_vfs(true);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   CHECK(copies("backups", SAVE_BACKUP_UNREADABLE, newest, sizeof(newest)) == 1
         && holds(newest, cut, (size_t)cut_len),
         "state_load_sync: the flush did not make the owed copy");
   CHECK(holds(SAVE, p1, BIG), "state_load_sync: the flush did not write");
   CHECK(!copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0),
         "state_load_sync: a copy before the load");

   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "state_load_sync: no copy of the pre-load save");
   CHECK(holds(SAVE, l1, BIG), "state_load_sync: not written after the copy");

   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "state_load_sync: no copy for the second load");

   /* Unchanged: nothing written. */
   opens = get_write_opens();
   event_flush_save_files(true, false, 0);
   CHECK(get_write_opens() == opens, "state_load_sync: unchanged, written");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* The session's first before-state-load copy outlives retention
 * over 12 state loads; the next session's copies prune it. Another
 * device's copy at its number is not held for it. */
static void lane_state_load_keeps_first_sync(void)
{
   static unsigned char ram[BIG], p0[BIG], p[BIG], l[BIG];
   char first[PATH_MAX_LENGTH], other[PATH_MAX_LENGTH];
   unsigned k;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   first[0]  = '\0';
   other[0]  = '\0';
   fill(p0, BIG, 100);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   for (k = 0; k < 13; k++)
   {
      if (k == 12)
      {
         path_deinit_savefile();
         path_init_savefile_new();
         path_init_savefile_rtc(SAVE);
         event_load_save_files(false);
      }
      fill(p, BIG, 100 + k);
      fill(l, BIG, 200 + k);
      memcpy(ram, p, BIG);
      event_flush_save_files(true, false, bsl);
      memcpy(ram, l, BIG);
      event_save_files(true, false, true, true, NULL, NULL);
      if (!k)
      {
         struct save_backup_name n;
         const char *base;
         CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, first,
                  sizeof(first)) == 1 && holds(first, p0, BIG),
               "keeps_first: no first copy");
         /* synced in from another device that took the same number */
         base = path_basename(first);
         if (save_backups_parse(base, &n))
         {
            snprintf(other, sizeof(other),
                  "backups/%.*s - 2000-01-01 00-00-00 - %04u-%s - %s",
                  (int)n.game_len, base, n.seq,
                  strcmp(n.device, "abcd") ? "abcd" : "bcde",
                  base + n.core_off);
            put(other, p0, BIG);
         }
         CHECK(exists(other), "keeps_first: no other device's copy");
      }
      if (k == 11)
      {
         CHECK(holds(first, p0, BIG),
               "keeps_first: the session's first copy pruned");
         CHECK(!exists(other),
               "keeps_first: another device's copy held for this one");
         CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0)
               == 11, "keeps_first: not 10 others beside it");
      }
   }
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 10
         && !exists(first), "keeps_first: kept past its session");
   path_deinit_savefile();
   clean();
}

/* Without a worker (no threads, or interval 0): menu open and
 * pause write a changed save on the main thread, after the copies it
 * owes, and not an unchanged one. A failed write leaves the image in
 * memory: no recovery file, told once a session. */
static void lane_flush_points_sync(void)
{
   static unsigned char disk[BIG], ram[BIG], mid[BIG], owed[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned opens;

   clean();
   fill(disk, BIG, 61);
   fill(mid, BIG, 62);
   fill(owed, BIG, 63);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "flush sync: no load");
   use_test_vfs(true);
   opens = get_write_opens();
   event_flush_kept_save_files(true, false);
   CHECK(get_write_opens() == opens, "flush sync: an unchanged save written");
   memcpy(ram, mid, BIG);
   event_flush_kept_save_files(true, false);
   CHECK(get_write_opens() == opens + 1 && holds(SAVE, mid, BIG),
         "flush sync: a changed save not written once");
   /* A state load owes a copy: made, then the save written. */
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   memcpy(ram, owed, BIG);
   event_flush_kept_save_files(true, false);
   CHECK(holds(SAVE, owed, BIG), "flush sync: an owed save not written");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, mid, BIG),
         "flush sync: the owed copy not made first");

   fill(ram, BIG, 64);
   set_vfs(4096, false);
   event_flush_kept_save_files(true, false);
   event_flush_kept_save_files(true, false);
   set_vfs(0, false);
   CHECK(holds(SAVE, owed, BIG), "flush sync: a failed write changed the save");
   CHECK(!copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "flush sync: a recovery file for memory that stays");
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1 && notice_num == 1,
         "flush sync: a failed write not told once");
   event_flush_kept_save_files(true, false);
   CHECK(holds(SAVE, ram, BIG), "flush sync: not written once it can be");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* Use This Save's wait after a kept flush: once every writer is idle,
 * whether the flush landed. What is flushed meanwhile writes nothing
 * and changes no answer. */
static bool use_landed(void)
{
   unsigned i;
   bool landed;
   runloop_state_get_ptr()->save_load_hold = SAVE_LOAD_HOLD_REPLACED;
   event_flush_kept_save_files(true, false);
   event_flush_save_files(true, false, 0);
   for (i = 0; i < 5000 && !autosave_quiet(SAVE); i++)
   {
      autosave_check();
      retro_sleep(1);
   }
   CHECK(autosave_quiet(SAVE), "a writer is not idle");
   landed = event_save_files_landed();
   runloop_state_get_ptr()->save_load_hold = 0;
   return landed;
}

static bool use_flush(void)
{
   event_flush_kept_save_files(true, false);
   return use_landed();
}

/* With no worker: a kept flush landed when the save holds memory, also
 * unchanged, new, or with no memory to save, and not when its write or
 * the copy it owes failed; the next one that can write lands. */
static void lane_flush_landed_sync(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG];
   static unsigned char cut[BIG * 2];
   int64_t cut_len = 0;
   unsigned c;

   fill(disk, BIG, 101);
   fill(p1, BIG, 102);
   fill(p2, BIG, 103);
   /* 0: over a save; 1: none yet */
   for (c = 0; c < 2; c++)
   {
      clean();
      if (!c)
         put(SAVE, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(event_load_save_files(false) == !c, "landed_sync: the load");
      use_test_vfs(true);
      if (!c)
         CHECK(use_flush() && holds(SAVE, disk, BIG),
               "landed_sync: an unchanged save did not land");
      memcpy(ram, p1, BIG);
      set_vfs(0, true);
      CHECK(!use_flush(), "landed_sync: a refused write landed");
      CHECK(c ? !exists(SAVE) : holds(SAVE, disk, BIG),
            "landed_sync: a refused write changed the save");
      set_vfs(0, false);
      CHECK(use_flush() && holds(SAVE, p1, BIG),
            "landed_sync: not landed once it can be written");
      memcpy(ram, p2, BIG);
      CHECK(use_flush() && holds(SAVE, p2, BIG),
            "landed_sync: a changed save did not land");
      core_data = NULL;
      core_size = 0;
      CHECK(use_flush(), "landed_sync: no memory did not land");
      use_test_vfs(false);
      path_deinit_savefile();
   }

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 104);
   put_cut_rzip("blk/game.srm", ram, BIG, cut, &cut_len);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc("blk/game.srm");
   CHECK(!event_load_save_files(false), "landed_sync: a cut rzip loaded");
   memcpy(ram, p1, BIG);
   CHECK(!use_flush() && holds("blk/game.srm", cut, (size_t)cut_len),
         "landed_sync: landed without the copy it owes");
   path_deinit_savefile();
   clean();
}

/* @path holds @data, rzip-compressed when @rzip */
static bool holds_as(const char *path, const void *data, size_t len,
      bool rzip)
{
   if (!rzip)
      return holds(path, data, len);
   return rzipstream_matches_buf(path, data, len) && !holds(path, data, len);
}

/* With no worker, a menu or pause flush is synced; a state load's
 * flush is not. */
static void lane_flush_points_sync_noworker(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c, synced;

   for (c = 0; c < 2; c++)
   {
      clean();
      fill(disk, BIG, 65);
      put(SAVE, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(event_load_save_files(false), "flush_noworker: no load");
      fill(ram, BIG, 66);
      synced = synced_writes;
      event_flush_kept_save_files(true, c != 0);
      CHECK(synced_writes == synced + 1,
            "flush_noworker: a menu or pause flush not synced");
      CHECK(holds_as(SAVE, ram, BIG, c != 0),
            "flush_noworker: a menu or pause flush not written");
      fill(ram, BIG, 67);
      synced = synced_writes;
      event_flush_save_files(true, c != 0, 0);
      CHECK(synced_writes == synced,
            "flush_noworker: a state load's flush synced");
      CHECK(holds_as(SAVE, ram, BIG, c != 0), "flush_noworker: not written");
      path_deinit_savefile();
   }

   /* Its owed copy fails: the image stays in memory and in one
    * recovery file, replaced as it changes and named once. */
   clean();
   path_mkdir("blk");
   fill(disk, BIG, 68);
   put("blk/game.srm", disk, BIG);
   memset(ram, 0, BIG);
   path_init_savefile_new();
   path_init_savefile_rtc("blk/game.srm");
   CHECK(event_load_save_files(false), "flush_noworker: no load");
   put("blk/backups", "x", 1);
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   fill(ram, BIG, 69);
   event_flush_kept_save_files(true, false);
   event_flush_kept_save_files(true, false);
   CHECK(holds("blk/game.srm", disk, BIG),
         "flush_noworker: written without its copy");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "flush_noworker: the image is not in one recovery file");
   fill(ram, BIG, 70);
   event_flush_kept_save_files(true, false);
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "flush_noworker: the recovery file not replaced");
   CHECK(holds("blk/game.srm", disk, BIG),
         "flush_noworker: written without its copy, later");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "flush_noworker: a failed copy not told once");
   path_deinit_savefile();
   clean();
}

/* With no worker, a menu or pause flush of a save on smb:// or nfs://
 * is written in place: no temporary, no rename. */
static void lane_flush_in_place_noworker(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned c;

   for (c = 0; c < 2; c++)
   {
      unsigned renames;
      clean();
      fill(disk, BIG, 71);
      put(SAVE, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(event_load_save_files(false), "in_place_noworker: no load");
      in_place_saves = true;
      use_test_vfs(true);
      fill(ram, BIG, 72);
      event_flush_kept_save_files(true, c != 0);
      VFS_LOCK();
      renames = put_num;
      VFS_UNLOCK();
      use_test_vfs(false);
      in_place_saves = false;
      CHECK(!renames && !path_is_valid(CLOSE_TEMP),
            "in_place_noworker: not written in place");
      CHECK(holds_as(SAVE, ram, BIG, c != 0),
            "in_place_noworker: not written");
      path_deinit_savefile();
   }
   clean();
}

#ifdef HAVE_THREADS
/* An image for the put log: @id is its first byte. */
static void fill_id(unsigned char *p, size_t len, unsigned seed, char id)
{
   fill(p, len, seed);
   p[0] = (unsigned char)id;
}

/* No recovery file, notice or warning. */
static bool quiet(void)
{
   return   !notice_num
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0)
         && !logged('W', "") && !logged('E', "");
}
#endif

/* With no worker, a flush whose owed copy cannot be made: the save
 * stays and the image, which the load replaces, goes to a recovery
 * file, one for each and shown each time. */
static void lane_flush_copy_fails_sync(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   const int bsl    = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 60);
   fill(p1, BIG, 61);
   fill(p2, BIG, 62);
   fill(l1, BIG, 63);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "flush_copy_sync: a cut rzip loaded");
   notice_num = 0;

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   CHECK(holds(save, cut, (size_t)cut_len),
         "flush_copy_sync: written without its copy");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "flush_copy_sync: the image is not in one recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "flush_copy_sync: not one recovery notice");
   CHECK(notice_num == 1, "flush_copy_sync: another notice");
   CHECK(logged('W', "Unsaved progress") == 1,
         "flush_copy_sync: the recovery file not logged");

   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "flush_copy_sync: the second image is not in a recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "flush_copy_sync: the second not shown");

   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, cut, (size_t)cut_len),
         "flush_copy_sync: written at close");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 3 && holds(newest, l1, BIG),
         "flush_copy_sync: the close's image is not in a recovery file");
   CHECK(notice_num == 3, "flush_copy_sync: not one notice each");
   CHECK(logged('W', "Unsaved progress") == 3,
         "flush_copy_sync: not one log line each");
   path_deinit_savefile();
   clean();
}

/* With no worker, the same memory flushed again into a failing save,
 * and at the close: one recovery file, in whichever folder the chain
 * reached, told and logged each time. Only the newest is compared. */
static void lane_flush_same_image_sync(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], p1[BIG], p2[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   unsigned c;
   const int bsl   = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill(p1, BIG, 67);
   fill(p2, BIG, 68);
   for (c = 0; c < 2; c++)
   {
      const char *dir = c ? "cfg/recovery" : "backups";
      clean();
      fill(ram, BIG, 69);
      if (c)
      {
         path_mkdir("blk");
         put("blk/backups", "x", 1);
         put_cut_rzip("blk/game.srm", ram, BIG, cut, &cut_len);
      }
      else
         put(SAVE, ram, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(c ? "blk/game.srm" : SAVE);
      event_load_save_files(false);
      notice_num = 0;
      if (!c)
      {
         use_test_vfs(true);
         set_vfs(4096, false);
      }

      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      event_flush_save_files(true, false, bsl);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
            && holds(newest, p1, BIG),
            "same_sync: the same image is not in one recovery file");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2 && notice_num == 2,
            "same_sync: not told each time");
      CHECK(logged('W', "Unsaved progress") == 2
            && logged('W', path_basename(newest)) == 2,
            "same_sync: its path not logged each time");

      /* A close with the image held: that file again. */
      event_save_files(true, false, true, true, NULL, NULL);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1,
            "same_sync: the close made another");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 3 && notice_num == 3
            && logged('W', path_basename(newest)) == 3,
            "same_sync: the close not told and logged");

      /* An older one holding it does not count. */
      memcpy(ram, p2, BIG);
      event_flush_save_files(true, false, bsl);
      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 3
            && holds(newest, p1, BIG),
            "same_sync: compared with more than the newest");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 5 && notice_num == 5,
            "same_sync: not one notice each");
      set_vfs(0, false);
      use_test_vfs(false);
      path_deinit_savefile();
   }
   clean();
}

/* With no worker, a flush whose write fails: its image goes to a
 * recovery file and the copy stays owed, of the save still there. */
static void lane_flush_write_fails_sync(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   fill(disk, BIG, 64);
   fill(p1, BIG, 65);
   fill(l1, BIG, 66);
   put(SAVE, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "flush_write_sync: no load");
   use_test_vfs(true);
   set_vfs(4096, false);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   CHECK(holds(SAVE, disk, BIG), "flush_write_sync: the save changed");
   CHECK(!exists(CLOSE_TEMP), "flush_write_sync: the temporary was left");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
         && holds(newest, p1, BIG),
         "flush_write_sync: the image is not in one recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "flush_write_sync: not one recovery notice");

   set_vfs(0, false);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, l1, BIG), "flush_write_sync: not written after");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, disk, BIG),
         "flush_write_sync: the old save is not in one copy");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 1
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
         "flush_write_sync: another recovery file or copy");
   CHECK(notice_num == 1, "flush_write_sync: another notice");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* With no worker, a save of the files whose write fails: its image goes
 * to a recovery file, and the save says it is only in memory. */
static void lane_explicit_write_fails(void)
{
   static unsigned char disk[BIG], ram[BIG], m1[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 67);
   fill(m1, BIG, 68);
   put(SAVE, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "explicit_write_fails: no load");
   use_test_vfs(true);
   set_vfs(4096, false);

   memcpy(ram, m1, BIG);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(event_save_files_in_memory() && !event_save_files_held(),
         "explicit_write_fails: not said only in memory");
   CHECK(holds(SAVE, disk, BIG), "explicit_write_fails: the save changed");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
         && holds(newest, m1, BIG),
         "explicit_write_fails: the image is not in one recovery file");
   set_vfs(0, false);
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* Two entries naming one file share its state: a copy owed through one
 * is made before the other writes the file. */
static void lane_save_file_by_path(void)
{
   static unsigned char disk[BIG], ram[BIG];
   union string_list_elem_attr attr;
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 40);
   put(SAVE, disk, BIG);
   fill(ram, BIG, 41);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   attr.i = RETRO_MEMORY_SAVE_RAM;
   string_list_append(task_save_files, SAVE, attr);
   CHECK(save_file_get(0) && save_file_get(0) == save_file_get(2),
         "by_path: one file, two states");
   CHECK(save_file_get(1) && save_file_get(1) != save_file_get(0),
         "by_path: two files, one state");
   save_file_owe(save_file_get(2), SAVE_BACKUP_NOT_LOADED);
   CHECK(content_save_ram_file(0, false, true, false, true, false, false),
         "by_path: not written");
   CHECK(copies("backups", SAVE_BACKUP_NOT_LOADED, newest,
            sizeof(newest)) == 1 && holds(newest, disk, BIG),
         "by_path: written over without the copy owed");
   CHECK(holds(SAVE, ram, BIG), "by_path: the save is not the memory");
   path_deinit_savefile();
   clean();
}

/* Names that differ only in case: one file where the file system
 * usually ignores case, else two, neither written over without the
 * copy it owes. On Windows either separator names one file. */
static void lane_save_file_case(void)
{
   static unsigned char disk[BIG], other[BIG], ram[BIG];
   union string_list_elem_attr attr;

   clean();
   fill(disk, BIG, 42);
   fill(other, BIG, 43);
   fill(ram, BIG, 44);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   attr.i = RETRO_MEMORY_SAVE_RAM;
   string_list_append(task_save_files, "GAME.SRM", attr);
#ifdef _WIN32
   string_list_append(task_save_files, "sub/Game.srm", attr);
   string_list_append(task_save_files, "SUB\\game.srm", attr);
#endif
#if defined(_WIN32) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
   CHECK(save_file_get(0) && save_file_get(0) == save_file_get(2),
         "by_case: two spellings, two states");
#ifdef _WIN32
   CHECK(save_file_get(3) && save_file_get(3) == save_file_get(4),
         "by_case: two separators, two states");
   CHECK(save_file_same_path("sub/Game.srm", "SUB\\game.srm"),
         "by_case: one recovery file, two names");
#endif
#else
   {
      char newest[PATH_MAX_LENGTH];
      put(SAVE, disk, BIG);
      put("GAME.SRM", other, BIG);
      CHECK(save_file_get(0) && save_file_get(2)
            && save_file_get(0) != save_file_get(2),
            "by_case: two files, one state");
      save_file_owe(save_file_get(2), SAVE_BACKUP_NOT_LOADED);
      CHECK(content_save_ram_file(0, false, true, false, true, false, false),
            "by_case: game.srm not written");
      CHECK(content_save_ram_file(2, false, true, false, true, false, false),
            "by_case: GAME.SRM not written");
      CHECK(copies("backups", SAVE_BACKUP_NOT_LOADED, newest,
               sizeof(newest)) == 1 && holds(newest, other, BIG),
            "by_case: GAME.SRM written over without its copy");
      CHECK(holds("GAME.SRM", ram, BIG), "by_case: GAME.SRM not the memory");
      filestream_delete("GAME.SRM");
   }
#endif
   path_deinit_savefile();
   clean();
}

/* A core that reports no save RAM at load: the file is copied
 * before the close writes over it; no notice. */
static void lane_late_core(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 20);
   put(SAVE, disk, BIG);
   core_data = NULL;
   core_size = 0;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "late_core: loaded without memory");
   CHECK(notice_num == 0, "late_core: a notice for a late core");
   fill(ram, BIG, 21);
   core_data = ram;
   core_size = BIG;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_NOT_LOADED, newest, sizeof(newest)) == 1,
         "late_core: no not-loaded copy");
   CHECK(holds(newest, disk, BIG), "late_core: the copy is not the old save");
   CHECK(holds(SAVE, ram, BIG), "late_core: the close did not write");
   path_deinit_savefile();
   clean();
}

/* A full disk or a refused rename at close, compressed or not: the
 * old file stays, no temporary is left and the image goes to a
 * recovery file. */
static void lane_close_full_disk(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;

   for (c = 0; c < 4; c++)
   {
      clean();
      fill(disk, BIG, 1);
      fill(ram, BIG, 2);
      put(SAVE, disk, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      use_test_vfs(true);
      set_vfs(c < 2 ? 4096 : 0, c >= 2);
      event_save_files(true, (c & 1) != 0, true, true, NULL, NULL);
      set_vfs(0, false);
      use_test_vfs(false);
      CHECK(holds(SAVE, disk, BIG), "close_full_disk: the save changed");
      CHECK(!exists(CLOSE_TEMP), "close_full_disk: a temporary was left");
      CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest,
               sizeof(newest)) == 1, "close_full_disk: no recovery file");
      CHECK(holds(newest, ram, BIG),
            "close_full_disk: the recovery is not the image");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "close_full_disk: not one recovery notice");
      path_deinit_savefile();
   }
   clean();
}

/* An unchanged raw save, compression on: the close write leaves it. */
static void lane_close_unchanged(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned before;

   clean();
   fill(disk, BIG, 3);
   memset(ram, 0, BIG);
   put(SAVE, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   use_test_vfs(true);
   CHECK(event_load_save_files(false), "close_unchanged: no load");
   CHECK(!memcmp(ram, disk, BIG), "close_unchanged: load differs");
   before = get_write_opens();
   event_save_files(true, true, true, true, NULL, NULL);
   CHECK(get_write_opens() == before, "close_unchanged: the save was written");
   use_test_vfs(false);
   CHECK(holds(SAVE, disk, BIG), "close_unchanged: raw bytes changed");
   path_deinit_savefile();
   clean();
}

/* Bytes an unsynced write left are written again by a synced request,
 * then skipped; an unsynced request skips them. */
static void lane_close_sync(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned c, before, synced;

   for (c = 0; c < 2; c++)
   {
      clean();
      fill(disk, BIG, 8);
      fill(ram, BIG, 9);
      put(SAVE, disk, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      use_test_vfs(true);
      event_save_files(true, c != 0, false, false, NULL, NULL);
      before = get_write_opens();
      event_save_files(true, c != 0, false, false, NULL, NULL);
      CHECK(get_write_opens() == before,
            "close_sync: an unsynced request rewrote matching bytes");
      synced = synced_writes;
      event_save_files(true, c != 0, true, true, NULL, NULL);
      CHECK(get_write_opens() > before,
            "close_sync: a synced request skipped unsynced bytes");
      CHECK(synced_writes > synced, "close_sync: the rewrite was not synced");
      before = get_write_opens();
      event_save_files(true, c != 0, true, true, NULL, NULL);
      CHECK(get_write_opens() == before,
            "close_sync: synced bytes were written again");
      use_test_vfs(false);
      path_deinit_savefile();
   }
   clean();
}

static unsigned char erased_disk[BIG];

/* A save if @file, and save RAM that reports @load_size bytes at load
 * and 0 at close, its pointer kept if @pointer. */
static void close_at_zero(bool file, size_t load_size, bool pointer,
      bool compress)
{
   static unsigned char ram[BIG];

   clean();
   fill(erased_disk, BIG, 11);
   if (file)
      put(SAVE, erased_disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = load_size;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   core_data = pointer ? ram : NULL;
   core_size = 0;
   event_save_files(true, compress, true, true, NULL, NULL);
   path_deinit_savefile();
}

/* Save RAM erased to 0 bytes, its pointer kept: the close write
 * empties the save and makes none.  Memory with no size all session,
 * or no pointer, leaves the save alone. */
static void lane_close_erased(void)
{
   unsigned c;

   for (c = 0; c < 2; c++)
   {
      close_at_zero(true, BIG, true, c != 0);
      CHECK(c ? emptied(SAVE) : holds(SAVE, erased_disk, 0),
            "close_erased: the save was not emptied");
      CHECK(!exists(CLOSE_TEMP), "close_erased: a temporary was left");
      close_at_zero(false, BIG, true, c != 0);
      CHECK(!exists(SAVE) && !exists(CLOSE_TEMP),
            "close_erased: an erase made a save");
   }
   close_at_zero(true, 0, true, false);
   CHECK(holds(SAVE, erased_disk, BIG),
         "close_erased: memory with no size changed the save");
   close_at_zero(false, 0, true, false);
   CHECK(!exists(SAVE), "close_erased: memory with no size made a save");
   close_at_zero(true, BIG, false, false);
   CHECK(holds(SAVE, erased_disk, BIG),
         "close_erased: vanished memory changed the save");
   /* An erase whose write fails leaves nothing to recover. */
   use_test_vfs(true);
   set_vfs(0, true);
   close_at_zero(true, BIG, true, false);
   set_vfs(0, false);
   use_test_vfs(false);
   CHECK(holds(SAVE, erased_disk, BIG),
         "close_erased: a failed erase changed the save");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 0
         && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0) == 0,
         "close_erased: a recovery file for an erase");
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 0,
         "close_erased: a failed erase not shown once");
   clean();
}

#ifdef HAVE_THREADS
static unsigned joins;
static unsigned creates;
static bool fail_create;
static retro_time_t now_usec;

/* Each worker's handle, so a join can tell whether the worker has
 * ended; only stop() and autosave_deinit() join running ones. */
#define MAX_WORKERS 64
static sthread_t *worker_threads[MAX_WORKERS];
static autosave_t *worker_handles[MAX_WORKERS];
static bool joining_all;

/* The next worker started is held after a wake from its wait for a
 * copy until the gate opens.  gate_ec is set while no worker runs. */
static bool gate_next;
static retro_eventcount_t *gate_ec;
static retro_atomic_int_t gate_parked;
static retro_atomic_int_t gate_open;
/* Entries to and returns from a worker's wait for a copy; wait_ec is
 * notified at each entry. */
static retro_atomic_int_t wait_entries;
static retro_atomic_int_t wait_leaves;
static retro_eventcount_t wait_ec;

sthread_t *test_sthread_create(void (*thread_func)(void*), void *userdata)
{
   unsigned i;
   sthread_t *t;
   creates++;
   if (fail_create)
      return NULL;
   if (gate_next)
   {
      gate_next = false;
      gate_ec   = &((autosave_t*)userdata)->ec;
   }
   t = sthread_create(thread_func, userdata);
   for (i = 0; t && i < MAX_WORKERS; i++)
      if (!worker_threads[i])
      {
         worker_threads[i] = t;
         worker_handles[i] = (autosave_t*)userdata;
         break;
      }
   return t;
}

void test_sthread_join(sthread_t *thread)
{
   unsigned i;
   joins++;
   for (i = 0; i < MAX_WORKERS; i++)
      if (worker_threads[i] == thread)
      {
         if (!retro_atomic_load_acquire_int(&worker_handles[i]->exited))
         {
            CHECK(joining_all, "a check joined a worker still running");
            /* Or the join waits for a held worker forever. */
            retro_atomic_store_release_int(&gate_open, 1);
         }
         worker_threads[i] = NULL;
      }
   sthread_join(thread);
}

void test_commit_wait(retro_eventcount_t *ec, int key)
{
   bool held = ec == gate_ec;
   retro_atomic_fetch_add_int(&wait_entries, 1);
   retro_eventcount_notify(&wait_ec);
   if (held)
      retro_atomic_store_release_int(&gate_parked, 1);
   retro_eventcount_commit_wait(ec, key);
   retro_atomic_fetch_add_int(&wait_leaves, 1);
   while (held && !retro_atomic_load_acquire_int(&gate_open))
      retro_sleep(1);
}

/* Set while no worker runs: a worker's rest ends at once, and the lane
 * moves the clock. rest_asked is the last rest asked for. */
static bool rest_fast;
static int64_t rest_asked;

bool test_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us)
{
   if (!rest_fast)
      return retro_eventcount_commit_wait_timeout(ec, key, timeout_us);
   rest_asked = timeout_us;
   retro_eventcount_cancel_wait(ec);
   return false;
}

/* Reads of the clock on the main thread */
static unsigned main_clock_reads;

retro_time_t test_time_usec(void)
{
   if (sthread_get_current_thread_id() == main_thread)
      main_clock_reads++;
   return now_usec;
}

static autosave_t *slots[1];

static bool requested(void)
{
   return   slots[0]
         && retro_atomic_load_acquire_int(&slots[0]->snapshot_requested);
}

/* Where a stalled run's worker is */
static void tell_worker(void)
{
   autosave_t *s = slots[0];
   int in        = retro_atomic_load_acquire_int(&wait_entries)
      - retro_atomic_load_acquire_int(&wait_leaves);
   if (!s)
      return;
   VFS_LOCK();
   put_log[put_num] = '\0';
   fprintf(stderr, "   worker %s; asked %d, flush %#x %#x, "
         "committing %d, main_gen %d, stall %d (%d), quit %d, exited %d, "
         "written \"%s\"\n",
         in ? "in a wait" : "in no wait",
         retro_atomic_load_acquire_int(&s->snapshot_requested),
         (unsigned)retro_atomic_load_acquire_int(&s->flush[0]),
         (unsigned)retro_atomic_load_acquire_int(&s->flush[1]),
         retro_atomic_load_acquire_int(&s->committing),
         retro_atomic_load_acquire_int(&s->main_gen),
         retro_atomic_load_acquire_int(&stall_mode),
         retro_atomic_load_acquire_int(&stalled),
         retro_atomic_load_acquire_int(&s->quit),
         retro_atomic_load_acquire_int(&s->exited), put_log);
   VFS_UNLOCK();
}

/* The worker asks before it waits, so its wait's entry wakes this
 * however busy the machine is. The bound only ends a stalled run: a
 * minute with no worker wait at all. */
static void wait_requested(void)
{
   unsigned idle = 0;
   while (!requested())
   {
      int key = retro_eventcount_prepare_wait(&wait_ec);
      if (requested())
      {
         retro_eventcount_cancel_wait(&wait_ec);
         return;
      }
      if (retro_eventcount_commit_wait_timeout(&wait_ec, key, 1000000))
         idle = 0;
      else if (++idle >= 60)
      {
         CHECK(0, "snapshot request timed out");
         tell_worker();
         return;
      }
   }
}

/* One check: the worker copies, writes if it differs, and asks again. */
static void capture_and_wait(void)
{
   autosave_lock();
   autosave_unlock();
   wait_requested();
}

/* A worker for @path; it has slot 0's session state when the save
 * file list is built. */
static void start_at(const char *path, void *ram, size_t len,
      bool compress)
{
   core_data = ram;
   core_size = len;
   slots[0]  = autosave_new(path, ram, len, 0, compress,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
}

static void start(void *ram, size_t len, bool compress)
{
   start_at(save_name, ram, len, compress);
}

static void stop(void)
{
   joining_all         = true;
   autosave_free_chain(slots[0], NULL);
   joining_all         = false;
   slots[0]            = NULL;
   autosave_state.list = NULL;
   autosave_state.num  = 0;
}

/* @n images have reached the save. Polls no fopen of it, which can
 * refuse the worker's rename on Windows. */
static bool wait_puts(unsigned n)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      unsigned done;
      VFS_LOCK();
      done = put_num;
      VFS_UNLOCK();
      if (done >= n)
         return true;
      retro_sleep(1);
   }
   return false;
}

/* The flushes out are written, or failed, and given back, and the
 * worker has gone on to wait again: it owes and asks nothing more. */
static void wait_flushed(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (!autosave_flush_waiting(slots[0]))
      {
         int left = retro_atomic_load_acquire_int(&wait_leaves);
         if (retro_atomic_load_acquire_int(&wait_entries) > left)
            return;
      }
      retro_sleep(1);
   }
   CHECK(0, "flush timed out");
}

/* With a worker resting a long interval: the flush before a
 * state load wakes it and it writes the save; the main thread only
 * copies. The next write after the load backs that up first. */
static void lane_state_load_copy_worker(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG], p2[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned opens;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   fill(disk, BIG, 41);
   fill(p1, BIG, 42);
   fill(l1, BIG, 43);
   fill(p2, BIG, 44);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "state_load: no load");
   use_test_vfs(true);
   main_thread      = sthread_get_current_thread_id();
   main_write_opens = 0;
   slots[0] = autosave_new(SAVE, ram, BIG, 100, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "state_load: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   /* Unchanged: it rests 100 s without writing. */
   autosave_check();

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   CHECK(holds(SAVE, p1, BIG), "state_load: the flush was not written");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "state_load: a copy before the load");

   memcpy(ram, l1, BIG);
   wait_requested();
   autosave_check();
   CHECK(wait_puts(2) && holds(SAVE, l1, BIG),
         "state_load: the load not written");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "state_load: no copy of the pre-load save");

   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   CHECK(holds(SAVE, p2, BIG), "state_load: second flush not written");
   memcpy(ram, l1, BIG);
   wait_requested();
   autosave_check();
   CHECK(wait_puts(4) && holds(SAVE, l1, BIG),
         "state_load: second load not written");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "state_load: no copy for the second load");

   /* Unchanged: the flush wakes it from its rest; nothing written. */
   opens = get_write_opens();
   event_flush_save_files(true, false, 0);
   wait_requested();
   CHECK(get_write_opens() == opens, "state_load: unchanged, written");
   CHECK(main_write_opens == 0, "state_load: the main thread wrote");
   stop();
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* A loaded save with its session state; the test VFS on. */
static void flush_lane_begin(const void *disk, void *ram)
{
   clean();
   put(save_name, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save_name);
   CHECK(event_load_save_files(false), "flush lane: no load");
   use_test_vfs(true);
   main_thread      = sthread_get_current_thread_id();
   main_write_opens = 0;
}

static void flush_lane_end(void)
{
   stop();
   gate_next = false;
   gate_ec   = NULL;
   set_vfs(0, false);
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* A worker parked in its wait for a copy; it writes nothing after its
 * next wake until the gate opens. */
static void start_parked_at(const char *path, void *ram)
{
   unsigned i;
   retro_atomic_int_init(&gate_parked, 0);
   retro_atomic_int_init(&gate_open, 0);
   gate_next = true;
   start_at(path, ram, BIG, false);
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&gate_parked); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&gate_parked),
         "parked: the worker did not wait");
}

static void start_parked(void *ram)
{
   start_parked_at(save_name, ram);
}

/* With a worker and FAT mtimes: the worker's stat after its own
 * writes, two flushes back to back included, keeps them from looking
 * like another program's; another program's write is backed up before
 * the next one, with one notice, on screen only. */
static void lane_changed_elsewhere_worker(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned i;
   const enum save_backup_reason ce = SAVE_BACKUP_CHANGED_ELSEWHERE;

   clean();
   fill(disk, BIG, 61);
   put(SAVE, disk, BIG);
   CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
         "changed_worker: cannot age the save");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "changed_worker: no load");
   start_parked_at(SAVE, ram);
   ram[0] = 1;
   event_flush_save_files(true, false, 0);
   ram[0] = 2;
   event_flush_save_files(true, false, 0);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   for (i = 0; i < 3; i++)
   {
      ram[0] = (unsigned char)(i + 3);
      capture_and_wait();
   }
   capture_and_wait();
   CHECK(holds(SAVE, ram, BIG), "changed_worker: an own write not written");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "changed_worker: an own write was backed up");
   CHECK(!notice_num, "changed_worker: an own write told");

   fill(other, BIG, 62);
   put_elsewhere(SAVE, other, BIG, 4);
   ram[0] = 9;
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("backups", ce, newest, sizeof(newest)) == 1
         && holds(newest, other, BIG),
         "changed_worker: no copy of the other program's save");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "changed_worker: another copy or recovery file");
   CHECK(holds(SAVE, ram, BIG), "changed_worker: not written after the copy");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_worker: not one notice");

   put_elsewhere(SAVE, other, BIG / 2, 0);
   ram[0] = 10;
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("backups", ce, newest, sizeof(newest)) == 2
         && holds(newest, other, BIG / 2),
         "changed_worker: a size change was not backed up");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_worker: a second notice");

   ram[0] = 11;
   capture_and_wait();
   capture_and_wait();
   CHECK(holds(SAVE, ram, BIG)
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
         "changed_worker: an own write after it was backed up");
   CHECK(notice_num == 1, "changed_worker: an own write after it told");
   stop();
   gate_next = false;
   gate_ec   = NULL;
   CHECK(notice_num == 1 && !logged('W', "") && !logged('E', ""),
         "changed_worker: logged or told at the end");
   fat_mtime = false;
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* lane_changed_elsewhere_no_room_close() with a worker: its notice
 * names that folder too. */
static void lane_changed_elsewhere_no_room_worker(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   static char path[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned wrong = notice_dir_wrong;

   clean();
   deep_save(path, sizeof(path));
   fill(disk, BIG, 74);
   put(path, disk, BIG);
   CHECK(path_get_mtime(path, &mtime) && path_set_mtime(path, mtime - 60),
         "no_room_worker: cannot age the save");
   memset(ram, 0, BIG);
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(path);
   CHECK(event_load_save_files(false), "no_room_worker: no load");
   start_at(path, ram, BIG, false);

   fill(other, BIG, 75);
   put_elsewhere(path, other, BIG, 4);
   ram[0] = 9;
   capture_and_wait();
   capture_and_wait();
   CHECK(holds(path, ram, BIG), "no_room_worker: not written after the copy");
   CHECK(no_room_copy_told(path, other, wrong),
         "no_room_worker: the copy or its notice not in its recovery folder");
   stop();
   fat_mtime = false;
   use_test_vfs(false);
   path_deinit_savefile();
   deep_save_remove(path);
   clean();
}

/* A flush and a filled snapshot pending together, whichever came
 * first: the flush is written and the snapshot, which the next check
 * makes again, is not. */
static void lane_flush_with_snapshot(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 70, 'D');
   fill_id(s1, BIG, 71, 'S');
   fill_id(p1, BIG, 72, 'P');
   fill_id(l1, BIG, 73, 'L');
   for (c = 0; c < 2; c++)
   {
      flush_lane_begin(disk, ram);
      start_parked(ram);
      if (c)
      {
         memcpy(ram, s1, BIG);
         autosave_check();
      }
      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      memcpy(ram, l1, BIG);
      if (!c)
         autosave_check();
      CHECK(  !retro_atomic_load_acquire_int(&slots[0]->snapshot_requested)
            && autosave_flush_waiting(slots[0]),
            "with_snapshot: not both pending");
      CHECK(holds(SAVE, disk, BIG), "with_snapshot: written while held");

      retro_atomic_store_release_int(&gate_open, 1);
      wait_flushed();
      wait_requested();
      CHECK(holds(SAVE, p1, BIG), "with_snapshot: the flush not written");
      CHECK(written_in_order("P"), "with_snapshot: a snapshot was written");
      CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
            "with_snapshot: a copy before the next write");

      capture_and_wait();
      CHECK(holds(SAVE, l1, BIG), "with_snapshot: the load not written");
      CHECK(written_in_order("PL"), "with_snapshot: written out of order");
      CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == 1 && holds(newest, p1, BIG),
            "with_snapshot: the pre-load save is not in one copy");
      CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
            "with_snapshot: another copy");
      CHECK(logged('I', "is backed up before its next write") == 1
            && logged('I', "Backed up") == 1,
            "with_snapshot: not one log line per load and per copy");
      CHECK(quiet(), "with_snapshot: a recovery file, notice or warning");
      CHECK(main_write_opens == 0, "with_snapshot: the main thread wrote");
      flush_lane_end();
   }
}

/* A second flush queues behind the first and both are written in
 * order, each owing its own copy. A third, with both out, takes the
 * waiting one's place and owes what that one owed: the image it
 * replaced gets no copy, and nothing is recovered or told. */
static void lane_flush_queue(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], p3[BIG],
                        l1[BIG], p4[BIG], p5[BIG], p6[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 74, 'D');
   fill_id(p1, BIG, 75, 'P');
   fill_id(p2, BIG, 76, 'Q');
   fill_id(p3, BIG, 77, 'R');
   fill_id(l1, BIG, 78, 'L');
   fill_id(p4, BIG, 79, 'T');
   fill_id(p5, BIG, 80, 'U');
   fill_id(p6, BIG, 73, 'V');
   flush_lane_begin(disk, ram);
   start_parked(ram);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p3, BIG);
   event_flush_save_files(true, false, 0);
   memcpy(ram, l1, BIG);
   CHECK(holds(SAVE, disk, BIG), "queue: written while held");
   CHECK(quiet(), "queue: the third image refused");

   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, p3, BIG), "queue: the third image not written");
   CHECK(written_in_order("PR"), "queue: not the first and third in order");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "queue: the first image is not in one copy");

   /* The third image owed nothing; the copy the second owed is owed now. */
   capture_and_wait();
   CHECK(holds(SAVE, l1, BIG), "queue: the load not written");
   CHECK(written_in_order("PRL"), "queue: the load out of order");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p3, BIG),
         "queue: the third image not copied for the second's load");

   /* Slot 1 holds the older image now: it still goes first. */
   memcpy(ram, p4, BIG);
   event_flush_save_files(true, false, 0);
   wait_flushed();
   wait_requested();
   retro_atomic_store_release_int(&gate_open, 0);
   memcpy(ram, p5, BIG);
   event_flush_save_files(true, false, 0);
   memcpy(ram, p6, BIG);
   event_flush_save_files(true, false, 0);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(written_in_order("PRLTUV"), "queue: a later flush out of order");
   CHECK(holds(SAVE, p6, BIG), "queue: a later flush not written");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2,
         "queue: a copy for a flush that owed none");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
         "queue: another copy");
   CHECK(logged('I', "is backed up before its next write") == 2
         && logged('I', "Backed up") == 2,
         "queue: not one log line per load and per copy");
   CHECK(quiet(), "queue: a recovery file, notice or warning");
   CHECK(main_write_opens == 0, "queue: the main thread wrote");
   flush_lane_end();
}

/* A load's image the same as the one waiting adds what it owes to that
 * one, unfilled; a later load's image then takes the waiting one's
 * place and owes that too. */
static void lane_flush_queue_same(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], p3[BIG],
                        l1[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned last;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 81, 'D');
   fill_id(p1, BIG, 82, 'P');
   fill_id(p2, BIG, 83, 'Q');
   fill_id(p3, BIG, 84, 'R');
   fill_id(l1, BIG, 85, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, 0);
   event_flush_save_files(true, false, bsl);
   last = !slots[0]->flush_fill;
   CHECK(     !slots[0]->flush_owed[last]
         && (retro_atomic_load_acquire_int(&slots[0]->flush[last]) & bsl),
         "queue_same: the same image filled again");
   memcpy(ram, p3, BIG);
   event_flush_save_files(true, false, 0);
   memcpy(ram, l1, BIG);
   CHECK(quiet(), "queue_same: an image refused");

   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, p3, BIG), "queue_same: the third image not written");
   CHECK(written_in_order("PR"),
         "queue_same: not the first and third in order");
   capture_and_wait();
   CHECK(holds(SAVE, l1, BIG), "queue_same: the next write not made");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p3, BIG),
         "queue_same: the third image not copied for the second's load");
   CHECK(quiet(), "queue_same: a recovery file, notice or warning");
   CHECK(main_write_opens == 0, "queue_same: the main thread wrote");
   flush_lane_end();
}

/* A slot whose memory changed size is not retired while a flush is
 * out; once it is written, it is, and the new worker backs it up. */
static void lane_flush_retire_guard(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], big[BIG + 64];
   char newest[PATH_MAX_LENGTH];
   unsigned i, before;
   autosave_t *held;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 81, 'D');
   fill_id(p1, BIG, 82, 'P');
   fill_id(big, sizeof(big), 83, 'B');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   held = slots[0];

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   core_data = big;
   core_size = sizeof(big);
   before    = creates;
   for (i = 0; i < 3; i++)
      autosave_check();
   CHECK(slots[0] == held && !autosave_quitting(held) && creates == before,
         "retire_guard: retired with a flush out");
   CHECK(autosave_flush_waiting(held), "retire_guard: the flush not out");

   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   CHECK(holds(SAVE, p1, BIG), "retire_guard: the flush not written");
   wait_requested();
   for (i = 0; i < 5000 && slots[0] == held; i++)
   {
      autosave_check();
      retro_sleep(1);
   }
   CHECK(slots[0] != held && creates == before + 1,
         "retire_guard: not retired once written");
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, big, sizeof(big)), "retire_guard: new size not written");
   CHECK(written_in_order("PB"), "retire_guard: written out of order");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "retire_guard: the flush is not in one copy");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "retire_guard: another copy");
   CHECK(logged('I', "is backed up before its next write") == 1
         && logged('I', "Backed up") == 1,
         "retire_guard: not one log line per load and per copy");
   CHECK(quiet(), "retire_guard: a recovery file, notice or warning");
   CHECK(main_write_opens == 0, "retire_guard: the main thread wrote");
   flush_lane_end();
}

/* Quit with one flush out, and with two: all are written, in order, a
 * filled snapshot is dropped, and the close pays what the last owes. */
static void lane_flush_at_quit(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 84, 'D');
   fill_id(p1, BIG, 85, 'P');
   fill_id(p2, BIG, 86, 'Q');
   fill_id(l1, BIG, 87, 'L');
   for (c = 0; c < 2; c++)
   {
      flush_lane_begin(disk, ram);
      start_parked(ram);
      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      if (c)
      {
         memcpy(ram, p2, BIG);
         event_flush_save_files(true, false, bsl);
      }
      memcpy(ram, l1, BIG);
      autosave_check();

      stop();
      CHECK(holds(SAVE, c ? p2 : p1, BIG), "at_quit: a flush not written");
      CHECK(written_in_order(c ? "PQ" : "P"), "at_quit: not those in order");
      CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == c && (!c || holds(newest, p1, BIG)),
            "at_quit: the first flush is not in a copy");
      CHECK(main_write_opens == 0, "at_quit: the main thread wrote");

      event_save_files(true, false, true, true, NULL, NULL);
      CHECK(holds(SAVE, l1, BIG), "at_quit: the close did not write");
      CHECK(written_in_order(c ? "PQL" : "PL"), "at_quit: close out of order");
      CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == c + 1 && holds(newest, c ? p2 : p1, BIG),
            "at_quit: the close did not copy the last flush");
      CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == c + 1,
            "at_quit: another copy");
      CHECK(logged('I', "is backed up before its next write") == c + 1
            && logged('I', "Backed up") == c + 1,
            "at_quit: not one log line per load and per copy");
      CHECK(quiet(), "at_quit: a recovery file, notice or warning");
      gate_next = false;
      gate_ec   = NULL;
      use_test_vfs(false);
      path_deinit_savefile();
      clean();
   }
}

/* A live worker's memory changed size: the flush is written on the
 * main thread, then the copy is owed; the next check retires the
 * worker and the new one pays it. */
static void lane_flush_size_changed(void)
{
   static unsigned char disk[BIG], ram[BIG], n1[BIG + 64], l1[BIG + 64];
   char newest[PATH_MAX_LENGTH];
   autosave_t *old;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 88, 'D');
   fill_id(n1, sizeof(n1), 89, 'N');
   fill_id(l1, sizeof(l1), 90, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   old = slots[0];

   core_data = n1;
   core_size = sizeof(n1);
   event_flush_save_files(true, false, bsl);
   CHECK(holds(SAVE, n1, sizeof(n1)), "size_changed: not written");
   CHECK(main_write_opens == 1, "size_changed: not on the main thread");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "size_changed: a copy before the next write");
   CHECK(slots[0] == old && !autosave_quitting(old),
         "size_changed: retired by the flush");

   core_data = l1;
   autosave_check();
   CHECK(slots[0] != old, "size_changed: not retired at the next check");
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, l1, sizeof(l1)), "size_changed: the load not written");
   CHECK(written_in_order("NL"), "size_changed: written out of order");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, n1, sizeof(n1)),
         "size_changed: the flush is not in one copy");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "size_changed: another copy");
   CHECK(logged('I', "is backed up before its next write") == 1
         && logged('I', "Backed up") == 1,
         "size_changed: not one log line per load and per copy");
   CHECK(quiet(), "size_changed: a recovery file, notice or warning");
   CHECK(main_write_opens == 1, "size_changed: the main thread wrote again");
   flush_lane_end();
}

/* A flush whose write fails, cut short or its rename refused: the save
 * stays, the image goes to one recovery file, one notice and no line
 * in the log from the worker; the next write backs up the old save. */
static void lane_flush_write_fails(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 91, 'D');
   fill_id(p1, BIG, 92, 'P');
   fill_id(l1, BIG, 93, 'L');
   for (c = 0; c < 2; c++)
   {
      flush_lane_begin(disk, ram);
      start(ram, BIG, false);
      set_vfs(c ? 0 : 4096, c != 0);
      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      wait_flushed();
      set_vfs(0, false);
      memcpy(ram, l1, BIG);
      wait_requested();

      CHECK(holds(SAVE, disk, BIG), "flush_write: the save changed");
      CHECK(!exists(WORKER_TEMP), "flush_write: the temporary was left");
      CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest,
               sizeof(newest)) == 1 && holds(newest, p1, BIG),
            "flush_write: the image is not in one recovery file");
      CHECK(!copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0),
            "flush_write: a copy before the next write");

      capture_and_wait();
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
            "flush_write: not one recovery notice");
      CHECK(!logged('W', "") && !logged('E', ""),
            "flush_write: the worker logged");
      CHECK(holds(SAVE, l1, BIG), "flush_write: the load not written");
      CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == 1 && holds(newest, disk, BIG),
            "flush_write: the old save is not in one copy");
      CHECK(copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 1
            && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
            "flush_write: another recovery file or copy");
      capture_and_wait();
      CHECK(notice_num == 1, "flush_write: another notice");
      CHECK(main_write_opens == 0, "flush_write: the main thread wrote");
      flush_lane_end();
   }
}

/* With a worker, as lane_flush_landed_sync(); also once the worker
 * itself wrote what had failed, refused with both slots full, and
 * behind a writer of the old size that has not ended */
static void lane_flush_landed_worker(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], p3[BIG],
                        n1[BIG + 64];
   unsigned c, opens;

   fill_id(disk, BIG, 105, 'D');
   fill_id(p1, BIG, 106, 'P');
   fill_id(p2, BIG, 107, 'Q');
   fill_id(p3, BIG, 108, 'R');
   /* 0: over a save; 1: none yet */
   for (c = 0; c < 2; c++)
   {
      flush_lane_begin(disk, ram);
      if (c)
         filestream_delete(SAVE);
      start(ram, BIG, false);
      opens = get_write_opens();
      CHECK(use_flush() && get_write_opens() == opens,
            "landed: an unchanged save did not land, or was written");
      memcpy(ram, p1, BIG);
      set_vfs(0, true);
      CHECK(!use_flush(), "landed: a refused write landed");
      CHECK(c ? !exists(SAVE) : holds(SAVE, disk, BIG),
            "landed: a refused write changed the save");
      set_vfs(0, false);
      capture_and_wait();
      CHECK(holds(SAVE, p1, BIG) && event_save_files_landed(),
            "landed: not landed once the worker wrote it");
      CHECK(use_flush(), "landed: refused for a write since mended");
      memcpy(ram, p2, BIG);
      CHECK(use_flush() && holds(SAVE, p2, BIG),
            "landed: a changed save did not land");
      CHECK(main_write_opens == 0, "landed: the main thread wrote");
      flush_lane_end();
   }

   flush_lane_begin(disk, ram);
   start_parked(ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, 0);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, 0);
   memcpy(ram, p3, BIG);
   event_flush_kept_save_files(true, false);
   CHECK(!autosave_quiet(SAVE), "landed: idle with two flushes out");
   retro_atomic_store_release_int(&gate_open, 1);
   CHECK(!use_landed() && holds(SAVE, p2, BIG),
         "landed: a kept image refused outright landed");
   capture_and_wait();
   CHECK(holds(SAVE, p3, BIG), "landed: the refused image not written after");
   flush_lane_end();

   for (c = 0; c < 2; c++)
   {
      fill_id(n1, sizeof(n1), 109, 'N');
      flush_lane_begin(disk, ram);
      start_parked(ram);
      core_data = n1;
      core_size = sizeof(n1);
      autosave_check();
      slots[0]  = autosave_state.list[0];
      CHECK(slots[0]->prev != NULL, "landed: the old writer has ended");
      n1[1]++;
      set_vfs(0, c != 0);
      event_flush_kept_save_files(true, false);
      CHECK(!autosave_quiet(SAVE), "landed: idle behind the old writer");
      retro_atomic_store_release_int(&gate_open, 1);
      CHECK(use_landed() == !c && holds(SAVE, c ? disk : n1,
               c ? BIG : sizeof(n1)),
            "landed: the new writer's image behind the old one");
      set_vfs(0, false);
      flush_lane_end();
   }
}

/* Flushes the image, which cannot be written, and shows it. */
static void flush_failing(void *ram, const void *image)
{
   memcpy(ram, image, BIG);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_flushed();
   capture_and_wait();
}

/* The same memory flushed again into a failing save: one recovery file,
 * in whichever folder the chain reached, each flush told. Only the
 * newest recovery file is compared, not a newer copy nor an older one.
 * Newest by mtime: in one second, so the held file, rewritten by each
 * check, is never newer than the flushes' (lane_held_named_flush). */
static void lane_flush_same_image(void)
{
   static unsigned char cut[BIG * 2], disk[BIG], ram[BIG], p1[BIG], p2[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   unsigned c;

   fill_id(disk, BIG, 103, 'D');
   fill_id(p1, BIG, 104, 'P');
   fill_id(p2, BIG, 105, 'Q');
   for (c = 0; c < 2; c++)
   {
      const char *save = c ? "blk/game.srm" : SAVE;
      const char *dir  = c ? "cfg/recovery" : "backups";
      clean();
      if (c)
      {
         path_mkdir("blk");
         put("blk/backups", "x", 1);
         put_cut_rzip(save, disk, BIG, cut, &cut_len);
      }
      else
         put(save, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      event_load_save_files(false);
      notice_num = 0;
      LOG_LOCK();
      log_num = 0;
      LOG_UNLOCK();
      use_test_vfs(true);
      recovery_one_second = true;
      set_vfs(4096, false);
      start_at(save, ram, BIG, false);

      /* Besides one notice per flush, once a session: the autosave
       * write that failed. A check's image is in the flush's file, which
       * that flush named. The copy that cannot be made is logged. */
      flush_failing(ram, p1);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
            && holds(newest, p1, BIG),
            "same: the image is not in one recovery file");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && notice_num == 1, "same: not told");
      if (!c)
         CHECK(copies(dir, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
               "same: no newer copy to skip over");

      flush_failing(ram, p1);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
            && holds(newest, p1, BIG),
            "same: the same image made another file");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2
            && notice_num == 3 - c, "same: the same image not told");

      flush_failing(ram, p2);
      flush_failing(ram, p1);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 3
            && holds(newest, p1, BIG),
            "same: compared with more than the newest");
      flush_failing(ram, p1);
      CHECK(copies(dir, SAVE_BACKUP_UNSAVED, NULL, 0) == 3,
            "same: the newest not compared");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 5
            && notice_num == 6 - c, "same: not one notice each");

      /* The chain's first folder works again: the newest is still in
       * the fallback, and is the file. */
      if (c)
      {
         filestream_delete("blk/backups");
         flush_failing(ram, p1);
         CHECK(!copies("blk/backups", SAVE_BACKUP_UNSAVED, NULL, 0)
               && copies(dir, SAVE_BACKUP_UNSAVED, NULL, 0) == 3,
               "same: the newest in another folder not compared");
         CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 6 && notice_num == 6,
               "same: the other folder's not told");
      }
      capture_and_wait();
      CHECK(holds(save, c ? cut : disk, c ? (size_t)cut_len : BIG),
            "same: the save changed");
      CHECK(logged('W', "Couldn't back up") == (c ? 5u : 0u)
            && logged('W', "") == (c ? 5u : 0u) && !logged('E', ""),
            "same: the worker logged other than its failed copies");
      stop();
      recovery_one_second = false;
      set_vfs(0, false);
      use_test_vfs(false);
      path_deinit_savefile();
      clear_dir("blk/backups");
      path_rmdir("blk/backups");
   }
   clean();
}

static void stall(int mode);
static bool wait_stalled(void);

/* A flush whose owed copy cannot be made: the save stays and the image
 * goes to one recovery file; both notices, each once. Later checks
 * hold their image in the session's one recovery file, named once,
 * where the close's image goes too. */
static void lane_flush_copy_fails(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   unsigned i;
   const int bsl    = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 94);
   fill(p1, BIG, 95);
   fill(l1, BIG, 96);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "flush_copy: a cut rzip loaded");
   notice_num = 0;
   use_test_vfs(true);
   start_at(save, ram, BIG, false);

   /* No notice before the image is kept, then only where it is */
   memcpy(ram, p1, BIG);
   stall(12);
   event_flush_save_files(true, false, bsl);
   CHECK(wait_stalled(), "flush_copy: the image never kept");
   autosave_check();
   CHECK(!notice_num, "flush_copy: told before the image was kept");
   stall(0);
   wait_flushed();
   memcpy(ram, l1, BIG);
   wait_requested();
   CHECK(holds(save, cut, (size_t)cut_len),
         "flush_copy: written without its copy");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "flush_copy: the image is not in one recovery file");

   for (i = 0; i < 3; i++)
      capture_and_wait();
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "flush_copy: not one recovery notice each");
   CHECK(!notices(MSG_SAVE_BACKUP_FAILED),
         "flush_copy: a backup notice besides where the save went");
   CHECK(notice_num == 2, "flush_copy: another notice");
   CHECK(logged('W', "Couldn't back up") == 1,
         "flush_copy: the failed copy not logged");
   CHECK(!logged('W', "Unsaved progress"), "flush_copy: the worker logged");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 2 && holds(newest, l1, BIG),
         "flush_copy: the checks' image is not in one recovery file");
   CHECK(holds(save, cut, (size_t)cut_len), "flush_copy: written after");
   stop();

   fill(ram, BIG, 97);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, cut, (size_t)cut_len), "flush_copy: written at close");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 2 && holds(newest, ram, BIG),
         "flush_copy: the close's image is not in the session's file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2 && notice_num == 2,
         "flush_copy: the close named it again");
   CHECK(logged('W', "Couldn't back up") == 2,
         "flush_copy: the close's failed copy not logged");
   CHECK(logged('W', "Unsaved progress") == 1,
         "flush_copy: the close not logged");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* A flush with nowhere for its image: each is shown as not saved. */
static void lane_flush_unrecoverable(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], p3[BIG];
   const char *save = "blk/game.srm";
   const int bsl    = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   clean();
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(disk, BIG, 97);
   fill(p1, BIG, 98);
   fill(p2, BIG, 99);
   fill(p3, BIG, 106);
   put(save, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(event_load_save_files(false), "unrecoverable: no load");
   use_test_vfs(true);
   set_vfs(4096, false);
   start_at(save, ram, BIG, false);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   autosave_check();
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1, "unrecoverable: not shown");
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   autosave_check();
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 2,
         "unrecoverable: the second not shown");
   CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1 && notice_num == 3,
         "unrecoverable: the lost image's failed copy not shown");
   CHECK(!notices(MSG_SAVE_WRITE_RECOVERED),
         "unrecoverable: told it was recovered");
   CHECK(holds(save, disk, BIG), "unrecoverable: the save changed");
   CHECK(!exists("blk/game.srm.auto.tmp"),
         "unrecoverable: the temporary was left");
   CHECK(!copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "unrecoverable: a recovery file");
   CHECK(!logged('W', "Unsaved progress") && !logged('W', "msg"),
         "unrecoverable: the worker logged");

   /* Lost at the exit: no later session can tell. */
   memcpy(ram, p3, BIG);
   event_flush_save_files(true, false, bsl);
   stop();
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 3, "unrecoverable: not shown at exit");
   CHECK(logged_msg(MSG_SAVE_WRITE_FAILED) == 1
         && logged('W', "Couldn't back up") == 2 && logged('W', "") == 3,
         "unrecoverable: not one log line at exit and each failed copy");
   set_vfs(0, false);
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* A flush that fails at quit: no check runs after it, and the image is
 * in a recovery file and shown all the same. */
static void lane_flush_fails_at_quit(void)
{
   static unsigned char cut[BIG * 2], disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   const int bsl    = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 100, 'D');
   fill_id(p1, BIG, 101, 'P');
   fill_id(l1, BIG, 102, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   set_vfs(4096, false);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   stop();
   set_vfs(0, false);
   CHECK(holds(SAVE, disk, BIG), "fails_at_quit: the save changed");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
         && holds(newest, p1, BIG),
         "fails_at_quit: the image is not in one recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "fails_at_quit: not one recovery notice");
   CHECK(logged_msg(MSG_SAVE_WRITE_RECOVERED) == 1 && logged('W', "") == 1,
         "fails_at_quit: not one log line");

   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, l1, BIG), "fails_at_quit: the close did not write");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, disk, BIG),
         "fails_at_quit: the old save is not in one copy");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 1
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
         "fails_at_quit: another recovery file or copy");
   CHECK(logged('W', "") == 1, "fails_at_quit: the close logged a warning");
   gate_next = false;
   gate_ec   = NULL;
   use_test_vfs(false);
   path_deinit_savefile();
   clean();

   /* Its copy fails too: that notice is not logged here. */
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill_id(disk, BIG, 107, 'D');
   put_cut_rzip(save, disk, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   event_load_save_files(false);
   notice_num = 0;
   LOG_LOCK();
   log_num = 0;
   LOG_UNLOCK();
   start_parked_at(save, ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   stop();
   CHECK(holds(save, cut, (size_t)cut_len),
         "fails_at_quit: written without its copy");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "fails_at_quit: the image is not in one recovery file, copy failed");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED) && notice_num == 1,
         "fails_at_quit: not one notice, copy failed");
   CHECK(logged_msg(MSG_SAVE_WRITE_RECOVERED) == 1
         && logged('W', "Couldn't back up") == 1 && logged('W', "") == 2,
         "fails_at_quit: not one log line each, copy failed");
   gate_next = false;
   gate_ec   = NULL;
   path_deinit_savefile();

   /* Through autosave_deinit() itself. */
   flush_lane_begin(disk, ram);
   CHECK(autosave_start(false, 1), "fails_at_quit: autosave_start failed");
   set_vfs(4096, false);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   joining_all = true;
   autosave_deinit();
   joining_all = false;
   CHECK(holds(SAVE, disk, BIG), "fails_at_quit: deinit, the save changed");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest, sizeof(newest)) == 1
         && holds(newest, p1, BIG),
         "fails_at_quit: deinit, the image is not in one recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "fails_at_quit: deinit, not one recovery notice");
   CHECK(logged_msg(MSG_SAVE_WRITE_RECOVERED) == 1 && logged('W', "") == 1,
         "fails_at_quit: deinit, not one log line");
   flush_lane_end();
}

/* A retired worker is reaped inside a check, which does not log: what
 * it raised is only shown. */
static void lane_flush_reap_no_log(void)
{
   static unsigned char disk[BIG], ram[BIG], big[BIG + 64];
   static char rec[PATH_MAX_LENGTH];
   unsigned i;
   autosave_t *held;

   fill_id(disk, BIG, 108, 'D');
   fill_id(big, sizeof(big), 109, 'B');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   held      = slots[0];
   core_data = big;
   core_size = sizeof(big);
   autosave_check();
   CHECK(slots[0] != held && slots[0]->prev == held,
         "reap: not retired");
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&held->exited); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&held->exited),
         "reap: the retired worker did not end");
   CHECK(save_backups_recover(rec, sizeof(rec), SAVE, big, BIG, false),
         "reap: no recovery file made");
   retro_atomic_fetch_or_int(&held->file->flags, SAVE_FILE_FLUSH_RECOVERED);
   autosave_reap(slots[0]);
   CHECK(!slots[0]->prev, "reap: not joined");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "reap: not shown");
   CHECK(!logged('W', ""), "reap: logged inside a check");
   flush_lane_end();
}

/* Erased memory's flush that fails leaves nothing to recover: told as
 * not saved, and no empty recovery file. */
static void lane_flush_zero_bytes(void)
{
   static unsigned char disk[BIG], ram[BIG];

   fill_id(disk, BIG, 110, 'D');
   flush_lane_begin(disk, ram);
   core_size = 0;
   slots[0]  = autosave_new(SAVE, ram, 0, 0, false, RETRO_MEMORY_SAVE_RAM,
         true, save_file_get(0));
   CHECK(slots[0] != NULL, "zero_bytes: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   set_vfs(0, true);
   event_flush_save_files(true, false, 0);
   wait_flushed();
   stop();
   set_vfs(0, false);
   CHECK(holds(SAVE, disk, BIG), "zero_bytes: the save changed");
   CHECK(!copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "zero_bytes: an empty recovery file");
   CHECK(     notices(MSG_SAVE_WRITE_FAILED) == 1
         && notices(MSG_SAVE_RAM_CUT_COPIED) == 1 && notice_num == 2,
         "zero_bytes: not told as not saved, or the cut copy not shown");
   flush_lane_end();
}

/* TSan's instrumentation, not the flush, is what is timed there. */
#if defined(__SANITIZE_THREAD__)
#define FLUSH_TIMED 0
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define FLUSH_TIMED 0
#endif
#endif
#ifndef FLUSH_TIMED
#define FLUSH_TIMED 1
#endif

/* With a worker resting a long interval: menu open and pause
 * only copy on the main thread (timed); the worker writes a changed
 * save at once and not an unchanged one. A failed write is left to
 * the next check: no recovery file, autosave's notice. */
static void lane_flush_points_worker(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned opens, i;

   fill(disk, BIG, 51);
   flush_lane_begin(disk, ram);
   slots[0] = autosave_new(SAVE, ram, BIG, 100, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "flush: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   autosave_check();

   for (i = 0; i < 3; i++)
   {
      retro_time_t t;
      fill(ram, BIG, 52 + i);
      opens = get_write_opens();
      t     = cpu_features_get_time_usec();
      event_flush_kept_save_files(true, false);
      t     = cpu_features_get_time_usec() - t;
      CHECK(!FLUSH_TIMED || t < 2000,
            "flush: the main thread took 2 ms or more");
      CHECK(wait_puts(i + 1) && holds(SAVE, ram, BIG),
            "flush: a changed save not written");
      wait_requested();
      autosave_check();
      CHECK(get_write_opens() == opens + 1, "flush: not one write");
      opens = get_write_opens();
      event_flush_kept_save_files(true, false);
      wait_requested();
      autosave_check();
      CHECK(get_write_opens() == opens, "flush: an unchanged save written");
   }

   fill(ram, BIG, 58);
   set_vfs(4096, false);
   event_flush_kept_save_files(true, false);
   wait_requested();
   set_vfs(0, false);
   CHECK(!holds(SAVE, ram, BIG), "flush: a failed write changed the save");
   CHECK(!copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "flush: a recovery file for memory that stays");
   autosave_check();
   CHECK(wait_puts(4) && holds(SAVE, ram, BIG),
         "flush: a failed write not left to the next check");
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1 && notice_num == 1,
         "flush: a failed write not told as autosave's");
   CHECK(main_write_opens == 0, "flush: the main thread wrote");
   flush_lane_end();
}

static void stall(int mode)
{
   retro_atomic_store_release_int(&stalled, 0);
   retro_atomic_store_release_int(&stall_mode, mode);
}

static bool wait_stalled(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&stalled))
         return true;
      retro_sleep(1);
   }
   return false;
}

/* Another program writes the save, then removes it between the
 * worker's stat and its copy: nothing to copy, so no notice names a
 * folder; a later change is still copied and told. */
static void lane_changed_elsewhere_vanished_worker(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned wrong = notice_dir_wrong;
   const enum save_backup_reason ce = SAVE_BACKUP_CHANGED_ELSEWHERE;

   clean();
   fill(disk, BIG, 76);
   put(SAVE, disk, BIG);
   CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
         "vanished_worker: cannot age the save");
   memset(ram, 0, BIG);
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "vanished_worker: no load");
   main_thread = sthread_get_current_thread_id();
   stall_owed  = &save_file_get(0)->owed;
   start(ram, BIG, false);

   fill(other, BIG, 77);
   put_elsewhere(SAVE, other, BIG, 4);
   ram[0] = 9;
   stall(13);
   autosave_check();
   CHECK(wait_stalled(), "vanished_worker: the worker did not stop");
   remove(SAVE);
   stall(0);
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, BIG), "vanished_worker: the memory not written");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "vanished_worker: a copy or recovery file of nothing");
   CHECK(notice_dir_wrong == wrong && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
         "vanished_worker: told of a copy that was never made");

   put_elsewhere(SAVE, other, BIG, 4);
   ram[0] = 10;
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("backups", ce, newest, sizeof(newest)) == 1
         && holds(newest, other, BIG),
         "vanished_worker: a later change not backed up");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1
         && notice_dir_wrong == wrong,
         "vanished_worker: a later change not told once");
   stop();
   stall_owed = NULL;
   CHECK(holds(SAVE, ram, BIG), "vanished_worker: not written at the end");
   fat_mtime = false;
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* Suspend writes on the main thread, synced, while the
 * worker runs. An image the worker took before that write never ends
 * up over it: one not yet written is dropped, and the main thread's
 * write is not taken for another program's; one being written is
 * followed by the suspend's image, which also replaces a flush waiting
 * behind it. A state load's write of memory that changed size, made
 * on the main thread, drops it too. */
static void lane_suspend_race(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], m2[BIG],
                        s3[BIG], f4[BIG], m5[BIG], s6[BIG];
   int64_t mtime = 0;

   fill_id(disk, BIG, 71, 'D');
   fill_id(s1, BIG, 72, 'A');
   fill_id(m2, BIG, 73, 'B');
   fill_id(s3, BIG, 74, 'C');
   fill_id(f4, BIG, 75, 'E');
   fill_id(m5, BIG, 76, 'F');
   fill_id(s6, BIG, 77, 'G');
   flush_lane_begin(disk, ram);
   /* Aged: the suspend's write gives the save another mtime. */
   CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
         "suspend: cannot age the save");
   save_file_keep_stat(save_file_get(0), SAVE);
   start(ram, BIG, false);

   /* Taken, not yet written: dropped. */
   memcpy(ram, s1, BIG);
   stall(1);
   autosave_check();
   CHECK(wait_stalled(), "suspend: the worker did not stop in its stat");
   memcpy(ram, m2, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, m2, BIG), "suspend: the first write not made");
   stall(0);
   wait_requested();
   CHECK(holds(SAVE, m2, BIG) && written_in_order("B"),
         "suspend: an older image written over the first");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "suspend: its own write taken for another program's");

   /* Being written, a flush waiting behind it. */
   memcpy(ram, s3, BIG);
   stall(2);
   autosave_check();
   CHECK(wait_stalled(), "suspend: the worker did not stop in its write");
   memcpy(ram, f4, BIG);
   event_flush_kept_save_files(true, false);
   memcpy(ram, m5, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, m5, BIG), "suspend: the second write not made");
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, m5, BIG), "suspend: the second write not put back");
   CHECK(written_in_order("BFCF"),
         "suspend: an older flush written over the second");

   /* A state load's resized write on the main thread. */
   memcpy(ram, s6, BIG);
   stall(1);
   autosave_check();
   CHECK(wait_stalled(), "suspend: the worker did not stop in its stat");
   ram[0]    = 'H';
   core_size = BIG / 2;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   stall(0);
   wait_requested();
   CHECK(holds(SAVE, ram, BIG / 2) && written_in_order("BFCFH"),
         "suspend: an older image written over the resized save");
   CHECK(notice_num == 1 && notices(MSG_SAVE_RAM_CUT_COPIED) == 1,
         "suspend: told, or the resized save's copy not shown");
   flush_lane_end();
}

/* A state load's (pass 0) or a suspend's (pass 1) write of memory that
 * changed size, made while the worker writes an older image, which
 * lands after it: that worker can't be handed the newer one, so it is
 * in one recovery file. Erased memory (pass 2) leaves none, and is not
 * told as a failed write. */
static void lane_resized_write_landed_over(void)
{
   static unsigned char disk[BIG], ram[BIG], older[BIG], newer[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;

   fill_id(disk, BIG, 31, 'D');
   fill_id(older, BIG, 32, 'A');
   fill_id(newer, BIG, 33, 'B');
   for (c = 0; c < 3; c++)
   {
      size_t len = c < 2 ? BIG / 2 : 0;
      flush_lane_begin(disk, ram);
      start(ram, BIG, false);
      memcpy(ram, older, BIG);
      stall(2);
      autosave_check();
      CHECK(wait_stalled(), "landed_over: the worker did not stop in its write");
      memcpy(ram, newer, BIG);
      core_size = len;
      if (c)
         event_save_files(true, false, true, true, NULL, NULL);
      else
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      CHECK(len ? holds(SAVE, newer, len) : emptied(SAVE),
            "landed_over: the main thread's write not made");
      stall(0);
      wait_requested();
      CHECK(holds(SAVE, older, BIG),
            "landed_over: the older image did not land");
      if (len)
         CHECK(copies("backups", SAVE_BACKUP_UNSAVED, newest,
                  sizeof(newest)) == 1 && holds(newest, newer, len)
               && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
               "landed_over: the newer image not in one recovery file, told");
      else
         CHECK(!copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0),
               "landed_over: a recovery file for erased memory");
      CHECK(!notices(MSG_SAVE_WRITE_FAILED),
            "landed_over: a write that was made told as failed");
      flush_lane_end();
   }
}

/* main_renamed: the worker stopped in its write goes on and ends it */
static void worker_write_ends(void)
{
   unsigned i;
   stall(0);
   for (i = 0; i < 5000
         && retro_atomic_load_acquire_int(&slots[0]->committing); i++)
      retro_sleep(1);
}

/* A state load's image of the old size, then a second state load writes
 * memory of another size. Taken but not yet in its write, the image is
 * paid and dropped: nothing lands, so nothing is recovered. In its
 * write, it lands over the main thread's even when it ends before the
 * main thread looks: the newer image is recovered. */
static void lane_resized_paid_dropped(void)
{
   static unsigned char disk[BIG], ram[BIG], older[BIG], newer[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned c;

   fill_id(disk, BIG, 41, 'D');
   fill_id(older, BIG, 42, 'A');
   fill_id(newer, BIG, 43, 'B');
   for (c = 0; c < 2; c++)
   {
      flush_lane_begin(disk, ram);
      start(ram, BIG, false);
      memcpy(ram, older, BIG);
      stall(c ? 2 : 1);
      event_flush_save_files(true, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      CHECK(wait_stalled(), "resized_paid: the worker did not stop");
      memcpy(ram, newer, BIG);
      core_size = BIG / 2;
      if (c)
         main_renamed = worker_write_ends;
      event_flush_save_files(true, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      main_renamed = NULL;
      stall(0);
      wait_requested();
      if (c)
         CHECK(holds(SAVE, older, BIG)
               && copies("backups", SAVE_BACKUP_UNSAVED, newest,
                  sizeof(newest)) == 1 && holds(newest, newer, BIG / 2)
               && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
               "resized_paid: the newer image, landed over, not recovered");
      else
         CHECK(holds(SAVE, newer, BIG / 2)
               && !copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0)
               && !notices(MSG_SAVE_WRITE_RECOVERED),
               "resized_paid: a dropped image recovered the save's memory");
      CHECK(!notices(MSG_SAVE_WRITE_FAILED),
            "resized_paid: a write that was made told as failed");
      flush_lane_end();
   }
}

/* The same at a kept flush: the save has not landed, and memory, which
 * stays, is written after. */
static void lane_flush_landed_resized(void)
{
   static unsigned char disk[BIG], ram[BIG], older[BIG], newer[BIG];

   fill_id(disk, BIG, 34, 'D');
   fill_id(older, BIG, 35, 'A');
   fill_id(newer, BIG, 36, 'B');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, older, BIG);
   stall(2);
   autosave_check();
   CHECK(wait_stalled(), "landed_resized: the worker did not stop in its write");
   memcpy(ram, newer, BIG);
   core_size = BIG / 2;
   event_flush_kept_save_files(true, false);
   CHECK(holds(SAVE, newer, BIG / 2),
         "landed_resized: the main thread's write not made");
   stall(0);
   CHECK(!use_landed() && holds(SAVE, older, BIG),
         "landed_resized: landed with an older image over it");
   CHECK(!copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0),
         "landed_resized: a recovery file for memory that stays");
   /* The writer is replaced, and the new one writes memory */
   wait_requested();
   capture_and_wait();
   capture_and_wait();
   CHECK(holds(SAVE, newer, BIG / 2), "landed_resized: not written after");
   flush_lane_end();
}

/* The worker stopped in a write. */
static bool wait_parked(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&stalled))
         return true;
      retro_sleep(1);
   }
   return false;
}

/* Until the worker asks for a copy. It asks before it takes a flush:
 * until that is written too. */
static bool serve_until_requested(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (     retro_atomic_load_acquire_int(&slots[0]->snapshot_requested)
            && !autosave_flush_waiting(slots[0]))
         return true;
      retro_sleep(1);
   }
   return false;
}

/* A save name with no room for ".auto.tmp": the worker writes it through
 * ".atm", the frame loop nothing. A suspend's write beside it is not
 * torn, stays the last, and takes neither a notice nor a copy. */
static void lane_long_name(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], s3[BIG], m5[BIG];

   fill_id(disk, BIG, 81, 'D');
   fill_id(s1, BIG, 82, 'A');
   fill_id(s3, BIG, 83, 'C');
   fill_id(m5, BIG, 84, 'F');
   if (!long_save(LONG_SAVE_LEN))
      return;
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);

   synced_writes = 0;
   memcpy(ram, s1, BIG);
   autosave_check();
   wait_requested();
   CHECK(holds(save_name, s1, BIG),
         "long name: not written without another check");
   CHECK(main_write_opens == 0 && synced_writes == 0,
         "long name: written in the frame loop");
   CHECK(!exists(worker_temp) && !exists(close_temp),
         "long name: a temporary left");

   memcpy(ram, s3, BIG);
   stall(2);
   autosave_check();
   CHECK(wait_parked(), "long name: the worker did not stop");
   memcpy(ram, m5, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save_name, m5, BIG),
         "long name: the suspend's write not made");
   stall(0);
   CHECK(serve_until_requested(), "long name: the worker did not ask again");
   autosave_check();
   wait_requested();
   CHECK(holds(save_name, m5, BIG), "long name: the suspend's write lost");
   CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "long name: a write of its own taken for another program's");
   CHECK(!notice_num, "long name: told");
   CHECK(!exists(worker_temp) && !exists(close_temp),
         "long name: a temporary left");
   flush_lane_end();
   long_save(0);
}

/* A write of a long-named save that stops part-way, as at a full disk:
 * the save keeps its old image, by the worker and at a close, and takes
 * the new one once there is room. From 252 bytes no temporary fits: the
 * save is not written, which is told. */
static void lane_long_name_cut(void)
{
   static const unsigned lens[] = { 246, 247, 250, 251, 252, 255 };
   static unsigned char disk[BIG], ram[BIG];
   char msg[96];
   unsigned i, close;

   /* A notice is cut, and the end of such a name with it */
   notice_dir_unchecked = true;
   fill_id(disk, BIG, 85, 'D');
   for (i = 0; i < 2 * ARRAY_SIZE(lens); i++)
   {
      unsigned len = lens[i / 2];
      unsigned n;
      close        = i & 1;
      if (!long_save(len))
         break;
      flush_lane_begin(disk, ram);
      start(ram, BIG, false);
      if (close)
         stop();
      set_vfs(BIG / 4, false);
      fill_id(ram, BIG, 86, 'A');
      for (n = 0; n < 2; n++)
      {
         if (close)
            event_save_files(true, false, true, true, NULL, NULL);
         else
         {
            autosave_check();
            CHECK(serve_until_requested(), "long name cut: no answer");
            /* Where a failed write is told */
            autosave_check();
            CHECK(serve_until_requested(), "long name cut: no answer");
         }
         snprintf(msg, sizeof(msg), "long name cut: %u bytes, %s: %s", len,
               close ? "close" : "autosave",
               n ? "not as it should be with room again"
                 : "the old save not kept");
         CHECK(holds(save_name, n && len < 252 ? ram : disk, BIG), msg);
         if (!n)
         {
            snprintf(msg, sizeof(msg), "long name cut: %u bytes, %s: "
                  "not told", len, close ? "close" : "autosave");
            CHECK(notice_num, msg);
         }
         CHECK(!exists(worker_temp) && !exists(close_temp),
               "long name cut: a temporary left");
         set_vfs(0, false);
      }
      if (close)
         start(ram, BIG, false);
      flush_lane_end();
   }
   notice_dir_unchecked = false;
   long_save(0);
}

/* A save folder that takes no writes (no write access, a read-only or
 * lost mount): the worker's writes fail as any other and are told; the
 * main thread opens nothing for them. */
static void lane_unwritable_folder(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG];

   fill_id(disk, BIG, 111, 'D');
   fill_id(s1, BIG, 112, 'A');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   VFS_LOCK();
   unwritable = true;
   VFS_UNLOCK();

   memcpy(ram, s1, BIG);
   autosave_check();
   CHECK(serve_until_requested(), "unwritable: the worker did not ask again");
   autosave_check();
   CHECK(serve_until_requested(), "unwritable: the worker did not ask again");
   CHECK(main_write_opens == 0, "unwritable: the main thread opened the save");
   CHECK(holds(SAVE, disk, BIG), "unwritable: the save changed");
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1 && notice_num == 1,
         "unwritable: not told once");
   flush_lane_end();
}

/* A save written in place (smb://, nfs://; stood in for here): a
 * SAVE_FILES while the worker writes it hands its image to the worker,
 * which writes it after its own. The two never write the save at once,
 * the newest lands last, and nothing is told. */
static void lane_in_place_save_files(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], m2[BIG];

   fill_id(disk, BIG, 101, 'D');
   fill_id(s1, BIG, 102, 'A');
   fill_id(m2, BIG, 103, 'B');
   flush_lane_begin(disk, ram);
   in_place_saves = true;
   start(ram, BIG, false);
   VFS_LOCK();
   worker_save_opens = 0;
   save_overlap      = false;
   VFS_UNLOCK();

   memcpy(ram, s1, BIG);
   stall(6);
   autosave_check();
   CHECK(wait_stalled(), "in place: the worker did not stop in its write");
   memcpy(ram, m2, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   VFS_LOCK();
   CHECK(!save_overlap, "in place: the save written by both at once");
   VFS_UNLOCK();
   CHECK(holds(SAVE, m2, BIG), "in place: the newest image not last");
   CHECK(!notice_num && !copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "in place: a notice or a copy");
   flush_lane_end();
   in_place_saves = false;
}

/* A save written in place whose worker is still writing an image of
 * the old size when the core's memory changes size: a SAVE_FILES then
 * writes nothing itself and says it is only in memory; the worker that
 * replaces the old one writes the new memory at once. */
static void lane_in_place_resized(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], m2[BIG];

   fill_id(disk, BIG, 104, 'D');
   fill_id(s1, BIG, 105, 'A');
   fill_id(m2, BIG, 106, 'B');
   flush_lane_begin(disk, ram);
   in_place_saves = true;
   start(ram, BIG, false);
   VFS_LOCK();
   worker_save_opens = 0;
   save_overlap      = false;
   VFS_UNLOCK();

   memcpy(ram, s1, BIG);
   stall(6);
   autosave_check();
   CHECK(wait_stalled(), "in place resized: the worker did not stop");
   memcpy(ram, m2, BIG);
   core_size = BIG / 2;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(event_save_files_in_memory() && !event_save_files_held(),
         "in place resized: not said only in memory");
   stall(0);
   wait_requested();
   autosave_check();
   wait_requested();
   autosave_check();
   wait_requested();
   VFS_LOCK();
   CHECK(!save_overlap, "in place resized: the save written by both at once");
   VFS_UNLOCK();
   CHECK(holds(SAVE, m2, BIG / 2), "in place resized: the newest not last");
   CHECK(!notice_num, "in place resized: told");
   flush_lane_end();
   in_place_saves = false;
}

/* A save written in place whose worker holds two SAVE_FILES images
 * besides its own: a third goes to a recovery file, and the save says
 * it is only in memory. */
static void lane_in_place_both_out(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], m1[BIG], m2[BIG],
                        m3[BIG];
   char rec[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 136, 'D');
   fill_id(s1, BIG, 137, 'A');
   fill_id(m1, BIG, 138, 'B');
   fill_id(m2, BIG, 139, 'C');
   fill_id(m3, BIG, 140, 'E');
   flush_lane_begin(disk, ram);
   in_place_saves = true;
   start(ram, BIG, false);
   VFS_LOCK();
   worker_save_opens = 0;
   VFS_UNLOCK();

   memcpy(ram, s1, BIG);
   stall(6);
   autosave_check();
   CHECK(wait_stalled(), "in place both out: the worker did not stop");
   memcpy(ram, m1, BIG);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(!event_save_files_in_memory() && !event_save_files_held(),
         "in place both out: the first not handed over");
   memcpy(ram, m2, BIG);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(!event_save_files_in_memory() && !event_save_files_held(),
         "in place both out: the second not handed over");
   memcpy(ram, m3, BIG);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(event_save_files_in_memory() && !event_save_files_held(),
         "in place both out: not said only in memory");
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, rec, sizeof(rec)) == 1
         && holds(rec, m3, BIG),
         "in place both out: the third image not in a recovery file");
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, m2, BIG), "in place both out: the second not last");
   flush_lane_end();
   in_place_saves = false;
}

/* A SAVE_FILES image a worker writes in place for the main thread and
 * fails to write goes to a recovery file, as the main thread's own
 * failed write did. */
static void lane_in_place_write_fails(void)
{
   static unsigned char disk[BIG], ram[BIG], m1[BIG];
   char rec[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 107, 'D');
   fill_id(m1, BIG, 108, 'A');
   flush_lane_begin(disk, ram);
   in_place_saves = true;
   start(ram, BIG, false);
   set_vfs(BIG / 2, false);

   memcpy(ram, m1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   wait_flushed();
   wait_requested();
   autosave_check();
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, rec, sizeof(rec)) == 1
         && holds(rec, m1, BIG),
         "in place fails: the image not in a recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "in place fails: not told it was recovered");
   flush_lane_end();
   in_place_saves = false;
}

/* A write in place that fails part-way, by the worker (passes 0, 1) or
 * the main thread (2, 3): its image is in a recovery file, and the next
 * write takes what it left for its own, not another program's. Once
 * another program writes the save after it (1, 3), that is copied and
 * told. */
static void lane_in_place_failed_then(void)
{
   static unsigned char disk[BIG], ram[BIG], m1[BIG], m2[BIG], o1[BIG];
   char rec[PATH_MAX_LENGTH];
   unsigned pass;

   fill_id(disk, BIG, 130, 'D');
   fill_id(m1, BIG, 131, 'A');
   fill_id(m2, BIG, 132, 'B');
   fill_id(o1, BIG, 133, 'O');
   for (pass = 0; pass < 4; pass++)
   {
      bool worker = pass < 2;
      flush_lane_begin(disk, ram);
      in_place_saves = true;
      if (worker)
         start(ram, BIG, false);
      set_vfs(BIG / 2, false);
      memcpy(ram, m1, BIG);
      event_save_files(true, false, true, true, NULL, NULL);
      if (worker)
      {
         wait_flushed();
         wait_requested();
         autosave_check();
         wait_requested();
      }
      CHECK(copies("backups", SAVE_BACKUP_UNSAVED, rec, sizeof(rec)) == 1
            && holds(rec, m1, BIG),
            "in place failed then: the image not in a recovery file");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "in place failed then: not told it was recovered");
      set_vfs(0, false);
      if (pass & 1)
         put_elsewhere(SAVE, o1, BIG, 4);
      memcpy(ram, m2, BIG);
      event_save_files(true, false, true, true, NULL, NULL);
      if (worker)
      {
         wait_flushed();
         wait_requested();
         autosave_check();
         wait_requested();
      }
      CHECK(holds(SAVE, m2, BIG), "in place failed then: not written");
      if (pass & 1)
      {
         char newest[PATH_MAX_LENGTH];
         CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
                  sizeof(newest)) == 1 && holds(newest, o1, BIG)
               && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
               "in place failed then: another program's write not told");
      }
      else
         CHECK(!copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0)
               && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
               "in place failed then: what it left taken for another "
               "program's");
      flush_lane_end();
      in_place_saves = false;
   }
}

/* At a quit: state loads' images of a long-named save queued when
 * the main thread joins the worker are written by it, in order; none
 * goes to a recovery file. */
static void lane_long_name_at_quit(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 94, 'D');
   fill_id(p1, BIG, 95, 'P');
   fill_id(p2, BIG, 96, 'Q');
   fill_id(l1, BIG, 97, 'L');
   if (!long_save(LONG_SAVE_LEN))
      return;
   flush_lane_begin(disk, ram);
   start_parked(ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   autosave_check();

   stop();
   CHECK(holds(save_name, p2, BIG),
         "long name at quit: the newest not written");
   CHECK(written_in_order("PQ"), "long name at quit: not those in order");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "long name at quit: the first image is not in a copy");
   CHECK(quiet(), "long name at quit: a recovery file, notice or warning");
   CHECK(!exists(worker_temp) && !exists(close_temp),
         "long name at quit: a temporary left");
   gate_next = false;
   gate_ec   = NULL;
   set_vfs(0, false);
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
   long_save(0);
}

/* Beside state loads, the worker parked: a flush of memory that
 * stays never drops or reorders a state load's image. It replaces only
 * one of its own not yet taken, and a state load's replaces that too.
 * With both slots out it is left out: the worker asks for a copy as
 * soon as they are written, though it rests a long interval. */
static void lane_flush_points_queue(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], k1[BIG], k2[BIG],
                        p4[BIG], k4[BIG], p5[BIG], p2[BIG], p3[BIG],
                        k3[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned i;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 81, 'D');
   fill_id(p1, BIG, 82, 'P');
   fill_id(k1, BIG, 83, 'K');
   fill_id(k2, BIG, 84, 'L');
   fill_id(p4, BIG, 85, 'S');
   fill_id(k4, BIG, 86, 'N');
   fill_id(p5, BIG, 87, 'T');
   fill_id(p2, BIG, 88, 'Q');
   fill_id(p3, BIG, 89, 'R');
   fill_id(k3, BIG, 90, 'M');
   flush_lane_begin(disk, ram);
   /* As start_parked(), resting 100 s after each copy it writes */
   retro_atomic_int_init(&gate_parked, 0);
   retro_atomic_int_init(&gate_open, 0);
   gate_next = true;
   slots[0]  = autosave_new(SAVE, ram, BIG, 100, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "flush queue: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&gate_parked); i++)
      retro_sleep(1);

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, k1, BIG);
   event_flush_kept_save_files(true, false);
   memcpy(ram, k2, BIG);
   event_flush_kept_save_files(true, false);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(written_in_order("PL") && holds(SAVE, k2, BIG),
         "flush queue: not the state load's image, then the newest");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "flush queue: the state load's image not backed up");

   retro_atomic_store_release_int(&gate_open, 0);
   memcpy(ram, p4, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, k4, BIG);
   event_flush_kept_save_files(true, false);
   memcpy(ram, p5, BIG);
   event_flush_save_files(true, false, bsl);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(written_in_order("PLST"),
         "flush queue: a state load's image did not replace one that stays");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p4, BIG),
         "flush queue: the replacing load's first image not backed up");

   retro_atomic_store_release_int(&gate_open, 0);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p3, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, k3, BIG);
   event_flush_kept_save_files(true, false);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(written_in_order("PLSTQR"),
         "flush queue: memory that stays took a state load's slot");
   autosave_check();
   CHECK(wait_puts(7) && holds(SAVE, k3, BIG)
         && written_in_order("PLSTQRM"),
         "flush queue: memory that stays not written after the slots");
   CHECK(main_write_opens == 0, "flush queue: the main thread wrote");
   flush_lane_end();
}

/* A write on the main thread that finds a state load's
 * image still queued backs it up itself, from the image: the copy
 * holds the pre-load save whatever the worker does next. Here the
 * image is the worker's last write, which it does not write again. */
static void lane_main_write_pays_waiting(void)
{
   static unsigned char disk[BIG], ram[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 91, 'D');
   fill_id(l1, BIG, 92, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, l1, BIG), "pays waiting: the write not made");
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG), "pays waiting: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, disk, BIG),
         "pays waiting: the copy is not the pre-load save");
   flush_lane_end();
}

/* The same, the image renamed into place but its copy not yet owed. */
static void lane_main_write_pays_landed(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 93, 'D');
   fill_id(p1, BIG, 94, 'P');
   fill_id(l1, BIG, 95, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(3);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "pays landed: the worker did not stop after "
         "its rename");
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG), "pays landed: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "pays landed: the copy is not the pre-load save");
   flush_lane_end();
}

/* The same with the save aged, so the worker's rename always changes
 * its stat: a main thread's write while the worker has not yet kept it
 * takes the change for the worker's, not another program's. So does
 * the next, made once the worker is done (pass 0) or while it opens its
 * next temporary (1): the worker kept the stat of what the main thread
 * wrote, in another second, not of its own temporary. */
static void lane_main_write_landed_own(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG], l2[BIG];
   unsigned pass;

   fill_id(disk, BIG, 122, 'D');
   fill_id(p1, BIG, 123, 'P');
   fill_id(l1, BIG, 124, 'L');
   fill_id(l2, BIG, 129, 'M');
   for (pass = 0; pass < 2; pass++)
   {
      int64_t mtime = 0;
      clean();
      put(SAVE, disk, BIG);
      CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
            "landed own: cannot age the save");
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(event_load_save_files(false), "landed own: no load");
      use_test_vfs(true);
      main_thread      = sthread_get_current_thread_id();
      main_write_opens = 0;
      age_main_renames = true;
      start(ram, BIG, false);
      memcpy(ram, p1, BIG);
      stall(3);
      event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      CHECK(wait_stalled(), "landed own: the worker did not stop after "
            "its rename");
      memcpy(ram, l1, BIG);
      event_save_files(true, false, true, true, NULL, NULL);
      if (pass)
      {
         stall(2);
         CHECK(wait_stalled(), "landed own: the worker did not stop in "
               "its next write");
      }
      else
      {
         stall(0);
         wait_flushed();
         wait_requested();
         CHECK(holds(SAVE, l1, BIG),
               "landed own: the save is not the memory");
      }
      memcpy(ram, l2, BIG);
      event_save_files(true, false, true, true, NULL, NULL);
      stall(0);
      wait_flushed();
      wait_requested();
      autosave_check();
      wait_requested();
      CHECK(holds(SAVE, l2, BIG), "landed own: the next write not made");
      CHECK(!copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0)
            && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
            "landed own: the worker's write taken for another program's");
      age_main_renames = false;
      flush_lane_end();
   }
}

/* As lane_main_write_landed_own() pass 0, with another program's write
 * landing after the worker's rename: the main thread's write copies it
 * and says so. */
static void lane_main_write_outside_landed(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG], o1[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t mtime = 0;

   fill_id(disk, BIG, 125, 'D');
   fill_id(p1, BIG, 126, 'P');
   fill_id(l1, BIG, 127, 'L');
   fill_id(o1, BIG, 128, 'O');
   clean();
   put(SAVE, disk, BIG);
   CHECK(path_get_mtime(SAVE, &mtime) && path_set_mtime(SAVE, mtime - 60),
         "outside landed: cannot age the save");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "outside landed: no load");
   use_test_vfs(true);
   main_thread      = sthread_get_current_thread_id();
   main_write_opens = 0;
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(3);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "outside landed: the worker did not stop after "
         "its rename");
   put_elsewhere(SAVE, o1, BIG, 4);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG), "outside landed: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
            sizeof(newest)) == 1 && holds(newest, o1, BIG),
         "outside landed: no copy of the other program's save");
   CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
         "outside landed: not told it changed elsewhere");
   flush_lane_end();
}

/* The worker about to owe the copy for @r (cut or blanked) when a
 * write on the main thread finds the same: the old save is copied
 * once, before either writes over it. */
static void owed_by_both(int mode, enum save_backup_reason r, size_t len)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 39);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = len;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "owed by both: no load");
   main_thread = sthread_get_current_thread_id();
   stall_owed  = &save_file_get(0)->owed;
   start(ram, len, false);
   if (r == SAVE_BACKUP_CUT)
      fill(ram, len, 40);
   else
      memset(ram, 0, len);
   stall(mode);
   autosave_check();
   CHECK(wait_stalled(), "owed by both: the worker did not stop");
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_requested();
   stop();
   stall_owed = NULL;
   CHECK(copies("backups", r, newest, sizeof(newest)) == 1
         && holds(newest, disk, BIG),
         "owed by both: the copy is not the old save");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "owed by both: another copy");
   CHECK(holds(SAVE, ram, len), "owed by both: the memory not written");
   path_deinit_savefile();
   clean();
}

static void lane_owed_by_both(void)
{
   owed_by_both(8, SAVE_BACKUP_CUT, 2048);
   owed_by_both(9, SAVE_BACKUP_BLANKED, BIG);
}

/* The worker about to claim the cut copy (11) or making it (10) when a
 * write on the main thread finds it owed: the old save is copied once,
 * and the main thread's memory lands after it. */
static void cut_paid_once(int mode)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 41);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = 2048;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "cut paid once: no load");
   use_test_vfs(true);
   main_thread = sthread_get_current_thread_id();
   stall_owed  = &save_file_get(0)->owed;
   start(ram, 2048, false);
   fill(ram, 2048, 42);
   stall(mode);
   autosave_check();
   CHECK(wait_stalled(), "cut paid once: the worker did not stop");
   fill(ram, 2048, 43);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   stop();
   stall_owed = NULL;
   CHECK(copies("backups", SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, disk, BIG),
         "cut paid once: not one copy, of the old save");
   CHECK(holds(SAVE, ram, 2048), "cut paid once: the memory not written");
   CHECK(     notice_num == 1 && notices(MSG_SAVE_RAM_CUT_COPIED) == 1
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0),
         "cut paid once: a recovery file, or not one notice of the copy");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

static void lane_cut_paid_once(void)
{
   cut_paid_once(10);
   cut_paid_once(11);
}

/* Both slots hold a state load's image and no check follows the
 * write, as on Android in the background: neither image lands over
 * it, and each is backed up. */
static void lane_main_write_pays_both(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 96, 'D');
   fill_id(p1, BIG, 97, 'P');
   fill_id(p2, BIG, 98, 'Q');
   fill_id(l1, BIG, 99, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("LL"),
         "pays both: a state load's image written over the save");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "pays both: the pre-load images not both backed up");
   flush_lane_end();
}

/* Compression on, a state load's image backed up from the image and
 * from the file it was written to, as when the main thread pays it
 * while the worker owes it: one copy, raw and rzip being the same. */
static void lane_state_load_copy_once_compressed(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 104, 'D');
   fill_id(p1, BIG, 105, 'P');
   fill_id(l1, BIG, 106, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, true, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   /* The worker's write of the image, and its copy owed */
   CHECK(rzipstream_write_file(SAVE, p1, BIG), "copy once: not written");
   save_file_keep_stat(save_file_get(0), SAVE);
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   memcpy(ram, l1, BIG);
   event_save_files(true, true, true, true, NULL, NULL);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   CHECK(reads_as(SAVE, l1, BIG), "copy once: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && reads_as(newest, p1, BIG),
         "copy once: the pre-load save not backed up once");
   flush_lane_end();
}

/* A copy dropped for the main thread's write is taken again at the
 * next check, not after the worker's interval. */
static void lane_main_write_no_rest(void)
{
   static unsigned char disk[BIG], ram[BIG], s1[BIG], m2[BIG], s3[BIG];

   fill_id(disk, BIG, 100, 'D');
   fill_id(s1, BIG, 101, 'A');
   fill_id(m2, BIG, 102, 'B');
   fill_id(s3, BIG, 103, 'C');
   flush_lane_begin(disk, ram);
   slots[0] = autosave_new(SAVE, ram, BIG, 100, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "no rest: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   memcpy(ram, s1, BIG);
   stall(1);
   autosave_check();
   CHECK(wait_stalled(), "no rest: the worker did not stop in its stat");
   memcpy(ram, m2, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   memcpy(ram, s3, BIG);
   stall(0);
   wait_requested();
   autosave_check();
   CHECK(wait_puts(2) && holds(SAVE, s3, BIG) && written_in_order("BC"),
         "no rest: the next copy waited out the interval");
   flush_lane_end();
}

/* A state load's image whose copy the main thread could not make: that
 * write leaves the file, its memory kept in a recovery file, and the
 * image is written and backed up from the file before the memory
 * lands. The image is the worker's last write. */
static void lane_main_write_pays_failed(void)
{
   static unsigned char disk[BIG], ram[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 104, 'D');
   fill_id(l1, BIG, 105, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   refuse_copies(true);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   refuse_copies(false);
   CHECK(holds(SAVE, disk, BIG), "pays failed: the write made");
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   autosave_check();
   wait_requested();
   stop();
   CHECK(copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, newest,
            sizeof(newest)) == 1 && holds(newest, l1, BIG),
         "pays failed: the memory not in a recovery file");
   CHECK(holds(SAVE, l1, BIG) && written_in_order("DL"),
         "pays failed: the image not written before the memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, disk, BIG),
         "pays failed: the copy is not the pre-load save");
   flush_lane_end();
}

/* As above, at an explicit save: it tells its caller the memory is
 * only in memory, and the next check writes it after the image. */
static void lane_main_write_unpaid_said(void)
{
   static unsigned char disk[BIG], ram[BIG], l1[BIG];

   fill_id(disk, BIG, 134, 'D');
   fill_id(l1, BIG, 135, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   refuse_copies(true);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   memcpy(ram, l1, BIG);
   CHECK(   !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held(),
         "unpaid said: not said only in memory");
   refuse_copies(false);
   CHECK(   holds(SAVE, disk, BIG)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "unpaid said: the write made or the memory held");
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   autosave_check();
   wait_requested();
   stop();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("DL"),
         "unpaid said: the memory not written after the image");
   flush_lane_end();
}

/* A state load's image renamed into place, its copy not yet owed, and
 * the main thread's copy from the image refused: that write leaves the
 * file, and the next check writes the memory once the copy is made
 * from the file. */
static void lane_main_write_pay_fails_landed(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 119, 'D');
   fill_id(p1, BIG, 120, 'P');
   fill_id(l1, BIG, 121, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(3);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "pay fails landed: the worker did not stop "
         "after its rename");
   memcpy(ram, l1, BIG);
   refuse_copies(true);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holds(SAVE, p1, BIG), "pay fails landed: the image written over");
   refuse_copies(false);
   stall(0);
   wait_flushed();
   wait_requested();
   autosave_check();
   wait_requested();
   stop();
   CHECK(holds(SAVE, l1, BIG), "pay fails landed: the save is not the "
         "memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "pay fails landed: the copy is not the pre-load save");
   flush_lane_end();
}

/* An image backed up before the worker took it is not written, so a
 * copy it would owe cannot fail: no recovery file and no notice. */
static void lane_main_write_paid_taken(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 106, 'D');
   memset(p1, 0, BIG);
   fill_id(p2, BIG, 107, 'Q');
   fill_id(l1, BIG, 108, 'L');
   flush_lane_begin(disk, ram);
   start_parked(ram);
   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "paid taken: the pre-load images not both backed up");
   refuse_copies(true);
   retro_atomic_store_release_int(&gate_open, 1);
   wait_flushed();
   wait_requested();
   stop();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("LL"),
         "paid taken: the main write's image not written again");
   CHECK(quiet(), "paid taken: a recovery file or notice");
   refuse_copies(false);
   flush_lane_end();
}

/* The older image is being written and lands after the main thread's
 * write; the newer, backed up and not taken, is replaced by that
 * write's image, which lands last with no check after. */
static void lane_main_write_replaces_paid(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], p2[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill_id(disk, BIG, 109, 'D');
   fill_id(p1, BIG, 110, 'P');
   fill_id(p2, BIG, 111, 'Q');
   fill_id(l1, BIG, 112, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(2);
   event_flush_save_files(true, false, bsl);
   CHECK(wait_stalled(), "replaces paid: the worker did not stop in "
         "opening its temporary");
   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("LPL"),
         "replaces paid: the older image left over the save");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "replaces paid: the pre-load images not both backed up");
   flush_lane_end();
}

/* An image backed up while the worker writes it: its failed write is
 * the main thread's to replace, so no recovery file and no notice. */
static void lane_main_write_paid_out_fails(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 113, 'D');
   fill_id(p1, BIG, 114, 'P');
   fill_id(l1, BIG, 115, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(2);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "paid out fails: the worker did not stop in "
         "opening its temporary");
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   set_vfs(0, true);
   stall(1);
   CHECK(wait_stalled(), "paid out fails: the worker did not stop in "
         "its stat");
   set_vfs(0, false);
   stall(0);
   wait_flushed();
   wait_requested();
   stop();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("LL"),
         "paid out fails: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "paid out fails: the copy is not the pre-load save");
   CHECK(quiet(), "paid out fails: a recovery file or notice");
   flush_lane_end();
}

/* An image backed up while the worker stats the save is dropped before
 * its write: only the main thread's image lands, then again. */
static void lane_main_write_paid_dropped(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 116, 'D');
   fill_id(p1, BIG, 117, 'P');
   fill_id(l1, BIG, 118, 'L');
   flush_lane_begin(disk, ram);
   start(ram, BIG, false);
   memcpy(ram, p1, BIG);
   stall(1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "paid dropped: the worker did not stop in its "
         "stat");
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   stall(0);
   wait_flushed();
   wait_requested();
   CHECK(holds(SAVE, l1, BIG) && written_in_order("LL"),
         "paid dropped: a backed up image written after the main write");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "paid dropped: the copy is not the pre-load save");
   flush_lane_end();
}

/* claimed_ce: the stalled worker goes on, and its flush ends while the
 * main thread's copy is under way */
static void flush_during_main_copy(void)
{
   unsigned i;
   stall(0);
   for (i = 0; i < 5000 && autosave_flush_waiting(slots[0]); i++)
      retro_sleep(1);
}

/* Another program's save, owed its copy, which the main thread's save
 * makes while the worker has a state load's image: the worker that
 * meets that copy under way raises no backup failure. */
static void lane_main_write_copy_met(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG], p1[BIG], l1[BIG];
   char newest[PATH_MAX_LENGTH];

   fill_id(disk, BIG, 119, 'D');
   fill_id(other, BIG, 120, 'O');
   fill_id(p1, BIG, 121, 'P');
   fill_id(l1, BIG, 122, 'L');
   flush_lane_begin(disk, ram);
   stall_owed = &save_file_get(0)->owed;
   start(ram, BIG, false);
   put_elsewhere(SAVE, other, BIG, 4);
   memcpy(ram, p1, BIG);
   stall(1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(wait_stalled(), "copy met: the worker did not stop in its stat");
   claimed_ce = flush_during_main_copy;
   memcpy(ram, l1, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(!claimed_ce, "copy met: the main thread made no copy of the "
         "change");
   claimed_ce = NULL;
   stall(0);
   wait_flushed();
   wait_requested();
   stop();
   stall_owed = NULL;
   CHECK(holds(SAVE, l1, BIG), "copy met: the save is not the memory");
   CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
            sizeof(newest)) == 1 && holds(newest, other, BIG),
         "copy met: not one copy of the other program's save");
   CHECK(!notices(MSG_SAVE_BACKUP_FAILED)
         && !logged('W', "Couldn't back up"),
         "copy met: a backup failure told");
   flush_lane_end();
}

/* Before each cadence check, the clock and the core's frame count move
 * on this much. */
static retro_time_t cadence_step;
static unsigned cadence_frames;

/* A worker of @len bytes checking only when the lane makes a copy,
 * its rests ending at once, with an @interval s and a busy cap of
 * @busy_usec. */
static void cadence_start_len(unsigned char *ram, size_t len,
      long long busy_usec, unsigned interval)
{
   test_busy_usec = busy_usec;
   rest_fast      = true;
   rest_asked     = 0;
   core_data      = ram;
   core_size      = len;
   slots[0] = autosave_new(SAVE, ram, len, interval, false,
         RETRO_MEMORY_SAVE_RAM, false, NULL);
   CHECK(slots[0] != NULL, "cadence: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
}

static void cadence_start(unsigned char *ram, long long busy_usec,
      unsigned interval)
{
   cadence_start_len(ram, BIG, busy_usec, interval);
}

/* As the default: 2 s checks with 121 frames each at 60 Hz, a 60 s
 * cap. */
static void settle_start(unsigned char *ram, unsigned interval)
{
   cadence_start(ram, 60000000, interval);
   cadence_step   = AUTOSAVE_SETTLE_USEC;
   cadence_frames = 121;
   video_st.av_info.timing.fps = 60.0;
}

/* One check, save RAM changed first if @change: the writes it made. */
static unsigned cadence_check(unsigned char *ram, bool change)
{
   static unsigned char next;
   unsigned opens = get_write_opens();
   if (change)
      ram[next++] ^= 0xFF;
   now_usec               += cadence_step;
   runloop_st.core_frames += cadence_frames;
   capture_and_wait();
   return get_write_opens() - opens;
}

static void cadence_end(void)
{
   test_busy_usec = 0;
   rest_fast      = false;
   cadence_step   = 0;
   cadence_frames = 0;
   video_st.av_info.timing.fps = 0.0;
   set_vfs(0, false);
   use_test_vfs(false);
   clean();
}

/* The autosave cadence, one check at a time: a change after a quiet
 * check is written at that check; a save changing at every check is
 * not written until the busy cap has passed since its last write; a
 * settled image at the first quiet check. */
static void lane_autosave_cadence(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned i, w;

   clean();
   fill(disk, BIG, 81);
   put(SAVE, disk, BIG);
   memcpy(ram, disk, BIG);
   use_test_vfs(true);

   /* A cap that never passes here. */
   cadence_start(ram, 3600000000LL, 0);
   w  = cadence_check(ram, false);
   w += cadence_check(ram, false);
   CHECK(w == 0, "cadence: an unchanged save written");
   w = cadence_check(ram, true);
   CHECK(w == 1 && holds(SAVE, ram, BIG),
         "cadence: a first change not written at the next check");
   w = cadence_check(ram, false);
   CHECK(w == 0, "cadence: a quiet check wrote");
   w = cadence_check(ram, true);
   CHECK(w == 1, "cadence: a change after a quiet check not written");
   for (i = w = 0; i < 3; i++)
      w += cadence_check(ram, true);
   CHECK(w == 0, "cadence: a save changing at every check written");
   w = cadence_check(ram, false);
   CHECK(w == 1 && holds(SAVE, ram, BIG),
         "cadence: a settled save not written at the first quiet check");
   w = cadence_check(ram, false);
   CHECK(w == 0, "cadence: a settled save written again");
   stop();

   /* A 1 s cap on the worker's clock, from its last write: still
    * changing once it has passed, written. */
   cadence_start(ram, 1000000, 0);
   now_usec += test_busy_usec;
   cadence_check(ram, true);
   w = cadence_check(ram, true);
   now_usec += test_busy_usec - 1;
   w += cadence_check(ram, true);
   CHECK(w == 0, "cadence: a save changing at every check written early");
   now_usec += 1;
   w = cadence_check(ram, true);
   CHECK(w == 1 && holds(SAVE, ram, BIG),
         "cadence: a save changing at every check not written after the cap");
   stop();

   /* An interval longer than the cap is the cap: still changing, not
    * written once the cap has passed, written once the interval has. */
   cadence_start(ram, 500000, 11);
   cadence_check(ram, true);
   now_usec += test_busy_usec;
   w = cadence_check(ram, true);
   CHECK(w == 0, "cadence: a save changing at every check written "
         "before the interval");
   now_usec += 11000000 - test_busy_usec;
   w = cadence_check(ram, true);
   CHECK(w == 1 && holds(SAVE, ram, BIG),
         "cadence: a save changing at every check not written after "
         "the interval");
   CHECK(rest_asked == 11000000, "cadence: the rest is not the interval");
   stop();

   /* A failed write is tried again at the next check, though the save
    * still changes and the cap has not passed. */
   cadence_start(ram, 3600000000LL, 0);
   set_vfs(0, true);
   w = cadence_check(ram, true);
   CHECK(w == 1 && !holds(SAVE, ram, BIG), "cadence: a refused write");
   set_vfs(0, false);
   w = cadence_check(ram, true);
   CHECK(w == 1 && holds(SAVE, ram, BIG),
         "cadence: a failed write not tried again at the next check");
   stop();

   cadence_end();
}

/* A check for each of @changes, 'c' changing save RAM first: in @out,
 * the writes each made, as digits. */
static const char *settle_run(unsigned char *ram, const char *changes,
      char *out)
{
   unsigned i;
   for (i = 0; changes[i]; i++)
      out[i] = (char)('0' + cadence_check(ram, changes[i] == 'c'));
   out[i] = '\0';
   return out;
}

/* Save RAM of up to 1 MiB with an interval of 10 s or less: checked
 * every 2 s; written once a check sees it unchanged 2 s of the core's
 * frames (120 for a rate it can't have) after the first change not on
 * disk, at most 3 times in a row and
 * then once per 3 intervals; while it keeps changing, once a busy
 * period after that first change; a failed write an interval later. */
static void lane_autosave_cadence_settle(void)
{
   static unsigned char disk[BIG], ram[BIG];
   static char got[128];
   unsigned char *big;
   unsigned i, w;

   clean();
   fill(disk, BIG, 82);
   put(SAVE, disk, BIG);
   memcpy(ram, disk, BIG);
   use_test_vfs(true);

   /* A save over 3 checks: written once, at the quiet check after. */
   settle_start(ram, 10);
   CHECK(!strcmp(settle_run(ram, "ccc..", got), "00010"),
         "settle: a burst not written once, at the quiet check after");
   CHECK(holds(SAVE, ram, BIG), "settle: the burst's last image not on disk");
   CHECK(rest_asked == AUTOSAVE_SETTLE_USEC, "settle: not a 2 s check");
   stop();

   /* A minute quiet, then a save: nothing written while it changes. */
   settle_start(ram, 10);
   for (i = w = 0; i < 31; i++)
      w += cadence_check(ram, false);
   CHECK(w == 0, "settle: an unchanged save written");
   CHECK(!strcmp(settle_run(ram, "ccc.", got), "0001"),
         "settle: written mid-save after a long quiet");
   stop();

   /* Changing at every check: once per busy period, counted from the
    * first change not on disk. */
   settle_start(ram, 10);
   for (i = 0; i < 62; i++)
      got[i] = 'c';
   got[62] = '\0';
   settle_run(ram, got, got);
   CHECK(!strcmp(got, "00000000000000000000000000000010"
                      "000000000000000000000000000001"),
         "settle: a save changing at every check not written once per "
         "busy period from its first change");
   stop();

   /* A save every 4 s: 3 in a row, then once per 30 s. */
   settle_start(ram, 10);
   for (i = 0; i < 48; i++)
      got[i] = (i & 1) ? '.' : 'c';
   got[48] = '\0';
   settle_run(ram, got, got);
   CHECK(!strcmp(got, "010101000000000001000000000000010000000000000001"),
         "settle: a periodic save not held to 3 in a row, then 1 per 30 s");
   stop();

   /* The core paused: no write while its frames stand still; slowed
    * to 30 frames a check, once 120 have run since the change. */
   settle_start(ram, 10);
   cadence_frames = 0;
   CHECK(!strcmp(settle_run(ram, "c.....", got), "000000"),
         "settle: written with no frames run");
   cadence_frames = 30;
   CHECK(!strcmp(settle_run(ram, "....", got), "0001"),
         "settle: not written once 120 frames ran from the change");
   stop();

   /* 2 s of the core's own frames: 100 at 50 Hz, 120 at 60 Hz, at the
    * rate of the check that writes; slowed, still held. */
   settle_start(ram, 10);
   video_st.av_info.timing.fps = 50.0;
   cadence_frames = 99;
   CHECK(!strcmp(settle_run(ram, "c..", got), "001"),
         "settle: 50 Hz written before 100 frames");
   cadence_frames = 100;
   CHECK(!strcmp(settle_run(ram, "c.", got), "01"),
         "settle: 50 Hz not written at the quiet check after 100 frames");
   stop();
   settle_start(ram, 10);
   video_st.av_info.timing.fps = 59.94;
   cadence_frames = 119;
   CHECK(!strcmp(settle_run(ram, "c..", got), "001"),
         "settle: 60 Hz written before 120 frames");
   cadence_frames = 120;
   CHECK(!strcmp(settle_run(ram, "c.", got), "01"),
         "settle: 60 Hz not written after 120 frames");
   stop();
   settle_start(ram, 10);
   video_st.av_info.timing.fps = 50.0;
   cadence_frames = 25;
   CHECK(!strcmp(settle_run(ram, "c.....", got), "000010"),
         "settle: 50 Hz slowed not held to 100 frames");
   stop();
   settle_start(ram, 10);
   cadence_frames = 100;
   CHECK(!strcmp(settle_run(ram, "c", got), "0"), "settle: 60 Hz wrote");
   video_st.av_info.timing.fps = 50.0;
   CHECK(!strcmp(settle_run(ram, ".", got), "1"),
         "settle: not written at the rate the core changed to (50 Hz)");
   CHECK(!strcmp(settle_run(ram, "c", got), "0"), "settle: 50 Hz wrote");
   video_st.av_info.timing.fps = 60.0;
   CHECK(!strcmp(settle_run(ram, "..", got), "01"),
         "settle: not held at the rate the core changed to (60 Hz)");
   stop();

   /* A rate the core can't have: 120 frames. */
   {
      static const double rates[] = { 0.0, -60.0, 0.5, 1e30 };
      volatile double zero = 0.0;
      for (i = 0; i <= sizeof(rates) / sizeof(rates[0]); i++)
      {
         settle_start(ram, 10);
         video_st.av_info.timing.fps = i < sizeof(rates) / sizeof(rates[0])
            ? rates[i] : zero / zero;
         cadence_frames = 100;
         CHECK(!strcmp(settle_run(ram, "c..", got), "001"),
               "settle: a rate the core can't have not 120 frames");
         stop();
      }
   }

   /* A refused write: tried again 10 s later, not at each check. */
   settle_start(ram, 10);
   set_vfs(0, true);
   CHECK(!strcmp(settle_run(ram, "c.", got), "01")
         && !holds(SAVE, ram, BIG), "settle: no refused write");
   CHECK(!strcmp(settle_run(ram, ".....", got), "00001"),
         "settle: a failed write not tried again after the interval");
   set_vfs(0, false);
   CHECK(!strcmp(settle_run(ram, ".....", got), "00001")
         && holds(SAVE, ram, BIG),
         "settle: a failed write not written after the interval");
   stop();

   /* Above 10 s, checks at the interval itself, with no settling. */
   settle_start(ram, 11);
   CHECK(!strcmp(settle_run(ram, "c", got), "1")
         && rest_asked == 11000000,
         "settle: on with an interval over 10 s");
   stop();

   /* Up to 1 MiB, 2 s checks; over, checks at the interval itself. */
   if ((big = (unsigned char*)calloc(1, AUTOSAVE_SETTLE_SIZE + 1)))
   {
      cadence_start_len(big, AUTOSAVE_SETTLE_SIZE, 60000000, 10);
      cadence_step   = AUTOSAVE_SETTLE_USEC;
      cadence_frames = 121;
      CHECK(!strcmp(settle_run(big, "c.", got), "01")
            && rest_asked == AUTOSAVE_SETTLE_USEC,
            "settle: off at 1 MiB");
      stop();
      cadence_start_len(big, AUTOSAVE_SETTLE_SIZE + 1, 60000000, 10);
      CHECK(!strcmp(settle_run(big, "c", got), "1")
            && rest_asked == 10000000,
            "settle: on over 1 MiB");
      stop();
      free(big);
   }
   else
      CHECK(0, "settle: no memory");

   cadence_end();
}

/* A worker settling at 2 s checks with the session state: a written
 * image is not written again by the flush after it. */
static void lane_settle_then_flush(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG];
   char got[8];

   fill(disk, BIG, 83);
   fill(p1, BIG, 84);
   flush_lane_begin(disk, ram);
   memcpy(ram, disk, BIG);
   rest_fast = true;
   slots[0]  = autosave_new(SAVE, ram, BIG, 10, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "settle_flush: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   cadence_step   = AUTOSAVE_SETTLE_USEC;
   cadence_frames = 121;

   memcpy(ram, p1, BIG);
   CHECK(!strcmp(settle_run(ram, "..", got), "01")
         && holds(SAVE, p1, BIG), "settle_flush: the save not written");
   {
      unsigned opens = get_write_opens();
      event_flush_save_files(true, false, 0);
      wait_flushed();
      wait_requested();
      CHECK(get_write_opens() == opens,
            "settle_flush: the flush wrote the same image again");
   }
   flush_lane_end();
   rest_fast      = false;
   cadence_step   = 0;
   cadence_frames = 0;
}

/* As lane_state_load_copy_worker, settling: each load is written at
 * the quiet check after it, with the one copy of the pre-load save it
 * owes. */
static void lane_state_load_copy_settle(void)
{
   static unsigned char disk[BIG], ram[BIG], p1[BIG], l1[BIG], p2[BIG];
   char newest[PATH_MAX_LENGTH];
   char got[8];
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   fill(disk, BIG, 85);
   fill(p1, BIG, 86);
   fill(l1, BIG, 87);
   fill(p2, BIG, 88);
   flush_lane_begin(disk, ram);
   rest_fast = true;
   slots[0]  = autosave_new(SAVE, ram, BIG, 10, false,
         RETRO_MEMORY_SAVE_RAM, false, save_file_get(0));
   CHECK(slots[0] != NULL, "state_load_settle: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();
   cadence_step   = AUTOSAVE_SETTLE_USEC;
   cadence_frames = 121;

   memcpy(ram, p1, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   CHECK(holds(SAVE, p1, BIG), "state_load_settle: the flush not written");
   memcpy(ram, l1, BIG);
   CHECK(!strcmp(settle_run(ram, ".", got), "0")
         && !copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "state_load_settle: written or copied at the load's check");
   CHECK(!strcmp(settle_run(ram, "...", got), "100")
         && holds(SAVE, l1, BIG),
         "state_load_settle: the load not written once settled");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 1 && holds(newest, p1, BIG),
         "state_load_settle: not one copy of the pre-load save");

   memcpy(ram, p2, BIG);
   event_flush_save_files(true, false, bsl);
   wait_flushed();
   CHECK(holds(SAVE, p2, BIG), "state_load_settle: second flush not written");
   memcpy(ram, l1, BIG);
   CHECK(!strcmp(settle_run(ram, "....", got), "0100")
         && holds(SAVE, l1, BIG),
         "state_load_settle: second load not written once settled");
   CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
            sizeof(newest)) == 2 && holds(newest, p2, BIG),
         "state_load_settle: not one copy for the second load");
   flush_lane_end();
   rest_fast      = false;
   cadence_step   = 0;
   cadence_frames = 0;
}

/* A full disk or a refused rename keeps the old save whole and
 * leaves no temporary; the image is written at the next check. */
static void lane_autosave_full_disk(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned c;

   for (c = 0; c < 2; c++)
   {
      clean();
      fill(disk, BIG, 4);
      memcpy(ram, disk, BIG);
      put(SAVE, disk, BIG);
      use_test_vfs(true);
      start(ram, BIG, c != 0);

      set_vfs(4096, false);
      fill(ram, BIG, 5);
      capture_and_wait();
      CHECK(holds(SAVE, disk, BIG), "full_disk: the save was cut");
      CHECK(!exists(WORKER_TEMP), "full_disk: the temporary was left");
      CHECK(memcmp(slots[0]->buffer, ram, BIG) != 0,
            "full_disk: a failed image counted as written");
      set_vfs(0, false);
      capture_and_wait();
      CHECK(reads_as(SAVE, ram, BIG), "full_disk: no retry after the failure");

      memcpy(disk, ram, BIG);
      set_vfs(0, true);
      fill(ram, BIG, 6);
      capture_and_wait();
      CHECK(reads_as(SAVE, disk, BIG), "rename refused: the save changed");
      CHECK(!exists(WORKER_TEMP), "rename refused: the temporary was left");
      set_vfs(0, false);
      capture_and_wait();
      CHECK(reads_as(SAVE, ram, BIG), "rename refused: no retry");
      CHECK(!exists(WORKER_TEMP), "full_disk: a temporary was left");

      stop();
      use_test_vfs(false);
   }
   clean();
}

/* Started after the load, the worker writes nothing for an
 * unchanged raw save, and compresses it only once it changes. */
static void lane_no_rewrite_at_launch(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned i, before;
   unsigned char head[6];
   FILE *f;

   clean();
   fill(disk, BIG, 7);
   memset(ram, 0, BIG);
   put(SAVE, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   use_test_vfs(true);
   CHECK(event_load_save_files(false), "no_rewrite: no load");
   CHECK(autosave_start(true, 1), "no_rewrite: autosave_start failed");
   slots[0] = autosave_state.list ? autosave_state.list[0] : NULL;
   CHECK(slots[0] != NULL, "no_rewrite: no worker for save RAM");
   wait_requested();
   before = get_write_opens();
   for (i = 0; slots[0] && i < 3; i++)
      capture_and_wait();
   CHECK(get_write_opens() == before, "no_rewrite: an unchanged save was written");
   CHECK(holds(SAVE, disk, BIG), "no_rewrite: raw bytes changed");

   if (slots[0])
   {
      ram[0] ^= 0xFF;
      capture_and_wait();
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture_and_wait();
   }
   joining_all = true;
   autosave_deinit();
   joining_all = false;
   slots[0] = NULL;
   CHECK(reads_as(SAVE, ram, BIG), "no_rewrite: a change was not written");
   memset(head, 0, sizeof(head));
   if ((f = fopen(SAVE, "rb")))
   {
      CHECK(fread(head, 1, sizeof(head), f) == sizeof(head), "short save");
      fclose(f);
   }
   CHECK(!memcmp(head, "#RZIPv", 6), "no_rewrite: a change was not compressed");
   use_test_vfs(false);
   path_deinit_savefile();
   clean();
}

/* A moved buffer is followed; a resized or vanished one retires
 * its worker without a join and a new one carries on. */
static void lane_pointer_requery(void)
{
   static unsigned char a[64], b[64], c[128];
   autosave_t *first, *second;

   clean();
   memset(a, 0, sizeof(a));
   joins = 0;
   start(a, sizeof(a), false);
   first = slots[0];

   memset(a, 1, sizeof(a));
   capture_and_wait();
   CHECK(holds(SAVE, a, sizeof(a)), "requery: first write");

   memset(b, 2, sizeof(b));
   core_data = b;
   capture_and_wait();
   CHECK(slots[0] == first, "requery: a moved buffer replaced the worker");
   CHECK(holds(SAVE, b, sizeof(b)), "requery: the moved buffer was not followed");

   memset(c, 3, sizeof(c));
   memcpy(c, b, sizeof(b));
   core_data = c;
   core_size = sizeof(c);
   autosave_lock();
   autosave_unlock();
   CHECK(slots[0] != first && slots[0] && slots[0]->prev == first,
         "requery: a resize did not replace the worker");
   CHECK(joins == 0, "requery: autosave_check joined a thread");
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, c, sizeof(c)), "requery: a resize was not written");
   memset(c, 4, sizeof(c));
   capture_and_wait();
   CHECK(holds(SAVE, c, sizeof(c)), "requery: the new size was not written");
   second = slots[0];

   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   CHECK(slots[0] == second && autosave_quitting(second),
         "requery: vanished memory did not retire the worker");
   autosave_lock();
   autosave_unlock();
   CHECK(slots[0] == second, "requery: replaced while memory is gone");

   core_data = c;
   core_size = sizeof(c);
   autosave_lock();
   autosave_unlock();
   CHECK(slots[0] != second && slots[0] && slots[0]->prev == second,
         "requery: returned memory did not get a worker");
   wait_requested();
   memset(c, 5, sizeof(c));
   capture_and_wait();
   CHECK(holds(SAVE, c, sizeof(c)), "requery: the returned memory was not written");

   stop();
   CHECK(joins == 3, "requery: retired workers were not joined at the end");
   clean();
}

/* What a retired worker had not written, a change or a
 * refused write, is written by the new one. */
static void lane_resize_unwritten(void)
{
   static unsigned char a[64], c[128], d[192], e[256];

   clean();
   memset(a, 1, sizeof(a));
   put(SAVE, a, sizeof(a));
   use_test_vfs(true);
   start(a, sizeof(a), false);

   memset(c, 6, sizeof(c));
   core_data = c;
   core_size = sizeof(c);
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, c, sizeof(c)), "resize: a pending change was not written");

   set_vfs(0, true);
   memset(d, 7, sizeof(d));
   core_data = d;
   core_size = sizeof(d);
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, c, sizeof(c)), "resize: a refused write changed the save");

   memset(e, 7, sizeof(e));
   core_data = e;
   core_size = sizeof(e);
   set_vfs(0, false);
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, e, sizeof(e)), "resize: a retry was dropped");

   stop();
   use_test_vfs(false);
   clean();
}

/* A core that reports the extent in use grows it on an append and
 * shrinks it on an erase, the bytes before it unchanged: both are
 * written.  Memory back at its old size and bytes is not, unless its
 * last image was never written. */
static void lane_resize_extent(void)
{
   static unsigned char ram[256];
   unsigned before;

   clean();
   memset(ram, 0xFF, sizeof(ram));
   fill(ram, 128, 8);
   put(SAVE, ram, 128);
   use_test_vfs(true);
   start(ram, 128, false);

   fill(ram + 128, 64, 9);
   core_size = 192;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 192), "extent: a grow was not written");

   memset(ram + 64, 0xFF, 128);
   core_size = 64;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 64), "extent: a shrink was not written");

   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   fill(ram + 64, 32, 10);
   core_data = ram;
   core_size = 96;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 96), "extent: a new size after a gap was not written");

   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   core_data = ram;
   core_size = 96;
   before    = get_write_opens();
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(get_write_opens() == before, "extent: an unchanged return was written");
   CHECK(holds(SAVE, ram, 96), "extent: an unchanged return changed the save");

   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   ram[10]  ^= 0x5A;
   core_data = ram;
   core_size = 96;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 96), "extent: a change while gone was not written");

   /* The new handle's first write is refused: its image is pending
    * although it matches memory. */
   set_vfs(0, true);
   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   ram[20]  ^= 0x5A;
   core_data = ram;
   core_size = 96;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   core_data = NULL;
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   set_vfs(0, false);
   core_data = ram;
   core_size = 96;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 96), "extent: a refused write was dropped on return");

   stop();
   use_test_vfs(false);
   clean();
}

/* Save RAM erased to 0 bytes, its pointer kept: the worker empties the
 * save and makes none, and writes the size when it comes back.  Memory
 * that vanishes writes nothing, and once back is compared as usual;
 * memory with no size all session gets no worker and no save. */
static void lane_resize_erased(void)
{
   static unsigned char ram[128];
   unsigned c, before;

   for (c = 0; c < 2; c++)
   {
      clean();
      fill(ram, 128, 12);
      put(SAVE, ram, 128);
      start(ram, 128, c != 0);
      core_size = 0;
      autosave_lock();
      autosave_unlock();
      wait_requested();
      capture_and_wait();
      CHECK(c ? emptied(SAVE) : holds(SAVE, ram, 0),
            "erased: the save was not emptied");
      core_size = 128;
      autosave_lock();
      autosave_unlock();
      wait_requested();
      capture_and_wait();
      CHECK(reads_as(SAVE, ram, 128), "erased: the returned size was not written");
      stop();
   }

   clean();
   start(ram, 128, false);
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(!exists(SAVE) && !exists(WORKER_TEMP), "erased: an erase made a save");
   stop();

   clean();
   put(SAVE, ram, 128);
   use_test_vfs(true);
   start(ram, 128, false);
   before    = get_write_opens();
   core_data = NULL;
   autosave_lock();
   autosave_unlock();
   autosave_lock();
   autosave_unlock();
   core_data = ram;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(get_write_opens() == before, "erased: vanished memory was written");
   CHECK(holds(SAVE, ram, 128), "erased: vanished memory changed the save");
   stop();
   use_test_vfs(false);

   clean();
   core_data = ram;
   core_size = 0;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   CHECK(autosave_start(false, 1), "erased: autosave_start failed");
   CHECK(!autosave_state.list[0], "erased: memory with no size got a worker");
   autosave_lock();
   autosave_unlock();
   autosave_deinit();
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(!exists(SAVE), "erased: memory with no size made a save");
   path_deinit_savefile();

   /* No size at load, a size mid-session, 0 at close: emptied. */
   clean();
   core_data = ram;
   core_size = 0;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   start(ram, 128, false);
   fill(ram, 128, 13);
   capture_and_wait();
   CHECK(holds(SAVE, ram, 128), "erased: the mid-session size not written");
   stop();
   core_size = 0;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, 0), "erased: a size had mid-session not emptied");
   path_deinit_savefile();
   clean();
}

/* Memory with no size at autosave_start() gets its worker once it has
 * one, also when a save of the files saw the size first or an earlier
 * start did. Until then it is looked at once each AUTOSAVE_SETTLE_USEC,
 * never at every check; the worker writes its first copy. */
static void lane_unsized_start(void)
{
   static unsigned char ram[128];
   unsigned i, reads;

   clean();
   fill(ram, 128, 14);
   core_data   = ram;
   core_size   = 0;
   main_thread = sthread_get_current_thread_id();
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   CHECK(autosave_start(false, 1), "unsized: autosave_start failed");
   CHECK(!autosave_state.list[0], "unsized: memory with no size got a worker");
   /* Past any look earlier lanes left due */
   runloop_st.iter_time += AUTOSAVE_SETTLE_USEC;
   reads                 = memory_reads;
   autosave_lock();
   autosave_unlock();
   CHECK(memory_reads != reads && !autosave_state.list[0],
         "unsized: not looked at when due");
   /* A size without its memory is none yet */
   core_data             = NULL;
   core_size             = 128;
   runloop_st.iter_time += AUTOSAVE_SETTLE_USEC;
   autosave_lock();
   autosave_unlock();
   CHECK(!autosave_state.list[0], "unsized: a worker without memory");
   core_data             = ram;
   reads                 = memory_reads;
   runloop_st.iter_time += AUTOSAVE_SETTLE_USEC - 1;
   for (i = 0; i < 10; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   CHECK(memory_reads == reads && !autosave_state.list[0],
         "unsized: looked at before it was due");
   event_flush_kept_save_files(true, false);
   CHECK(holds(SAVE, ram, 128), "unsized: not flushed");
   fill(ram, 128, 15);
   runloop_st.iter_time += 1;
   autosave_lock();
   autosave_unlock();
   CHECK(autosave_state.list[0] != NULL,
         "unsized: no worker once it had a size");
   if ((slots[0] = autosave_state.list[0]))
   {
      wait_requested();
      capture_and_wait();
   }
   CHECK(holds(SAVE, ram, 128), "unsized: its first copy was not written");
   slots[0]    = NULL;
   core_size   = 0;
   joining_all = true;
   autosave_deinit();
   joining_all = false;
   CHECK(autosave_start(false, 1), "unsized: not started again");
   core_size             = 128;
   runloop_st.iter_time += AUTOSAVE_SETTLE_USEC;
   autosave_lock();
   autosave_unlock();
   CHECK(autosave_state.list[0] != NULL,
         "unsized: no worker when it had a size before the start");
   joining_all = true;
   autosave_deinit();
   joining_all = false;
   path_deinit_savefile();
   clean();
}

/* Resizes again and again leave no retired handles behind once their
 * workers have ended. */
static void lane_retire_bounded(void)
{
   static unsigned char a[64], c[128];
   unsigned i, n;
   autosave_t *h;

   clean();
   memset(a, 1, sizeof(a));
   memset(c, 1, sizeof(c));
   joins = 0;
   start(a, sizeof(a), false);
   for (i = 0; i < 20; i++)
   {
      core_data = (i & 1) ? a : c;
      core_size = (i & 1) ? sizeof(a) : sizeof(c);
      autosave_lock();
      autosave_unlock();
      /* Again at once, while the retired worker is likely still
       * ending: it must not be joined yet. */
      autosave_lock();
      autosave_unlock();
      wait_requested();
   }
   for (i = 0; i < 5000 && slots[0]->prev; i++)
   {
      retro_sleep(1);
      autosave_lock();
      autosave_unlock();
   }
   for (n = 0, h = slots[0]->prev; h; h = h->prev)
      n++;
   CHECK(n == 0, "bounded: retired handles were kept");
   CHECK(joins == 20, "bounded: retired workers were not joined");
   stop();
   CHECK(joins == 21, "bounded: a worker was not joined at the end");
   clean();
}

/* A retired worker that has not ended is not joined: held after its
 * wake, it stays on the chain until it ends, then is joined. */
static void lane_no_join_running(void)
{
   static unsigned char a[64], c[128];
   unsigned i, before;
   autosave_t *held;

   clean();
   memset(a, 1, sizeof(a));
   memset(c, 1, sizeof(c));
   retro_atomic_int_init(&gate_parked, 0);
   retro_atomic_int_init(&gate_open, 0);
   gate_next = true;
   start(a, sizeof(a), false);
   held = slots[0];
   for (i = 0; i < 5000 && !retro_atomic_load_acquire_int(&gate_parked); i++)
      retro_sleep(1);
   CHECK(retro_atomic_load_acquire_int(&gate_parked),
         "running: the worker did not wait");

   before    = joins;
   core_data = c;
   core_size = sizeof(c);
   for (i = 0; i < 20; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   CHECK(joins == before, "running: a worker still running was joined");
   CHECK(slots[0] && slots[0]->prev == held && !slots[0]->prev->prev,
         "running: the retired handle is not alone on the chain");

   retro_atomic_store_release_int(&gate_open, 1);
   for (i = 0; i < 5000 && slots[0] && slots[0]->prev; i++)
   {
      retro_sleep(1);
      autosave_lock();
      autosave_unlock();
   }
   CHECK(slots[0] && !slots[0]->prev, "running: the ended worker was kept");
   CHECK(joins == before + 1, "running: the ended worker was not joined");
   stop();
   gate_next = false;
   gate_ec   = NULL;
   clean();
}

/* A replacement whose worker cannot start is tried again once per
 * interval, not at every check. */
static void lane_create_retry(void)
{
   static unsigned char a[64], c[128];
   unsigned i, before, reads;

   clean();
   memset(a, 1, sizeof(a));
   memset(c, 1, sizeof(c));
   core_data   = a;
   core_size   = sizeof(a);
   now_usec    = 1000000;
   main_thread = sthread_get_current_thread_id();
   runloop_st.iter_time = 1000000;
   slots[0]    = autosave_new(SAVE, a, sizeof(a), 1, false,
         RETRO_MEMORY_SAVE_RAM, false, NULL);
   CHECK(slots[0] != NULL, "create_retry: autosave_new failed");
   autosave_state.list = slots;
   autosave_state.num  = 1;
   wait_requested();

   core_data   = c;
   core_size   = sizeof(c);
   fail_create = true;
   before      = creates;
   for (i = 0; i < 10; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   CHECK(creates == before + 1, "create_retry: tried again at every check");
   /* The iteration's time, not the clock, tells when it is due */
   reads = main_clock_reads;
   runloop_st.iter_time += 999999;
   for (i = 0; i < 10; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   CHECK(creates == before + 1, "create_retry: tried again within the interval");
   CHECK(main_clock_reads == reads, "create_retry: a check read the clock");
   runloop_st.iter_time += 1;
   for (i = 0; i < 10; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   CHECK(creates == before + 2, "create_retry: not tried once per interval");

   fail_create = false;
   runloop_st.iter_time += 1000000;
   autosave_lock();
   autosave_unlock();
   CHECK(creates == before + 3 && slots[0] && !autosave_quitting(slots[0]),
         "create_retry: no worker once it could start");
   wait_requested();
   stop();
   clean();
}
#endif

/* When another program's save can't be copied, it stays, and nothing
 * says it is in Save Backups until it is. */
static void lane_changed_elsewhere_copy_fails(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];
   const char *save = "blk/game.srm";
   unsigned c;

   for (c = 0; c < 2; c++)
   {
      bool worker = c == 1;
#ifndef HAVE_THREADS
      if (worker)
         break;
#endif
      clean();
      path_mkdir("blk");
      fill(disk, BIG, 81);
      put(save, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      use_test_vfs(true);
      fat_mtime = true;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(event_load_save_files(false), "changed_fails: no load");
#ifdef HAVE_THREADS
      if (worker)
         start_at(save, ram, BIG, false);
#endif
      put("blk/backups", "x", 1);
      fill(other, BIG, 82);
      put_elsewhere(save, other, BIG, 4);
      fill(ram, BIG, 83);
#ifdef HAVE_THREADS
      if (worker)
      {
         capture_and_wait();
         capture_and_wait();
      }
      else
#endif
         event_save_files(true, false, true, true, NULL, NULL);
      CHECK(holds(save, other, BIG),
            "changed_fails: the other's save written over");
      CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
               sizeof(newest)) == 1 && holds(newest, ram, BIG),
            "changed_fails: not one recovery file");
      CHECK(!notices(MSG_SAVE_CHANGED_ELSEWHERE) && notice_num == 1
            && !logged_msg(MSG_SAVE_CHANGED_ELSEWHERE),
            "changed_fails: told it is in Save Backups");

      filestream_delete("blk/backups");
#ifdef HAVE_THREADS
      if (worker)
      {
         capture_and_wait();
         capture_and_wait();
      }
      else
#endif
         event_save_files(true, false, true, true, NULL, NULL);
      CHECK(copies("blk/backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
               sizeof(newest)) == 1 && holds(newest, other, BIG)
            && copies("blk/backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
            "changed_fails: not backed up once it could be");
      CHECK(holds(save, ram, BIG), "changed_fails: not written then");
      CHECK(notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 2
            && logged_msg(MSG_SAVE_CHANGED_ELSEWHERE) == !worker,
            "changed_fails: not told then");
#ifdef HAVE_THREADS
      if (worker)
         stop();
#endif
      fat_mtime = false;
      use_test_vfs(false);
      path_deinit_savefile();
      clear_dir("blk/backups");
      path_rmdir("blk/backups");
   }
   clean();
}

/* A save that is there but does not read is copied as it is on
 * disk before the first write over it; one notice at load. */
static void lane_unreadable_backed_up(void)
{
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;

   clean();
   fill(ram, BIG, 22);
   put_cut_rzip(SAVE, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "unreadable: a cut rzip loaded");
   CHECK(notices(MSG_SAVE_FILE_UNREADABLE) == 1, "unreadable: no notice");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 0,
         "unreadable: copied at load");
#ifdef HAVE_THREADS
   start(ram, BIG, false);
   fill(ram, BIG, 23);
   capture_and_wait();
   stop();
#else
   fill(ram, BIG, 23);
   event_save_files(true, false, true, true, NULL, NULL);
#endif
   CHECK(copies("backups", SAVE_BACKUP_UNREADABLE, newest, sizeof(newest)) == 1,
         "unreadable: no unreadable copy");
   CHECK(holds(newest, cut, (size_t)cut_len),
         "unreadable: the copy is not the file's bytes");
   CHECK(holds(SAVE, ram, BIG), "unreadable: not written after the copy");
   CHECK(notices(MSG_SAVE_FILE_UNREADABLE) == 1, "unreadable: notices");
   path_deinit_savefile();
   clean();
}

/* A save that is there and cannot be read is not lost to the game that
 * started without it: each is copied, and one that can't be stays, the
 * game's own in a recovery file, until it can. */
static void lane_unreadable_save(void)
{
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned i;
   int64_t cut_len = 0;

   clean();
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   /* None there is a first run: nothing to say or keep */
   CHECK(!event_load_save_files(false) && !notice_num,
         "unreadable_save: no save, told");
   path_deinit_savefile();

   for (i = 0; i < 2; i++)
   {
      fill(ram, BIG, 0x61 + i);
      put_cut_rzip(SAVE, ram, BIG, cut, &cut_len);
      memset(ram, 0, BIG);
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(!event_load_save_files(false)
            && notices(MSG_SAVE_FILE_UNREADABLE) == i + 1
            && notice_num == i + 1, "unreadable_save: not told once");
      CHECK(holds(SAVE, cut, (size_t)cut_len),
            "unreadable_save: not left under its name");
      CHECK(event_save_files(true, false, true, true, NULL, NULL)
            && holds(SAVE, ram, BIG), "unreadable_save: not written");
      CHECK(copies("backups", SAVE_BACKUP_UNREADABLE, newest,
               sizeof(newest)) == i + 1
            && holds(newest, cut, (size_t)cut_len),
            "unreadable_save: a save that could not be read was lost");
      path_deinit_savefile();
   }

   /* Not copied either */
   refuse_copies(true);
   fill(ram, BIG, 0x63);
   put_cut_rzip(SAVE, ram, BIG, cut, &cut_len);
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "unreadable_save: loaded");
#ifdef HAVE_THREADS
   start(ram, BIG, false);
   ram[0] ^= 0x5A;
   capture_and_wait();
   stop();
#endif
   ram[1] ^= 0x5A;
   CHECK(!event_save_files(true, false, true, true, NULL, NULL)
         && holds(SAVE, cut, (size_t)cut_len),
         "unreadable_save: written over with no copy");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "unreadable_save: the game's own is lost");
   /* Copied by then, and the save made */
   refuse_copies(false);
   CHECK(event_save_files(true, false, true, true, NULL, NULL)
         && holds(SAVE, ram, BIG)
         && copies("backups", SAVE_BACKUP_UNREADABLE, newest,
            sizeof(newest)) == 1 && holds(newest, cut, (size_t)cut_len),
         "unreadable_save: not saved once it could be copied");

   /* Loaded again and read: an ordinary save from then on */
   CHECK(event_load_save_files(false), "unreadable_save: not read again");
   ram[2] ^= 0x5A;
   CHECK(event_save_files(true, false, true, true, NULL, NULL)
         && holds(SAVE, ram, BIG)
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "unreadable_save: copied once it was read");
   path_deinit_savefile();
   clean();
}

/* An empty save, as a write killed part-way leaves one, counts as
 * missing: told at a load, never unreadable, older than any recovery
 * file, and what another program writes over it is copied first.
 * Pass 1 has noload-save. */
static void lane_empty_file_at_load(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char rec[PATH_MAX_LENGTH], newest[PATH_MAX_LENGTH];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      int64_t mtime = 0;
      bool noload   = pass == 1;
      clean();
      put(SAVE, "", 0);
      fill(disk, BIG, 91);
      CHECK(save_backups_recover(rec, sizeof(rec), SAVE, disk, BIG, false)
            && path_get_mtime(SAVE, &mtime)
            && path_set_mtime(rec, mtime - 60),
            "empty_at_load: no older recovery file");
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(!event_load_save_files(noload), "empty_at_load: loaded");
      CHECK(notices(MSG_SAVE_FILE_EMPTY) == (unsigned)!noload
            && logged_msg(MSG_SAVE_FILE_EMPTY) == (unsigned)!noload,
            "empty_at_load: not told once at a load");
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1
            && notice_num == 2u - noload,
            "empty_at_load: an older recovery file not announced");
      fill(other, BIG, 92);
      if (!noload)
         put_elsewhere(SAVE, other, BIG, 4);
      fill(ram, BIG, 93);
      event_save_files(true, false, true, true, NULL, NULL);
      CHECK(noload || (copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE,
               newest, sizeof(newest)) == 1 && holds(newest, other, BIG)),
            "empty_at_load: what was written over it not copied");
      CHECK(!copies("backups", SAVE_BACKUP_UNREADABLE, NULL, 0),
            "empty_at_load: copied as unreadable");
      CHECK(holds(SAVE, ram, BIG), "empty_at_load: not written");
      path_deinit_savefile();
   }
   clean();
}

/* Save RAM erased, compressed or not: the next load reads the save
 * as empty, not unreadable, and it is not written again while the
 * memory stays empty. */
static void lane_erased_reload(void)
{
   static unsigned char ram[BIG];
   unsigned opens, c;

   for (c = 0; c < 2; c++)
   {
      bool compress = c == 0;
      close_at_zero(true, BIG, true, compress);
      CHECK(emptied(SAVE), "erased_reload: the save was not emptied");
      notice_num = 0;
      use_test_vfs(true);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      CHECK(!event_load_save_files(false), "erased_reload: loaded");
      CHECK(     notices(MSG_SAVE_FILE_EMPTY) == 1
            &&  !notices(MSG_SAVE_FILE_UNREADABLE)
            &&  !copies("backups", SAVE_BACKUP_UNREADABLE, NULL, 0),
            "erased_reload: not read as empty");
      core_size = 0;
      opens     = get_write_opens();
      event_save_files(true, compress, false, true, NULL, NULL);
      event_save_files(true, compress, false, true, NULL, NULL);
      CHECK(get_write_opens() == opens && emptied(SAVE), compress
            ? "erased_reload: the empty compressed save written again"
            : "erased_reload: the empty raw save written again");
      path_deinit_savefile();
      use_test_vfs(false);
      clean();
   }
}

/* One write of the current image: by the worker, or at close. */
static void write_once(void *ram, size_t len)
{
#ifdef HAVE_THREADS
   if (slots[0])
   {
      capture_and_wait();
      return;
   }
#endif
   (void)ram;
   (void)len;
   event_save_files(true, false, true, true, NULL, NULL);
}

/* A non-blank save written over with all 0xFF, then all 0x00: one
 * blanked copy, before the first. */
static void lane_blanked_backed_up(void)
{
   static unsigned char disk[BIG], ram[BIG], ones[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 24);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   memset(ones, 0xFF, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "blanked: no load");
#ifdef HAVE_THREADS
   start(ram, BIG, false);
#endif
   memset(ram, 0xFF, BIG);
   write_once(ram, BIG);
   CHECK(copies("backups", SAVE_BACKUP_BLANKED, newest, sizeof(newest)) == 1,
         "blanked: no blanked copy");
   CHECK(holds(newest, disk, BIG), "blanked: the copy is not the old save");
   CHECK(holds(SAVE, ones, BIG), "blanked: 0xFF not written");
   memset(ram, 0x00, BIG);
   write_once(ram, BIG);
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "blanked: a second copy in one session");
   CHECK(holds(SAVE, ram, BIG), "blanked: 0x00 not written");
#ifdef HAVE_THREADS
   stop();
#endif
   path_deinit_savefile();
   clean();
}

/* A copy that cannot be made (a file where its folder goes) keeps the
 * save as it was all session, with a try at each check; the image goes
 * to one recovery file, replaced as it changes, named once; at close
 * the image goes there too. */
static void lane_owed_copy_fails(void)
{
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 25);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "owed_fails: a cut rzip loaded");
#ifdef HAVE_THREADS
   {
      unsigned i;
      start_at(save, ram, BIG, false);
      for (i = 0; i < 3; i++)
      {
         ram[0] = (unsigned char)(i + 1);
         capture_and_wait();
         CHECK(retro_atomic_load_acquire_int(&save_file_get(0)->flags)
               & SAVE_FILE_BACKUP_FAILED, "owed_fails: no copy tried");
         CHECK(holds(save, cut, (size_t)cut_len),
               "owed_fails: written without its copy");
         CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
                  sizeof(newest)) == 1 && holds(newest, ram, BIG),
               "owed_fails: the image is not in one recovery file");
      }
      capture_and_wait();
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED), "owed_fails: not one notice");
      CHECK(!logged('W', "Unsaved progress"),
            "owed_fails: the worker logged");
      stop();
   }
#endif
   fill(ram, BIG, 26);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, cut, (size_t)cut_len), "owed_fails: written at close");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1, "owed_fails: not one recovery file");
   CHECK(holds(newest, ram, BIG), "owed_fails: the recovery is not the image");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "owed_fails: not one recovery notice");
   CHECK(logged('W', "Unsaved progress") == 1,
         "owed_fails: the close not logged");
   path_deinit_savefile();
   clean();
}

/* The held file can't take a newer image: that image is only in
 * memory, so "Couldn't back up" is shown, once, though the held file's
 * notice came before; the held file keeps the image it has. */
static void lane_held_rewrite_fails(void)
{
#ifdef HAVE_THREADS
   static unsigned char cut[BIG * 2], ram[BIG], first[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   unsigned i, base;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 31);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "held_rewrite: a cut rzip loaded");
   start_at(save, ram, BIG, false);
   base = notice_num;
   fill(ram, BIG, 32);
   memcpy(first, ram, BIG);
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, NULL, 0) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == base + 1,
         "held_rewrite: the first image not held and told");

   refuse_recovery_rewrite = true;
   for (i = 0; i < 2; i++)
   {
      fill(ram, BIG, 33 + i);
      capture_and_wait();
      capture_and_wait();
      CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1,
            "held_rewrite: the image only in memory not told once");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == base + 2,
            "held_rewrite: another notice");
      CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
               sizeof(newest)) == 1 && holds(newest, first, BIG),
            "held_rewrite: the held file changed or another made");
   }
   refuse_recovery_rewrite = false;

   fill(ram, BIG, 35);
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "held_rewrite: the held file did not take the image again");
   CHECK(notice_num == base + 2, "held_rewrite: told when held again");
   stop();
   fill(ram, BIG, 36);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, cut, (size_t)cut_len), "held_rewrite: save written");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "held_rewrite: the close not in the one recovery file");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && notices(MSG_SAVE_BACKUP_FAILED) == 1 && notice_num == base + 2,
         "held_rewrite: another file or notice at the close");
   path_deinit_savefile();
   clean();
#endif
}

/* An explicit save's image held while a worker runs: its notice names
 * the folder and no check tells it again as only in memory. */
static void lane_explicit_held_worker(void)
{
#ifdef HAVE_THREADS
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   unsigned base;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 37);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "explicit_held: a cut rzip loaded");
   start_at(save, ram, BIG, false);
   base = notice_num;
   fill(ram, BIG, 38);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "explicit_held: the image not held");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == base + 1,
         "explicit_held: not told where it is");
   capture_and_wait();
   capture_and_wait();
   CHECK(!notices(MSG_SAVE_BACKUP_FAILED) && notice_num == base + 1,
         "explicit_held: a check told it as only in memory");
   stop();
   path_deinit_savefile();
   clean();
#endif
}

/* An explicit save whose copy fails tells its caller the image is
 * held; the next one, which writes, does not. */
static void lane_explicit_held_said(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   path_mkdir("blk");
   fill(disk, BIG, 39);
   put("blk/game.srm", disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc("blk/game.srm");
   CHECK(event_load_save_files(false), "held_said: no load");
   put("blk/backups", "x", 1);
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   fill(ram, BIG, 40);
   CHECK(   !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held(), "held_said: not said held");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "held_said: the image not held");
   filestream_delete("blk/backups");
   fill(ram, BIG, 41);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(   holds("blk/game.srm", ram, BIG) && !event_save_files_held(),
         "held_said: written and said held");
   path_deinit_savefile();
   clear_dir("blk/backups");
   path_rmdir("blk/backups");
   clean();
}

/* An explicit save whose copy fails with nowhere to hold its image
 * tells its caller the image is only in memory; the next one, which
 * writes, does not. */
static void lane_explicit_memory_said(void)
{
   static unsigned char disk[BIG], ram[BIG];

   clean();
   path_mkdir("blk");
   fill(disk, BIG, 42);
   put("blk/game.srm", disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc("blk/game.srm");
   CHECK(event_load_save_files(false), "memory_said: no load");
   put("blk/backups", "x", 1);
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   fill(ram, BIG, 43);
   CHECK(   !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held(),
         "memory_said: not said only in memory");
   CHECK(   holds("blk/game.srm", disk, BIG)
         && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0),
         "memory_said: the save written or the image held");
   filestream_delete("blk/backups");
   fill(ram, BIG, 44);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(   holds("blk/game.srm", ram, BIG) && !event_save_files_in_memory(),
         "memory_said: written and said only in memory");
   path_deinit_savefile();
   clear_dir("blk/backups");
   path_rmdir("blk/backups");
   clean();
}

/* A state load's flush that the session's recovery file already holds
 * keeps that file: the image after the load goes to another. */
static void lane_held_flush_kept(void)
{
#ifdef HAVE_THREADS
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 28);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "held_flush: a cut rzip loaded");
   start_at(save, ram, BIG, false);
   fill(ram, BIG, 29);
   capture_and_wait();
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, NULL, 0) == 1,
         "held_flush: the image is not held");
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_flushed();
   fill(ram, BIG, 30);
   capture_and_wait();
   capture_and_wait();
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 2 && holds(newest, ram, BIG),
         "held_flush: the flush's image written over");
   CHECK(holds(save, cut, (size_t)cut_len), "held_flush: the save written");
   stop();
   path_deinit_savefile();
   clean();
#endif
}

/* Copies that fail with nowhere to hold the image: the backup notice,
 * once, is all that tells it; a state load's flush or a close write adds
 * that it was not saved. */
static void lane_copy_fails_nowhere(void)
{
#ifdef HAVE_THREADS
   static unsigned char cut[BIG * 2], ram[BIG];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   unsigned i;

   for (i = 0; i < 3; i++)
   {
      clean();
      save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(ram, BIG, 31);
      put_cut_rzip(save, ram, BIG, cut, &cut_len);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(!event_load_save_files(false), "nowhere: a cut rzip loaded");
      notice_num = 0;
      start_at(save, ram, BIG, false);
      fill(ram, BIG, 32);
      if (i == 2)
      {
         /* On the main thread; autosave's last check tells the copy */
         event_save_files(true, false, true, true, NULL, NULL);
         stop();
         CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1
               && notices(MSG_SAVE_WRITE_FAILED) == 1 && notice_num == 2,
               "nowhere: the close not shown as not saved and not backed up");
         CHECK(holds(save, cut, (size_t)cut_len),
               "nowhere: the close wrote the save");
         CHECK(logged('W', "Couldn't back up") == 1,
               "nowhere: the close's failed copy not logged");
         path_deinit_savefile();
         continue;
      }
      if (i)
      {
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         wait_flushed();
         autosave_check();
         CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1
               && notices(MSG_SAVE_WRITE_FAILED) == 1 && notice_num == 2,
               "nowhere: the flush not shown as not saved and not backed up");
      }
      capture_and_wait();
      ram[0]++;
      capture_and_wait();
      CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1,
            "nowhere: the backup notice not shown once");
      CHECK(notices(MSG_SAVE_WRITE_FAILED) == i && notice_num == 1 + i,
            "nowhere: another notice");
      CHECK(!notices(MSG_SAVE_WRITE_RECOVERED), "nowhere: told recovered");
      CHECK(holds(save, cut, (size_t)cut_len), "nowhere: the save written");
      stop();
      path_deinit_savefile();
   }
   clean();
#endif
}

#ifdef HAVE_THREADS
static unsigned files_in(const char *dir)
{
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   unsigned n = list ? (unsigned)list->size : 0;
   if (list)
      dir_listing_free(list);
   return n;
}
#endif

/* A flush's image in a recovery file, then a check's failed copy whose
 * image no recovery file can take: that one is shown, as it is only in
 * memory and the flush's file holds an older image. */
static void lane_flush_then_unheld(void)
{
#ifdef HAVE_THREADS
   static unsigned char cut[BIG * 2], ram[BIG], a[BIG], b[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   unsigned top;

   clean();
   top = files_in(".");
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 36);
   fill(a, BIG, 37);
   fill(b, BIG, 38);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "unheld: a cut rzip loaded");
   notice_num = 0;

   memcpy(ram, a, BIG);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, a, BIG),
         "unheld: the flush's image not in one recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
         "unheld: the flush not told");

   /* No recovery folder any more */
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   start_at(save, ram, BIG, false);
   memcpy(ram, b, BIG);
   capture_and_wait();
   capture_and_wait();
   CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1 && notice_num == 2,
         "unheld: the image only in memory not told");
   stop();
   CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 2,
         "unheld: told again at the end");
   CHECK(holds(save, cut, (size_t)cut_len), "unheld: the save written");
   CHECK(files_in("cfg/recovery") == 1
         && copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, a, BIG),
         "unheld: the flush's recovery file changed or another made");
   CHECK(files_in("blk") == 2 && files_in(".") == top,
         "unheld: another file");
   path_deinit_savefile();
   clean();
#endif
}

/* Files in @dir holding @data */
static unsigned holding(const char *dir, const void *data, size_t len)
{
   size_t i;
   unsigned n = 0;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      if (holds(list->entries[i].name, data, len))
         n++;
   if (list)
      dir_listing_free(list);
   return n;
}

/* Memory shrunk while a copy fails: its shorter image does not cut the
 * held one, but is told as only in memory and goes to a recovery file
 * of its own at the close; written by explicit saves (pass 0) or a
 * worker (pass 1). */
static void lane_held_shrink(void)
{
   static unsigned char disk[BIG], ram[BIG], first[BIG];
   unsigned pass;
   const char *save = "blk/game.srm";

   for (pass = 0; pass < 2; pass++)
   {
#ifndef HAVE_THREADS
      if (pass)
         break;
#endif
      clean();
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(disk, BIG, 44);
      put(save, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(event_load_save_files(false), "held_shrink: no load");
      save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
#ifdef HAVE_THREADS
      if (pass)
         start_at(save, ram, BIG, false);
#endif
      fill(ram, BIG, 45);
      memcpy(first, ram, BIG);
#ifdef HAVE_THREADS
      if (pass)
      {
         capture_and_wait();
         capture_and_wait();
      }
      else
#endif
         event_save_files(true, false, false, true, NULL, NULL);
      CHECK(holding("cfg/recovery", first, BIG) == 1,
            "held_shrink: the image not held");
      core_size = BIG / 2;
      fill(ram, BIG / 2, 46);
#ifdef HAVE_THREADS
      if (pass)
      {
         autosave_lock();
         autosave_unlock();
         wait_requested();
         capture_and_wait();
         capture_and_wait();
      }
      else
#endif
         event_save_files(true, false, false, true, NULL, NULL);
      CHECK(holding("cfg/recovery", first, BIG) == 1,
            "held_shrink: the held image cut");
#ifdef HAVE_THREADS
      if (pass)
         stop();
#endif
      event_save_files(true, false, true, true, NULL, NULL);
      CHECK(holds(save, disk, BIG), "held_shrink: written without its copy");
      CHECK(     holding("cfg/recovery", first, BIG) == 1
            &&   holding("cfg/recovery", ram, BIG / 2) == 1,
            "held_shrink: an image not kept at the close");
      CHECK(notices(MSG_SAVE_BACKUP_FAILED) == 1,
            "held_shrink: the shorter image not told once");
      path_deinit_savefile();
      clean();
   }
}

#define RTC_SAVE "blk/game.rtc"

/* A held file named once: a state load's flush of its image lands in
 * it, not told again, from the main thread (pass 0) or a worker (pass
 * 1). */
static void lane_held_named_flush(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], a[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len  = 0;
   const char *save = "blk/game.srm";
   unsigned pass;

   fill(a, BIG, 46);
   for (pass = 0; pass < 2; pass++)
   {
#ifndef HAVE_THREADS
      if (pass)
         break;
#endif
      clean();
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(ram, BIG, 45);
      put_cut_rzip(save, ram, BIG, cut, &cut_len);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(!event_load_save_files(false),
            "held_named_flush: a cut rzip loaded");
      notice_num = 0;
#ifdef HAVE_THREADS
      if (pass)
      {
         start_at(save, ram, BIG, false);
         memcpy(ram, a, BIG);
         capture_and_wait();
         capture_and_wait();
      }
      else
#endif
      {
         memcpy(ram, a, BIG);
         event_save_files(true, false, false, true, NULL, NULL);
      }
      CHECK(     copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
                  sizeof(newest)) == 1 && holds(newest, a, BIG)
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1,
            "held_named_flush: not held, or not told");
      event_flush_save_files(true, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
#ifdef HAVE_THREADS
      if (pass)
         wait_flushed();
#endif
      CHECK(     holds(save, cut, (size_t)cut_len)
            && copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
                  sizeof(newest)) == 1 && holds(newest, a, BIG),
            "held_named_flush: the flush not in the held file");
#ifdef HAVE_THREADS
      if (pass)
      {
         capture_and_wait();
         stop();
      }
#endif
      CHECK(     notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1
            && logged('W', "Unsaved progress") <= 1,
            "held_named_flush: named again");
      path_deinit_savefile();
      clean();
   }
}

/* A .srm and its .rtc recovered in one save, held (pass 0) or at a
 * close (pass 1): one notice names both. Then the .srm's held file
 * can't take its newer image, only in memory: that shows; the .rtc's
 * held file takes its own, not named again. */
static void lane_ram_rtc_one_notice(void)
{
   static unsigned char cut[BIG * 2], rcut[BIG * 2], ram[BIG], rtc[BIG];
   char held[PATH_MAX_LENGTH], inner[PATH_MAX_LENGTH + 2];
   struct dir_listing *list;
   int64_t cut_len  = 0;
   int64_t rcut_len = 0;
   const char *save = "blk/game.srm";
   size_t i;
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      clean();
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(ram, BIG, 50);
      fill(rtc, BIG, 51);
      put_cut_rzip(save, ram, BIG, cut, &cut_len);
      put_cut_rzip(RTC_SAVE, rtc, BIG, rcut, &rcut_len);
      memset(ram, 0, BIG);
      memset(rtc, 0, BIG);
      core_data = ram;
      core_size = BIG;
      rtc_data  = rtc;
      rtc_size  = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(!event_load_save_files(false), "ram_rtc: cut rzips loaded");
      notice_num = 0;
      fill(ram, BIG, 52);
      fill(rtc, BIG, 53);
      event_save_files(true, false, pass == 1, true, NULL, NULL);
      CHECK(     holds(save, cut, (size_t)cut_len)
            && holds(RTC_SAVE, rcut, (size_t)rcut_len)
            && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2
            && holding("cfg/recovery", ram, BIG) == 1
            && holding("cfg/recovery", rtc, BIG) == 1,
            "ram_rtc: not both recovered");
      CHECK(     notices(MSG_SAVES_WRITE_RECOVERED) == 1 && notice_num == 1
            && string_ends_with(notice_last, " game.srm")
            && logged_msg(MSG_SAVES_WRITE_RECOVERED) == 1,
            "ram_rtc: not one notice for both");
      if (!pass)
      {
         held[0] = '\0';
         list    = dir_paths_new("cfg/recovery", NULL, false, true, false,
               false);
         for (i = 0; list && i < list->size; i++)
            if (holds(list->entries[i].name, ram, BIG))
               strlcpy(held, list->entries[i].name, sizeof(held));
         if (list)
            dir_listing_free(list);
         /* A folder in its place, not empty: no rename can take it */
         filestream_delete(held);
         path_mkdir(held);
         snprintf(inner, sizeof(inner), "%s/x", held);
         put(inner, "x", 1);
         fill(ram, BIG, 54);
         fill(rtc, BIG, 55);
         event_save_files(true, false, false, true, NULL, NULL);
         CHECK(     holds(save, cut, (size_t)cut_len)
               && holds(RTC_SAVE, rcut, (size_t)rcut_len)
               && holding("cfg/recovery", rtc, BIG) == 1
               && !holding("cfg/recovery", ram, BIG)
               && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0)
                  == 1,
               "ram_rtc: the .rtc's held file not replaced");
         CHECK(     notices(MSG_SAVE_BACKUP_FAILED) == 1
               && notices(MSG_SAVES_WRITE_RECOVERED) == 1
               && !notices(MSG_SAVE_WRITE_RECOVERED) && notice_num == 2,
               "ram_rtc: the image only in memory not told, or named again");
         filestream_delete(inner);
         path_rmdir(held);
      }
      rtc_data = NULL;
      rtc_size = 0;
      path_deinit_savefile();
      clean();
   }
}

/* The .rtc beside a save in a dotted folder, then a subsystem's
 * memory types after it, each path and type kept as the list grows. */
static void lane_savefile_slot_growth(void)
{
   unsigned i;
   char path[64];
   path_init_savefile_new();
   path_init_savefile_rtc("dir.with.dot/game");
   CHECK(!strcmp(task_save_files->elems[1].data, "dir.with.dot/game.rtc"),
         "slot_growth: .rtc path");
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      savefile_add(path, i);
   }
   CHECK(savefile_count_console(0) == 34, "slot_growth: count");
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      CHECK(!strcmp(task_save_files->elems[i + 2].data, path)
            && savefile_memory_type(0, i + 2) == i,
            "slot_growth: a grown slot's path or type");
   }
   CHECK(   !strcmp(task_save_files->elems[0].data, "dir.with.dot/game")
         && !strcmp(task_save_files->elems[1].data,
               "dir.with.dot/game.rtc"),
         "slot_growth: the first two moved");
   path_deinit_savefile();
}

/* A .srm and its .rtc held by different saves: a notice each. */
static void lane_ram_rtc_two_saves(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], rtc[BIG], other[BIG];
   int64_t cut_len  = 0;
   int64_t mtime    = 0;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 56);
   fill(rtc, BIG, 57);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   put(RTC_SAVE, rtc, BIG);
   CHECK(     path_get_mtime(RTC_SAVE, &mtime)
         && path_set_mtime(RTC_SAVE, mtime - 60),
         "rtc_two_saves: cannot age the .rtc");
   memset(ram, 0, BIG);
   memset(rtc, 0, BIG);
   core_data = ram;
   core_size = BIG;
   rtc_data  = rtc;
   rtc_size  = BIG;
   use_test_vfs(true);
   fat_mtime = true;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   event_load_save_files(false);
   notice_num = 0;
   fill(ram, BIG, 58);
   fill(rtc, BIG, 59);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(     holds(RTC_SAVE, rtc, BIG) && holding("cfg/recovery", ram, BIG) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1 && notice_num == 1
         && string_ends_with(notice_last, " game.srm"),
         "rtc_two_saves: the .srm not held and told alone");
   fill(other, BIG, 60);
   put_elsewhere(RTC_SAVE, other, BIG, 4);
   fill(rtc, BIG, 61);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(     holds(RTC_SAVE, other, BIG)
         && holding("cfg/recovery", rtc, BIG) == 1
         && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0) == 2,
         "rtc_two_saves: the .rtc not held");
   CHECK(     notices(MSG_SAVE_WRITE_RECOVERED) == 2
         && !notices(MSG_SAVES_WRITE_RECOVERED) && notice_num == 2
         && string_ends_with(notice_last, " game.rtc"),
         "rtc_two_saves: not a notice each");
   fat_mtime = false;
   use_test_vfs(false);
   rtc_data  = NULL;
   rtc_size  = 0;
   path_deinit_savefile();
   clean();
}

/* One explicit save whose .rtc goes to its recovery file and whose
 * .srm stays only in memory (a shorter image would cut its held one)
 * tells its caller both. */
static void lane_explicit_both_said(void)
{
   static unsigned char disk[BIG], rdisk[BIG], ram[BIG], rtc[BIG];

   clean();
   path_mkdir("blk");
   fill(disk, BIG, 62);
   fill(rdisk, BIG, 63);
   put("blk/game.srm", disk, BIG);
   put(RTC_SAVE, rdisk, BIG);
   memset(ram, 0, BIG);
   memset(rtc, 0, BIG);
   core_data = ram;
   core_size = BIG;
   rtc_data  = rtc;
   rtc_size  = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc("blk/game.srm");
   CHECK(event_load_save_files(false), "both_said: no load");
   put("blk/backups", "x", 1);
   save_file_owe(save_file_get(0), SAVE_BACKUP_BEFORE_STATE_LOAD);
   save_file_owe(save_file_get(1), SAVE_BACKUP_BEFORE_STATE_LOAD);
   fill(ram, BIG, 64);
   CHECK(   !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held() && !event_save_files_in_memory()
         && holding("cfg/recovery", ram, BIG) == 1,
         "both_said: the .srm not held");
   core_size = BIG / 2;
   fill(rtc, BIG, 65);
   CHECK(   !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held() && event_save_files_in_memory(),
         "both_said: not said held and only in memory");
   CHECK(   holds("blk/game.srm", disk, BIG) && holds(RTC_SAVE, rdisk, BIG)
         && holding("cfg/recovery", rtc, BIG) == 1
         && holding("cfg/recovery", ram, BIG) == 1,
         "both_said: a save written, or not the .rtc held");
   rtc_data = NULL;
   rtc_size = 0;
   path_deinit_savefile();
   clean();
}

#ifdef HAVE_THREADS
/* The worker for slot 0 of autosave_start(), once it asks for a copy */
static void start_listed(void)
{
   slots[0] = autosave_state.list ? autosave_state.list[0] : NULL;
   CHECK(slots[0] != NULL, "no worker for save RAM");
   wait_requested();
}

static void stop_listed(void)
{
   joining_all = true;
   autosave_deinit();
   joining_all = false;
   slots[0]    = NULL;
}

/* An interval change (CMD_EVENT_AUTOSAVE_INIT): a change the old worker
 * took but had not written (pass 0) or was not served (pass 1) is on
 * disk once the new worker has checked, as at a kill there. The close
 * reads no memory for it. */
static void lane_interval_unwritten(void)
{
   static unsigned char disk[BIG], ram[BIG];
   unsigned c, reads, top;

   for (c = 0; c < 2; c++)
   {
      clean();
      top = files_in(".");
      fill(disk, BIG, 39);
      put(SAVE, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      use_test_vfs(true);
      CHECK(event_load_save_files(false), "interval_unwritten: no load");
      autosave_deinit_carry();
      CHECK(autosave_start(false, 1), "interval_unwritten: no autosave");
      start_listed();
      ram[0] ^= 1;
      capture_and_wait();
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture_and_wait();
      CHECK(holds(SAVE, ram, BIG),
            "interval_unwritten: the first change not written");
      ram[1] ^= 1;
      if (!c)
      {
         capture_and_wait();
         CHECK(!holds(SAVE, ram, BIG),
               "interval_unwritten: a busy change written at once");
      }
      joining_all = true;
      autosave_deinit_carry();
      joining_all = false;
      CHECK(autosave_start(false, 2),
            "interval_unwritten: no autosave at the new interval");
      start_listed();
      capture_and_wait();
      capture_and_wait();
      CHECK(holds(SAVE, ram, BIG),
            "interval_unwritten: the change not on disk at a kill point");
      reads = memory_reads;
      stop_listed();
      CHECK(memory_reads == reads, "interval_unwritten: the close read memory");
      CHECK(holds(SAVE, ram, BIG) && !files_in("backups")
            && !files_in("cfg/recovery") && files_in(".") == top + 1
            && !notice_num,
            "interval_unwritten: a copy, recovery file, temporary or notice");
      use_test_vfs(false);
      path_deinit_savefile();
   }
   clean();
}

/* Autosave started from off after the load's own start (netplay's end,
 * a disk append) writes each file once at its first check, so a change
 * made while off is on disk at a kill point there. The load's own start
 * writes nothing. Pass 1: off since the load (netplay on); pass 2: no
 * change while off. */
static void lane_enable_unwritten(void)
{
   static unsigned char disk[BIG], ram[BIG], img[BIG];
   unsigned c, before, top;

   for (c = 0; c < 3; c++)
   {
      clean();
      top = files_in(".");
      fill(disk, BIG, 40);
      put(SAVE, disk, BIG);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      use_test_vfs(true);
      CHECK(event_load_save_files(false), "enable: no load");
      before = get_write_opens();
      /* The load's own CMD_EVENT_AUTOSAVE_INIT; netplay on: no init */
      autosave_deinit_carry();
      if (c != 1)
      {
         CHECK(autosave_start(false, 1), "enable: no autosave at the load");
         start_listed();
         capture_and_wait();
         capture_and_wait();
         CHECK(get_write_opens() == before,
               "enable: the load's own start wrote");
         stop_listed();
      }
      if (c != 2)
         ram[0] ^= 1;
      memcpy(img, ram, BIG);
      autosave_deinit_carry();
      CHECK(autosave_start(false, 1), "enable: no autosave from off");
      start_listed();
      capture_and_wait();
      capture_and_wait();
      CHECK(holds(SAVE, img, BIG),
            "enable: a change made while off not on disk at a kill point");
      CHECK(get_write_opens() == before + 1, "enable: not one write");
      stop_listed();
      CHECK(holds(SAVE, img, BIG) && !files_in("backups")
            && !files_in("cfg/recovery") && files_in(".") == top + 1
            && !notice_num,
            "enable: a copy, recovery file, temporary or notice");
      use_test_vfs(false);
      path_deinit_savefile();
   }
   clean();
}
#endif

/* An autosave that keeps failing is shown once a session; each
 * close or flush write that fails is shown. No recovery file can be
 * made here (a file where its folder goes, no config folder). */
static void lane_write_failed_notice(void)
{
   static unsigned char disk[BIG], ram[BIG];
   const char *save = "blk/game.srm";
   unsigned expect  = 0;

   clean();
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(disk, BIG, 27);
   put(save, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(event_load_save_files(false), "write_failed: no load");
   use_test_vfs(true);
   set_vfs(4096, false);
#ifdef HAVE_THREADS
   {
      unsigned i;
      char line[64];
      start_at(save, ram, BIG, false);
      for (i = 0; i < 3; i++)
      {
         ram[0] = (unsigned char)(i + 1);
         capture_and_wait();
      }
      capture_and_wait();
      CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1,
            "write_failed: not one autosave notice");
      stop();
      snprintf(line, sizeof(line), "msg%d %s", (int)MSG_SAVE_WRITE_FAILED,
            save);
      CHECK(logged('W', line) == 0,
            "write_failed: the autosave notice logged");
      expect = 1;
   }
#endif
   fill(ram, BIG, 28);
   event_save_files(true, false, true, true, NULL, NULL);
   event_save_files(true, false, false, false, NULL, NULL);
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == expect + 2,
         "write_failed: a close or flush failure not shown");
   set_vfs(0, false);
   use_test_vfs(false);
   CHECK(holds(save, disk, BIG), "write_failed: the save changed");
   path_deinit_savefile();
   clean();
}

/* Unsaved progress newer than the save is announced once at load, also
 * with noload-save, and not after the save was written again. */
static void lane_recovery_announced(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char rec[PATH_MAX_LENGTH];
   int64_t mtime = 0;

   clean();
   fill(disk, BIG, 29);
   put(SAVE, disk, BIG);
   CHECK(save_backups_recover(rec, sizeof(rec), SAVE, disk, BIG, false),
         "recovery_announced: no recovery file made");
   CHECK(path_get_mtime(SAVE, &mtime)
         && path_set_mtime(SAVE, mtime - 60),
         "recovery_announced: cannot age the save");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_announced: not announced");
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_announced: twice in one session");
   path_deinit_savefile();

   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(true);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 2,
         "recovery_announced: not announced with noload-save");
   fill(ram, BIG, 30);
   event_save_files(true, false, true, true, NULL, NULL);
   path_deinit_savefile();

   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 2,
         "recovery_announced: announced after the save was written");
   path_deinit_savefile();
   clean();
}

/* A recovery file a session made is announced at the next load, also
 * when the session wrote the save after it, with FAT's mtimes too (a
 * re-date of 1 s reads back as the save's time); once a load announced
 * it, a newer save write resolves it and leaves its time as it was. */
static void lane_recovery_announced_after_write(void)
{
   static unsigned char cut[BIG * 2], ram[BIG], p1[BIG];
   char rec[PATH_MAX_LENGTH];
   int64_t cut_len   = 0;
   int64_t mtime     = 0;
   int64_t dated     = 0;
   unsigned before, fat;
   const char *save  = "blk/game.srm";
   const int bsl     = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (fat = 0; fat < 2; fat++)
   {
      clean();
      use_test_vfs(fat != 0);
      fat_mtime = fat != 0;
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(ram, BIG, 31);
      put_cut_rzip(save, ram, BIG, cut, &cut_len);
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      CHECK(!event_load_save_files(false),
            "announced_after_write: a cut rzip loaded");
      fill(p1, BIG, 32);
      memcpy(ram, p1, BIG);
      event_flush_save_files(true, false, bsl);
      CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, rec, sizeof(rec))
               == 1
            && holds(rec, p1, BIG),
            "announced_after_write: no recovery file");
      /* made a minute before the session's later write */
      CHECK(path_get_mtime(rec, &mtime) && path_set_mtime(rec, mtime - 60),
            "announced_after_write: cannot age the recovery file");
      CHECK(filestream_delete("blk/backups") == 0,
            "announced_after_write: cannot clear the copy's way");
      fill(ram, BIG, 33);
      event_save_files(true, false, true, true, NULL, NULL);
      CHECK(holds(save, ram, BIG),
            "announced_after_write: the save not written");
      path_deinit_savefile();

      before = notices(MSG_SAVE_RECOVERY_NEWER);
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      event_load_save_files(false);
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == before + 1, fat
            ? "announced_after_write: not announced after a write (FAT)"
            : "announced_after_write: not announced after the session's "
              "write");
      /* that write long after it: a re-date would move it */
      CHECK(   path_get_mtime(rec, &mtime)
            && path_set_mtime(rec, mtime - 120)
            && path_get_mtime(rec, &dated),
            "announced_after_write: cannot age the recovery file again");
      fill(ram, BIG, 34);
      event_save_files(true, false, true, true, NULL, NULL);
      path_deinit_savefile();
      CHECK(path_get_mtime(rec, &mtime) && mtime == dated,
            "announced_after_write: re-dated by the resolving session");
      /* that write a minute later than the recovery file */
      CHECK(path_set_mtime(save, mtime + 60),
            "announced_after_write: cannot date the save");

      path_init_savefile_new();
      path_init_savefile_rtc(save);
      event_load_save_files(false);
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == before + 1,
            "announced_after_write: announced once resolved");
      path_deinit_savefile();
      fat_mtime = false;
      use_test_vfs(false);
      clear_dir("blk/backups");
      path_rmdir("blk/backups");
   }
   clean();
}

/* A recovery file used again for the same image is announced, though
 * the save was written after the file was first made. */
static void lane_recovery_reused_announced(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char rec[PATH_MAX_LENGTH], again[PATH_MAX_LENGTH];
   int64_t mtime = 0;

   clean();
   fill(disk, BIG, 35);
   put(SAVE, disk, BIG);
   CHECK(   save_backups_recover(rec, sizeof(rec), SAVE, disk, BIG, false)
         && path_get_mtime(SAVE, &mtime)
         && path_set_mtime(rec, mtime - 120)
         && path_set_mtime(SAVE, mtime - 60),
         "recovery_reused: cannot age the recovery file and the save");
   CHECK(   save_backups_recover(again, sizeof(again), SAVE, disk, BIG,
               false)
         && copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 1,
         "recovery_reused: the recovery file not used again");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_reused: not announced");
   path_deinit_savefile();
   clean();
}

/* A recovery that only <config>/recovery or <app data>/recovery could
 * take is announced from there. */
static void lane_recovery_elsewhere(void)
{
   static unsigned char disk[BIG], ram[BIG];
   static const char *const dirs[] = { "cfg/recovery",
      "cfg/appdata/recovery" };
   const char *save = "blk/game.srm";
   char rec[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned i;

   for (i = 0; i < 2; i++)
   {
      clean();
      clear_dir(dirs[1]);
      save_backups_set_roots(NULL, NULL, NULL, NULL, i ? NULL : "cfg",
            "cfg/appdata", "as_core");
      path_mkdir("blk");
      put("blk/backups", "x", 1);
      fill(disk, BIG, 33);
      put(save, disk, BIG);
      CHECK(save_backups_recover(rec, sizeof(rec), save, disk, BIG, false)
            && copies(dirs[i], SAVE_BACKUP_UNSAVED, NULL, 0) == 1,
            "recovery_elsewhere: not made in the shared folder");
      remove("blk/backups");
      CHECK(path_get_mtime(save, &mtime)
            && path_set_mtime(save, mtime - 60),
            "recovery_elsewhere: cannot age the save");
      memset(ram, 0, BIG);
      core_data = ram;
      core_size = BIG;
      path_init_savefile_new();
      path_init_savefile_rtc(save);
      event_load_save_files(false);
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1, i
            ? "recovery_elsewhere: not announced from app data"
            : "recovery_elsewhere: not announced from config");
      path_deinit_savefile();
   }
   clear_dir(dirs[1]);
   clean();
}

static int RETRO_CALLCONV test_get_mtime(const char *path, int64_t *mtime)
{
   return save_own(path) ? -1 : retro_vfs_get_mtime_impl(path, mtime);
}

/* Path calls through a backend with no mtime for the save's files. */
static void use_no_mtime(bool on)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;
   iface.stat         = retro_vfs_stat_impl;
   iface.mkdir        = retro_vfs_mkdir_impl;
   iface.stat_64      = retro_vfs_stat_64_impl;
   iface.set_readonly = retro_vfs_set_readonly_impl;
   iface.get_mtime    = test_get_mtime;
   iface.set_mtime    = retro_vfs_set_mtime_impl;
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface                      = on ? &iface : NULL;
   path_vfs_init(&info);
}

/* A save with no mtime: any recovery with an mtime is announced, even
 * one older than the save. */
static void lane_recovery_no_mtime(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char rec[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   unsigned i;

   clean();
   fill(disk, BIG, 34);
   put(SAVE, disk, BIG);
   CHECK(save_backups_recover(rec, sizeof(rec), SAVE, disk, BIG, false)
         && path_get_mtime(SAVE, &mtime)
         && path_set_mtime(rec, mtime - 60),
         "no_mtime: no older recovery file made");
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   for (i = 0; i < 2; i++)
   {
      use_no_mtime(i == 1);
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      event_load_save_files(false);
      path_deinit_savefile();
      use_no_mtime(false);
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == i, i
            ? "no_mtime: not announced"
            : "no_mtime: an older recovery announced");
   }
   clean();
}

/* A save with no mtime: own writes are not changes, nor is the unknown
 * time; another program's size change still is. */
static void lane_changed_no_mtime(void)
{
   static unsigned char disk[BIG], ram[BIG], other[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 91);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   use_no_mtime(true);
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "changed_no_mtime: no load");
   fill(ram, BIG, 92);
   event_save_files(true, false, true, true, NULL, NULL);
   fill(ram, BIG, 93);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, BIG)
         && !copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !notice_num,
         "changed_no_mtime: an own write was backed up or told");

   fill(other, BIG, 94);
   put(SAVE, other, BIG / 2);
   fill(ram, BIG, 95);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
            sizeof(newest)) == 1 && holds(newest, other, BIG / 2)
         && copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "changed_no_mtime: a size change was not backed up");
   CHECK(holds(SAVE, ram, BIG) && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1
         && notice_num == 1,
         "changed_no_mtime: not written, or not told once");
   use_no_mtime(false);
   path_deinit_savefile();
   clean();
}

/* --sram-mode noload-save: the save is not loaded, so it is copied
 * before the first write over it. */
static void lane_noload_save(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];

   clean();
   fill(disk, BIG, 31);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(true), "noload_save: loaded");
   CHECK(notice_num == 0, "noload_save: a notice");
#ifdef HAVE_THREADS
   start(ram, BIG, false);
   fill(ram, BIG, 32);
   capture_and_wait();
   stop();
#else
   fill(ram, BIG, 32);
   event_save_files(true, false, true, true, NULL, NULL);
#endif
   CHECK(copies("backups", SAVE_BACKUP_NOT_LOADED, newest, sizeof(newest)) == 1,
         "noload_save: no not-loaded copy");
   CHECK(holds(newest, disk, BIG), "noload_save: the copy is not the old save");
   CHECK(holds(SAVE, ram, BIG), "noload_save: not written after the copy");
   path_deinit_savefile();
   clean();
}

/* A write inside a frame leaves a save that owes a copy; an explicit
 * request (not synced) makes the copy, then writes. */
static void lane_explicit_request(void)
{
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   int64_t cut_len = 0;

   clean();
   fill(ram, BIG, 33);
   put_cut_rzip(SAVE, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "explicit: a cut rzip loaded");
   fill(ram, BIG, 34);
   CHECK(!content_save_ram_file(0, false, false, false, false, false, false),
         "explicit: a frame's write went ahead");
   CHECK(holds(SAVE, cut, (size_t)cut_len), "explicit: a frame's write wrote");
   /* What CMD_EVENT_SAVE_FILES does for a NULL request */
   CHECK(content_save_ram_file(0, false, false, false, true, false, false),
         "explicit: the request failed");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, newest, sizeof(newest)) == 1,
         "explicit: not one copy");
   CHECK(holds(newest, cut, (size_t)cut_len),
         "explicit: the copy is not the file's bytes");
   CHECK(holds(SAVE, ram, BIG), "explicit: not written after the copy");
   path_deinit_savefile();
   clean();
}

/* A save longer than the memory it was loaded into, raw or rzip. Until
 * the memory changes, no autosave, flush or close writes it, and nothing
 * is copied or told; the first write then copies it whole. What the
 * session wrote is its own: written as any other from there on. */
static void larger_save(unsigned way, bool compress)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned i;
   void *raw   = NULL;
   int64_t len = 0;

   clean();
   fill(disk, BIG, 71);
   if (compress)
      rzipstream_write_file(SAVE, disk, BIG);
   else
      put(SAVE, disk, BIG);
   filestream_read_file(SAVE, &raw, &len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = 2048;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false) && !memcmp(ram, disk, 2048),
         "larger: no partial load");
#ifdef HAVE_THREADS
   if (way >= 3)
   {
      /* As autosave turned on, or restarted, in the session */
      slots[0] = autosave_new(SAVE, ram, 2048, 0, compress,
            RETRO_MEMORY_SAVE_RAM, true, save_file_get(0));
      CHECK(slots[0] != NULL, "larger: autosave_new failed");
      autosave_state.list = slots;
      autosave_state.num  = 1;
      wait_requested();
   }
#endif
   for (i = 0; i < 3; i++)
   {
      if (i == 2)
         ram[2047] ^= 0x5A;
      switch (way)
      {
         case 0:
            event_save_files(true, compress, true, true, NULL, NULL);
            break;
         case 1:
            event_flush_kept_save_files(true, compress);
            break;
         case 2:
            event_flush_save_files(true, compress,
                  1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
            break;
#ifdef HAVE_THREADS
         case 3:
            capture_and_wait();
            break;
         case 4:
            event_flush_kept_save_files(true, compress);
            wait_flushed();
            break;
         case 5:
            event_flush_save_files(true, compress,
                  1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
            wait_flushed();
            break;
#endif
      }
      if (i == 2)
         break;
      CHECK(holds(SAVE, raw, (size_t)len), "larger: cut, not changed");
      CHECK(!copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0)
            && !copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0)
            && !notice_num, "larger: a copy or notice, not changed");
   }
#ifdef HAVE_THREADS
   if (way >= 3)
      stop();
#endif
   /* The copy a state load asks for serves as the cut's */
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, newest,
            sizeof(newest)) == 1 && holds(newest, raw, (size_t)len),
         "larger: not one copy of the whole save");
   event_save_files(true, compress, true, true, NULL, NULL);
   CHECK(save_file_matches(SAVE, ram, 2048), "larger: a change not written");
   CHECK(notices(MSG_SAVE_RAM_CUT_COPIED) == 1 && notice_num == 1,
         "larger: not told once");
   ram[2047] ^= 0x5A;
   event_save_files(true, compress, true, true, NULL, NULL);
   core_size  = 1024;
   event_save_files(true, compress, true, true, NULL, NULL);
   CHECK(save_file_matches(SAVE, disk, 1024),
         "larger: the session's own save not shortened");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0)
            == (way == 2 || way == 5 ? 2u : 1u) && notice_num == 1,
         "larger: another copy or notice");
   path_deinit_savefile();
   free(raw);
   clean();
}

static void lane_larger_save(void)
{
   unsigned way;
#ifdef HAVE_THREADS
   const unsigned ways = 6;
#else
   const unsigned ways = 3;
#endif
   for (way = 0; way < ways; way++)
   {
      larger_save(way, false);
#if defined(HAVE_COMPRESSION)
      larger_save(way, true);
#endif
   }
}

/* A write shorter than the save as loaded (an old core's partial
 * load, an erase to 0 bytes) copies the save first, once a session. */
static void lane_cut_copy_old_core(void)
{
   static unsigned char disk[BIG], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   unsigned i;

   clean();
   fill(disk, BIG, 35);
   put(SAVE, disk, BIG);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = 2048;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "cut: no partial load");
#ifdef HAVE_THREADS
   start(ram, 2048, false);
#endif
   for (i = 0; i < 2; i++)
   {
      fill(ram, 2048, 36 + i);
      write_once(ram, 2048);
   }
#ifdef HAVE_THREADS
   stop();
#endif
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1,
         "cut: not one cut copy");
   CHECK(holds(newest, disk, BIG), "cut: the copy is not the old save");
   CHECK(copies("backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "cut: another copy");
   CHECK(holds(SAVE, ram, 2048), "cut: not written after the copy");
   CHECK(notices(MSG_SAVE_RAM_CUT_COPIED) == 1, "cut: not shown once");
   path_deinit_savefile();

   /* Erased to 0 bytes with the pointer kept (Genesis Plus GX) */
   clean();
   put(SAVE, disk, BIG);
   fill(ram, BIG, 38);
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(event_load_save_files(false), "cut: no load");
#ifdef HAVE_THREADS
   start(ram, BIG, false);
   core_size = 0;
   autosave_lock();
   autosave_unlock();
   wait_requested();
   capture_and_wait();
   CHECK(holds(SAVE, ram, 0), "cut: the worker did not empty the save");
   stop();
#endif
   core_size = 0;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(copies("backups", SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1,
         "cut: not one copy before the erase");
   CHECK(holds(newest, disk, BIG), "cut: the erase's copy is not the old save");
   CHECK(holds(SAVE, ram, 0), "cut: the erase did not empty the save");
   path_deinit_savefile();
   clean();
}

/* An erase whose cut copy cannot be made at close: the save stays,
 * no recovery file, and it is shown as not saved. */
static void lane_erase_copy_fails(void)
{
   static unsigned char disk[BIG], ram[BIG];
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(disk, BIG, 40);
   put(save, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(event_load_save_files(false), "erase_fails: no load");
   core_size = 0;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, disk, BIG), "erase_fails: the save changed");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0) == 0,
         "erase_fails: a recovery file");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 0,
         "erase_fails: a recovery notice");
   CHECK(notices(MSG_SAVE_WRITE_FAILED) == 1,
         "erase_fails: not one write-failed notice");
   CHECK(logged('W', "\"blk/game.srm\" not emptied: it could not be "
            "backed up") == 1, "erase_fails: not one not-emptied line");
   CHECK(logged('E', "Couldn't back up or keep") == 0,
         "erase_fails: logged as lost");
   path_deinit_savefile();
   clean();
}

/* A synced request whose owed copy fails has not synced the earlier
 * unsynced write: the next synced request writes it again, synced,
 * though memory matches the disk. */
static void lane_rewrite_after_failed_copy(void)
{
   static unsigned char disk[BIG], ram[BIG], image[BIG];
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   fill(disk, BIG, 41);
   put(save, disk, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(event_load_save_files(false), "rewrite: no load");
   fill(image, BIG, 42);
   memcpy(ram, image, BIG);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holds(save, image, BIG), "rewrite: the unsynced request did not write");
   /* All 0x00 owes a blanked copy; it cannot be made. */
   put("blk/backups", "x", 1);
   memset(ram, 0, BIG);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(save, image, BIG), "rewrite: written without its copy");
   remove("blk/backups");
   memcpy(ram, image, BIG);
   synced_writes = 0;
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(synced_writes == 1, "rewrite: the unsynced write was not synced");
   CHECK(holds(save, image, BIG), "rewrite: the save changed");
   clear_dir("blk/backups");
   path_rmdir("blk/backups");
   path_deinit_savefile();
   clean();
}

/* An explicit request (not synced) whose owed copy fails, twice: the
 * save stays, the image in one recovery file, one notice on screen and
 * in the log. */
static void lane_explicit_copy_fails(void)
{
   static unsigned char cut[BIG * 2], ram[BIG];
   char newest[PATH_MAX_LENGTH];
   char line[64];
   int64_t cut_len = 0;
   const char *save = "blk/game.srm";

   clean();
   path_mkdir("blk");
   put("blk/backups", "x", 1);
   fill(ram, BIG, 43);
   put_cut_rzip(save, ram, BIG, cut, &cut_len);
   memset(ram, 0, BIG);
   core_data = ram;
   core_size = BIG;
   path_init_savefile_new();
   path_init_savefile_rtc(save);
   CHECK(!event_load_save_files(false), "explicit_fails: a cut rzip loaded");
   fill(ram, BIG, 44);
   event_save_files(true, false, false, true, NULL, NULL);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holds(save, cut, (size_t)cut_len),
         "explicit_fails: written without its copy");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "explicit_fails: not one notice");
   snprintf(line, sizeof(line), "msg%d game.srm (\"%s\" -> ",
         (int)MSG_SAVE_WRITE_RECOVERED, save);
   CHECK(logged('W', line) == 1, "explicit_fails: not logged once");
   CHECK(copies("cfg/recovery", SAVE_BACKUP_UNSAVED, newest,
            sizeof(newest)) == 1 && holds(newest, ram, BIG),
         "explicit_fails: the image is not in one recovery file");
   path_deinit_savefile();
   clean();
}

/* A late core's copy is logged once with its reason; a slot whose
 * memory is never reported is logged at load only. */
static void lane_backup_logged(void)
{
   static unsigned char disk[BIG], ram[BIG];

   clean();
   fill(disk, BIG, 45);
   put(SAVE, disk, BIG);
   put("game.rtc", disk, 16);
   core_data = NULL;
   core_size = 0;
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   CHECK(!event_load_save_files(false), "logged: loaded without memory");
   CHECK(logged('I', "reported no memory for \"game.srm\" at load; "
            "left unread.") == 1, "logged: no load line for the save");
   CHECK(logged('I', "reported no memory for \"game.rtc\" at load; "
            "left unread.") == 1, "logged: no load line for the rtc");
   fill(ram, BIG, 46);
#ifdef HAVE_THREADS
   start(ram, BIG, false);
   capture_and_wait();
   fill(ram, BIG, 47);
   capture_and_wait();
   stop();
#else
   core_data = ram;
   core_size = BIG;
   event_save_files(true, false, true, true, NULL, NULL);
   fill(ram, BIG, 47);
#endif
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holds(SAVE, ram, BIG), "logged: not written");
   CHECK(logged('I', "Backed up \"game.srm\" (not-loaded) before "
            "writing it.") == 1, "logged: the copy not logged once");
   CHECK(logged('I', "Backed up \"game.rtc\"") == 0,
         "logged: a copy of a slot never reported");
   CHECK(holds("game.rtc", disk, 16), "logged: the rtc changed");
   path_deinit_savefile();
   clean();
}

/* The content load sweeps the save's temps and its copies' older than
 * the session (pass 0), and keeps them while the save is missing (1),
 * when newer (2), at a later load of the same content, and another
 * file's temp, a recovery file beside the save and the temps of copies
 * that may be an image's only one. */
static void lane_load_sweeps_temps(void)
{
   static const enum save_backup_reason only[] = {
      SAVE_BACKUP_BEFORE_STATE_LOAD, SAVE_BACKUP_UNREADABLE,
      SAVE_BACKUP_CORE_CHANGED, SAVE_BACKUP_OTHER_CONTENT,
      SAVE_BACKUP_UNSAVED };
   static char only_tmp[ARRAY_SIZE(only)][PATH_MAX_LENGTH];
   static char copy_tmp[PATH_MAX_LENGTH];
   static char other_tmp[PATH_MAX_LENGTH];
   static char rec[PATH_MAX_LENGTH];
   static char dir[PATH_MAX_LENGTH];
   static char msg[128];
   static unsigned char disk[BIG];
   int64_t now = (int64_t)time(NULL);
   unsigned pass, i;
   for (pass = 0; pass < 3; pass++)
   {
      bool kept = pass != 0;
      int claim = -1;
      clean();
      remove("other.srm.tmp");
      event_save_items_deinit();
      save_session_start = now;
      fill(disk, BIG, 31);
      if (pass != 1)
         put(SAVE, disk, BIG);
      if (     !save_backups_dir(dir, sizeof(dir), SAVE)
            || !path_mkdir(dir)
            || save_backups_name_copy(copy_tmp, sizeof(copy_tmp), dir, SAVE,
                  NULL, SAVE_BACKUP_CUT, &claim) != SAVE_BACKUP_MADE)
      {
         CHECK(0, "load_sweeps_temps: no copy name");
         return;
      }
      strlcat(copy_tmp, ".tmp", sizeof(copy_tmp));
      put(copy_tmp, disk, 16);
      save_backups_unclaim(claim);
      if (save_backups_name_copy(rec, sizeof(rec), dir, SAVE, NULL,
               SAVE_BACKUP_UNSAVED, &claim) != SAVE_BACKUP_MADE)
      {
         CHECK(0, "load_sweeps_temps: no recovery name");
         return;
      }
      put(rec, disk, 16);
      save_backups_unclaim(claim);
      if (save_backups_name_copy(other_tmp, sizeof(other_tmp), dir,
               "other.srm", NULL, SAVE_BACKUP_CUT, &claim) != SAVE_BACKUP_MADE)
      {
         CHECK(0, "load_sweeps_temps: no other copy name");
         return;
      }
      strlcat(other_tmp, ".tmp", sizeof(other_tmp));
      put(other_tmp, disk, 16);
      save_backups_unclaim(claim);
      /* As a crash between its sync and its rename leaves it */
      for (i = 0; i < ARRAY_SIZE(only); i++)
      {
         if (save_backups_name_copy(only_tmp[i], sizeof(only_tmp[i]), dir,
                  SAVE, NULL, only[i], &claim) != SAVE_BACKUP_MADE)
         {
            CHECK(0, "load_sweeps_temps: no only copy's name");
            return;
         }
         strlcat(only_tmp[i], ".tmp", sizeof(only_tmp[i]));
         put(only_tmp[i], disk, 16);
         save_backups_unclaim(claim);
         CHECK(path_set_mtime(only_tmp[i], now - 60),
               "load_sweeps_temps: cannot age an only copy's temp");
      }
      put(CLOSE_TEMP, disk, 16);
      put(WORKER_TEMP, disk, 16);
      put("other.srm.tmp", disk, 16);
      put(SAVE ".atm", disk, 16);
      CHECK(     path_set_mtime(rec, now - 60)
            && path_set_mtime(other_tmp, now - 60)
            && path_set_mtime(SAVE ".atm", now - 60),
            "load_sweeps_temps: cannot age the recovery file");
      if (pass != 2)
         CHECK(     path_set_mtime(CLOSE_TEMP, now - 60)
               && path_set_mtime(WORKER_TEMP, now - 60)
               && path_set_mtime(copy_tmp, now - 60)
               && path_set_mtime("other.srm.tmp", now - 60),
               "load_sweeps_temps: cannot age the temps");
      path_init_savefile_new();
      path_init_savefile_rtc(SAVE);
      event_load_save_files(false);
      CHECK(path_is_valid(CLOSE_TEMP) == kept,
            kept ? "load_sweeps_temps: <save>.tmp swept"
                 : "load_sweeps_temps: <save>.tmp left");
      CHECK(path_is_valid(WORKER_TEMP) == kept,
            kept ? "load_sweeps_temps: <save>.auto.tmp swept"
                 : "load_sweeps_temps: <save>.auto.tmp left");
      CHECK(path_is_valid(copy_tmp) == kept,
            kept ? "load_sweeps_temps: a copy's temp swept"
                 : "load_sweeps_temps: a copy's temp left");
      CHECK(path_is_valid("other.srm.tmp"),
            "load_sweeps_temps: another file's temp swept");
      CHECK(path_is_valid(SAVE ".atm"),
            "load_sweeps_temps: a short name's \".atm\" swept");
      CHECK(path_is_valid(rec), "load_sweeps_temps: a recovery file swept");
      CHECK(path_is_valid(other_tmp),
            "load_sweeps_temps: another file's copy temp swept");
      for (i = 0; i < ARRAY_SIZE(only); i++)
      {
         snprintf(msg, sizeof(msg),
               "load_sweeps_temps: the %s copy's temp swept",
               save_backups_reason_name(only[i]));
         CHECK(path_is_valid(only_tmp[i]), msg);
      }
      if (!pass)
      {
         put(CLOSE_TEMP, disk, 16);
         CHECK(path_set_mtime(CLOSE_TEMP, now - 60),
               "load_sweeps_temps: cannot age the temp");
         event_load_save_files(false);
         CHECK(path_is_valid(CLOSE_TEMP),
               "load_sweeps_temps: swept at a later load");
      }
      path_deinit_savefile();
      event_save_items_deinit();
   }
   remove("other.srm.tmp");
   remove(SAVE ".atm");
   clean();
}

/* As does the temporary of a save whose name has no room for
 * ".auto.tmp" */
static void lane_load_sweeps_long_temp(void)
{
   static unsigned char disk[BIG];
   int64_t now = (int64_t)time(NULL);

   if (!long_save(LONG_SAVE_LEN))
      return;
   clean();
   save_session_start = now;
   fill(disk, BIG, 31);
   put(save_name, disk, BIG);
   put(worker_temp, disk, 16);
   CHECK(path_set_mtime(worker_temp, now - 60),
         "load_sweeps_long_temp: cannot age the temp");
   path_init_savefile_new();
   path_init_savefile_rtc(save_name);
   event_load_save_files(false);
   CHECK(!path_is_valid(worker_temp), "load_sweeps_long_temp: left");
   CHECK(holds(save_name, disk, BIG), "load_sweeps_long_temp: the save");
   path_deinit_savefile();
   clean();
   long_save(0);
}

/* A cut copy name may be another file's: the content load sweeps the
 * save's own temp, and no copy temp under such a name, here another
 * save's while that save is missing. */
static void lane_load_sweeps_cut_names(void)
{
   static char a[256];
   static char b[256];
   static char a_tmp[PATH_MAX_LENGTH];
   static char b_tmp[PATH_MAX_LENGTH];
   static char dir[PATH_MAX_LENGTH];
   static unsigned char disk[BIG];
   int64_t now = (int64_t)time(NULL);
   int claim   = -1;
   size_t n;
   clean();
   event_save_items_deinit();
   save_session_start = now;
   for (n = 0; n < 150; n++)
      a[n] = b[n] = 'g';
   strlcpy(a + n, " (Rev 1).srm", sizeof(a) - n);
   strlcpy(b + n, " (Rev 2).srm", sizeof(b) - n);
   strlcpy(a_tmp, a, sizeof(a_tmp));
   strlcat(a_tmp, ".tmp", sizeof(a_tmp));
   fill(disk, BIG, 31);
   put(a, disk, BIG);
   put(a_tmp, disk, 16);
   if (     !save_backups_dir(dir, sizeof(dir), b)
         || !path_mkdir(dir)
         || save_backups_name_copy(b_tmp, sizeof(b_tmp), dir, b, NULL,
               SAVE_BACKUP_CUT, &claim) != SAVE_BACKUP_MADE)
   {
      CHECK(0, "load_sweeps_cut_names: no copy name");
      remove(a);
      remove(a_tmp);
      return;
   }
   strlcat(b_tmp, ".tmp", sizeof(b_tmp));
   put(b_tmp, disk, 16);
   save_backups_unclaim(claim);
   CHECK(!strstr(path_basename(b_tmp), "Rev"),
         "load_sweeps_cut_names: the copy's name is not cut");
   CHECK(     path_set_mtime(a_tmp, now - 60)
         && path_set_mtime(b_tmp, now - 60),
         "load_sweeps_cut_names: cannot age the temps");
   path_init_savefile_new();
   path_init_savefile_rtc(a);
   event_load_save_files(false);
   CHECK(!path_is_valid(a_tmp),
         "load_sweeps_cut_names: the save's temp left");
   CHECK(path_is_valid(b_tmp),
         "load_sweeps_cut_names: another save's copy temp swept");
   path_deinit_savefile();
   event_save_items_deinit();
   remove(a);
   remove(a_tmp);
   clean();
}

/* Recovery file @seq of game.srm in cfg/recovery, its name in @s */
static void rec_plant(char *s, size_t len, unsigned seq)
{
   snprintf(s, len, "cfg/recovery/game - 2026-11-03 10-00-%02u - %04u-kqmz"
         " - as_core - unsaved.srm", seq, seq);
   put(s, "t", 1);
}

/* As rec_plant(), a file @f made this session */
static void rec_made(struct save_file *f, char *s, size_t len, unsigned seq)
{
   rec_plant(s, len, seq);
   save_file_session_add(f, s);
}

/* A save file for @path, its recovery folder empty, no file newer
 * than the save */
static struct save_file *rec_begin(const char *path)
{
   static unsigned char disk[BIG];
   int64_t mtime = 0;
   clean();
   path_mkdir("cfg/recovery");
   fill(disk, BIG, 40);
   put(SAVE, disk, BIG);
   if (path_get_mtime(SAVE, &mtime))
      path_set_mtime(SAVE, mtime + 1000);
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   return save_file_at(path);
}

/* Keep Newest 1, then Thin Over Time, on a recovery write: the files
 * lent, held, set aside and last kept in stay; older ones go. */
static void lane_recovery_retention_live(void)
{
   static unsigned char image[BIG];
   static char names[6][PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   struct save_file *f;
   unsigned mode, k;
   for (mode = 0; mode < 2; mode++)
   {
      f = rec_begin(SAVE);
      for (k = 0; k < 6; k++)
         rec_made(f, names[k], sizeof(names[k]), k + 1);
      retro_atomic_store_release_int(&f->lent[0],
            save_file_lent_key(names[1]));
      retro_atomic_store_release_int(&f->held_name,
            save_file_held_name(names[2]));
      retro_atomic_store_release_int(&f->aside_name,
            save_file_held_name(names[3]));
      retro_atomic_store_release_int(&f->rec_name,
            save_file_held_name(names[4]));
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
      fill(image, BIG, 41);
      CHECK(save_file_recover_own(f, rec, sizeof(rec), SAVE, image, BIG,
            false, true), "recovery_retention_live: none made");
      for (k = 1; k < 5; k++)
         CHECK(path_is_valid(names[k]),
               "recovery_retention_live: a live file pruned");
      CHECK(!path_is_valid(names[0]),
            "recovery_retention_live: an older file kept");
      /* Thin Over Time: the newest in the week holds it */
      CHECK(path_is_valid(names[5]) == (mode == 1),
            "recovery_retention_live: the newest planted file");
      retro_atomic_store_release_int(&f->lent[0], 0);
      path_deinit_savefile();
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* While another maker of a recovery file is counted nothing is
 * pruned; then the next file made catches up. */
static void lane_recovery_retention_making(void)
{
   static unsigned char image[BIG];
   char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH], rec[PATH_MAX_LENGTH];
   struct save_file *f = rec_begin(SAVE);
   rec_made(f, a, sizeof(a), 1);
   rec_made(f, b, sizeof(b), 2);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   retro_atomic_store_release_int(&f->rec_making, 1);
   fill(image, BIG, 42);
   CHECK(save_file_recover_own(f, rec, sizeof(rec), SAVE, image, BIG,
         false, true), "recovery_retention_making: none made");
   CHECK(path_is_valid(a) && path_is_valid(b),
         "recovery_retention_making: pruned while another made one");
   CHECK(retro_atomic_load_acquire_int(&f->rec_making) == 1,
         "recovery_retention_making: the count moved");
   retro_atomic_store_release_int(&f->rec_making, 0);
   fill(image, BIG, 43);
   CHECK(save_file_recover_own(f, rec, sizeof(rec), SAVE, image, BIG,
         false, true), "recovery_retention_making: none made after");
   CHECK(!path_is_valid(a) && !path_is_valid(b),
         "recovery_retention_making: not pruned after");
   path_deinit_savefile();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* The file a load announces is the guard, and stays: under Keep
 * Newest 1 and in a newer file's bucket under Thin Over Time. Here it
 * is also the newest a write may reuse: save_backups_test.c pins the
 * guard alone. */
static void lane_recovery_retention_guard(void)
{
   static unsigned char image[BIG];
   char g[PATH_MAX_LENGTH], x[PATH_MAX_LENGTH], y[PATH_MAX_LENGTH];
   char found[PATH_MAX_LENGTH], rec[PATH_MAX_LENGTH];
   int64_t t = 0;
   struct save_file *f;
   unsigned mode;
   for (mode = 0; mode < 2; mode++)
   {
      f = rec_begin(SAVE);
      CHECK(path_get_mtime(SAVE, &t), "recovery_retention_guard: no mtime");
      rec_made(f, y, sizeof(y), 1);
      rec_made(f, g, sizeof(g), 2);
      CHECK(path_set_mtime(g, t + 100),
            "recovery_retention_guard: cannot date the file");
      rec_made(f, x, sizeof(x), 3);
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
      fill(image, BIG, 44);
      CHECK(save_file_recover_own(f, rec, sizeof(rec), SAVE, image, BIG,
            false, true), "recovery_retention_guard: none made");
      CHECK(path_is_valid(g) && !path_is_valid(y),
            "recovery_retention_guard: the announced file pruned");
      /* Thin Over Time: the newest in the week holds it */
      CHECK(path_is_valid(x) == (mode == 1),
            "recovery_retention_guard: the newest planted file");
      CHECK(   save_backups_find_mine(found, sizeof(found), SAVE, t,
                  save_file_not_lent, f)
            && string_is_equal(path_basename(found), path_basename(g))
            && save_backups_find_mine(found, sizeof(found), SAVE, t,
                  save_file_prunable, f)
            && string_is_equal(path_basename(found), path_basename(g)),
            "recovery_retention_guard: not the announced file");
      path_deinit_savefile();
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* Two saves of one name share the recovery folder: a write of one
 * prunes nothing there, the other's newest included. */
static void lane_retention_recovery_shared_name(void)
{
   static unsigned char image[BIG];
   static char names[3][PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   unsigned k;
   struct save_file *f = rec_begin("blk/a/game.srm");
   CHECK(save_file_at("blk/b/game.srm")
         && (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_NAME_SHARED),
         "retention_recovery_shared_name: not shared");
   for (k = 0; k < 3; k++)
      rec_made(f, names[k], sizeof(names[k]), k + 1);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   fill(image, BIG, 45);
   CHECK(save_file_recover_own(f, rec, sizeof(rec), "blk/a/game.srm", image,
         BIG, false, true), "retention_recovery_shared_name: none made");
   for (k = 0; k < 3; k++)
      CHECK(path_is_valid(names[k]),
            "retention_recovery_shared_name: a file pruned");
   path_deinit_savefile();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* An aside made through save_file_hold_aside() prunes as one maker:
 * under Keep Newest 1 an older file goes, the aside stays. */
static void lane_recovery_retention_aside(void)
{
   static unsigned char image[BIG];
   char older[PATH_MAX_LENGTH];
   struct dir_listing *list;
   struct save_file *f = rec_begin(SAVE);
   rec_made(f, older, sizeof(older), 1);
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   fill(image, BIG, 46);
   CHECK(save_file_hold_aside(f, SAVE, image, BIG, false),
         "recovery_retention_aside: no aside");
   CHECK(!path_is_valid(older),
         "recovery_retention_aside: the older file kept");
   list = dir_paths_new("cfg/recovery", NULL, false, true, false, false);
   CHECK(   list && list->size == 1
         && holds(list->entries[0].name, image, BIG)
         &&    save_file_held_name(list->entries[0].name)
            == retro_atomic_load_acquire_int(&f->aside_name),
         "recovery_retention_aside: the aside not kept");
   if (list)
      dir_listing_free(list);
   CHECK(retro_atomic_load_acquire_int(&f->rec_making) == 0,
         "recovery_retention_aside: still counted");
   path_deinit_savefile();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* Recovery files of another save of the name, this core's or
 * another's, never opened this session, stay: under Keep Newest 1 and
 * under Thin Over Time with a maximum age. */
static void lane_recovery_retention_other_saves(void)
{
   static unsigned char image[BIG];
   static char names[4][PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   struct save_file *f;
   unsigned mode, k;
   for (mode = 0; mode < 2; mode++)
   {
      f = rec_begin("blk/a/game.srm");
      for (k = 0; k < 4; k++)
      {
         snprintf(names[k], sizeof(names[k]), "cfg/recovery/game - 2026-11-03"
               " 10-00-%02u - %04u-kqmz - %s - unsaved.srm", k + 1, k + 1,
               (k & 1) ? "bs_core" : "as_core");
         put(names[k], "t", 1);
      }
      save_backups_set_retention(mode ? SAVE_BACKUPS_RETAIN_THIN
            : SAVE_BACKUPS_RETAIN_NEWEST, 1, mode);
      fill(image, BIG, 47);
      CHECK(save_file_recover_own(f, rec, sizeof(rec), "blk/a/game.srm",
            image, BIG, false, true),
            "recovery_retention_other_saves: none made");
      for (k = 0; k < 4; k++)
         CHECK(path_is_valid(names[k]),
               "recovery_retention_other_saves: another save's file pruned");
      path_deinit_savefile();
   }
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* Recovery files this save made in an earlier session stay */
static void lane_recovery_retention_earlier_session(void)
{
   static unsigned char image[BIG];
   static char names[2][PATH_MAX_LENGTH];
   char rec[PATH_MAX_LENGTH];
   struct save_file *f = rec_begin(SAVE);
   unsigned k;
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   for (k = 0; k < 2; k++)
   {
      fill(image, BIG, 48 + k);
      CHECK(save_file_recover_own(f, names[k], sizeof(names[k]), SAVE,
            image, BIG, false, true),
            "recovery_retention_earlier_session: none made");
   }
   path_deinit_savefile();
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
   f = save_file_at(SAVE);
   fill(image, BIG, 50);
   CHECK(save_file_recover_own(f, rec, sizeof(rec), SAVE, image, BIG, false,
         true), "recovery_retention_earlier_session: none made after");
   for (k = 0; k < 2; k++)
      CHECK(path_is_valid(names[k]),
            "recovery_retention_earlier_session: an earlier file pruned");
   path_deinit_savefile();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* This session's own older files are pruned, through each kind of
 * maker, and their names forgotten; a lent file's too once dropped. */
static void lane_recovery_retention_this_session(void)
{
   static unsigned char image[BIG];
   static char names[3][PATH_MAX_LENGTH];
   struct dir_listing *list;
   struct save_file *f = rec_begin(SAVE);
   unsigned k;
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, 1, 0);
   for (k = 0; k < 3; k++)
   {
      fill(image, BIG, 51 + k);
      CHECK(save_file_recover_own(f, names[k], sizeof(names[k]), SAVE,
            image, BIG, false, true),
            "recovery_retention_this_session: none made");
   }
   /* The second was the file last kept in while the third was made */
   CHECK(   !path_is_valid(names[0]) && path_is_valid(names[1])
         && path_is_valid(names[2]),
         "recovery_retention_this_session: not the oldest pruned");
   CHECK(   !save_file_of_session(f, names[0])
         && save_file_of_session(f, names[2]),
         "recovery_retention_this_session: names not kept as made");
   path_deinit_savefile();
   f = rec_begin(SAVE);
   for (k = 0; k < 3; k++)
   {
      fill(image, BIG, 54 + k);
      CHECK(save_file_hold_aside(f, SAVE, image, BIG, false),
            "recovery_retention_this_session: no aside");
   }
   list = dir_paths_new("cfg/recovery", NULL, false, true, false, false);
   fill(image, BIG, 54);
   CHECK(list && list->size == 2,
         "recovery_retention_this_session: the oldest aside kept");
   for (k = 0; list && k < list->size; k++)
      CHECK(!holds(list->entries[k].name, image, BIG),
            "recovery_retention_this_session: the oldest aside kept");
   if (list)
      dir_listing_free(list);
#ifdef HAVE_THREADS
   {
      char gone[PATH_MAX_LENGTH];
      char *lent;
      retro_atomic_fetch_or_int(&f->owed, 1 << SAVE_BACKUP_MID_SAVE);
      lent = autosave_lend(f, SAVE, image, BIG, false);
      CHECK(lent && save_file_of_session(f, lent),
            "recovery_retention_this_session: a lent file not kept as made");
      gone[0] = '\0';
      if (lent)
         strlcpy(gone, lent, sizeof(gone));
      autosave_lent_drop(f, &lent);
      CHECK(!save_file_of_session(f, gone),
            "recovery_retention_this_session: a dropped file kept as made");
   }
#endif
   path_deinit_savefile();
   save_backups_set_retention(SAVE_BACKUPS_RETAIN_NEWEST, SAVE_BACKUPS_KEEP, 0);
   clean();
}

/* Two recovery files whose first keys collide: only the one made is
 * kept as made, and the other is never prunable. */
static void lane_recovery_session_hash_collision(void)
{
   const char *a       = "cfg/recovery/Game - x0a.srm";
   const char *b       = "cfg/recovery/Game - x1@.srm";
   struct save_file *f = rec_begin(SAVE);
   CHECK(save_file_lent_key(a) == save_file_lent_key(b),
         "recovery_session_hash_collision: the pair no longer collides");
   save_file_session_add(f, a);
   CHECK(save_file_of_session(f, a),
         "recovery_session_hash_collision: a not kept as made");
   CHECK(!save_file_of_session(f, b),
         "recovery_session_hash_collision: another file kept as made");
   CHECK(!save_file_prunable(b, f),
         "recovery_session_hash_collision: another file prunable");
   save_file_session_drop(f, a);
   CHECK(!save_file_of_session(f, a),
         "recovery_session_hash_collision: a dropped file kept as made");
   path_deinit_savefile();
   clean();
}

/* A state a cloud sync fetched is one more state file change for the
 * menu's slots, and one the state limit's check tells apart. */
static void lane_state_fetched(void)
{
   unsigned fetches = content_state_fetches();
   state_changes    = 0;
   content_state_fetched();
   CHECK(state_changes == 1, "state_fetched: the slots were not told");
   CHECK(content_state_fetches() == fetches + 1,
         "state_fetched: not counted");
}

/* A session's consoles 0 and 1, BIG bytes of save RAM each */
#define SAVE_P2 "game (P2).srm"
static unsigned char session_ram[2][BIG];

static void session_begin(void)
{
   clean();
   remove(SAVE_P2);
   fill(session_ram[0], BIG, 51);
   fill(session_ram[1], BIG, 52);
   core_data     = session_ram[0];
   core_size     = BIG;
   console1_data = session_ram[1];
   path_init_savefile_new();
   path_init_savefile_rtc(SAVE);
}

static void session_end(void)
{
   path_deinit_savefile();
   CHECK(!content_savefile_is_live(SAVE_P2) && !runloop_st.savefile_consoles,
         "session: a console's saves outlived the list");
   console1_data = NULL;
   remove(SAVE_P2);
   clean();
}

/* Each console writes and loads its own file */
static void lane_session_saves(void)
{
   static unsigned char disk[BIG], ram[BIG];
   size_t i;
   unsigned lifetime;
   unsigned plain = 0;

   session_begin();
   CHECK(!runloop_st.savefile_consoles,
         "session: one console's types read as a session's");
   lifetime = content_savefile_lifetime();
   path_init_savefile_rtc_console(1, SAVE_P2);
   CHECK(content_savefile_lifetime() != lifetime,
         "session: a sync's move cannot tell that its files came up");
   CHECK(runloop_st.savefile_consoles, "session: its types read as plain");
   CHECK(   content_savefile_is_live("GAME (P2).SRM")
         && content_savefile_is_live("game (P2).rtc")
         && content_savefile_is_live(SAVE),
         "session: a console's saves are not live");
   for (i = 0; i < task_save_files->size; i++)
      if (task_save_files->elems[i].attr.i == RETRO_MEMORY_SAVE_RAM)
      {
         plain++;
         CHECK(!strcmp(task_save_files->elems[i].data, SAVE),
               "session: a plain type is console 1's");
      }
   CHECK(plain == 1, "session: a plain type is not console 0's alone");
   event_save_files(true, 0, true, true, NULL, NULL);
   CHECK(holds(SAVE, session_ram[0], BIG) && holds(SAVE_P2, session_ram[1], BIG),
         "session: each console did not write its own save RAM");

   memcpy(ram, session_ram[0], BIG);
   fill(disk, BIG, 53);
   put(SAVE_P2, disk, BIG);
   CHECK(event_load_save_files_console(1, false)
         && !memcmp(session_ram[1], disk, BIG)
         && !memcmp(session_ram[0], ram, BIG),
         "session: console 1's load touched console 0");
   memset(session_ram[1], 0, BIG);
   CHECK(event_load_save_files(false)
         && !memcmp(session_ram[1], disk, BIG)
         && !memcmp(session_ram[0], ram, BIG),
         "session: a load of every file mixed the consoles up");
   session_end();
}

/* Console 1 comes up while the saves are held: its save loads once
 * nothing holds them, and the shorter one that came meanwhile is not laid
 * over the older. */
static void lane_session_console_held(void)
{
   static unsigned char disk[BIG], want[BIG];

   session_begin();
   memcpy(want, session_ram[1], BIG);
   fill(disk, BIG, 65);
   put(SAVE_P2, disk, BIG);
   runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC
      | SAVE_LOAD_HOLD_PENDING;
   path_init_savefile_rtc_console(1, SAVE_P2);
   CHECK(!event_load_save_files_console(1, false)
         && !memcmp(session_ram[1], want, BIG),
         "session_console_held: its save loaded while held");
   fill(disk, BIG, 66);
   put(SAVE_P2, disk, BIG / 2);
   memcpy(want, disk, BIG / 2);
   runloop_st.save_load_hold = 0;
   CHECK(event_load_save_files(false)
         && !memcmp(session_ram[1], want, BIG),
         "session_console_held: not the save alone once nothing held it");
   session_end();
}

/* Console 1 unloads first: console 0's close leaves its file alone */
static void lane_session_console_gone(void)
{
   static unsigned char left[BIG], disk[BIG], ram[BIG];

   session_begin();
   path_init_savefile_rtc_console(1, SAVE_P2);
   event_save_files(true, 0, true, true, NULL, NULL);
   memcpy(left, session_ram[1], BIG);
   console1_data = NULL;
   fill(session_ram[0], BIG, 54);
   fill(session_ram[1], BIG, 55);
   event_save_files(true, 0, true, true, NULL, NULL);
   CHECK(holds(SAVE, session_ram[0], BIG) && holds(SAVE_P2, left, BIG),
         "session_console_gone: its file was written");
   CHECK(!event_load_save_files_console(1, false),
         "session_console_gone: its file was loaded");
   memcpy(ram, session_ram[1], BIG);
   fill(disk, BIG, 53);
   put(SAVE, disk, BIG);
   put(SAVE_P2, disk, BIG);
   CHECK(event_load_save_files(false)
         && !memcmp(session_ram[0], disk, BIG)
         && !memcmp(session_ram[1], ram, BIG),
         "session_console_gone: a load of every file is not console 0's");
#ifdef HAVE_THREADS
   CHECK(autosave_apply(0, 1), "session_console_gone: no autosave");
   CHECK(autosave_state.list[0] && !autosave_state.list[2],
         "session_console_gone: it has an autosave");
   stop_listed();
#endif
   session_end();
}

/* Console 1 joins once console 0's saves have loaded, and its file is
 * kept as console 0's: an earlier run's temp swept, unsaved progress told,
 * a save not loaded, one another program wrote over and the one a state
 * load rolls back each copied first. */
static void lane_session_console_files(void)
{
   static unsigned char disk[BIG], other[BIG], before[2][BIG];
   static char p2[PATH_MAX_LENGTH];
   char newest[PATH_MAX_LENGTH];
   int64_t mtime     = 0;
   const char *tmp   = SAVE_P2 ".tmp";
   unsigned i, pass;

   for (pass = 0; pass < 2; pass++)
   {
      bool noload = pass != 0;
      session_begin();
      save_session_start = (int64_t)time(NULL);
      event_load_save_files(noload);
      fill(disk, BIG, 56);
      fill(other, BIG, 61);
      put(SAVE_P2, disk, BIG);
      put(tmp, disk, 16);
      CHECK(save_backups_recover(p2, sizeof(p2), SAVE_P2, other, BIG, false),
            "session_files: no recovery file made");
      CHECK(path_get_mtime(SAVE_P2, &mtime)
            && path_set_mtime(SAVE_P2, mtime - 60)
            && path_set_mtime(tmp, mtime - 60),
            "session_files: cannot age the save");
      path_init_savefile_rtc_console(1, SAVE_P2);
      CHECK(event_load_save_files_console(1, noload) == !noload,
            "session_files: loaded and said not, or not loaded");
      CHECK(noload || !memcmp(session_ram[1], disk, BIG),
            "session_files: console 1's save not loaded");
      CHECK(!exists(tmp), "session_files: the old temp is left");
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER_IN) == 1 && notice_num == 1,
            "session_files: unsaved progress not told with its folder");
      for (i = 0; i < task_save_files->size; i++)
         CHECK(save_file_get(i), "session_files: a slot with no state");

      if (noload)
         event_save_files(true, 0, true, true, NULL, NULL);
      CHECK(copies("backups", SAVE_BACKUP_NOT_LOADED, newest, sizeof(newest))
            == (noload ? 1 : 0)
            && (!noload || holds(newest, disk, BIG)),
            "session_files: the save not loaded was not copied");

      fill(other, BIG, 57);
      put_elsewhere(SAVE_P2, other, BIG, 5);
      fill(session_ram[1], BIG, 58);
      event_save_files(true, 0, true, true, NULL, NULL);
      CHECK(copies("backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
               sizeof(newest)) == 1 && holds(newest, other, BIG),
            "session_files: another program's save was not copied");
      CHECK(     notices(MSG_SAVE_CHANGED_ELSEWHERE_IN) == 1
              && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
            "session_files: its copy is said to be in Save Backups");

      for (i = 0; i < 2; i++)
         memcpy(before[i], session_ram[i], BIG);
      event_flush_save_files(true, 0, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      fill(session_ram[0], BIG, 59);
      fill(session_ram[1], BIG, 60);
      event_save_files(true, 0, true, true, NULL, NULL);
      CHECK(copies("backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2,
            "session_files: a state load's copy is not every console's");
      CHECK(holds(SAVE, session_ram[0], BIG)
            && holds(SAVE_P2, session_ram[1], BIG),
            "session_files: not written after the copies");
      for (i = 0; i < 2; i++)
      {
         struct dir_listing *list = dir_paths_new("backups", NULL, false, true,
               false, false);
         bool found = false;
         size_t j;
         for (j = 0; list && j < list->size; j++)
            found = found || (
                     strstr(list->entries[j].name, "before-state-load")
                  && save_backups_copy_of(path_basename(list->entries[j].name),
                     i ? SAVE_P2 : SAVE)
                  && holds(list->entries[j].name, before[i], BIG));
         dir_listing_free(list);
         CHECK(found, i ? "session_files: no copy of console 1's save"
               : "session_files: no copy of console 0's save");
      }
      remove(tmp);
      session_end();
   }
}

/* Save Backups lists console 0's files: when neither save can be written,
 * console 1's notice names the folder its recovery file is in. */
static void lane_session_write_fails(void)
{
   static unsigned char disk[BIG];

   session_begin();
   fill(disk, BIG, 62);
   put(SAVE, disk, BIG);
   put(SAVE_P2, disk, BIG);
   event_load_save_files(false);
   path_init_savefile_rtc_console(1, SAVE_P2);
   event_load_save_files_console(1, false);
   fill(session_ram[0], BIG, 63);
   fill(session_ram[1], BIG, 64);
   /* Console 1's has a folder in its place */
   remove(SAVE_P2);
   path_mkdir(SAVE_P2);
   use_test_vfs(true);
   set_vfs(4096, false);
   event_flush_save_files(true, 0, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   set_vfs(0, false);
   use_test_vfs(false);
   CHECK(copies("backups", SAVE_BACKUP_UNSAVED, NULL, 0) == 2,
         "session_write_fails: not a recovery file each");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && notices(MSG_STATE_WRITE_RECOVERED) == 1
         && notice_num == 2 && !notice_dir_wrong,
         "session_write_fails: console 1's is said to be in Save Backups");
   path_rmdir(SAVE_P2);
   session_end();
}

/* The search for a missing save goes by console 0's name: console 1's
 * file of that name, its game's in another folder, is not one of them. */
static void lane_session_find_files(void)
{
   struct save_find_name name;
   struct save_find_input in;
   size_t i;

   session_begin();
   path_mkdir("blk");
   path_init_savefile_rtc_console(1, "blk/" SAVE);
   memset(&name, 0, sizeof(name));
   memset(&in, 0, sizeof(in));
   name.stem    = (char*)"game";
   in.names     = &name;
   in.num_names = 1;
   CHECK(event_save_find_files(&in) && in.num_files == 1
         && !strcmp(in.files[0].path, SAVE),
         "session_find: not console 0's save alone");
   for (i = 0; i < in.num_files; i++)
   {
      free(in.files[i].path);
      free(in.files[i].record);
      free(in.files[i].suffix);
   }
   free(in.files);
   session_end();
}

#ifdef HAVE_THREADS
/* Every worker has copied, written what settled, and asked again */
static void session_autosaved(void)
{
   unsigned i, n;
   for (n = 0; n < 2; n++)
   {
      autosave_lock();
      autosave_unlock();
      autosave_check();
      for (i = 0; i < autosave_state.num; i++)
         if ((slots[0] = autosave_state.list[i]))
            wait_requested();
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   }
   slots[0] = NULL;
}

/* Console 1 comes up while autosave runs over console 0 alone */
static void lane_session_console_late(void)
{
   session_begin();
   CHECK(autosave_apply(0, 1), "session_console_late: no autosave");
   session_autosaved();
   session_ram[0][0] ^= 1;
   session_autosaved();
   CHECK(holds(SAVE, session_ram[0], BIG) && !exists(SAVE_P2),
         "session_console_late: not console 0's autosave alone");

   path_init_savefile_rtc_console(1, SAVE_P2);
   session_autosaved();
   /* as core_session_poll() once every console is up */
   joining_all = true;
   CHECK(autosave_apply(0, 1), "session_console_late: autosave ended");
   session_autosaved();
   joining_all = false;
   session_ram[0][1] ^= 1;
   session_ram[1][1] ^= 1;
   session_autosaved();
   CHECK(holds(SAVE, session_ram[0], BIG) && holds(SAVE_P2, session_ram[1], BIG),
         "session_console_late: not autosaved to its own file");
   stop_listed();
   session_end();
}

/* @path's worker waits for a copy, so it isn't renaming over the save:
 * on Windows a save open for reading refuses the rename, and the clock
 * the retry needs stands still here. */
static bool session_worker_waits(const char *path)
{
   unsigned i;
   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *h = autosave_state.list[i];
      if (h && string_is_equal(h->path, path))
         return retro_atomic_load_acquire_int(&h->snapshot_requested) != 0;
   }
   return true;
}

/* The same while console 0's worker rests, so autosave starts again
 * only after that rest: what console 1's game saves in it reaches its
 * file once it is over (pass 0); unchanged blank save RAM makes no
 * file (pass 1). */
static void lane_session_console_rest(void)
{
   unsigned c, n;
   for (c = 0; c < 2; c++)
   {
      session_begin();
      if (c)
         memset(session_ram[1], 0, BIG);
      else
         put(SAVE_P2, session_ram[1], BIG);
      CHECK(autosave_apply(0, 1), "session_console_rest: no autosave");
      slots[0] = autosave_state.list[0];
      wait_requested();
      autosave_check();
      slots[0] = NULL;

      path_init_savefile_rtc_console(1, SAVE_P2);
      joining_all = true;
      CHECK(autosave_apply(0, 1), "session_console_rest: autosave ended");
      if (!c)
         session_ram[1][1] ^= 1;
      /* Longer than the rest; with a change, until it is written */
      for (n = 0; n < (c ? 400 : 1500); n++)
      {
         if (     session_worker_waits(SAVE_P2)
               && holds(SAVE_P2, session_ram[1], BIG))
            break;
         runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
         autosave_check();
         retro_sleep(10);
      }
      if (c)
         CHECK(!exists(SAVE_P2),
               "session_console_rest: a file for blank save RAM");
      else
         CHECK(holds(SAVE_P2, session_ram[1], BIG),
               "session_console_rest: a save made in the rest not written");
      stop_listed();
      session_end();
   }
}
#endif

int main(int argc, char **argv)
{
#if defined(_WIN32) && !defined(_XBOX)
   if (deep_save_want("nr", 2) <= 2 + 2)
   {
      puts("FAIL autosave_io_test: run folder too long");
      return 1;
   }
#endif
   if (argc > 1)
      lane_only = argv[1];
#ifdef HAVE_THREADS
   if (!(vfs_lock = slock_new()) || !(log_lock = slock_new()))
      return 2;
#endif
   LANE(lane_load_sweeps_temps);
   LANE(lane_load_sweeps_long_temp);
   LANE(lane_load_sweeps_cut_names);
   LANE(lane_close_full_disk);
   LANE(lane_close_unchanged);
   LANE(lane_close_sync);
   LANE(lane_close_erased);
   LANE(lane_save_file_by_path);
   LANE(lane_save_file_case);
   LANE(lane_late_core);
   LANE(lane_unreadable_backed_up);
   LANE(lane_unreadable_save);
   LANE(lane_empty_file_at_load);
   LANE(lane_erased_reload);
   LANE(lane_blanked_backed_up);
   LANE(lane_owed_copy_fails);
   LANE(lane_held_flush_kept);
   LANE(lane_copy_fails_nowhere);
   LANE(lane_flush_then_unheld);
   LANE(lane_held_rewrite_fails);
   LANE(lane_explicit_held_worker);
   LANE(lane_explicit_held_said);
   LANE(lane_explicit_memory_said);
   LANE(lane_held_named_flush);
   LANE(lane_held_shrink);
   LANE(lane_ram_rtc_one_notice);
   LANE(lane_ram_rtc_two_saves);
   LANE(lane_savefile_slot_growth);
   LANE(lane_explicit_both_said);
   LANE(lane_write_failed_notice);
   LANE(lane_recovery_announced);
   LANE(lane_recovery_announced_after_write);
   LANE(lane_recovery_reused_announced);
   LANE(lane_recovery_elsewhere);
   LANE(lane_recovery_no_mtime);
   LANE(lane_recovery_retention_live);
   LANE(lane_recovery_retention_making);
   LANE(lane_recovery_retention_guard);
   LANE(lane_retention_recovery_shared_name);
   LANE(lane_recovery_retention_aside);
   LANE(lane_recovery_retention_other_saves);
   LANE(lane_recovery_retention_earlier_session);
   LANE(lane_recovery_retention_this_session);
   LANE(lane_recovery_session_hash_collision);
   LANE(lane_changed_no_mtime);
   LANE(lane_noload_save);
   LANE(lane_explicit_request);
   LANE(lane_cut_copy_old_core);
   LANE(lane_larger_save);
   LANE(lane_erase_copy_fails);
   LANE(lane_rewrite_after_failed_copy);
   LANE(lane_explicit_copy_fails);
   LANE(lane_backup_logged);
   LANE(lane_state_load_copy_sync);
   LANE(lane_state_load_keeps_first_sync);
   LANE(lane_flush_copy_fails_sync);
   LANE(lane_flush_write_fails_sync);
   LANE(lane_explicit_write_fails);
   LANE(lane_flush_same_image_sync);
   LANE(lane_changed_elsewhere_close);
   LANE(lane_changed_elsewhere_appeared);
   LANE(lane_changed_elsewhere_no_room_close);
   LANE(lane_place_notice_no_name);
   LANE(lane_changed_elsewhere_copy_fails);
   LANE(lane_flush_points_sync);
   LANE(lane_flush_landed_sync);
   LANE(lane_flush_points_sync_noworker);
   LANE(lane_flush_in_place_noworker);
   LANE(lane_state_fetched);
   LANE(lane_session_saves);
   LANE(lane_session_console_held);
   LANE(lane_session_console_gone);
   LANE(lane_session_console_files);
   LANE(lane_session_write_fails);
   LANE(lane_session_find_files);
#ifdef HAVE_THREADS
   retro_atomic_int_init(&wait_entries, 0);
   retro_atomic_int_init(&wait_leaves, 0);
   if (!retro_eventcount_init(&wait_ec))
      return 2;
   LANE(lane_state_load_copy_worker);
   LANE(lane_changed_elsewhere_worker);
   LANE(lane_changed_elsewhere_no_room_worker);
   LANE(lane_changed_elsewhere_vanished_worker);
   LANE(lane_flush_with_snapshot);
   LANE(lane_flush_queue);
   LANE(lane_flush_queue_same);
   LANE(lane_flush_retire_guard);
   LANE(lane_flush_at_quit);
   LANE(lane_flush_size_changed);
   LANE(lane_flush_write_fails);
   LANE(lane_flush_landed_worker);
   LANE(lane_flush_copy_fails);
   LANE(lane_flush_unrecoverable);
   LANE(lane_flush_fails_at_quit);
   LANE(lane_flush_reap_no_log);
   LANE(lane_flush_zero_bytes);
   LANE(lane_flush_same_image);
   LANE(lane_flush_points_worker);
   LANE(lane_suspend_race);
   LANE(lane_resized_write_landed_over);
   LANE(lane_resized_paid_dropped);
   LANE(lane_flush_landed_resized);
   LANE(lane_long_name);
   LANE(lane_long_name_cut);
   LANE(lane_long_name_at_quit);
   LANE(lane_unwritable_folder);
   LANE(lane_in_place_save_files);
   LANE(lane_in_place_resized);
   LANE(lane_in_place_both_out);
   LANE(lane_in_place_write_fails);
   LANE(lane_in_place_failed_then);
   LANE(lane_flush_points_queue);
   LANE(lane_main_write_pays_waiting);
   LANE(lane_main_write_pays_landed);
   LANE(lane_main_write_landed_own);
   LANE(lane_main_write_outside_landed);
   LANE(lane_main_write_pay_fails_landed);
   LANE(lane_main_write_pays_both);
   LANE(lane_owed_by_both);
   LANE(lane_cut_paid_once);
   LANE(lane_state_load_copy_once_compressed);
   LANE(lane_main_write_no_rest);
   LANE(lane_main_write_pays_failed);
   LANE(lane_main_write_unpaid_said);
   LANE(lane_main_write_paid_taken);
   LANE(lane_main_write_replaces_paid);
   LANE(lane_main_write_paid_out_fails);
   LANE(lane_main_write_paid_dropped);
   LANE(lane_main_write_copy_met);
   LANE(lane_autosave_cadence);
   LANE(lane_autosave_cadence_settle);
   LANE(lane_settle_then_flush);
   LANE(lane_state_load_copy_settle);
   LANE(lane_autosave_full_disk);
   LANE(lane_no_rewrite_at_launch);
   LANE(lane_interval_unwritten);
   LANE(lane_enable_unwritten);
   LANE(lane_pointer_requery);
   LANE(lane_resize_unwritten);
   LANE(lane_resize_extent);
   LANE(lane_resize_erased);
   LANE(lane_unsized_start);
   LANE(lane_retire_bounded);
   LANE(lane_no_join_running);
   LANE(lane_create_retry);
   LANE(lane_session_console_late);
   LANE(lane_session_console_rest);
   slock_free(vfs_lock);
   slock_free(log_lock);
#endif
   lane_now = "end";
   CHECK(!notice_dir_wrong, "a notice names a folder its file is not in");
   if (failures)
   {
      printf("autosave io: %d failure(s)\n", failures);
      return 1;
   }
   puts("autosave io tests passed");
   return 0;
}
