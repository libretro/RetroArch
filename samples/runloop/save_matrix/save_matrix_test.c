/* Run valid save scenarios against the shipping save implementation. */
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef HAVE_THREADS
#include <features/features_cpu.h>
static void *host_save_malloc(size_t size, const char *function, const char *arg);
static void *host_save_calloc(size_t count, size_t size, const char *function,
      const char *arg);
static void host_save_free(void *ptr);
static retro_time_t host_autosave_time(void);

#define malloc(size) host_save_malloc(size, __FUNCTION__, #size)
#define calloc(count, size) host_save_calloc(count, size, __FUNCTION__, #size)
#define free(ptr) host_save_free(ptr)
#define cpu_features_get_time_usec host_autosave_time
#define retro_eventcount_commit_wait_timeout host_autosave_wait
#define sthread_create host_autosave_create
#define sthread_join host_autosave_join
#endif
#include "../save_items/save_io_stubs.h"
#undef free
#undef calloc
#undef malloc
#undef cpu_features_get_time_usec
#undef sthread_join
#undef sthread_create
#undef retro_eventcount_commit_wait_timeout
#include "../../../save_items.c"
#include "save_matrix_disk.h"

#ifdef HAVE_THREADS
/* The synthetic core uses the real thread API. */
sthread_t *sthread_create(void (*thread_func)(void *), void *userdata);
void sthread_join(sthread_t *thread);
#endif

#define SAVE_MATRIX_HOST 1
#include "save_matrix_core.c"

#ifdef HAVE_THREADS
#define HOST_BUILD "threads"
#else
#define HOST_BUILD "nothreads"
#endif
#define HOST_CONTRACTS 128

#ifndef va_copy
# ifdef __va_copy
#  define va_copy(dst, src) __va_copy(dst, src)
# else
#  define va_copy(dst, src) ((dst) = (src))
# endif
#endif

enum host_stop
{
   HOST_CLOSE,
   HOST_KILL,
   HOST_SETTLED,
   HOST_RETRY,
   HOST_HELD,
   HOST_RESTART,
   HOST_PENDING,
   HOST_BEFORE_SAVE,
   HOST_ORPHAN,
   HOST_ESTABLISHED,
   HOST_FILLED
};

enum host_count
{
   HOST_UNDO,
   HOST_RECOVERY,
   HOST_NOTICES,
   HOST_ERRORS,
   HOST_COUNTS
};

enum host_location
{
   HOST_PATH,
   HOST_BACKUP,
   HOST_RECOVERED,
   HOST_SIBLING_RECOVERY
};

struct host_selector
{
   const char *path;
   enum host_location location;
   enum save_backup_reason reason;
};

struct host_image
{
   unsigned gen;
   unsigned sizes[SMC_SEGS];
   unsigned segments;
   enum host_stop stop;
   char path[256];
   char item[24];
};

struct host_absence
{
   unsigned frame;
   bool checked;
   char path[256];
};

struct host_registration
{
   unsigned frame;
   unsigned callback;
   bool accepted;
};

struct host_reload
{
   unsigned gen;
   char path[256];
   char item[24];
};

struct host_golden_entry
{
   int counts[HOST_COUNTS];
   char name[48];
   bool threads;
};

struct host_log_contract
{
   char markers[HOST_CONTRACTS][160];
   unsigned count, seen;
};

enum host_recovery_notice
{
   HOST_RECOVERED_NOTICE,
   HOST_LOST_NOTICE,
   HOST_NEWER_NOTICE,
   HOST_RECOVERY_NOTICES
};

static const char *const host_recovery_messages[] = {
   "Write recovered: %s",
   "Write failed: %s",
   "Newer recovery: %s"
};

struct host_recovery_diagnostics
{
   unsigned notices[HOST_RECOVERY_NOTICES];
   unsigned named, errors, mappings;
   char path[256];
   char mapping[768];
};

#ifdef HAVE_THREADS
/* Order within one start of the single named BUFFER fixture. */
enum host_start_alloc
{
   HOST_START_THREAD,
   HOST_START_LIST,
   HOST_START_WAITS,
   HOST_START_IMAGE,
   HOST_START_HANDLE,
   HOST_START_ALLOCS
};

static const char *const host_start_faults[] = {
   "worker-start", "worker-list", "worker-waits", "worker-image",
   "worker-handle", NULL
};
#endif

static struct
{
   const int *golden;
   const char *content_fixture;
   struct disk_entry *recovery_disk;
   int64_t recovery_mtime;
   struct host_image images[HOST_CONTRACTS];
   struct host_reload reloads[SMC_ITEMS];
   struct host_absence absent[HOST_CONTRACTS];
   struct host_registration expected[HOST_CONTRACTS];
   struct host_registration registered[HOST_CONTRACTS];
#ifdef HAVE_THREADS
   sthread_t *close_join;
   void *start_cleanup;
   uintptr_t prior_workers[SMC_ITEMS + 1];
   uintptr_t portmove_workers[2];
   uintptr_t portmove_threads[2];
   uintptr_t retired_writer;
   uintptr_t gen_worker_thread;
   retro_time_t fake_now;
   int64_t worker_mtime;
   uint64_t start_counter;
   unsigned num_prior_slots;
   unsigned worker_attempts, worker_failures, worker_warnings;
   unsigned retry_hits;
   unsigned gen_stuck_warnings, cap_warnings;
   unsigned gen_steps_checked;
   unsigned start_attempts[HOST_START_ALLOCS];
   enum host_start_alloc start_alloc, start_refused;
   char worker_path[256];
   char retired_path[256];
   bool fake_clock, burst_checked;
   bool worker_failed_checked, check_worker_mtime;
   bool worker_write_faulted, worker_recovered_checked;
   bool gen_skipped_checked, gen_stuck_checked, gen_published_checked;
   bool gen_init_checked, gen_final_checked;
   bool check_torn_after_join, torn_checked;
   bool start_watching, start_inactive_checked, start_reapplied;
#endif
   struct host_log_contract initial_log, restart_log;
   struct host_recovery_diagnostics recovery;
   int counts[HOST_COUNTS];
   unsigned got[HOST_COUNTS];
   unsigned num_images, num_absent, num_expected, num_registered, num_reloads;
   unsigned observed_registrations;
   unsigned unreadable_notices;
   unsigned frame;
   unsigned recovery_attempts, recovery_failures;
   unsigned recovery_names;
   unsigned undo_attempts, undo_failures, undo_last_save;
   unsigned undo_from_storage, undo_to_storage;
   const char *name;
   char content[256];
   char primary[256];
   char drain_temp[256];
   char unreadable_notice[128];
   char recovered_path[256];
   char finding[512];
   int wanted_faults;
   int wanted_final_faults;
   enum host_stop stop;
   bool autosave, stopped, shutdown, benign, retry_checked, audit_restart;
   bool before_save, before_save_checked, final_checked, restarting;
   bool recovery_reloaded, recovery_retried;
   bool undo_filled, undo_released, undo_published, undo_retried;
   bool portmove_init_checked, portmove_save_checked;
   bool portmove_worker_checked, portmove_final_checked;
} run;

static const char *const host_stops[] = {
   "close", "kill", "settled", "retry", "held", "restart", "pending",
   "before-save", "orphan", "established", "filled", NULL
};
static const char *const host_counts[] = { "undo", "rec", "notices", "errs" };
static unsigned host_errors, host_notices;
static bool verbose;

#ifdef HAVE_THREADS
static const char host_worker_warning[] = "Autosave worker start failed";

bool retro_eventcount_commit_wait_timeout(retro_eventcount_t *ec,
      int key, int64_t timeout_us);

static retro_time_t host_autosave_time(void)
{
   retro_time_t now;
   bool fake;
   disk_lock();
   fake = run.fake_clock;
   now  = run.fake_now;
   disk_unlock();
   return fake ? now : cpu_features_get_time_usec();
}

bool host_autosave_wait(retro_eventcount_t *ec, int key, int64_t timeout_us)
{
   bool fake;
   disk_lock();
   fake = run.fake_clock;
   /* The failed attempt has returned; its next snapshot is not requested. */
   if (disk_armed == DISK_GATE_RETRY && disk_fault_retry_pending
         && sthread_get_current_thread_id() == disk_fault_writer)
   {
      disk_fault_retry_pending = false;
      disk_gate_at(DISK_GATE_RETRY, disk_fault_path);
   }
   disk_unlock();
   if (fake)
   {
      retro_eventcount_cancel_wait(ec);
      return false;
   }
   return retro_eventcount_commit_wait_timeout(ec, key, timeout_us);
}

static bool host_decode_gen(const unsigned char *buf, size_t len, uint32_t *gen)
{
   uint32_t id;
   return smc_decode(buf, len, &id, gen);
}
#endif

static void host_fail(const char *fmt, ...)
{
   va_list args;
   if (run.finding[0])
      return;
   va_start(args, fmt);
   vsnprintf(run.finding, sizeof(run.finding), fmt, args);
   va_end(args);
}

#ifdef HAVE_THREADS
static bool host_start_arrays(void)
{
   return run.start_alloc == HOST_START_LIST || run.start_alloc == HOST_START_WAITS;
}

static bool host_start_watching(void)
{
   return sthread_get_current_thread_id() == disk_main
      && run.start_watching && !run.stopped && !run.finding[0];
}

static bool host_start_refuse(enum host_start_alloc site)
{
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   const struct smc_item *item = smc_by_reg(0);
   unsigned expected = site <= run.start_alloc && !run.start_attempts[site] ? 1 : 2;

   run.start_attempts[site]++;
   if (!set || set->num_items != 1 || strcmp(set->items[0].path, run.worker_path)
         || !item || item->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
   {
      host_fail("%s: allocation outside single BUFFER start for %s",
            host_start_faults[site], run.worker_path);
      return false;
   }
   if (item->gen != expected)
      host_fail("%s: allocation at generation %u, expected %u",
            host_start_faults[site], (unsigned)item->gen, expected);
   else if (expected == 2 && host_start_arrays() && !run.start_reapplied)
      host_fail("%s: allocation before explicit autosave reapply", host_start_faults[site]);
   if (site != run.start_alloc || run.start_refused)
      return false;
   run.start_refused = site;
   run.start_counter = item->counter;
   return true;
}

/* Match the function and allocation expression, independent of byte size.
 * The same size is used for the image and several writer buffers. */
static void *host_save_malloc(size_t size, const char *function, const char *arg)
{
   if (!strcmp(function, "save_item_image") && !strcmp(arg, "*len ? *len : 1")
         && host_start_watching())
   {
      void *ptr;
      if (host_start_refuse(HOST_START_IMAGE))
         return NULL;
      ptr = malloc(size);
      if (run.start_alloc == HOST_START_HANDLE && !run.start_refused)
         run.start_cleanup = ptr;
      return ptr;
   }
   if (!strcmp(function, "autosave_new_writer") && !strcmp(arg, "sizeof(*handle)")
         && host_start_watching() && host_start_refuse(HOST_START_HANDLE))
      return NULL;
   return malloc(size);
}

static void *host_save_calloc(size_t count, size_t size, const char *function,
      const char *arg)
{
   if (!strcmp(function, "autosave_start") && host_start_watching())
   {
      if (!strcmp(arg, "sizeof(*autosave_state.list)"))
      {
         void *ptr;
         if (host_start_refuse(HOST_START_LIST))
            return NULL;
         ptr = calloc(count, size);
         if (run.start_alloc == HOST_START_WAITS && !run.start_refused)
            run.start_cleanup = ptr;
         return ptr;
      }
      if (!strcmp(arg, "sizeof(*waits)") && host_start_refuse(HOST_START_WAITS))
         return NULL;
   }
   return calloc(count, size);
}

static void host_save_free(void *ptr)
{
   if (ptr && sthread_get_current_thread_id() == disk_main && ptr == run.start_cleanup)
      run.start_cleanup = NULL;
   free(ptr);
}

sthread_t *host_autosave_create(void (*thread_func)(void *), void *userdata)
{
   const autosave_t *writer = (const autosave_t*)userdata;
   if (run.worker_path[0] && thread_func == autosave_thread
         && !strcmp(writer->path, run.worker_path))
   {
      const struct smc_item *item = smc_by_reg(writer->item);
      unsigned attempt = ++run.worker_attempts;
      unsigned generation = item ? (unsigned)item->gen : 0;
      if (run.start_alloc)
      {
         if (run.start_refused && generation != 2)
            host_fail("worker-start: thread creation at generation %u, expected 2",
                  generation);
      }
      else if (generation != attempt)
         host_fail("worker-start: attempt %u at generation %u, expected %u",
               attempt, generation, attempt);
      if (!run.start_alloc && attempt == 1)
      {
         run.worker_failures++;
         return NULL;
      }
   }
   return sthread_create(thread_func, userdata);
}
#endif

static void host_log(const char *fmt, va_list args)
{
   if (verbose)
      vfprintf(stderr, fmt, args);
}

static void host_check_log(const char *fmt, va_list args)
{
   struct host_log_contract *log = run.restarting
      ? &run.restart_log : &run.initial_log;
   if (log->count && (!run.stopped || run.restarting))
   {
      unsigned i;
      char line[sizeof(log->markers[0]) + 1];
      va_list copy;
      int len;
      va_copy(copy, args);
      len = vsnprintf(line, sizeof(line), fmt, copy);
      va_end(copy);
      if (len <= 0 || (size_t)len >= sizeof(line) || line[len - 1] != '\n')
         return;
      line[len - 1] = '\0';
      for (i = 0; i < log->count; i++)
         if (!strcmp(log->markers[i], line))
         {
            if (i != log->seen)
               host_fail("%s log out of order: %s (next expected: %s)",
                     run.restarting ? "restart" : "initial", line,
                     log->seen < log->count ? log->markers[log->seen] : "none");
            else
               log->seen++;
            break;
         }
   }
}

static void save_io_log(char level, const char *fmt, va_list args)
{
   static const char named[] = "[SRAM] Unsaved progress: \"%s\"\n";
   static const char mapping[] = "[SRAM] %s (\"%s\" -> \"%s\")\n";
#ifdef HAVE_THREADS
   if (level == 'W')
   {
      if (run.worker_path[0] && !strcmp(fmt, "[SRAM] %s\n"))
      {
         va_list copy;
         va_copy(copy, args);
         if (!strcmp(va_arg(copy, const char *), host_worker_warning))
         {
            disk_lock();
            run.worker_warnings++;
            disk_unlock();
         }
         va_end(copy);
      }
      else if (strstr(fmt, "it did not change while the bytes did"))
      {
         disk_lock();
         run.gen_stuck_warnings++;
         disk_unlock();
      }
      else if (strstr(fmt, "while the game was still saving it"))
      {
         disk_lock();
         run.cap_warnings++;
         disk_unlock();
      }
   }
#endif
   if (level == 'E')
   {
      if (run.recovery_attempts)
      {
         char line[64];
         va_list copy;
         va_copy(copy, args);
         vsnprintf(line, sizeof(line), fmt, copy);
         va_end(copy);
         if (!strcmp(line, "[SRAM] Save stream failed.\n"))
            run.recovery.errors++;
      }
      disk_lock();
      host_errors++;
      disk_unlock();
   }
   if (run.recovery_attempts && level == 'W' && !strcmp(fmt, named))
   {
      va_list copy;
      char line[sizeof(run.recovery.path) + sizeof(named)];
      size_t prefix = sizeof("[SRAM] Unsaved progress: \"") - 1;
      int len;
      va_copy(copy, args);
      len = vsnprintf(line, sizeof(line), fmt, copy);
      va_end(copy);
      disk_lock();
      run.recovery.named++;
      run.recovery_names++;
      run.recovery.path[0] = '\0';
      if (len >= (int)prefix + 2 && (size_t)len < sizeof(line)
            && (size_t)len - prefix - 2 < sizeof(run.recovery.path))
      {
         line[len - 2] = '\0';
         disk_normalize(run.recovery.path, line + prefix);
      }
      disk_unlock();
   }
   else if (run.recovery_attempts && level == 'W' && !strcmp(fmt, mapping))
   {
      static const char recovered[] = "[SRAM] Write recovered: ";
      static const char newer[] = "[SRAM] Newer recovery: ";
      va_list copy;
      char line[sizeof(run.recovery.mapping)];
      int len;
      va_copy(copy, args);
      len = vsnprintf(line, sizeof(line), fmt, copy);
      va_end(copy);
      if (len >= 0 && (!strncmp(line, recovered, sizeof(recovered) - 1)
            || !strncmp(line, newer, sizeof(newer) - 1)))
      {
         disk_lock();
         run.recovery.mappings++;
         run.recovery.mapping[0] = '\0';
         if ((size_t)len < sizeof(line))
            disk_normalize(run.recovery.mapping, line);
         disk_unlock();
      }
   }
   if (run.wanted_final_faults >= 0
#ifdef HAVE_THREADS
         && sthread_get_current_thread_id() == disk_main
#endif
      )
      host_check_log(fmt, args);
   host_log(fmt, args);
}

static void RETRO_CALLCONV host_core_log(enum retro_log_level level,
      const char *fmt, ...)
{
   va_list args;
   (void)level;
   va_start(args, fmt);
   host_check_log(fmt, args);
   host_log(fmt, args);
   va_end(args);
}

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
#ifdef HAVE_THREADS
   if (run.worker_path[0] && msg == MSG_AUTOSAVE_FAILED)
      return host_worker_warning;
#endif
   if (run.recovery_attempts)
      switch (msg)
      {
         case MSG_SAVE_WRITE_RECOVERED:
            return host_recovery_messages[HOST_RECOVERED_NOTICE];
         case MSG_SAVE_WRITE_FAILED:
            return host_recovery_messages[HOST_LOST_NOTICE];
         case MSG_SAVE_RECOVERY_NEWER:
            return host_recovery_messages[HOST_NEWER_NOTICE];
         case MSG_FAILED_TO_SAVE_SRAM:
            return "Save stream failed";
         default:
            break;
      }
   return msg == MSG_SAVE_FILE_UNREADABLE ? "%s" : "%s %s";
}

void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio,
      unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   disk_lock();
   host_notices++;
   if (run.recovery_attempts && disk_recovery.primary[0])
   {
      unsigned i;
      char expected[256];
      for (i = 0; i < HOST_RECOVERY_NOTICES; i++)
      {
         int size = snprintf(expected, sizeof(expected), host_recovery_messages[i],
               path_basename(disk_recovery.primary));
         if (size >= 0 && (size_t)size == len && len < sizeof(expected)
               && !memcmp(msg, expected, len))
            run.recovery.notices[i]++;
      }
   }
   if (run.unreadable_notice[0] && strlen(run.unreadable_notice) == len
         && !memcmp(msg, run.unreadable_notice, len))
      run.unreadable_notices++;
   disk_unlock();
   if (verbose)
      fprintf(stderr, "%.*s\n", (int)len, msg);
}

void runloop_save_items_notice(const char *name)
{
   disk_lock();
   host_notices++;
   disk_unlock();
   if (verbose)
      fprintf(stderr, "save interface: %s\n", name ? name : "refused");
}

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   info->data = retro_get_memory_data(info->id);
   info->size = retro_get_memory_size(info->id);
   return true;
}

size_t content_write_target(char *s, size_t len, const char *path)
{
   size_t size = strlcpy(s, path, len);
   return size < len ? size : 0;
}

static bool smc_host_write(const char *path, const void *buf, size_t len)
{
   return filestream_write_file(path, buf, len);
}

static bool smc_host_read(const char *path, void **buf, size_t *len)
{
   int64_t size;
   if (!filestream_read_file(path, buf, &size))
      return false;
   *len = (size_t)size;
   return true;
}

static bool smc_host_has_temp(const char *path)
{
   char temp[SMC_PATH + 16];
   snprintf(temp, sizeof(temp), "%s.tmp", path);
   if (path_is_valid(temp))
      return true;
   snprintf(temp, sizeof(temp), "%s.auto.tmp", path);
   return path_is_valid(temp);
}

static bool smc_host_writer_held(const char *path)
{
   char temp[SMC_PATH + sizeof(".auto.tmp")];
   bool held;
   snprintf(temp, sizeof(temp), "%s.auto.tmp", path);
   disk_lock();
   held = disk_armed == DISK_GATE_RENAME && disk_reached_id == disk_arm_id
      && !strcmp(disk_hold_path, temp);
   disk_unlock();
   return held;
}

static bool smc_host_binding_kept(const char *path)
{
   const struct save_item_file *item = save_item_files.files;
   return save_item_files.num == 1 && item && item->taken_up && item->file
      && !strcmp(item->file->path, path);
}

static bool smc_host_slot_matches(unsigned slot, const char *path)
{
   const struct save_item_file *item;
   if (slot >= save_item_files.num)
   {
#ifdef HAVE_THREADS
      if (!*path && run.autosave && slot < run.num_prior_slots)
      {
         unsigned i;
         for (i = 0; i < autosave_state.num_retired; i++)
         {
            autosave_t *writer = autosave_state.retired[i];
            if ((uintptr_t)writer == run.prior_workers[slot])
            {
               if (!autosave_quitting(writer))
                  return false;
               if (!strcmp(run.retired_path, writer->path))
                  run.retired_writer = sthread_get_thread_id(writer->thread);
               return true;
            }
         }
         return false;
      }
#endif
      return !*path;
   }
   item = &save_item_files.files[slot];
   if (!*path)
      return !item->taken_up && !item->file;
   if (!item->taken_up || !item->file || strcmp(item->file->path, path))
      return false;
#ifdef HAVE_THREADS
   if (run.autosave)
      return slot < run.num_prior_slots && item->autosave
         && (uintptr_t)item->autosave == run.prior_workers[slot]
         && !strcmp(item->autosave->path, path)
         && !autosave_quitting(item->autosave) && !save_file_open(path);
#endif
   return true;
}

static bool host_register(const struct retro_save_interface *iface)
{
   unsigned i;
   struct save_items_paths paths;
   const char *left_out;
   if (!save_items_can_register())
      return false;
   save_items_check_caller("save_matrix", false);
   if (save_items_state_get_ptr()->unloading)
      return true;
   memset(&paths, 0, sizeof(paths));
   paths.core = "save_matrix";
   paths.content = run.content;
   paths.savefile = run.primary;
   paths.savefile_dir = "/s";
   paths.system_dir = "/sys";
   for (i = 0; i < ARRAY_SIZE(paths.legacy_live); i++)
   {
      retro_ctx_memory_info_t mem;
      mem.id = i;
      mem.data = NULL;
      mem.size = 0;
      paths.legacy_live[i] = core_get_memory(&mem) && mem.data && mem.size;
   }
   if (!save_items_register(iface, &paths))
   {
      if (save_items_take_refusal())
         runloop_save_items_notice(NULL);
      if (save_items_state_get_ptr()->dropped)
         event_save_items_registered();
      save_items_drop_previous();
      return false;
   }
   while ((left_out = save_items_take_left_out()))
      runloop_save_items_notice(left_out);
   event_save_items_registered();
   save_items_drop_previous();
   return true;
}

static bool host_environ(unsigned cmd, void *data)
{
   switch (cmd)
   {
      case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
         ((struct retro_log_callback*)data)->log = host_core_log;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
         *(const char**)data = "/s";
         return true;
      case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
         *(const char**)data = "/sys";
         return true;
      case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
         return true;
      case RETRO_ENVIRONMENT_SHUTDOWN:
         run.shutdown = true;
         return true;
      case RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE:
         return save_items_get_frontend_interface(data,
               RETRO_SAVE_INSTANCE_PRIMARY, RETRO_SAVE_COMPRESSION_OFF);
      case RETRO_ENVIRONMENT_SET_SAVE_INTERFACE:
      {
         unsigned index = run.num_registered++;
         bool accepted;
#ifdef HAVE_THREADS
         if (run.autosave)
         {
            unsigned i;
            run.num_prior_slots = save_item_files.num < ARRAY_SIZE(run.prior_workers)
               ? save_item_files.num : ARRAY_SIZE(run.prior_workers);
            for (i = 0; i < run.num_prior_slots; i++)
               run.prior_workers[i] = (uintptr_t)save_item_files.files[i].autosave;
         }
#endif
         if (index < HOST_CONTRACTS)
         {
            run.registered[index].frame = run.frame;
            run.registered[index].callback = smc.callback;
         }
         accepted = host_register(data);
         if (index < HOST_CONTRACTS)
            run.registered[index].accepted = accepted;
         return accepted;
      }
      default:
         return false;
   }
}

static bool host_load(const char *text)
{
   struct retro_game_info info;
   memset(&info, 0, sizeof(info));
   info.path = run.content;
   info.data = text;
   info.size = strlen(text);
   save_items_loading();
   path_init_savefile_new();
   path_init_savefile_rtc(run.primary);
   if (!retro_load_game(&info))
   {
      path_deinit_savefile();
      host_fail("core refused scenario");
      return false;
   }
   video_st.av_info.timing.fps = smc.fps ? smc.fps : 60;
   save_backups_set_roots("/s", NULL, "/c", "/sys", "/cfg", "/app",
         "save_matrix");
   event_load_save_files(false);
#ifdef HAVE_THREADS
   if (run.autosave)
   {
      bool should_start = !host_start_arrays();
      bool active;
      run.start_watching = run.start_alloc != HOST_START_THREAD;
      active = autosave_apply(RETRO_SAVE_COMPRESSION_OFF, 1);
      if (run.start_watching && !run.start_refused)
         host_fail("%s: missing allocation refusal",
               host_start_faults[run.start_alloc]);
      else if (run.start_watching && run.start_refused != run.start_alloc)
         host_fail("%s: wrong allocation refusal at %s",
               host_start_faults[run.start_alloc], host_start_faults[run.start_refused]);
      else if (run.start_watching && active != should_start)
         host_fail("%s: initial autosave_apply returned %s",
               host_start_faults[run.start_alloc], active ? "true" : "false");
   }
#endif
   return true;
}

static void host_content(const char *name)
{
   snprintf(run.content, sizeof(run.content), "/c/%s.smc", name);
   snprintf(run.primary, sizeof(run.primary), "/s/%s.srm", name);
}

/* CMD_EVENT_SAVE_FILES with SRAM on, no folder change, no compression. */
static bool host_save(bool sync)
{
   return event_save_files(true, RETRO_SAVE_COMPRESSION_OFF, sync, true,
         NULL, NULL);
}

#ifdef HAVE_THREADS
/* The caller holds the disk lock. */
static bool host_at_rename_gate(const char *path)
{
   return disk_armed == DISK_GATE_RENAME && disk_reached_id == disk_arm_id
      && !strcmp(disk_hold_path, path);
}

void host_autosave_join(sthread_t *thread)
{
   if (sthread_get_current_thread_id() == disk_main
         && thread && thread == run.close_join)
   {
      disk_lock();
      if (disk_drain_deadline
            && disk_drain_deadline <= cpu_features_get_time_usec())
         disk_drain_expired = true;
      if (!disk_drain_expired && (!host_at_rename_gate(run.drain_temp)
            || disk_gate_thread != sthread_get_thread_id(thread)))
         host_fail("close: retired writer was released before join at %s",
               run.drain_temp);
      disk_release_locked();
      disk_unlock();
      run.close_join = NULL;
   }
   sthread_join(thread);
}

static sthread_t *host_held_retired_thread(void)
{
   unsigned i;
   sthread_t *thread = NULL;
   disk_lock();
   if (host_at_rename_gate(run.drain_temp))
      for (i = 0; i < autosave_state.num_retired; i++)
      {
         autosave_t *writer = autosave_state.retired[i];
         if (writer->thread && autosave_quitting(writer)
               && sthread_get_thread_id(writer->thread) == disk_gate_thread)
         {
            thread = writer->thread;
            /* Bound close even if it waits before entering the join hook. */
            disk_drain_deadline = cpu_features_get_time_usec() + 2000000;
            scond_broadcast(disk_cond);
            break;
         }
      }
   disk_unlock();
   return thread;
}
#endif

static void host_close(bool save)
{
#ifdef HAVE_THREADS
   bool drain = save && run.shutdown && run.drain_temp[0];
   if (drain && !(run.close_join = host_held_retired_thread()))
      host_fail("close: no retired writer held at %s", run.drain_temp);
   if (!run.close_join)
      disk_release();
   autosave_deinit();
   if (run.check_torn_after_join && !run.restarting)
   {
      run.check_torn_after_join = false;
      if (save_item_files.num != 1
            || !save_file_holds_torn(save_item_files.files[0].file))
         host_fail("snapshot_cap: expected save_file_holds_torn after worker join");
      run.torn_checked = true;
   }
   if (drain)
   {
      disk_lock();
      if (disk_drain_expired)
         host_fail("close: timed out waiting for the join of the held retired writer at %s",
               run.drain_temp);
      disk_unlock();
   }
   if (run.close_join)
   {
      run.close_join = NULL;
      disk_release();
      host_fail("close: did not join the held retired writer at %s", run.drain_temp);
   }
#else
   disk_release();
#endif
   if (save)
      host_save(true);
   event_save_items_unloading(save, false);
   retro_unload_game();
   /* The workers have stopped; only the final writer may hit this fault. */
   if (save && run.wanted_final_faults >= 0 && disk_fault_hits)
      host_fail("before final save: %u matching VFS faults, expected none",
            disk_fault_hits);
   event_save_items_final(save, RETRO_SAVE_COMPRESSION_OFF, false);
   run.final_checked = save && run.wanted_final_faults >= 0;
   if (run.final_checked)
   {
      if (disk_fault_hits != (unsigned)run.wanted_final_faults)
         host_fail("final save: %u matching VFS faults, expected %d",
               disk_fault_hits, run.wanted_final_faults);
      run.audit_restart = true;
   }
   event_save_items_deinit();
   save_items_clear();
   path_deinit_savefile();
}

static size_t host_path(char *out, size_t size, const char *path)
{
   const char *name = strstr(path, "{row}");
   if (name)
      return snprintf(out, size, "%.*s%s%s", (int)(name - path), path,
            run.name, name + 5);
   return strlcpy(out, path, size);
}

static unsigned host_segments(unsigned *sizes, const char *text)
{
   unsigned n = 0;
   size_t total = 0;
   while (n < SMC_SEGS)
   {
      char *end;
      unsigned long size = strtoul(text, &end, 10);
      if (end == text || size > DISK_LIMIT - total)
         break;
      total += size;
      sizes[n++] = (unsigned)size;
      if (!*end)
         return total ? n : 0;
      if (*end != ',')
         break;
      text = end + 1;
   }
   return 0;
}

static unsigned char *host_stamp(const struct host_image *image, size_t *len)
{
   unsigned i;
   unsigned char *bytes;
   size_t offset = 0;
   *len = 0;
   for (i = 0; i < image->segments; i++)
      *len += image->sizes[i];
   if (!(bytes = malloc(*len)))
      return NULL;
   for (i = 0; i < image->segments; i++)
   {
      smc_stamp_seg(bytes + offset, image->sizes[i], smc_hash(image->item),
            i, image->gen);
      offset += image->sizes[i];
   }
   return bytes;
}

static bool host_temporary(const char *path)
{
   return string_ends_with(path, ".tmp");
}

static bool host_recovery(const char *path)
{
   struct save_backup_name backup;
   const char *name = path_basename(path);
   return !host_temporary(path)
      && ((save_backups_parse(name, &backup) && backup.reason == SAVE_BACKUP_UNSAVED)
            || string_starts_with_size(name, "RetroArch-recovery-", 19));
}

static bool host_undo(const char *path, enum save_backup_reason reason)
{
   struct save_backup_name backup;
   return strstr(path, "/backups/")
      && save_backups_parse(path_basename(path), &backup)
      && backup.reason != SAVE_BACKUP_UNSAVED
      && (reason == SAVE_BACKUP_REASON_LAST || backup.reason == reason);
}

static bool host_metadata(const char *path)
{
   return (strstr(path, "/backups/records/") && string_ends_with(path, ".json"))
      || !strcmp(path, "/cfg/" SAVE_BACKUPS_FOLDERS_FILE);
}

static bool host_select(const char *text, struct host_selector *selector)
{
   selector->path     = text;
   selector->location = HOST_PATH;
   selector->reason   = SAVE_BACKUP_REASON_LAST;
   if (!strncmp(text, "rec:", 4))
   {
      selector->path     += 4;
      selector->location  = HOST_RECOVERED;
   }
   else if (!strncmp(text, "rec-of:", 7))
   {
      selector->path     += 7;
      selector->location  = HOST_SIBLING_RECOVERY;
   }
   else if (!strncmp(text, "undo:", 5))
   {
      unsigned i;
      selector->path     += 5;
      selector->location  = HOST_BACKUP;
      if (*selector->path != '/')
         for (i = 0; i < SAVE_BACKUP_REASON_LAST; i++)
         {
            enum save_backup_reason reason = (enum save_backup_reason)i;
            const char *name = save_backups_reason_name(reason);
            size_t len = strlen(name);
            if (reason != SAVE_BACKUP_UNSAVED
                  && !strncmp(selector->path, name, len)
                  && selector->path[len] == ':')
            {
               selector->reason = reason;
               selector->path  += len + 1;
               break;
            }
         }
   }
   return *selector->path == '/';
}

static bool host_selected(const struct host_selector *selector,
      const char *path, const struct disk_entry *entry)
{
   if (!entry->path[0] || entry->directory)
      return false;
   if (selector->location == HOST_PATH)
      return !strcmp(entry->path, path);
   if (selector->location == HOST_SIBLING_RECOVERY)
   {
      static const char dir[] = SAVE_BACKUPS_DIR "/";
      static const char core[] = "save_matrix";
      struct save_backup_name backup;
      const char *name = path_basename(entry->path);
      size_t parent = path_basename(path) - path;
      return (size_t)(name - entry->path) == parent + sizeof(dir) - 1
         && !memcmp(entry->path, path, parent)
         && !memcmp(entry->path + parent, dir, sizeof(dir) - 1)
         && save_backups_parse(name, &backup)
         && backup.reason == SAVE_BACKUP_UNSAVED
         && backup.core_len == sizeof(core) - 1
         && !memcmp(name + backup.core_off, core, sizeof(core) - 1)
         && save_backups_copy_of(name, path);
   }
   if (strncmp(entry->path, path, strlen(path)) || host_metadata(entry->path))
      return false;
   return selector->location == HOST_BACKUP
         ? host_undo(entry->path, selector->reason) : host_recovery(entry->path);
}

static void host_check_absences(void)
{
   unsigned i;
   for (i = 0; i < run.num_absent; i++)
   {
      struct host_absence *absence = &run.absent[i];
      if (absence->frame == run.frame)
      {
         size_t j;
         char path[DISK_PATH];
         struct host_selector selector;
         host_select(absence->path, &selector);
         host_path(path, sizeof(path), selector.path);
         absence->checked = true;
         disk_lock();
         for (j = 0; j < DISK_FILES; j++)
            if (host_selected(&selector, path, &disk[j]))
            {
               host_fail("before frame %u: expected %s absent, found %s",
                     run.frame, absence->path, disk[j].path);
               break;
            }
         disk_unlock();
      }
   }
}

static void host_check_image(const struct host_image *image, bool *claimed,
      enum host_stop stop)
{
   struct disk_entry *actual = NULL;
   struct host_selector selector;
   char path[DISK_PATH];
   unsigned char *expected;
   size_t i, len;
   host_select(image->path, &selector);
   host_path(path, sizeof(path), selector.path);
   expected = host_stamp(image, &len);
   if (!expected)
   {
      host_fail("can't build expected image for %s", image->item);
      return;
   }
   for (i = 0; i < DISK_FILES; i++)
   {
      struct disk_entry *entry = &disk[i];
      if (claimed[i] || !host_selected(&selector, path, entry))
         continue;
      actual = entry;
      if (entry->size == len && !memcmp(entry->bytes, expected, len))
      {
         claimed[i] = true;
         free(expected);
         return;
      }
   }
   if (actual)
   {
      size_t diff = 0;
      uint32_t id, gen;
      while (diff < len && diff < actual->size
            && actual->bytes[diff] == expected[diff])
         diff++;
      if (smc_decode(actual->bytes, actual->size, &id, &gen))
         host_fail("%s item %s path %s: expected gen %u (%lu bytes), "
               "got gen %u (%lu bytes), first difference at %lu",
                host_stops[stop], image->item, actual->path, image->gen,
               (unsigned long)len, (unsigned)gen, (unsigned long)actual->size,
               (unsigned long)diff);
      else
         host_fail("%s item %s path %s: expected gen %u (%lu bytes), "
               "got %lu bytes, first difference at %lu",
                host_stops[stop], image->item, actual->path, image->gen,
               (unsigned long)len, (unsigned long)actual->size, (unsigned long)diff);
   }
   else
   {
      const char *reason = save_backups_reason_name(selector.reason);
      host_fail("%s item %s path %s%s%s: expected gen %u (%lu bytes), missing",
             host_stops[stop], image->item, path,
            *reason ? " reason " : "", reason, image->gen, (unsigned long)len);
   }
   free(expected);
}

/* The caller holds the disk lock for the whole observation. */
static void host_check_disk(enum host_stop stop)
{
   unsigned i, images = 0;
   enum host_stop contract = stop == HOST_RESTART ? run.stop : stop;
   bool claimed[DISK_FILES] = { false };
   if (stop == HOST_RETRY)
      run.retry_checked = true;
   run.got[HOST_UNDO] = 0;
   run.got[HOST_RECOVERY] = 0;
   if (run.content_fixture)
   {
      const struct disk_entry *content = disk_find(run.content);
      size_t len = strlen(run.content_fixture);
      if (!content || content->directory || content->size != len
            || memcmp(content->bytes, run.content_fixture, len))
         host_fail("%s: content fixture changed: %s", host_stops[stop], run.content);
   }
   for (i = 0; i < run.num_images; i++)
      if (run.images[i].stop == contract)
      {
         images++;
         host_check_image(&run.images[i], claimed, stop);
      }
   if (!images)
      host_fail("%s: no image contracts", host_stops[stop]);
   for (i = 0; i < DISK_FILES; i++)
   {
      const char *path = disk[i].path;
      if (!*path || disk[i].directory || host_metadata(path))
         continue;
      if (run.content_fixture && !strcmp(path, run.content))
         continue;
      if (host_undo(path, SAVE_BACKUP_REASON_LAST))
         run.got[HOST_UNDO]++;
      if (host_recovery(path))
         run.got[HOST_RECOVERY]++;
      if (!claimed[i])
         host_fail("%s: unexpected file %s (%lu bytes)", host_stops[stop],
               path, (unsigned long)disk[i].size);
   }
   if (run.wanted_faults >= 0)
   {
#ifdef HAVE_THREADS
      if (stop == HOST_RETRY && disk_fault_left)
      {
         if (disk_fault_hits != ++run.retry_hits
               || disk_fault_hits >= (unsigned)run.wanted_faults)
            host_fail("%s: %u matching VFS faults, expected retry hit %u of %d",
                  host_stops[stop], disk_fault_hits, run.retry_hits,
                  run.wanted_faults);
      }
      else
#endif
      if (disk_fault_hits != (unsigned)run.wanted_faults)
         host_fail("%s: %u matching VFS faults, expected %d", host_stops[stop],
               disk_fault_hits, run.wanted_faults);
   }
}

static void host_check_held_close(void)
{
   unsigned i;
   bool expect_held = false;
   bool named_gate  = false;
   disk_lock();
   for (i = 0; i < run.num_images; i++)
      if (run.images[i].stop == HOST_HELD)
      {
         char path[sizeof(run.images[0].path)];
         host_path(path, sizeof(path), run.images[i].path);
         expect_held = true;
         if (!strcmp(path, disk_hold_path))
            named_gate = true;
      }
   if (expect_held || run.drain_temp[0])
   {
      if (!run.shutdown || !named_gate || disk_armed != DISK_GATE_RENAME
            || disk_reached_id != disk_arm_id)
         host_fail("shutdown did not reach the expected held rename: %s",
               disk_hold_path);
      else
      {
         host_check_disk(HOST_HELD);
         run.audit_restart = true;
      }
   }
   disk_unlock();
}

static void host_check_pending(const struct host_image *image)
{
   char path[sizeof(image->path)];
   size_t len      = 0;
   const void *buf = NULL;
   size_t expected_len;
   unsigned char *expected;
   host_path(path, sizeof(path), image->path);
#ifdef HAVE_THREADS
   if (run.autosave && image->stop == HOST_PENDING)
   {
      char temp[sizeof(path) + sizeof(".auto.tmp")];
      autosave_t *writer = save_file_writer(path);
      snprintf(temp, sizeof(temp), "%s.auto.tmp", path);
      /* The cut owns disk_mutex; the held rename pins the worker's image. */
      if (writer && host_at_rename_gate(temp))
         buf = autosave_final_newest(writer, &len);
   }
   else
#endif
   {
      const struct save_item_orphan *orphan = save_item_waiting(path);
      if (orphan)
      {
         buf = orphan->data;
         len = orphan->len;
      }
#ifdef HAVE_THREADS
      if (image->stop == HOST_ORPHAN && run.autosave && orphan)
      {
         char temp[sizeof(path) + sizeof(".auto.tmp")];
         autosave_t *writer = save_file_writer(path);
         snprintf(temp, sizeof(temp), "%s.auto.tmp", path);
         if (!writer || !writer->thread || !autosave_quitting(writer)
               || len <= writer->final_cap || !host_at_rename_gate(temp)
               || sthread_get_thread_id(writer->thread) != disk_gate_thread)
            host_fail("orphan at %s is not behind the held retired writer "
                  "with too little final room", path);
      }
#endif
   }
   expected = host_stamp(image, &expected_len);
   if (!expected || !buf || len != expected_len || memcmp(buf, expected, len))
      host_fail("%s item %s at %s: missing or wrong generation %u",
            host_stops[image->stop], image->item, path, image->gen);
   free(expected);
}

static void host_observe(enum host_stop stop)
{
   unsigned i;
   run.stop = stop;
   run.stopped = true;
   run.observed_registrations = run.num_registered;
   if (run.before_save && !run.before_save_checked)
      host_fail("missing the Save Files command at the held checkpoint");
   disk_lock();
   /* Teardown must not finish a killed process's writes before restart. */
   disk_frozen = stop == HOST_KILL;
   host_check_disk(stop);
   for (i = 0; i < run.num_images; i++)
      if (run.images[i].stop == HOST_PENDING || run.images[i].stop == HOST_ORPHAN)
      {
         if (stop == HOST_KILL)
            host_check_pending(&run.images[i]);
         else
            host_fail("pending image requires a kill cut");
      }
   if (run.unreadable_notice[0] && run.unreadable_notices != 1)
      host_fail("%s: expected one unreadable notice for %s, got %u",
            host_stops[stop], run.unreadable_notice, run.unreadable_notices);
   run.got[HOST_NOTICES] = host_notices;
   run.got[HOST_ERRORS] = host_errors;
   disk_unlock();
}

static void smc_host_kill(void)
{
   if (!run.stopped)
      host_observe(HOST_KILL);
}

#ifdef HAVE_THREADS
static void host_check_start_alloc(bool published, bool inactive)
{
   const struct smc_item *item = smc_by_reg(0);
   const struct save_item_file *file = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   bool arrays = host_start_arrays();
   bool active = published || !arrays;
   unsigned threads = published ? 1 : 0;
   unsigned generation = published || inactive ? 2 : 1;
   unsigned site;
   if (!item || item->gen != generation || !file)
      host_fail("worker-start: expected sole item at generation %u", generation);
   else if (run.start_refused != run.start_alloc || run.start_cleanup)
      host_fail("%s: missing refusal or unfreed predecessor allocation",
            host_start_faults[run.start_alloc]);
   else if (run.worker_attempts != threads)
      host_fail("worker-start: %u thread creations, expected %u",
            run.worker_attempts, threads);
   else if (run.start_reapplied != (arrays && published))
      host_fail("worker-start: unexpected explicit autosave reapply state");
   else if (autosave_state.interval != (active ? 1U : 0U)
         || !!autosave_state.list != active || !!autosave_state.waits != active
         || (active && (!task_save_files || autosave_state.num != task_save_files->size))
         || (!active && autosave_state.num)
         || autosave_state.restart)
      host_fail("worker-start: incorrect autosave start state");
   else if (file->start_failed != (!arrays && !published)
         || file->start_told != !arrays
         || (!arrays && file->start_generation != run.start_counter)
         || (item->counter == run.start_counter) != (generation == 1))
      host_fail("worker-start: incorrect named-item failure latch");

   for (site = HOST_START_LIST; site < HOST_START_ALLOCS; site++)
   {
      unsigned attempts = (site <= run.start_alloc ? 1 : 0)
         + (published && (arrays || site >= HOST_START_IMAGE) ? 1 : 0);
      if (run.start_attempts[site] != attempts)
         host_fail("%s: %u allocation attempts, expected %u",
               host_start_faults[site], run.start_attempts[site], attempts);
   }
}

static void host_check_worker_start(bool published)
{
   unsigned attempts = published ? 2 : 1;
   unsigned warnings = host_start_arrays() ? 0 : 1;
   autosave_t *writer = save_item_files.num == 1
      ? save_item_files.files[0].autosave : NULL;
   if (run.start_alloc)
      host_check_start_alloc(published, false);
   disk_lock();
   if (!run.worker_path[0] || (!run.start_alloc && run.worker_failures != 1))
      host_fail("worker-start: injected %u failures for %s, expected one",
            run.worker_failures, run.worker_path);
   else if (!run.start_alloc && run.worker_attempts != attempts)
      host_fail("worker-start: %u attempts for %s, expected %u",
            run.worker_attempts, run.worker_path, attempts);
   else if (run.worker_warnings != warnings)
      host_fail("worker-start: %u autosave failure warnings, expected %u",
            run.worker_warnings, warnings);
   else if (!published)
   {
      if (save_item_files.num != 1 || writer || autosave_state.num_retired
            || disk_mtime != run.worker_mtime)
         host_fail("worker-start: writer or disk change after failed start");
      host_check_disk(HOST_RETRY);
      run.worker_failed_checked = true;
   }
   else
   {
      const struct disk_entry *entry = disk_find(run.worker_path);
      /* The rename is already visible, and the periodic writer is still held. */
      if (!run.worker_failed_checked || !writer || !writer->thread
            || !entry || disk_armed != DISK_GATE_RENAMED
            || disk_reached_id != disk_arm_id
            || entry->rename_thread != disk_gate_thread
            || disk_gate_thread != sthread_get_thread_id(writer->thread))
         host_fail("worker-start: no live periodic publication for %s",
               run.worker_path);
      run.worker_mtime = disk_mtime;
      run.audit_restart = true;
   }
   disk_unlock();
   if (published && !run.finding[0])
      host_observe(HOST_SETTLED);
}

static void host_check_worker_inactive(void)
{
   if (!host_start_arrays() || !run.worker_failed_checked)
   {
      host_fail("worker-start: unexpected inactive checkpoint");
      return;
   }
   host_check_start_alloc(false, true);
   disk_lock();
   if (save_item_files.num != 1 || save_item_files.files[0].autosave
         || autosave_state.num_retired || disk_mtime != run.worker_mtime)
      host_fail("worker-start: writer or disk change before explicit reapply");
   host_check_disk(HOST_RETRY);
   disk_unlock();
   run.start_inactive_checked = true;
}
#endif

static void host_wait_held(bool pump)
{
   unsigned arm;
#ifndef HAVE_THREADS
   (void)pump;
#endif
   disk_lock();
   arm = disk_arm_id;
#ifdef HAVE_THREADS
   {
      retro_time_t deadline = cpu_features_get_time_usec()
         + (pump ? 12000000 : 2000000);
      while (disk_armed && disk_arm_id == arm && disk_reached_id != arm)
      {
         retro_time_t remaining = deadline - cpu_features_get_time_usec();
         if (remaining <= 0)
            break;
         scond_wait_timeout(disk_cond, disk_mutex,
               pump && remaining > 10000 ? 10000 : remaining);
         if (pump && disk_reached_id != arm)
         {
            /* Answer ordinary snapshot requests with the core image fixed. */
            disk_unlock();
            autosave_check();
            ran(smc.fps);
            disk_lock();
         }
      }
   }
#endif
   if (!disk_armed || disk_arm_id != arm || disk_reached_id != arm)
      host_fail("missing gate at frame %u: %s (%u VFS faults)",
            run.frame, disk_hold_path, disk_fault_hits);
   else if (disk_armed == DISK_GATE_RETRY)
      host_check_disk(HOST_RETRY);
   disk_unlock();
}

#ifdef HAVE_THREADS
static bool host_wait_worker_idle(autosave_t *h, retro_time_t timeout_us)
{
   retro_time_t deadline = cpu_features_get_time_usec() + timeout_us;
   while (autosave_writing(h))
   {
      retro_time_t remaining = deadline - cpu_features_get_time_usec();
      if (remaining <= 0)
         return false;
      disk_lock();
      scond_wait_timeout(disk_cond, disk_mutex,
            remaining > 10000 ? 10000 : remaining);
      disk_unlock();
   }
   return true;
}

static void host_check_worker_recovered(void)
{
   autosave_t *writer = save_item_files.num == 1
      ? save_item_files.files[0].autosave : NULL;
   unsigned i;
   disk_lock();
   if (!run.worker_write_faulted || run.wanted_faults <= 0
         || !writer || !writer->thread)
      host_fail("worker-write: missing worker or fault setup");
   else
   {
      const struct disk_entry *entry = disk_find(writer->path);
      uintptr_t tid = sthread_get_thread_id(writer->thread);
      if (!entry || disk_armed != DISK_GATE_RENAMED
            || disk_reached_id != disk_arm_id
            || disk_fault_writer == disk_main
            || disk_fault_writer != tid
            || entry->rename_thread != disk_gate_thread
            || disk_gate_thread != tid)
         host_fail("worker-write: recovery did not publish on the same worker for %s",
               writer->path);
      else if (disk_fault_left || disk_fault_hits != (unsigned)run.wanted_faults
            || disk_fault_gen_num != (unsigned)run.wanted_faults
            || run.retry_hits != (unsigned)(run.wanted_faults - 1))
         host_fail("worker-write: left=%u hits=%u gens=%u retry_hits=%u, expected %d",
               disk_fault_left, disk_fault_hits, disk_fault_gen_num,
               run.retry_hits, run.wanted_faults);
      else
         for (i = 0; i < (unsigned)run.wanted_faults; i++)
            if (disk_fault_gens[i] != i + 2)
            {
               host_fail("worker-write: denied attempt %u had gen %u, expected %u",
                     i + 1, (unsigned)disk_fault_gens[i], i + 2);
               break;
            }
      run.worker_mtime = disk_mtime;
      run.check_worker_mtime = true;
      run.worker_recovered_checked = true;
      run.audit_restart = true;
   }
   disk_unlock();
   if (!run.finding[0])
      host_observe(HOST_SETTLED);
}

static void host_check_generation_skipped(void)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   const struct smc_item *it = smc_by_reg(0);
   unsigned gen_calls, i;
   if (!r || !h || !it || it->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB)
   {
      host_fail("generation_skipped: requires one live BLOB worker");
      return;
   }
   if (!host_wait_worker_idle(h, 2000000))
   {
      host_fail("generation_skipped: worker did not request a snapshot");
      return;
   }
   gen_calls = smc.cb_calls[SMC_CB_GENERATION];
   for (i = 0; i < 5; i++)
   {
      autosave_check();
      ran(smc.fps);
   }
   if (!retro_atomic_load_acquire_int(&h->snapshot_requested))
      host_fail("generation_skipped: worker snapshot consumed despite constant generation");
   else if (smc.cb_calls[SMC_CB_GENERATION] < gen_calls + 5)
      host_fail("generation_skipped: get_generation called %u times, expected at least 5",
            smc.cb_calls[SMC_CB_GENERATION] - gen_calls);
   else if (it->blob_saves != 1)
      host_fail("generation_skipped: %u blob_saves, expected 1", it->blob_saves);
   else if (r->generation_stuck || !h->has_generation)
      host_fail("generation_skipped: generation already marked stuck");
   else if (run.gen_stuck_warnings)
      host_fail("generation_skipped: unexpected stuck-generation warning (%u)",
            run.gen_stuck_warnings);
   else
   {
      disk_lock();
      host_check_disk(HOST_ESTABLISHED);
      disk_unlock();
      run.gen_skipped_checked = true;
   }
}

static void host_check_generation_stuck(void)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   const struct smc_item *it = smc_by_reg(0);
   if (!run.gen_skipped_checked || !r || !h || !it)
   {
      host_fail("generation_stuck: missing generation_skipped checkpoint");
      return;
   }
   host_save(false);
   host_save(false);
   if (event_save_files_held() || event_save_files_in_memory())
   {
      host_fail("generation_stuck: explicit save_files held=%d in_memory=%d",
            event_save_files_held(), event_save_files_in_memory());
      return;
   }
   if (!host_wait_worker_idle(h, 2000000))
   {
      host_fail("generation_stuck: worker did not settle after explicit save");
      return;
   }
   if (!r->generation_stuck || h->has_generation)
      host_fail("generation_stuck: stuck=%d has_generation=%d, expected 1 and 0",
            r->generation_stuck, h->has_generation);
   else if (run.gen_stuck_warnings != 1)
      host_fail("generation_stuck: %u stuck-generation warnings, expected 1",
            run.gen_stuck_warnings);
   else if (it->blob_saves < 2)
      host_fail("generation_stuck: %u blob_saves, expected at least 2",
            it->blob_saves);
   else
   {
      disk_lock();
      host_check_disk(HOST_RETRY);
      disk_unlock();
      run.gen_stuck_checked = true;
   }
}

static void host_check_generation_published(void)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   disk_lock();
   if (!run.gen_stuck_checked || !r || !h || !h->thread)
      host_fail("generation_published: missing generation_stuck checkpoint or worker");
   else
   {
      const struct disk_entry *entry = disk_find(h->path);
      uintptr_t tid = sthread_get_thread_id(h->thread);
      if (!entry || disk_armed != DISK_GATE_RENAMED
            || disk_reached_id != disk_arm_id
            || entry->rename_thread != disk_gate_thread
            || disk_gate_thread != tid)
         host_fail("generation_published: no live worker rename for %s", h->path);
      else if (!r->generation_stuck || h->has_generation
            || run.gen_stuck_warnings != 1)
         host_fail("generation_published: unexpected stuck state or warnings (%u)",
               run.gen_stuck_warnings);
      run.worker_mtime = disk_mtime;
      run.check_worker_mtime = true;
      run.gen_published_checked = true;
      run.audit_restart = true;
   }
   disk_unlock();
   if (!run.finding[0])
      host_observe(HOST_SETTLED);
}

static bool host_expected_gen(uint64_t counter, uint64_t *out)
{
   if (smc.gen_mode == 3)
   {
      *out = (uint64_t)0 - 2 + counter;
      return true;
   }
   if (smc.gen_mode == 4)
   {
      *out = (uint64_t)1000000 - counter;
      return true;
   }
   return false;
}

static void host_check_generation_init(void)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   const struct smc_item *it = smc_by_reg(0);
   uint64_t expected_u64;
   unsigned stuck_warnings;
   if (!r || !h || !h->thread || !it
         || it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
         || !host_expected_gen(it->counter, &expected_u64))
   {
      host_fail("generation_init: requires one live wrap/backwards BUFFER worker");
      return;
   }
   disk_lock();
   stuck_warnings = run.gen_stuck_warnings;
   disk_unlock();
   if (it->gen != 1 || it->counter != 0
         || !h->has_generation || h->generation != expected_u64
         || r->generation_stuck || stuck_warnings)
   {
      host_fail("generation_init: gen=%u counter=%lu has=%d stuck=%d warnings=%u",
            (unsigned)it->gen, (unsigned long)it->counter,
            h->has_generation, r->generation_stuck, stuck_warnings);
      return;
   }
   run.gen_worker_thread = sthread_get_thread_id(h->thread);
   run.gen_init_checked = true;
}

static void host_check_generation_step(unsigned gen, bool final_step)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   const struct smc_item *it = smc_by_reg(0);
   struct host_image img;
   unsigned char *expected = NULL;
   size_t len = 0;
   uint64_t expected_u64 = 0;
   int64_t mtime = 0, entry_mtime = 0;
   unsigned gen_calls, i;
   if (!run.gen_init_checked || gen != run.gen_steps_checked + 2
         || !r || !h || !h->thread || !it
         || it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
         || it->gen != gen || it->counter != (uint64_t)(gen - 1)
         || !host_expected_gen(it->counter, &expected_u64))
   {
      host_fail("generation_step %u: invalid worker or counter state", gen);
      return;
   }
   if ((smc.gen_mode == 3
            && ((gen == 2 && expected_u64 != ~(uint64_t)0)
               || (gen == 3 && expected_u64 != 0)
               || (gen == 4 && expected_u64 != 1)))
         || (smc.gen_mode == 4
            && ((gen == 2 && expected_u64 != 999999)
               || (gen == 3 && expected_u64 != 999998)
               || (gen == 4 && expected_u64 != 999997))))
   {
      host_fail("generation_step %u: unexpected generation value", gen);
      return;
   }
   memset(&img, 0, sizeof(img));
   strlcpy(img.item, "a", sizeof(img.item));
   img.gen = gen;
   img.segments = 2;
   img.sizes[0] = 24;
   img.sizes[1] = 24;
   expected = host_stamp(&img, &len);
   if (!expected)
   {
      host_fail("generation_step %u: out of memory", gen);
      return;
   }
   disk_lock();
   {
      const struct disk_entry *entry = disk_find(h->path);
      uintptr_t tid = sthread_get_thread_id(h->thread);
      if (!entry || disk_armed != DISK_GATE_RENAMED
            || disk_reached_id != disk_arm_id
            || disk_gate_thread != tid
            || run.gen_worker_thread != tid
            || entry->rename_thread != disk_gate_thread)
         host_fail("generation_step %u: no same-worker rename for %s",
               gen, h->path);
      else if (entry->size != len || memcmp(entry->bytes, expected, len))
         host_fail("generation_step %u: disk bytes mismatch for %s",
               gen, h->path);
      else if (!h->has_generation || h->generation != expected_u64
            || r->generation_stuck || run.gen_stuck_warnings)
         host_fail("generation_step %u: has=%d stuck=%d warnings=%u",
               gen, h->has_generation, r->generation_stuck,
               run.gen_stuck_warnings);
      else
      {
         mtime = disk_mtime;
         entry_mtime = entry->mtime;
      }
      disk_release_locked();
   }
   disk_unlock();
   free(expected);
   if (run.finding[0])
      return;
   if (!host_wait_worker_idle(h, 5000000))
   {
      host_fail("generation_step %u: worker did not return idle", gen);
      return;
   }
   gen_calls = smc.cb_calls[SMC_CB_GENERATION];
   for (i = 0; i < 150; i++)
   {
      autosave_check();
      ran(smc.fps ? smc.fps : 60);
   }
   if (!host_wait_worker_idle(h, 2000000))
   {
      host_fail("generation_step %u: worker busy after unchanged frames", gen);
      return;
   }
   disk_lock();
   {
      const struct disk_entry *entry = disk_find(h->path);
      if (smc.cb_calls[SMC_CB_GENERATION] < gen_calls + 150)
         host_fail("generation_step %u: get_generation called %u times",
               gen, smc.cb_calls[SMC_CB_GENERATION] - gen_calls);
      else if (retro_atomic_load_acquire_int(&h->snapshot_requested) != 1)
         host_fail("generation_step %u: snapshot taken while unchanged", gen);
      else if (!entry || entry->mtime != entry_mtime || disk_mtime != mtime)
         host_fail("generation_step %u: redundant write while unchanged", gen);
      else if (!h->has_generation || h->generation != expected_u64
            || r->generation_stuck || run.gen_stuck_warnings)
         host_fail("generation_step %u: bad state after unchanged frames", gen);
   }
   disk_unlock();
   if (run.finding[0])
      return;
   host_save(false);
   if (event_save_files_held() || event_save_files_in_memory())
   {
      host_fail("generation_step %u: explicit save held=%d in_memory=%d",
            gen, event_save_files_held(), event_save_files_in_memory());
      return;
   }
   if (!host_wait_worker_idle(h, 2000000))
   {
      host_fail("generation_step %u: worker busy after explicit save", gen);
      return;
   }
   disk_lock();
   {
      const struct disk_entry *entry = disk_find(h->path);
      if (!entry || entry->mtime != entry_mtime || disk_mtime != mtime)
         host_fail("generation_step %u: explicit save rewrote unchanged file", gen);
      else if (!h->has_generation || h->generation != expected_u64
            || r->generation_stuck || run.gen_stuck_warnings)
         host_fail("generation_step %u: explicit save flagged stuck (has=%d stuck=%d warn=%u)",
               gen, h->has_generation, r->generation_stuck,
               run.gen_stuck_warnings);
   }
   disk_unlock();
   if (run.finding[0])
      return;
   run.gen_steps_checked++;
   if (final_step)
   {
      if (run.gen_steps_checked != 3)
      {
         host_fail("generation_final %u: checked %u steps, expected 3",
               gen, run.gen_steps_checked);
         return;
      }
      disk_lock();
      run.worker_mtime = disk_mtime;
      run.check_worker_mtime = true;
      run.audit_restart = true;
      run.gen_final_checked = true;
      disk_unlock();
      if (!run.finding[0])
         host_observe(HOST_SETTLED);
   }
}

static void host_check_snapshot_cap(void)
{
   struct save_item_file *r = save_item_files.num == 1
      ? &save_item_files.files[0] : NULL;
   autosave_t *h = r ? r->autosave : NULL;
   const struct smc_item *it = smc_by_reg(0);
   unsigned elapsed, remaining, i;
   char temp[256];
   if (!r || !h || !h->thread || !it
         || it->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB)
   {
      host_fail("snapshot_cap: requires one live BLOB worker");
      return;
   }
   if (!host_wait_worker_idle(h, 2000000))
   {
      host_fail("snapshot_cap: worker did not request initial snapshot");
      return;
   }
   autosave_check();
   if (!h->refusing || it->blob_saves != 1 || run.cap_warnings)
   {
      host_fail("snapshot_cap: initial check refusing=%d saves=%u warnings=%u",
            h->refusing, it->blob_saves, run.cap_warnings);
      return;
   }
   for (i = 0; i < 50; i++)
      autosave_check();
   if (!h->refusing || !retro_atomic_load_acquire_int(&h->snapshot_requested)
         || it->blob_saves != 1 || run.cap_warnings)
   {
      host_fail("snapshot_cap: non-core-frame checks forced capture");
      return;
   }
   elapsed = runloop_st.core_frames - h->refused_at;
   if (elapsed >= 300)
   {
      host_fail("snapshot_cap: elapsed %u already at cap", elapsed);
      return;
   }
   remaining = 300 - elapsed;
   for (i = 0; i + 1 < remaining; i++)
   {
      ran(30.0);
      autosave_check();
   }
   if (!h->refusing || !retro_atomic_load_acquire_int(&h->snapshot_requested)
         || it->blob_saves != 1 || run.cap_warnings)
   {
      host_fail("snapshot_cap: captured before frame 300 (saves=%u warnings=%u)",
            it->blob_saves, run.cap_warnings);
      return;
   }
   disk_lock();
   host_check_disk(HOST_ESTABLISHED);
   disk_unlock();
   if (run.finding[0])
      return;

   ran(30.0);
   autosave_check();
   if (it->blob_saves != 2 || h->refusing || run.cap_warnings != 1)
   {
      host_fail("snapshot_cap: cap #1 saves=%u refusing=%d warnings=%u",
            it->blob_saves, h->refusing, run.cap_warnings);
      return;
   }

   if (!host_wait_worker_idle(h, 5000000))
   {
      host_fail("snapshot_cap: worker did not finish settle rest after cap #1");
      return;
   }
   autosave_check();
   if (!h->refusing || it->blob_saves != 2 || run.cap_warnings != 1)
   {
      host_fail("snapshot_cap: post-rest check refusing=%d saves=%u warnings=%u",
            h->refusing, it->blob_saves, run.cap_warnings);
      return;
   }
   elapsed = runloop_st.core_frames - h->refused_at;
   if (elapsed >= 300)
   {
      host_fail("snapshot_cap: cap #2 elapsed %u already at cap", elapsed);
      return;
   }
   remaining = 300 - elapsed;
   for (i = 0; i + 1 < remaining; i++)
   {
      ran(30.0);
      autosave_check();
   }
   if (!h->refusing || !retro_atomic_load_acquire_int(&h->snapshot_requested)
         || it->blob_saves != 2 || run.cap_warnings != 1)
   {
      host_fail("snapshot_cap: cap #2 captured early (saves=%u warnings=%u)",
            it->blob_saves, run.cap_warnings);
      return;
   }
   disk_lock();
   host_check_disk(HOST_ESTABLISHED);
   disk_unlock();
   if (run.finding[0])
      return;

   snprintf(temp, sizeof(temp), "%s.auto.tmp", h->path);
   disk_lock();
   if (disk_armed)
      host_fail("snapshot_cap: gate already armed");
   else
   {
      strlcpy(disk_hold_path, temp, sizeof(disk_hold_path));
      disk_arm_id++;
      disk_armed = DISK_GATE_RENAMED;
   }
   disk_unlock();
   if (run.finding[0])
      return;

   ran(30.0);
   autosave_check();
   host_wait_held(false);
   if (run.finding[0])
      return;

   disk_lock();
   {
      const struct disk_entry *entry = disk_find(h->path);
      uintptr_t tid = sthread_get_thread_id(h->thread);
      if (!entry || disk_armed != DISK_GATE_RENAMED
            || disk_reached_id != disk_arm_id
            || entry->rename_thread != disk_gate_thread
            || disk_gate_thread != tid)
         host_fail("snapshot_cap: worker did not publish torn image for %s", h->path);
      else if (it->blob_saves != 3 || run.cap_warnings != 1
            || smc.cb_calls[SMC_CB_SNAPSHOT] < 600)
         host_fail("snapshot_cap: cap #2 saves=%u warnings=%u snaps=%u",
               it->blob_saves, run.cap_warnings, smc.cb_calls[SMC_CB_SNAPSHOT]);
      run.worker_mtime = disk_mtime;
      run.check_worker_mtime = true;
      run.check_torn_after_join = true;
      run.audit_restart = true;
   }
   disk_unlock();
   if (!run.finding[0])
      host_observe(HOST_SETTLED);
}
#endif

static void host_verify_bytes(const char *tag, const unsigned char *got,
      size_t got_len, const char *item_name, unsigned gen,
      unsigned seg0, unsigned seg1)
{
   struct host_image img;
   unsigned char *expected;
   size_t len = 0;
   memset(&img, 0, sizeof(img));
   strlcpy(img.item, item_name, sizeof(img.item));
   img.gen = gen;
   img.segments = seg1 ? 2 : 1;
   img.sizes[0] = seg0;
   img.sizes[1] = seg1;
   expected = host_stamp(&img, &len);
   if (!expected)
   {
      host_fail("%s: out of memory verifying %s gen %u", tag, item_name, gen);
      return;
   }
   if (!got || got_len != len || memcmp(got, expected, len))
      host_fail("%s: %s bytes mismatch for gen %u (got %lu, expected %lu)",
            tag, item_name, gen, (unsigned long)got_len, (unsigned long)len);
   free(expected);
}

static void host_verify_disk_image(const char *tag, const char *path,
      const char *item_name, unsigned gen, unsigned seg0, unsigned seg1)
{
   disk_lock();
   {
      const struct disk_entry *entry = disk_find(path);
      if (!entry || entry->directory)
         host_fail("%s: missing disk image %s (expected %s gen %u)",
               tag, path, item_name, gen);
      else
         host_verify_bytes(tag, entry->bytes, entry->size,
               item_name, gen, seg0, seg1);
   }
   disk_unlock();
}

static void host_check_portmove_state(const char *tag, unsigned want_port,
      const char *want_reg_id, unsigned gen_a, unsigned gen_b)
{
   const save_items_set_t *set = save_items_state_get_ptr()->current;
   const struct smc_item *it_a = smc_by_reg(0);
   const struct smc_item *it_b = smc_by_reg(1);
   if (!set || set->num_items != 2 || save_item_files.num != 2 || !it_a || !it_b)
   {
      host_fail("%s: requires two live items", tag);
      return;
   }
   if (it_a->port != want_port || set->items[0].item.port != want_port
         || strcmp(set->items[0].item.id, want_reg_id)
         || strcmp(set->items[0].path, "/s/s-portmove.a")
         || strcmp(set->items[1].path, "/s/s-portmove.b"))
   {
      host_fail("%s: port=%u/%u id=%s path=%s/%s (expected port=%u id=%s)",
            tag, it_a->port, set->items[0].item.port, set->items[0].item.id,
            set->items[0].path, set->items[1].path, want_port, want_reg_id);
      return;
   }
   if (smc.cb_calls[SMC_CB_LOADED] != 2
         || save_item_files.num_orphans
         || !save_item_files.files[0].taken_up
         || !save_item_files.files[1].taken_up)
   {
      host_fail("%s: loaded=%u orphans=%u taken_up=%d/%d",
            tag, smc.cb_calls[SMC_CB_LOADED],
            (unsigned)save_item_files.num_orphans,
            save_item_files.files[0].taken_up,
            save_item_files.files[1].taken_up);
      return;
   }
#ifdef HAVE_THREADS
   if (run.autosave)
   {
      autosave_t *ha = save_item_files.files[0].autosave;
      autosave_t *hb = save_item_files.files[1].autosave;
      if (!ha || !hb || (uintptr_t)ha != run.portmove_workers[0]
            || (uintptr_t)hb != run.portmove_workers[1]
            || autosave_state.num_retired)
      {
         host_fail("%s: worker not preserved (retired=%u)",
               tag, (unsigned)autosave_state.num_retired);
         return;
      }
   }
#endif
   if (it_a->gen != gen_a || it_b->gen != gen_b)
   {
      host_fail("%s: gens a=%u b=%u, expected a=%u b=%u",
            tag, (unsigned)it_a->gen, (unsigned)it_b->gen, gen_a, gen_b);
      return;
   }
   if (gen_a)
      host_verify_bytes(tag, it_a->mem, it_a->len, "a", gen_a, 32, 32);
   if (!run.finding[0] && gen_b)
      host_verify_bytes(tag, it_b->mem, it_b->len, "b", gen_b, 48, 0);
}

static void host_check_portmove_init(void)
{
#ifdef HAVE_THREADS
   if (run.autosave)
   {
      autosave_t *ha = save_item_files.num == 2
         ? save_item_files.files[0].autosave : NULL;
      autosave_t *hb = save_item_files.num == 2
         ? save_item_files.files[1].autosave : NULL;
      if (!ha || !ha->thread || !hb || !hb->thread)
      {
         host_fail("portmove_init: missing live workers");
         return;
      }
      run.portmove_workers[0] = (uintptr_t)ha;
      run.portmove_workers[1] = (uintptr_t)hb;
      run.portmove_threads[0] = sthread_get_thread_id(ha->thread);
      run.portmove_threads[1] = sthread_get_thread_id(hb->thread);
      if (!host_wait_worker_idle(ha, 2000000)
            || !host_wait_worker_idle(hb, 2000000))
      {
         host_fail("portmove_init: initial workers did not become idle");
         return;
      }
      disk_lock();
      run.fake_now   = cpu_features_get_time_usec();
      run.fake_clock = true;
      disk_unlock();
   }
#endif
   host_check_portmove_state("portmove_init", 1, "a", 0, 0);
   if (!run.finding[0])
      run.portmove_init_checked = true;
}

static void host_check_portmove_save(void)
{
   if (!run.portmove_init_checked || run.portmove_save_checked)
   {
      host_fail("portmove_save: unexpected checkpoint order");
      return;
   }
   host_check_portmove_state("portmove_save", 11, "a_p10", 15, 20);
   if (run.finding[0])
      return;
   host_save(true);
   if (event_save_files_held() || event_save_files_in_memory())
   {
      host_fail("portmove_save: explicit save held=%d mem=%d",
            event_save_files_held(), event_save_files_in_memory());
      return;
   }
   disk_lock();
   host_check_disk(HOST_ESTABLISHED);
   disk_unlock();
   if (!run.finding[0])
      run.portmove_save_checked = true;
}

static void host_check_portmove_worker(void)
{
   if (!run.portmove_save_checked || run.portmove_worker_checked)
   {
      host_fail("portmove_worker: unexpected checkpoint order");
      return;
   }
   host_check_portmove_state("portmove_worker", 17, "a_p17", 23, 30);
   if (run.finding[0])
      return;
#ifdef HAVE_THREADS
   if (run.autosave)
   {
      autosave_t *ha = save_item_files.files[0].autosave;
      autosave_t *hb = save_item_files.files[1].autosave;
      unsigned i;
      if (!host_wait_worker_idle(ha, 2000000)
            || !host_wait_worker_idle(hb, 2000000))
      {
         host_fail("portmove_worker: workers busy before settle");
         return;
      }
      autosave_check();
      if (!host_wait_worker_idle(ha, 2000000)
            || !host_wait_worker_idle(hb, 2000000))
      {
         host_fail("portmove_worker: workers did not accept snapshot");
         return;
      }
      for (i = 0; i < 120; i++)
         ran(60.0);
      autosave_check();
      if (!host_wait_worker_idle(ha, 5000000)
            || !host_wait_worker_idle(hb, 5000000))
      {
         host_fail("portmove_worker: workers did not finish settle write");
         return;
      }
      disk_lock();
      {
         const struct disk_entry *ea = disk_find(ha->path);
         const struct disk_entry *eb = disk_find(hb->path);
         if (!ea || ea->rename_thread != run.portmove_threads[0]
               || !eb || eb->rename_thread != run.portmove_threads[1])
            host_fail("portmove_worker: rename did not run on original workers");
      }
      disk_unlock();
      if (run.finding[0])
         return;
   }
   else
#endif
   {
      host_save(false);
      if (event_save_files_held() || event_save_files_in_memory())
      {
         host_fail("portmove_worker: save held=%d mem=%d",
               event_save_files_held(), event_save_files_in_memory());
         return;
      }
   }
   host_verify_disk_image("portmove_worker", "/s/s-portmove.a", "a", 23, 32, 32);
   if (!run.finding[0])
      host_verify_disk_image("portmove_worker", "/s/s-portmove.b", "b", 30, 48, 0);
   if (!run.finding[0])
      host_check_portmove_state("portmove_worker_post", 17, "a_p17", 23, 30);
   if (!run.finding[0])
      run.portmove_worker_checked = true;
}

static void host_check_portmove_final(void)
{
   if (!run.portmove_worker_checked || run.portmove_final_checked)
   {
      host_fail("portmove_final: unexpected checkpoint order");
      return;
   }
#ifdef HAVE_THREADS
   disk_lock();
   run.fake_clock = false;
   disk_unlock();
#endif
   host_check_portmove_state("portmove_final", 22, "a_p21", 30, 40);
   if (!run.finding[0])
   {
      run.audit_restart = true;
      run.portmove_final_checked = true;
   }
}

#ifdef HAVE_THREADS
static bool host_burst_step(autosave_t *ha, autosave_t *hb)
{
   autosave_check();
   if (!host_wait_worker_idle(ha, 2000000)
         || !host_wait_worker_idle(hb, 2000000))
   {
      host_fail("burst_cadence: workers did not return idle");
      return false;
   }
   return true;
}

static void host_burst_expect_disk(const char *tag, autosave_t *ha,
      autosave_t *hb, unsigned gen, unsigned flushes, unsigned blob_saves)
{
   const struct smc_item *it_b = smc_by_reg(1);
   unsigned got_flushes;
   unsigned cap_warnings;
   disk_lock();
   got_flushes  = disk_flush_count;
   cap_warnings = run.cap_warnings;
   disk_unlock();
   if (got_flushes != flushes || !it_b || it_b->blob_saves != blob_saves
         || cap_warnings)
   {
      host_fail("%s: flushes=%u/%u blob_saves=%u/%u cap_warnings=%u",
            tag, got_flushes, flushes,
            it_b ? it_b->blob_saves : 0, blob_saves, cap_warnings);
      return;
   }
   host_verify_disk_image(tag, ha->path, "a", gen, 32, 32);
   if (!run.finding[0])
      host_verify_disk_image(tag, hb->path, "b", gen, 64, 0);
}

static void host_burst_cycle(autosave_t *ha, autosave_t *hb, double fps,
      unsigned settle_frames, unsigned prev_gen, unsigned target_gen,
      bool nested_busy, bool explicit_busy_save, bool test_credit_refill,
      unsigned flushes_before, unsigned *blob_saves)
{
   unsigned i;
   smc_write(&smc.items[0], 0);
   smc_write(&smc.items[1], 0);
   ran(fps);
   if (!host_burst_step(ha, hb))
      return;
   if (!ha->refusing || !hb->refusing)
   {
      host_fail("burst_cadence gen %u: refusal #1 did not latch refusing",
            target_gen);
      return;
   }
   host_burst_expect_disk("burst_refuse_1", ha, hb, prev_gen,
         flushes_before, *blob_saves);
   if (run.finding[0])
      return;

   ran(fps);
   if (!host_burst_step(ha, hb))
      return;
   if (!ha->refusing || !hb->refusing)
   {
      host_fail("burst_cadence gen %u: refusal #2 cleared refusing early",
            target_gen);
      return;
   }
   host_burst_expect_disk("burst_refuse_2", ha, hb, prev_gen,
         flushes_before, *blob_saves);
   if (run.finding[0])
      return;

   if (nested_busy)
   {
      /* Overwrite while still busy; intermediate gen must never land. */
      smc_write(&smc.items[0], 0);
      smc_write(&smc.items[1], 0);
      for (i = 0; i < 4; i++)
      {
         if (!host_burst_step(ha, hb))
            return;
         if (!ha->refusing || !hb->refusing)
         {
            host_fail("burst_cadence gen %u: nested refusal %u cleared refusing",
                  target_gen, i + 1);
            return;
         }
         host_burst_expect_disk("burst_nested_refuse", ha, hb, prev_gen,
               flushes_before, *blob_saves);
         if (run.finding[0])
            return;
      }
   }
   else if (explicit_busy_save)
   {
      host_save(false);
      if (event_save_files_held() || event_save_files_in_memory())
      {
         host_fail("burst_cadence gen %u: busy SAVE_FILES held=%d mem=%d",
               target_gen, event_save_files_held(),
               event_save_files_in_memory());
         return;
      }
      host_burst_expect_disk("burst_busy_save", ha, hb, prev_gen,
            flushes_before, *blob_saves);
      if (run.finding[0])
         return;
      if (!host_burst_step(ha, hb))
         return;
      if (!ha->refusing || !hb->refusing)
      {
         host_fail("burst_cadence gen %u: final refusal cleared refusing",
               target_gen);
         return;
      }
      host_burst_expect_disk("burst_refuse_4", ha, hb, prev_gen,
            flushes_before, *blob_saves);
      if (run.finding[0])
         return;
   }
   else
   {
      for (i = 0; i < 2; i++)
      {
         if (!host_burst_step(ha, hb))
            return;
         if (!ha->refusing || !hb->refusing)
         {
            host_fail("burst_cadence gen %u: refusal %u cleared refusing",
                  target_gen, i + 3);
            return;
         }
         host_burst_expect_disk("burst_refuse_tail", ha, hb, prev_gen,
               flushes_before, *blob_saves);
         if (run.finding[0])
            return;
      }
   }

   /* Advance to settle_frames - 1: first ready transition clears refusing,
    * but settle_frames has not elapsed so finished primary stays intact. */
   for (i = 2; i < settle_frames; i++)
      ran(fps);
   if (!host_burst_step(ha, hb) || !host_burst_step(ha, hb))
      return;
   if (ha->refusing || hb->refusing)
   {
      host_fail("burst_cadence gen %u: ready check stayed refusing", target_gen);
      return;
   }
   host_burst_expect_disk("burst_pre_settle", ha, hb, prev_gen,
         flushes_before, *blob_saves);
   if (run.finding[0])
      return;

   /* Advance to exact settle_frames boundary. */
   ran(fps);
   if (test_credit_refill)
   {
      if (!host_burst_step(ha, hb) || !host_burst_step(ha, hb))
         return;
      host_burst_expect_disk("burst_credit_empty", ha, hb, prev_gen,
            flushes_before, *blob_saves);
      if (run.finding[0])
         return;
      disk_lock();
      run.fake_now += 2999999;
      disk_unlock();
      if (!host_burst_step(ha, hb) || !host_burst_step(ha, hb))
         return;
      host_burst_expect_disk("burst_credit_short", ha, hb, prev_gen,
            flushes_before, *blob_saves);
      if (run.finding[0])
         return;
      disk_lock();
      run.fake_now += 1;
      disk_unlock();
   }

   /* First step settles & requests AUTOSAVE_ASK_QUIET; second copies & puts. */
   if (!host_burst_step(ha, hb) || !host_burst_step(ha, hb))
      return;
   (*blob_saves)++;
   host_burst_expect_disk("burst_flushed", ha, hb, target_gen,
         flushes_before + 2, *blob_saves);
   if (run.finding[0])
      return;
   if (ha->refusing || hb->refusing
         || !ha->has_generation || ha->generation != (uint64_t)(target_gen - 1)
         || !hb->has_generation || hb->generation != (uint64_t)(target_gen - 1))
      host_fail("burst_cadence gen %u: bad post-flush gen/refusing state",
            target_gen);
}

static void host_burst_verify_flushes(autosave_t *ha, autosave_t *hb)
{
   static const uint32_t want_gens[4] = { 2, 4, 5, 6 };
   unsigned seen_a = 0, seen_b = 0, i;
   uintptr_t tid_a = sthread_get_thread_id(ha->thread);
   uintptr_t tid_b = sthread_get_thread_id(hb->thread);
   disk_lock();
   if (disk_flush_count != 8)
      host_fail("burst_cadence: recorded %u flushes, expected 8",
            disk_flush_count);
   else
   {
      for (i = 0; i < disk_flush_count; i++)
      {
         const struct disk_flush_record *rec = &disk_flushes[i];
         if (!strcmp(rec->path, ha->path))
         {
            if (seen_a >= 4 || rec->gen != want_gens[seen_a]
                  || rec->size != 64 || rec->thread != tid_a)
            {
               host_fail("burst_cadence: unexpected a flush #%u gen=%u size=%lu",
                     seen_a, (unsigned)rec->gen, (unsigned long)rec->size);
               break;
            }
            seen_a++;
         }
         else if (!strcmp(rec->path, hb->path))
         {
            if (seen_b >= 4 || rec->gen != want_gens[seen_b]
                  || rec->size != 64 || rec->thread != tid_b)
            {
               host_fail("burst_cadence: unexpected b flush #%u gen=%u size=%lu",
                     seen_b, (unsigned)rec->gen, (unsigned long)rec->size);
               break;
            }
            seen_b++;
         }
         else
         {
            host_fail("burst_cadence: unexpected flush path %s", rec->path);
            break;
         }
      }
      if (!run.finding[0] && (seen_a != 4 || seen_b != 4))
         host_fail("burst_cadence: flush counts a=%u b=%u, expected 4/4",
               seen_a, seen_b);
   }
   disk_unlock();
}

static void host_check_burst_cadence(void)
{
   autosave_t *ha = save_item_files.num == 2
      ? save_item_files.files[0].autosave : NULL;
   autosave_t *hb = save_item_files.num == 2
      ? save_item_files.files[1].autosave : NULL;
   const struct smc_item *it_a = smc_by_reg(0);
   const struct smc_item *it_b = smc_by_reg(1);
   unsigned fps = smc.fps;
   unsigned settle_frames = fps * 2;
   unsigned blob_saves;
   if (!ha || !ha->thread || !hb || !hb->thread || !it_a || !it_b
         || it_a->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
         || it_b->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
         || smc.gen_mode != 1 || smc.snap_mode != 3 || smc.snap_burst != 4
         || (fps != 1 && fps != 60 && fps != 240))
   {
      host_fail("burst_cadence: invalid fixture configuration");
      return;
   }
   if (video_st.av_info.timing.fps != (double)fps
         || it_a->gen != 1 || it_b->gen != 1)
   {
      host_fail("burst_cadence: fps=%.1f gens=%u/%u",
            video_st.av_info.timing.fps,
            (unsigned)it_a->gen, (unsigned)it_b->gen);
      return;
   }
   if (!host_wait_worker_idle(ha, 2000000)
         || !host_wait_worker_idle(hb, 2000000))
   {
      host_fail("burst_cadence: initial workers did not become idle");
      return;
   }
   blob_saves = it_b->blob_saves;
   disk_lock();
   disk_flush_count     = 0;
   disk_flush_recording = true;
   run.fake_now         = cpu_features_get_time_usec();
   run.fake_clock       = true;
   disk_unlock();

   host_burst_expect_disk("burst_init", ha, hb, 1, 0, blob_saves);
   if (!run.finding[0])
      host_burst_cycle(ha, hb, (double)fps, settle_frames,
            1, 2, false, true, false, 0, &blob_saves);
   if (!run.finding[0])
      host_burst_cycle(ha, hb, (double)fps, settle_frames,
            2, 4, true, false, false, 2, &blob_saves);
   if (!run.finding[0])
      host_burst_cycle(ha, hb, (double)fps, settle_frames,
            4, 5, false, false, false, 4, &blob_saves);
   if (!run.finding[0])
      host_burst_cycle(ha, hb, (double)fps, settle_frames,
            5, 6, false, false, true, 6, &blob_saves);
   if (!run.finding[0])
      host_burst_verify_flushes(ha, hb);

   disk_lock();
   disk_flush_recording = false;
   run.fake_clock       = false;
   run.worker_mtime     = disk_mtime;
   run.check_worker_mtime = true;
   run.audit_restart    = true;
   disk_unlock();

   if (!run.finding[0])
   {
      run.burst_checked = true;
      host_observe(HOST_SETTLED);
   }
}
#endif

static void host_wait_image(const char *target, enum host_stop stop)
{
   unsigned i;
   char path[sizeof(run.images[0].path)];
   size_t len;
   const struct host_image *image = NULL;
   unsigned char *expected;
   for (i = 0; i < run.num_images; i++)
      if (!strcmp(run.images[i].path, target)
             && (run.images[i].stop == stop
                || (stop == HOST_CLOSE && run.images[i].stop == HOST_KILL)))
      {
         image = &run.images[i];
         break;
      }
   expected = image ? host_stamp(image, &len) : NULL;
   if (!expected)
   {
      host_fail("no %s image to wait for: %s", host_stops[stop], target);
      return;
   }
   host_path(path, sizeof(path), target);
   disk_lock();
#ifdef HAVE_THREADS
   {
      retro_time_t deadline = cpu_features_get_time_usec() + 2000000;
      disk_watch_path = path;
      for (;;)
      {
         const struct disk_entry *entry = disk_find(path);
         retro_time_t remaining;
         if (entry && entry->size == len && !memcmp(entry->bytes, expected, len))
            break;
         remaining = deadline - cpu_features_get_time_usec();
         if (remaining <= 0 || !scond_wait_timeout(disk_cond, disk_mutex, remaining))
         {
            host_fail("image did not land before teardown: %s", path);
            break;
         }
      }
      disk_watch_path = NULL;
   }
#else
   host_fail("waiting for a worker image requires threads: %s", path);
#endif
   disk_unlock();
   free(expected);
}

static void host_check_recovery_discovery(const char *expected)
{
   int64_t mtime;
   char *path = (char*)malloc(DISK_PATH);
   char normalized[sizeof(run.recovered_path)];
   if (!path || !path_get_mtime(disk_recovery.primary, &mtime))
      host_fail("frame %u: cannot check newer recovery for %s",
            run.frame, disk_recovery.primary);
   else
   {
      save_backups_find_mine(path, DISK_PATH, disk_recovery.primary, mtime,
            NULL, NULL);
      if (strlen(path) >= sizeof(normalized)
            || (*path && !disk_normalize(normalized, path))
            || strcmp(*path ? normalized : "", expected))
         host_fail("frame %u: recovery discovery found '%s', expected '%s'",
               run.frame, path, expected);
   }
   free(path);
}

static const struct host_image *host_primary_image(enum host_stop phase,
      const char *primary)
{
   unsigned i;
   for (i = 0; i < run.num_images; i++)
   {
      const struct host_image *image = &run.images[i];
      char path[sizeof(image->path)];
      if (image->stop == phase
            && host_path(path, sizeof(path), image->path) < sizeof(path)
            && !strcmp(path, primary))
         return image;
   }
   return NULL;
}

static void host_check_recovery_memory(enum host_stop phase)
{
   const char *path = disk_recovery.primary;
   const struct host_image *image = host_primary_image(phase, path);
   if (image)
   {
      size_t len;
      unsigned char *expected = host_stamp(image, &len);
      const struct smc_item *item = smc_find(image->item);
      if (!expected || !item || strcmp(item->disk_path, path)
            || item->len != len || memcmp(item->mem, expected, len))
         host_fail("frame %u: %s buffer at %s does not match generation %u",
               run.frame, host_stops[phase], path, image->gen);
      free(expected);
   }
   else
      host_fail("frame %u: missing %s primary image contract at %s",
            run.frame, host_stops[phase], path);
}

static void host_check_recovery_mapping(enum host_recovery_notice kind)
{
   char notice[256];
   char expected[sizeof(run.recovery.mapping)];
   int parent = (int)(path_basename(run.recovered_path) - run.recovered_path) - 1;
   snprintf(notice, sizeof(notice), host_recovery_messages[kind],
         path_basename(disk_recovery.primary));
   snprintf(expected, sizeof(expected), "[SRAM] %s (\"%s\" -> \"%.*s\")\n",
         notice, disk_recovery.primary, parent, run.recovered_path);
   if (run.recovery.mappings != 1 || strcmp(run.recovery.mapping, expected))
      host_fail("recovery %s mapping: expected %s got %s",
            kind == HOST_RECOVERED_NOTICE ? "fallback" : "load",
            expected, run.recovery.mappings ? run.recovery.mapping : "(none)");
}

/* Under the disk lock, fork the failed-save files for the load probe. */
static void host_capture_recovery_disk(void)
{
   unsigned i;
   run.recovery_disk = (struct disk_entry*)calloc(DISK_FILES, sizeof(*disk));
   if (!run.recovery_disk)
   {
      host_fail("cannot snapshot the failed-save disk");
      return;
   }
   run.recovery_mtime = disk_mtime;
   for (i = 0; i < DISK_FILES; i++)
   {
      struct disk_entry *entry = &run.recovery_disk[i];
      unsigned char *bytes = NULL;
      if (disk[i].handles)
      {
         host_fail("cannot snapshot an open VFS file: %s", disk[i].path);
         return;
      }
      if (!disk[i].path[0])
         continue;
      if (disk[i].size)
      {
         if (!(bytes = (unsigned char*)malloc(disk[i].size)))
         {
            host_fail("cannot snapshot %s", disk[i].path);
            return;
         }
         memcpy(bytes, disk[i].bytes, disk[i].size);
      }
      *entry = disk[i];
      entry->bytes = bytes;
   }
}

static void host_recovery_save(const char *kind)
{
   bool fallback = !strcmp(kind, "fallback");
   bool retry = !strcmp(kind, "retry");
   /* Uppercase sites report an injected short write. */
   const char *sites = retry ? "p" : fallback ? "PBc" : "PBCA";
   unsigned i;
   unsigned errors = host_errors, notices = host_notices;
   bool saved, held, in_memory;

   if (!run.recovery_attempts || !disk_recovery.primary[0]
         || run.recovery_retried
         || (retry && run.recovery_failures != run.recovery_attempts))
   {
      host_fail("frame %u: unexpected recovery Save Files %s", run.frame, kind);
      return;
   }
   memset(&run.recovery, 0, sizeof(run.recovery));
   memset(disk_recovery.sites, 0, sizeof(disk_recovery.sites));
   disk_recovery.writes = 0;
   disk_recovery.tracing = true;
   saved = host_save(true);
   disk_recovery.tracing = false;
   if (verbose)
      for (i = 0; i < disk_recovery.writes && i < ARRAY_SIZE(disk_recovery.paths); i++)
         fprintf(stderr, "frame %u: recovery Save Files %s stream %c: %s\n",
               run.frame, kind, disk_recovery.sites[i], disk_recovery.paths[i]);
   if (disk_recovery.writes != strlen(sites) || strcmp(disk_recovery.sites, sites))
      host_fail("frame %u: recovery Save Files %s streams '%s' (%u writes), "
            "expected '%s' (short writes uppercase)", run.frame, kind,
            disk_recovery.sites, disk_recovery.writes, sites);
   held      = event_save_files_held();
   in_memory = event_save_files_in_memory();
   if (saved != retry || held || in_memory == retry)
      host_fail("frame %u: unexpected Save Files %s receipt: saved=%d "
            "held=%d in_memory=%d", run.frame, kind, saved, held, in_memory);
   if (run.finding[0])
      return;

   if (fallback)
   {
      const char *path = disk_recovery.paths[2];
      strlcpy(run.recovered_path, path, sizeof(run.recovered_path));
      run.recovered_path[strlen(path) - 4] = '\0';
      host_check_recovery_mapping(HOST_RECOVERED_NOTICE);
   }
   else if (run.recovery.mappings)
      host_fail("frame %u: unexpected Save Files %s recovery mapping: %s",
            run.frame, kind, run.recovery.mapping);
   if (host_errors - errors != !retry || run.recovery.errors != !retry
         || host_notices - notices != !retry
         || run.recovery.notices[HOST_RECOVERED_NOTICE] != fallback
         || run.recovery.notices[HOST_LOST_NOTICE] != (!retry && !fallback)
         || run.recovery.named != fallback
         || (fallback && strcmp(run.recovery.path, run.recovered_path)))
      host_fail("frame %u: wrong Save Files %s diagnostic or recovery path",
            run.frame, kind);
   if (retry)
   {
      if (run.recovered_path[0] && !path_is_valid(run.recovered_path))
         host_fail("retry: designated recovery missing at %s", run.recovered_path);
      run.recovery_retried = true;
      host_observe(HOST_SETTLED);
      return;
   }
   run.recovery_failures++;
   disk_lock();
   host_check_disk(HOST_RETRY);
   if (fallback && !run.finding[0])
      host_capture_recovery_disk();
   disk_unlock();
   host_check_recovery_memory(HOST_SETTLED);
   host_check_recovery_discovery(run.recovered_path);
}

static void host_recovery_reload(const char *text)
{
   struct disk_entry *live = disk;
   int64_t live_mtime = disk_mtime;
   unsigned notices = host_notices, errors = host_errors;
   memset(&run.recovery, 0, sizeof(run.recovery));
   disk = run.recovery_disk;
   disk_mtime = run.recovery_mtime;
   if (host_load(text))
   {
      run.recovery_reloaded = true;
      host_check_recovery_memory(HOST_RETRY);
      if (host_errors != errors || host_notices - notices != 1
            || run.recovery.notices[HOST_NEWER_NOTICE] != 1
            || run.recovery.named != 1 || strcmp(run.recovery.path, run.recovered_path))
         host_fail("reload did not announce the designated newer recovery");
      host_check_recovery_mapping(HOST_NEWER_NOTICE);
      disk_lock();
      host_check_disk(HOST_RETRY);
      disk_unlock();
      host_close(false);
   }
   run.got[HOST_NOTICES] += host_notices - notices;
   run.got[HOST_ERRORS] += host_errors - errors;
   disk_mtime = live_mtime;
   disk = live;
}

/* Site: p primary, u core-changed, b/c/a beside/config/app recovery.
 * Result: + completed write, - denied, = renamed. */
static void host_undo_save_receipts(char *actual, size_t size,
      enum disk_undo_fault fault)
{
   unsigned i;
   size_t used = 0;
   disk_lock();
   disk_undo.count = 0;
   disk_undo.fault = fault;
   disk_undo.tracing = true;
   disk_unlock();
   host_save(true);
   disk_lock();
   disk_undo.tracing = false;
   if (disk_undo.count > ARRAY_SIZE(disk_undo.receipts))
      host_fail("frame %u: too many undo save receipts", run.frame);
   for (i = 0; i < disk_undo.count && i < ARRAY_SIZE(disk_undo.receipts); i++)
   {
      const struct disk_undo_receipt *r = &disk_undo.receipts[i];
      if (verbose)
         fprintf(stderr, "frame %u: undo save %c%c%c %s\n",
               run.frame, r->site, r->image, r->result, r->path);
      /* A's file copy and C's recovery need not be attempted. */
      if (fault == DISK_UNDO_STREAK && r->result == '-'
            && ((r->site == 'u' && r->image == 'A')
               || (strchr("bca", r->site) && r->image == 'C')))
         continue;
      if (used + 3 >= size)
      {
         host_fail("frame %u: undo receipt string overflow", run.frame);
         break;
      }
      actual[used++] = r->site;
      actual[used++] = r->image;
      actual[used++] = r->result;
   }
   actual[used] = '\0';
   disk_unlock();
}

static void host_undo_begin(const char *target)
{
   static const enum host_stop phases[] = { HOST_ESTABLISHED, HOST_FILLED, HOST_SETTLED };
   const struct smc_item *item = NULL;
   char actual[3 * ARRAY_SIZE(disk_undo.receipts) + 1];
   unsigned i;
   if (!run.undo_attempts || disk_undo.primary[0] || run.autosave
         || target[0] != '/' || host_path(disk_undo.primary,
               sizeof(disk_undo.primary), target) >= sizeof(disk_undo.primary))
   {
      host_fail("invalid undo save target: %s", target);
      return;
   }
   for (i = 0; i < ARRAY_SIZE(phases); i++)
   {
      size_t len;
      const struct host_image *image = host_primary_image(phases[i], disk_undo.primary);
      if (image)
         disk_undo.images[i] = host_stamp(image, &len);
      if (!disk_undo.images[i] || (i && len != disk_undo.size))
      {
         host_fail("missing or incompatible %s undo image at %s",
               host_stops[phases[i]], disk_undo.primary);
         return;
      }
      disk_undo.size = len;
      if (!i)
         item = smc_find(image->item);
   }
   if (!item || (item->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
            && item->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER))
      host_fail("undo save setup requires a live BLOB or BUFFER");
   else
   {
      run.undo_from_storage = item->storage;
      run.undo_to_storage = item->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
         ? RETRO_SAVE_STORAGE_FRONTEND_BUFFER
         : RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   }
   if (!memcmp(disk_undo.images[0], disk_undo.images[1], disk_undo.size)
         || !memcmp(disk_undo.images[0], disk_undo.images[2], disk_undo.size)
         || !memcmp(disk_undo.images[1], disk_undo.images[2], disk_undo.size))
      host_fail("undo save requires three distinct images");
   if (run.finding[0])
      return;
   host_undo_save_receipts(actual, sizeof(actual), DISK_UNDO_OFF);
   if (strcmp(actual, "pA+pA="))
      host_fail("frame %u: expected established publication, got '%s'",
            run.frame, actual);
   disk_lock();
   host_check_disk(HOST_ESTABLISHED);
   disk_unlock();
}

static void host_undo_check_successor(enum host_stop phase, unsigned index)
{
   const struct host_image *image = host_primary_image(phase, disk_undo.primary);
   const struct smc_item *item = image ? smc_find(image->item) : NULL;
   if (!item || item->storage != run.undo_to_storage
         || strcmp(item->disk_path, disk_undo.primary) || item->len != disk_undo.size
         || memcmp(item->mem, disk_undo.images[index], disk_undo.size))
      host_fail("frame %u: expected exact %s image %c at %s",
            run.frame,
            run.undo_to_storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB ? "BLOB" : "BUFFER",
            'A' + index, disk_undo.primary);
}

static void host_undo_save(const char *kind)
{
   static const char recovered_b[] = "uB-bB+bB=";
   static const char publish_after_a[] = "uA+uA=pC+pC=";
   bool streak = run.undo_attempts == 2;
   bool retry = !strcmp(kind, "retry");
   enum disk_undo_fault fault = retry ? DISK_UNDO_OFF
      : streak ? DISK_UNDO_STREAK : DISK_UNDO_ONCE;
   char actual[3 * ARRAY_SIZE(disk_undo.receipts) + 1];
   const char *expected;
   if (!run.undo_filled || run.undo_retried || run.frame <= run.undo_last_save
         || (retry ? (!run.undo_released || run.undo_failures != run.undo_attempts)
            : (run.undo_released || run.undo_failures >= run.undo_attempts
              || strcmp(kind, streak ? "lost" : "fallback"))))
   {
      host_fail("frame %u: unexpected undo save %s", run.frame, kind);
      return;
   }
   host_undo_check_successor(HOST_SETTLED, 2);
   if (run.finding[0])
      return;
   run.undo_last_save = run.frame;
   host_undo_save_receipts(actual, sizeof(actual), fault);
   if (retry)
   {
      expected = streak ? "uB+uB=pC+pC=" : run.undo_published ? "" : publish_after_a;
      run.undo_retried = true;
      run.audit_restart = true;
   }
   else if (streak)
      expected = "uB-bB-cB-aB-";
   else
   {
      expected = recovered_b;
      if (!strncmp(actual, recovered_b, sizeof(recovered_b) - 1)
            && !strcmp(actual + sizeof(recovered_b) - 1, publish_after_a))
      {
         run.undo_published = true;
         expected = NULL;
      }
   }
   if (expected && strcmp(actual, expected))
      host_fail("frame %u: undo save %s receipts '%s', expected '%s'%s",
            run.frame, kind, actual, expected,
            !retry && !streak ? " before any publication of C" : "");
   if (retry)
      host_observe(HOST_SETTLED);
   else
   {
      run.undo_failures++;
      disk_lock();
      host_check_disk(run.undo_published ? HOST_SETTLED : HOST_RETRY);
      disk_unlock();
   }
}

static void host_action(const char *action, const char *text)
{
   char op[32], kind[32], target[256];
   int words = sscanf(action, "%31s %31s %255s", op, kind, target);
   if (verbose)
      fprintf(stderr, "host frame %u: %s\n", run.frame, action);
   if (words == 1 && !strcmp(op, "save_files"))
   {
      if (run.before_save)
         host_fail("Save Files at the held checkpoint requires a receipt status");
      else
         host_save(false);
   }
   else if (words == 2 && !strcmp(op, "save_files")
         && (!strcmp(kind, "ok") || !strcmp(kind, "memory")))
   {
      bool want_memory = !strcmp(kind, "memory");
      bool saved, held, in_memory;
      if (run.before_save)
      {
         disk_lock();
         if (run.before_save_checked)
            host_fail("duplicate Save Files command at the held checkpoint");
         else if (disk_armed != DISK_GATE_RENAME
               || disk_reached_id != disk_arm_id)
            host_fail("Save Files requires a reached rename gate");
         else
         {
            host_check_disk(HOST_BEFORE_SAVE);
#ifdef HAVE_THREADS
            if (run.retired_path[0])
            {
               const struct disk_entry *entry = disk_find(run.retired_path);
               if (!entry || !run.retired_writer
                     || entry->rename_thread != run.retired_writer)
                  host_fail("before-save: %s was not published by its retired writer",
                        run.retired_path);
            }
#endif
            run.before_save_checked = true;
            run.audit_restart = true;
         }
         disk_unlock();
         if (run.finding[0])
            return;
      }
      saved     = host_save(false);
      held      = event_save_files_held();
      in_memory = event_save_files_in_memory();
      if (saved == want_memory || held || in_memory != want_memory)
         host_fail("frame %u: expected SAVE_FILES %s, got saved=%d "
               "recovery=%d memory=%d", run.frame, kind, saved, held, in_memory);
   }
   else if (words == 2 && !strcmp(op, "recovery_save")
          && (!strcmp(kind, "fallback") || !strcmp(kind, "lost") || !strcmp(kind, "retry")))
      host_recovery_save(kind);
   else if (words == 2 && !strcmp(op, "undo_begin"))
      host_undo_begin(kind);
   else if (words == 1 && !strcmp(op, "undo_filled"))
   {
      if (!disk_undo.primary[0] || run.undo_filled)
         host_fail("frame %u: unexpected undo fill check", run.frame);
      else
      {
         host_undo_check_successor(HOST_FILLED, 1);
         run.undo_filled = true;
      }
   }
   else if (words == 2 && !strcmp(op, "undo_save"))
      host_undo_save(kind);
   else if (words == 1 && !strcmp(op, "undo_release"))
   {
      if (!run.undo_attempts || run.undo_failures != run.undo_attempts
            || run.undo_released || run.frame <= run.undo_last_save)
         host_fail("frame %u: unexpected undo fault release", run.frame);
      else
      {
         disk_lock();
         disk_undo.fault = DISK_UNDO_OFF;
         disk_unlock();
         run.undo_released = true;
         run.undo_last_save = run.frame;
      }
   }
   else if (words == 1 && !strcmp(op, "flush"))
      event_flush_kept_save_files(true, RETRO_SAVE_COMPRESSION_OFF);
   else if (words == 1 && !strcmp(op, "pause"))
   {
      host_save(true);
      host_observe(HOST_SETTLED);
   }
   else if (words == 1 && !strcmp(op, "kill"))
      smc_host_kill();
#ifdef HAVE_THREADS
   else if (words == 2 && !strcmp(op, "check")
         && (!strcmp(kind, "worker_failed") || !strcmp(kind, "worker_published")))
      host_check_worker_start(!strcmp(kind, "worker_published"));
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "worker_inactive"))
      host_check_worker_inactive();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "worker_recovered"))
      host_check_worker_recovered();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "generation_skipped"))
      host_check_generation_skipped();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "generation_stuck"))
      host_check_generation_stuck();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "generation_published"))
      host_check_generation_published();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "generation_init"))
      host_check_generation_init();
   else if (words == 3 && !strcmp(op, "check")
         && (!strcmp(kind, "generation_step") || !strcmp(kind, "generation_final")))
   {
      char *end;
      unsigned long parsed = strtoul(target, &end, 10);
      if (end == target || *end || !parsed || parsed > UINT_MAX)
         host_fail("invalid generation checkpoint: %s", action);
      else
         host_check_generation_step((unsigned)parsed, !strcmp(kind, "generation_final"));
   }
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "snapshot_cap"))
      host_check_snapshot_cap();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "burst_cadence"))
      host_check_burst_cadence();
   else if (words == 1 && !strcmp(op, "autosave_reapply"))
   {
      if (!run.start_inactive_checked || run.start_reapplied)
         host_fail("worker-start: reapply requires an inactive checkpoint");
      else
      {
         run.start_reapplied = true;
         if (!autosave_apply(RETRO_SAVE_COMPRESSION_OFF, 1))
            host_fail("worker-start: explicit autosave_apply returned false");
      }
   }
#endif
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "retry"))
   {
      disk_lock();
      host_check_disk(HOST_RETRY);
      disk_unlock();
   }
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "portmove_init"))
      host_check_portmove_init();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "portmove_save"))
      host_check_portmove_save();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "portmove_worker"))
      host_check_portmove_worker();
   else if (words == 2 && !strcmp(op, "check") && !strcmp(kind, "portmove_final"))
      host_check_portmove_final();
   else if ((words == 1 || words == 2) && !strcmp(op, "switch"))
   {
      if (words == 2 && !save_items_safe_name(kind))
         host_fail("invalid next content: %s", kind);
      else
      {
         host_close(true);
         if (words == 2)
            host_content(kind);
         run.shutdown = false;
         host_load(text);
      }
   }
   else if (words == 1 && !strcmp(op, "release"))
      disk_release();
   else if (words == 2 && !strcmp(op, "wait") && !strcmp(kind, "held"))
      host_wait_held(false);
   else if (words == 2 && !strcmp(op, "wait") && !strcmp(kind, "worker"))
      host_wait_held(true);
   else if (words == 3 && !strcmp(op, "wait")
         && (!strcmp(kind, "image") || !strcmp(kind, "held_image")
            || !strcmp(kind, "before_save_image")))
      host_wait_image(target, !strcmp(kind, "before_save_image") ? HOST_BEFORE_SAVE
            : !strcmp(kind, "held_image") ? HOST_HELD : HOST_CLOSE);
   else if (words == 3 && !strcmp(op, "hold"))
   {
      enum disk_gate gate = !strcmp(kind, "rename") ? DISK_GATE_RENAME
         : !strcmp(kind, "renamed") ? DISK_GATE_RENAMED
         : !strcmp(kind, "retry") ? DISK_GATE_RETRY
         : !strcmp(kind, "temp") ? DISK_GATE_TEMP : DISK_GATE_NONE;
      disk_lock();
      if (!gate || disk_armed)
         host_fail("invalid or already armed gate: %s", action);
      else
      {
         host_path(disk_hold_path, sizeof(disk_hold_path), target);
         disk_arm_id++;
         disk_armed = gate;
      }
      disk_unlock();
   }
   else if (words == 3 && !strcmp(op, "fault")
         && (!strcmp(kind, "short") || !strcmp(kind, "rename")
            || !strcmp(kind, "short-worker") || !strcmp(kind, "write-once")))
   {
      disk_lock();
      host_path(disk_fault_path, sizeof(disk_fault_path), target);
      disk_fault = !strcmp(kind, "short") ? DISK_FAULT_SHORT
         : !strcmp(kind, "short-worker") ? DISK_FAULT_WORKER_SHORT
         : !strcmp(kind, "write-once") ? DISK_FAULT_WRITE_ONCE : DISK_FAULT_RENAME;
      disk_unlock();
   }
#ifdef HAVE_THREADS
   else if (words == 3 && !strcmp(op, "fault")
         && (!strcmp(kind, "write-worker")
            || !strncmp(kind, "write-worker:", 13)))
   {
      unsigned count = 1;
      if (kind[12] == ':')
      {
         char *end;
         unsigned long parsed = strtoul(kind + 13, &end, 10);
         if (end == kind + 13 || *end || !parsed
               || parsed > ARRAY_SIZE(disk_fault_gens))
         {
            host_fail("invalid write-worker fault count: %s", kind);
            return;
         }
         count = (unsigned)parsed;
      }
      disk_lock();
      host_path(disk_fault_path, sizeof(disk_fault_path), target);
      disk_fault = DISK_FAULT_WORKER_WRITE;
      disk_fault_left = count;
      disk_fault_gen_num = 0;
      disk_fault_retry_pending = false;
      disk_unlock();
      run.worker_write_faulted = true;
   }
#endif
   else if (words == 3 && !strcmp(op, "fault")
         && (!strcmp(kind, "recovery-once") || !strcmp(kind, "recovery-streak")))
   {
      if (!run.recovery_attempts || disk_recovery.primary[0] || run.autosave
            || target[0] != '/' || host_path(disk_recovery.primary,
               sizeof(disk_recovery.primary), target) >= sizeof(disk_recovery.primary))
         host_fail("invalid recovery stream fault: %s", action);
      else
         disk_recovery.fault = !strcmp(kind, "recovery-once")
            ? DISK_RECOVERY_ONCE : DISK_RECOVERY_STREAK;
   }
   else if (words == 2 && !strcmp(op, "fault") && !strcmp(kind, "clear"))
   {
      disk_lock();
      disk_fault = DISK_FAULT_NONE;
      disk_recovery.fault = DISK_RECOVERY_OFF;
      disk_unlock();
   }
   else
      host_fail("unknown host action: %s", action);
}

static void host_frame(const char *text)
{
   unsigned i;
   run.frame++;
   host_check_absences();
   for (i = 0; i < smc.num_events && !run.stopped && !run.finding[0]; i++)
   {
      const struct smc_event *event = &smc.events[i];
      if (event->act == SMC_ACT_HOST && (event->period
            ? run.frame % event->period == 0 : run.frame == event->frame))
         host_action(event->data.host, text);
   }
   if (run.stopped || run.finding[0])
      return;
#ifdef HAVE_THREADS
   if (run.autosave)
      autosave_check();
#endif
   event_save_items_fill(false);
#ifdef HAVE_THREADS
   if (run.autosave)
      autosave_lock();
#endif
   runloop_st.in_core_frame = true;
   retro_run();
   runloop_st.in_core_frame = false;
   if (!run.stopped)
      ran(smc.fps);
#ifdef HAVE_THREADS
   if (run.autosave)
      autosave_unlock();
#endif
}

static bool host_image_contract(char **words, unsigned n)
{
   struct host_image *image;
   struct host_selector selector;
   int stop;
   if (n != 7 || run.num_images == HOST_CONTRACTS
          || (stop = smc_name(host_stops, words[2])) < 0
          || stop == HOST_RESTART
          || !host_select(words[3], &selector)
          || ((stop == HOST_PENDING || stop == HOST_ORPHAN)
             && selector.location != HOST_PATH))
      return false;
   if (stop == HOST_BEFORE_SAVE)
      run.before_save = true;
   image = &run.images[run.num_images++];
   image->stop = (enum host_stop)stop;
   image->gen = (unsigned)strtoul(words[5], NULL, 10);
   image->segments = host_segments(image->sizes, words[6]);
   return image->segments
      && strlcpy(image->path, words[3], sizeof(image->path)) < sizeof(image->path)
      && strlcpy(image->item, words[4], sizeof(image->item)) < sizeof(image->item);
}

static bool host_absence_contract(char **words, unsigned n)
{
   char *end;
   unsigned long frame;
   struct host_selector selector;
   struct host_absence *absence;
   if (n != 4 || run.num_absent == HOST_CONTRACTS
         || !host_select(words[3], &selector) || !isdigit((unsigned char)words[2][0]))
      return false;
   frame = strtoul(words[2], &end, 10);
   if (!frame || frame > UINT_MAX || *end)
      return false;
   absence = &run.absent[run.num_absent++];
   absence->frame = (unsigned)frame;
   return strlcpy(absence->path, words[3], sizeof(absence->path))
      < sizeof(absence->path);
}

static bool host_registration_contract(char **words, unsigned n)
{
   struct host_registration *registration;
   unsigned callback;
   if (n != 5 || run.num_expected == HOST_CONTRACTS
         || (strcmp(words[4], "accepted") && strcmp(words[4], "refused")))
      return false;
   callback = !strcmp(words[3], "-") ? 0 : smc_enum(smc_cb_names, words[3]);
   if (callback > SMC_CB_UNLOAD)
      return false;
   registration = &run.expected[run.num_expected++];
   registration->frame = (unsigned)strtoul(words[2], NULL, 10);
   registration->callback = callback;
   registration->accepted = !strcmp(words[4], "accepted");
   return true;
}

static bool host_reload_contract(char **words, unsigned n)
{
   unsigned i;
   char *end;
   unsigned long gen;
   struct host_reload *reload;
   if ((n != 4 && n != 5) || run.num_reloads == ARRAY_SIZE(run.reloads)
         || !isdigit((unsigned char)words[3][0])
         || (n == 5 && words[4][0] != '/'))
      return false;
   for (i = 0; i < run.num_reloads; i++)
      if (!strcmp(run.reloads[i].item, words[2]))
         return false;
   errno = 0;
   gen = strtoul(words[3], &end, 10);
   if (*end || errno == ERANGE || gen > UINT32_MAX)
      return false;
   reload = &run.reloads[run.num_reloads++];
   reload->gen = (unsigned)gen;
   return strlcpy(reload->item, words[2], sizeof(reload->item)) < sizeof(reload->item)
      && (n == 4 || strlcpy(reload->path, words[4], sizeof(reload->path))
         < sizeof(reload->path));
}

static bool host_expect(char **words, unsigned n)
{
   unsigned i;
   if (n < 2)
      return false;
   if (!strcmp(words[1], "image"))
      return host_image_contract(words, n);
   if (n >= 3 && !strcmp(words[1], "l1") && !strcmp(words[2], "image"))
      return host_image_contract(words + 1, n - 1);
#ifdef HAVE_THREADS
   if (n == 4 && !strcmp(words[1], "l1") && !strcmp(words[2], "retired-write"))
      return !run.retired_path[0] && words[3][0] == '/'
         && host_path(run.retired_path, sizeof(run.retired_path), words[3])
            < sizeof(run.retired_path);
#endif
   if (!strcmp(words[1], "absent"))
      return host_absence_contract(words, n);
   if (!strcmp(words[1], "register"))
      return host_registration_contract(words, n);
   if (!strcmp(words[1], "load"))
      return host_reload_contract(words, n);
   if (!strcmp(words[1], "drain"))
      return n == 3 && !run.drain_temp[0] && words[2][0] == '/'
         && strlcpy(run.drain_temp, words[2], sizeof(run.drain_temp))
            < sizeof(run.drain_temp);
   if (!strcmp(words[1], "unreadable-notice"))
      return n == 3 && !run.unreadable_notice[0]
         && strlcpy(run.unreadable_notice, words[2], sizeof(run.unreadable_notice))
            < sizeof(run.unreadable_notice);
   for (i = 1; i < n; i++)
   {
      char *eq = strchr(words[i], '=');
      char *end;
      unsigned j;
      long count;
      if (!eq)
         return false;
      *eq = '\0';
      count = strtol(eq + 1, &end, 10);
      if (end == eq + 1 || *end || count < 0 || count > INT_MAX)
         return false;
      for (j = 0; j < HOST_COUNTS; j++)
         if (!strcmp(words[i], host_counts[j]))
            break;
      if (j < HOST_COUNTS)
         run.counts[j] = (int)count;
      else if (!strcmp(words[i], "faults"))
         run.wanted_faults = (int)count;
      else if (!strcmp(words[i], "final-faults"))
         run.wanted_final_faults = (int)count;
      else if (!strcmp(words[i], "recovery-attempts") && count && !run.recovery_attempts)
         run.recovery_attempts = (unsigned)count;
      else if (!strcmp(words[i], "undo-attempts") && (count == 1 || count == 2)
            && !run.undo_attempts)
         run.undo_attempts = (unsigned)count;
      else
         return false;
   }
   return true;
}

static void host_preseed(char **words, unsigned n)
{
   struct host_image image;
   unsigned char *bytes;
   size_t len;
   char parent[sizeof(image.path)];
   if (n != 6 || strlcpy(image.item, words[3], sizeof(image.item)) >= sizeof(image.item)
         || !(image.segments = host_segments(image.sizes, words[5])))
   {
      host_fail("invalid pre line");
      return;
   }
   if (!strcmp(words[1], "file") && words[2][0] == '/'
         && strlen(words[2]) < sizeof(image.path))
      host_path(image.path, sizeof(image.path), words[2]);
   else if (!strcmp(words[1], "put") && strlen(words[2]) <= 24)
      snprintf(image.path, sizeof(image.path), "/s/%s.%s", run.name, words[2]);
   else
   {
      host_fail("invalid pre target: %s", words[2]);
      return;
   }
   image.gen = (unsigned)strtoul(words[4], NULL, 10);
   bytes = host_stamp(&image, &len);
   fill_pathname_basedir(parent, image.path, sizeof(parent));
   if (!bytes || !strcmp(image.path, run.content) || !path_mkdir(parent)
         || !smc_host_write(image.path, bytes, len))
      host_fail("can't preseed %s", image.path);
   free(bytes);
}

static bool host_setup(const char *text, bool l3)
{
   static const char initial_log[] = "expect initial-log ";
   static const char restart_log[] = "expect restart-log ";
   char *line, *copy = strdup(text);
   if (!copy)
   {
      host_fail("can't read scenario expectations");
      return false;
   }
   /* The seed belongs to the row even when its preloads precede 'seed'. */
   for (line = copy; line; )
   {
      char *next = strchr(line, '\n');
      const char *key = line + strspn(line, " \t");
      if (key[0] && !strncmp(key, "seed", 4)
            && (key[4] == ' ' || key[4] == '\t'))
         smc.seed = (uint32_t)strtoul(key + 4, NULL, 0);
      line = next ? next + 1 : NULL;
   }
   for (line = copy; line && !run.finding[0]; )
   {
      char *words[16];
      char *next = strchr(line, '\n');
      const char *key = line + strspn(line, " \t");
      unsigned n;
      bool restarting;
      if (next)
         *next++ = '\0';
      restarting = !strncmp(key, restart_log, sizeof(restart_log) - 1);
      if (restarting || !strncmp(key, initial_log, sizeof(initial_log) - 1))
      {
         struct host_log_contract *log = restarting ? &run.restart_log : &run.initial_log;
         const char *marker = key + (restarting ? sizeof(restart_log) : sizeof(initial_log)) - 1;
         size_t len = strcspn(marker, "\r#");
         while (len && isspace((unsigned char)marker[len - 1]))
            len--;
         if (!len || len >= sizeof(log->markers[0])
               || log->count == ARRAY_SIZE(log->markers))
            host_fail("invalid %s log expectation", restarting ? "restart" : "initial");
         else
         {
            char *out = log->markers[log->count++];
            memcpy(out, marker, len);
            out[len] = '\0';
         }
         line = next;
         continue;
      }
      n = smc_split(line, words, ARRAY_SIZE(words));
      if (l3 && n >= 3 && !strcmp(words[0], "expect")
            && !strcmp(words[1], "l3"))
      {
         line = next;
         continue;
      }
      if (n == 2 && !strcmp(words[0], "expect") && !strcmp(words[1], "content"))
      {
         run.content_fixture = text;
         if (!smc_host_write(run.content, text, strlen(text)))
            host_fail("can't preseed content fixture: %s", run.content);
      }
      else if (n && !strcmp(words[0], "expect") && !host_expect(words, n))
         host_fail("invalid expect line");
      else if (n == 2 && !strcmp(words[0], "autosave"))
         run.autosave = !strcmp(words[1], "1");
#ifdef HAVE_THREADS
      else if (n == 4 && !strcmp(words[0], "pre") && !strcmp(words[1], "fault")
            && smc_name(host_start_faults, words[2]) >= 0)
      {
         if (run.worker_path[0] || words[3][0] != '/'
               || host_path(run.worker_path, sizeof(run.worker_path), words[3])
                  >= sizeof(run.worker_path))
            host_fail("invalid worker-start fault target: %s", words[3]);
         else
            run.start_alloc = (enum host_start_alloc)smc_name(host_start_faults, words[2]);
      }
#endif
      else if (n == 4 && !strcmp(words[0], "pre") && !strcmp(words[1], "fault")
            && !strcmp(words[2], "read") && words[3][0] == '/'
            && strlen(words[3]) < sizeof(disk_fault_path)
            && disk_fault == DISK_FAULT_NONE)
      {
         host_path(disk_fault_path, sizeof(disk_fault_path), words[3]);
         disk_fault = DISK_FAULT_READ;
      }
      else if (n && !strcmp(words[0], "pre"))
         host_preseed(words, n);
      line = next;
   }
   free(copy);
   disk_recovery.metadata = run.recovery_attempts != 0;
   if (run.restart_log.count && !run.num_reloads)
      host_fail("restart log requires a load expectation");
#ifdef HAVE_THREADS
   run.worker_mtime = disk_mtime;
   if (run.worker_path[0] && (!run.autosave || !run.num_reloads))
      host_fail("worker-start fault requires autosave and a load expectation");
   if (run.retired_path[0] && !run.before_save)
      host_fail("retired-write requires before-save images");
#endif
   return !run.finding[0];
}

static bool host_tag(const char *tags, const char *name)
{
   size_t n = strlen(name);
   while (*tags && *tags != '\n')
   {
      while (*tags != '\n' && isspace((unsigned char)*tags))
         tags++;
      if (!strncmp(tags, name, n) && (!tags[n] || isspace((unsigned char)tags[n])))
         return true;
      while (*tags && !isspace((unsigned char)*tags))
         tags++;
   }
   return false;
}

static bool host_golden_row(const char *row, const char *name, bool threads)
{
   size_t len = strlen(name);
   for (; row; )
   {
      const char *end = strchr(row, '\n');
      if (!strncmp(row, "row ", 4))
      {
         const char *id = row + 4 + strspn(row + 4, " \t");
         if (!strncmp(id, name, len) && isspace((unsigned char)id[len])
               && host_tag(id + len, "golden")
               && !host_tag(id + len, "l3-only")
               && (threads || !host_tag(id + len, "threads")))
            return true;
      }
      row = end ? end + 1 : NULL;
   }
   return false;
}

static bool host_parse_golden(char *text, const char *table,
      struct host_golden_entry **result)
{
   struct host_golden_entry *entries, *entry;
   char *line;
   size_t capacity = 2;
   for (line = text; (line = strchr(line, '\n')); line++)
      capacity++;
   if (!(entries = calloc(capacity, sizeof(*entries))))
      return false;
   entry = entries;
   for (line = text; line; )
   {
      char *words[HOST_COUNTS + 3];
      char *next = strchr(line, '\n');
      unsigned n, i;
      struct host_golden_entry *previous;
      if (next)
         *next++ = '\0';
      n = smc_split(line, words, ARRAY_SIZE(words));
      line = next;
      if (!n)
         continue;
      if (n != HOST_COUNTS + 2
            || (strcmp(words[1], "threads") && strcmp(words[1], "nothreads")))
      {
         fprintf(stderr, "invalid golden entry: %s\n", words[0]);
         goto invalid;
      }
      entry->threads = !strcmp(words[1], "threads");
      if (strlcpy(entry->name, words[0], sizeof(entry->name)) >= sizeof(entry->name)
            || !host_golden_row(table, entry->name, entry->threads))
      {
         fprintf(stderr, "stale golden entry: %s %s\n", words[0], words[1]);
         goto invalid;
      }
      for (previous = entries; previous < entry; previous++)
         if (previous->threads == entry->threads && !strcmp(previous->name, entry->name))
         {
            fprintf(stderr, "duplicate golden entry: %s %s\n", words[0], words[1]);
            goto invalid;
         }
      for (i = 0; i < HOST_COUNTS; i++)
      {
         char *end;
         long count;
         errno = 0;
         count = strtol(words[i + 2], &end, 10);
         if (end == words[i + 2] || *end || errno == ERANGE || count < 0 || count > INT_MAX)
         {
            fprintf(stderr, "invalid golden count: %s %s %s\n",
                  words[0], words[1], words[i + 2]);
            goto invalid;
         }
         entry->counts[i] = (int)count;
      }
      entry++;
   }
   *result = entries;
   return true;

invalid:
   free(entries);
   return false;
}

static void host_golden(const struct host_golden_entry *entry)
{
   bool threads = !strcmp(HOST_BUILD, "threads");
   for (; entry && entry->name[0]; entry++)
      if (entry->threads == threads && !strcmp(entry->name, run.name))
      {
         run.golden = entry->counts;
         return;
      }
   host_fail("missing golden counts for %s", HOST_BUILD);
}

static void host_check_results(void)
{
   unsigned i;
#ifdef HAVE_THREADS
   if (run.worker_path[0] && (!run.worker_failed_checked
            || run.stop != HOST_SETTLED || !run.audit_restart))
      host_fail("missing worker-start failure or periodic publication checkpoint");
   if (run.worker_write_faulted && (!run.worker_recovered_checked
            || run.stop != HOST_SETTLED || !run.audit_restart))
      host_fail("missing worker-write recovery checkpoint");
   if ((run.gen_skipped_checked || run.gen_stuck_checked)
         && (!run.gen_published_checked || run.stop != HOST_SETTLED
            || !run.audit_restart))
      host_fail("missing stuck-generation publication checkpoint");
   if ((run.gen_init_checked || run.gen_steps_checked)
         && (!run.gen_final_checked || run.gen_steps_checked != 3
            || run.stop != HOST_SETTLED || !run.audit_restart))
      host_fail("missing generation wrap/backwards final checkpoint");
   if (run.check_torn_after_join
         || (run.torn_checked && (run.stop != HOST_SETTLED || !run.audit_restart)))
      host_fail("missing snapshot-cap post-join or settled checkpoint");
   if (run.burst_checked && (run.stop != HOST_SETTLED || !run.audit_restart))
      host_fail("missing burst-cadence settled or restart audit checkpoint");
#endif
   if (run.portmove_init_checked
         && (!run.portmove_save_checked || !run.portmove_worker_checked
            || !run.portmove_final_checked || run.stop != HOST_CLOSE
            || !run.audit_restart))
      host_fail("missing portmove checkpoint or close audit");
   if (run.recovery_attempts && (run.recovery_failures != run.recovery_attempts
            || !run.recovery_retried || run.stop != HOST_SETTLED))
      host_fail("missing recovery Save Files failure or retry checkpoint");
   if (run.recovery_attempts && run.recovery_names != (run.recovery_reloaded ? 2 : 0))
      host_fail("unexpected number of named recovery warnings: %u", run.recovery_names);
   if (run.undo_attempts && (!run.undo_retried || run.stop != HOST_SETTLED))
      host_fail("missing undo save failure, release or retry checkpoint");
   if (run.wanted_final_faults >= 0
         && (run.stop != HOST_CLOSE || !run.final_checked))
      host_fail("%s: missing final save checkpoint", host_stops[run.stop]);
   if (run.initial_log.seen < run.initial_log.count)
      host_fail("missing initial log: %s", run.initial_log.markers[run.initial_log.seen]);
   for (i = 0; i < run.num_absent; i++)
      if (!run.absent[i].checked)
         host_fail("missing absence check before frame %u: %s",
               run.absent[i].frame, run.absent[i].path);
   for (i = 0; i < run.num_images; i++)
      if (run.images[i].stop == HOST_RETRY && !run.retry_checked
            && !(run.undo_retried && run.undo_published))
         host_fail("missing retry checkpoint for %s", run.images[i].path);
   if (!run.observed_registrations || !run.registered[0].accepted)
      host_fail("initial registration was not accepted");
   if (run.num_expected && run.num_expected != run.observed_registrations)
      host_fail("%u registrations, expected %u", run.observed_registrations,
            run.num_expected);
   for (i = 0; i < run.num_expected && i < run.observed_registrations; i++)
   {
      struct host_registration *got = &run.registered[i];
      struct host_registration *want = &run.expected[i];
      if (got->frame != want->frame || got->callback != want->callback
            || got->accepted != want->accepted)
         host_fail("registration %u: frame %u callback %s %s, expected frame "
               "%u callback %s %s", i + 1, got->frame, smc_cb_names[got->callback],
               got->accepted ? "accepted" : "refused", want->frame,
               smc_cb_names[want->callback], want->accepted ? "accepted" : "refused");
   }
   for (i = 0; i < HOST_COUNTS; i++)
   {
      if (run.counts[i] >= 0 && (unsigned)run.counts[i] != run.got[i])
         host_fail("%s: %s=%u, expected %d", host_stops[run.stop],
               host_counts[i], run.got[i], run.counts[i]);
      if (run.benign && run.got[i])
         host_fail("%s: benign row %s=%u, expected 0", host_stops[run.stop],
               host_counts[i], run.got[i]);
      if (run.golden && (unsigned)run.golden[i] != run.got[i])
         host_fail("%s: %s=%u, golden %d", host_stops[run.stop],
               host_counts[i], run.got[i], run.golden[i]);
   }
}

static void host_check_reload(const struct host_reload *reload)
{
   unsigned i;
   size_t len;
   char path[sizeof(reload->path)];
   unsigned char *expected;
   const struct host_image *image = NULL;
   const struct smc_item *item = smc_find(reload->item);
   if (*reload->path)
   {
      host_path(path, sizeof(path), reload->path);
      if (!item || strcmp(item->disk_path, path))
      {
         host_fail("restart: %s resolved to %s, expected %s",
               reload->item, item && *item->disk_path ? item->disk_path : "(none)", path);
         return;
      }
   }
   for (i = 0; i < run.num_images; i++)
      if (run.images[i].stop == run.stop && run.images[i].gen == reload->gen
            && (!*reload->path || !strcmp(run.images[i].path, reload->path))
            && !strcmp(run.images[i].item, reload->item))
      {
         if (image)
         {
            host_fail("restart: ambiguous image for %s generation %u",
                  reload->item, reload->gen);
            return;
         }
         image = &run.images[i];
      }
   if (!image)
   {
      host_fail("restart: no image contract for %s generation %u",
            reload->item, reload->gen);
      return;
   }
   expected = host_stamp(image, &len);
   if (!expected || !item || item->len != len || memcmp(item->mem, expected, len))
      host_fail("restart: %s did not load generation %u (%lu bytes) from %s",
            reload->item, reload->gen, (unsigned long)len, image->path);
   free(expected);
}

static void host_restart(const char *text)
{
   static const char restart[] = "restart\n";
   size_t len = strlen(text);
   char *line, *copy = malloc(sizeof(restart) + len);
   if (!copy)
   {
      host_fail("can't make restart scenario");
      return;
   }
   memcpy(copy, restart, sizeof(restart) - 1);
   memcpy(copy + sizeof(restart) - 1, text, len + 1);
   /* Remove scripts before registration, where load callbacks already run. */
   for (line = copy; line; )
   {
      char *next = strchr(line, '\n');
      char *key = line + strspn(line, " \t");
      size_t token = strcspn(key, " \t\r\n");
      if ((token == 2 && !strncmp(key, "at", token))
            || (token == 5 && !strncmp(key, "every", token)))
         memset(key, ' ', next ? (size_t)(next - key) : strlen(key));
      line = next ? next + 1 : NULL;
   }
   run.frame = 0;
   run.autosave = false;
   run.restarting = true;
   if (host_load(copy))
   {
      unsigned i;
      for (i = 0; i < run.num_reloads; i++)
         host_check_reload(&run.reloads[i]);
      if (run.audit_restart)
      {
         disk_lock();
         host_check_disk(HOST_RESTART);
         disk_unlock();
      }
      host_close(false);
#ifdef HAVE_THREADS
      if (run.worker_path[0] || run.check_worker_mtime)
      {
         disk_lock();
         if (disk_mtime != run.worker_mtime)
            host_fail("%s: disk write during teardown or read-only restart",
                  run.worker_path[0] ? "worker-start" : "worker");
         host_check_disk(HOST_RESTART);
         disk_unlock();
      }
#endif
   }
   if (run.restart_log.seen < run.restart_log.count)
      host_fail("missing restart log: %s", run.restart_log.markers[run.restart_log.seen]);
   free(copy);
}

static bool host_row(const char *name, const char *tags, const char *text,
      const struct host_golden_entry *golden, FILE *record)
{
   unsigned i;
   bool measured = host_tag(tags, "golden");
   memset(&run, 0, sizeof(run));
   run.name = name;
   run.benign = host_tag(tags, "benign");
   run.wanted_faults = -1;
   run.wanted_final_faults = -1;
   for (i = 0; i < HOST_COUNTS; i++)
      run.counts[i] = -1;
   host_content(name);
   disk_reset();
   disk_mkdir("/");
   disk_mkdir("/s");
   disk_mkdir("/c");
   disk_mkdir("/c/absolute");
   disk_mkdir("/sys");
   disk_mkdir("/cfg");
   disk_mkdir("/app");
   memset(&runloop_st, 0, sizeof(runloop_st));
   memset(&video_st, 0, sizeof(video_st));
   host_errors = 0;
   host_notices = 0;
   retro_set_environment(host_environ);
   retro_init();
   if (host_setup(text, host_tag(tags, "l3")) && host_load(text))
   {
      unsigned frames = smc.frames ? smc.frames : 60;
      while ((smc.frame < frames || smc.park) && !run.stopped && !run.shutdown
            && !run.finding[0])
         host_frame(text);
      if (!run.finding[0])
         host_check_held_close();
#ifdef HAVE_THREADS
      disk_lock();
      run.fake_clock = false;
      disk_unlock();
#endif
      host_close(!run.stopped && !run.finding[0]);
       disk_frozen = false;
       if (!run.stopped && !run.finding[0])
          host_observe(HOST_CLOSE);
       if (run.recovery_disk && run.recovery_retried && !run.finding[0])
          host_recovery_reload(text);
      if (measured && !record)
         host_golden(golden);
      host_check_results();
      if (run.num_reloads && !run.finding[0])
         host_restart(text);
   }
   retro_deinit();
   for (i = 0; i < ARRAY_SIZE(disk_undo.images); i++)
      free(disk_undo.images[i]);
   if (run.recovery_disk)
   {
      for (i = 0; i < DISK_FILES; i++)
         disk_unlink(&run.recovery_disk[i]);
      free(run.recovery_disk);
   }
   printf("%s %-24s undo=%u rec=%u notices=%u errs=%u %s%s\n",
         run.finding[0] ? "FAIL" : "ok  ", name, run.got[0], run.got[1],
         run.got[2], run.got[3], run.stop == HOST_CLOSE ? "" : "K ",
         run.finding);
   if (record && measured)
      fprintf(record, "%s %s %u %u %u %u\n", name, HOST_BUILD,
            run.got[0], run.got[1], run.got[2], run.got[3]);
   return !run.finding[0];
}

static char *host_read(const char *path)
{
   FILE *f = fopen(path, "rb");
   char *text = NULL;
   long size;
   if (!f)
      return NULL;
   if (!fseek(f, 0, SEEK_END) && (size = ftell(f)) >= 0
         && !fseek(f, 0, SEEK_SET) && (text = malloc((size_t)size + 1)))
   {
      if (fread(text, 1, (size_t)size, f) != (size_t)size)
      {
         free(text);
         text = NULL;
      }
      else
         text[size] = '\0';
   }
   fclose(f);
   return text;
}

int main(int argc, char **argv)
{
   const char *table = NULL, *only = NULL, *areas = NULL;
   const char *golden_path = NULL, *record_path = NULL;
   char *text, *row;
   struct host_golden_entry *golden = NULL;
   FILE *record = NULL;
   unsigned rows = 0, findings = 0, skipped = 0;
   bool soak = false;
   int i;
   for (i = 1; i < argc; i++)
   {
      if (!strcmp(argv[i], "--only") && i + 1 < argc)
         only = argv[++i];
      else if (!strcmp(argv[i], "--area") && i + 1 < argc)
         areas = argv[++i];
      else if (!strcmp(argv[i], "--golden") && i + 1 < argc)
         golden_path = argv[++i];
      else if (!strcmp(argv[i], "--record") && i + 1 < argc)
         record_path = argv[++i];
      else if (!strcmp(argv[i], "--soak"))
         soak = true;
      else if (!strcmp(argv[i], "-v"))
         verbose = true;
      else if (*argv[i] != '-' && !table)
         table = argv[i];
      else
      {
         fprintf(stderr, "invalid save matrix argument: %s\n", argv[i]);
         return 2;
      }
   }
   if (!table)
      table = "scenarios.smt";
   if (!golden_path && !strcmp(table, "scenarios.smt"))
      golden_path = "golden.txt";
   if (!(text = host_read(table)))
   {
      fprintf(stderr, "cannot read scenario table %s\n", table);
      return 2;
   }
   if (golden_path && !record_path)
   {
      char *golden_text = host_read(golden_path);
      bool valid = golden_text && host_parse_golden(golden_text, text, &golden);
      if (!golden_text)
         fprintf(stderr, "cannot read golden file %s\n", golden_path);
      free(golden_text);
      if (!valid)
      {
         free(text);
         return 2;
      }
   }
   if (record_path && !(record = fopen(record_path, "w")))
   {
      fprintf(stderr, "cannot write counts to %s\n", record_path);
      free(text);
      return 2;
   }
#ifdef HAVE_THREADS
   disk_main = sthread_get_current_thread_id();
   disk_mutex = slock_new();
   disk_cond = scond_new();
   if (!disk_mutex || !disk_cond)
      return 2;
#endif
   disk_init();
#ifdef HAVE_THREADS
   disk_decode_gen = host_decode_gen;
#endif
   row = !strncmp(text, "row ", 4) ? text : strstr(text, "\nrow ");
   if (row && *row == '\n')
      row++;
   while (row)
   {
      char name[48];
      char *body = strchr(row, '\n');
      char *next = body ? strstr(body, "\nrow ") : NULL;
      if (!body)
         break;
      *body++ = '\0';
      if (next)
         *next++ = '\0';
      if (sscanf(row + 4, "%47s", name) == 1)
      {
         const char *tags = row + 4 + strspn(row + 4, " \t") + strlen(name);
         if ((!only || !strcmp(name, only)) && (!areas
               || strchr(areas, toupper((unsigned char)name[0]))))
         {
            const char *skip = NULL;
            if (host_tag(tags, "l3-only"))
               skip = "l3-only";
            else if (!soak && host_tag(tags, "soak"))
               skip = "soak";
#ifndef HAVE_THREADS
            else if (host_tag(tags, "threads"))
               skip = "threads";
#endif
            if (skip)
            {
               printf("skip %-24s %s\n", name, skip);
               skipped++;
            }
            else
            {
               rows++;
               if (!host_row(name, tags, body, golden, record))
                  findings++;
            }
         }
      }
      row = next;
   }
   if (record && fclose(record))
      findings++;
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, NULL);
   disk_reset();
#ifdef HAVE_THREADS
   scond_free(disk_cond);
   slock_free(disk_mutex);
#endif
   free(golden);
   free(text);
   if (!rows && !skipped)
      fprintf(stderr, "no matching rows\n");
   printf("save_matrix_test (%s): %u rows, %u findings\n",
         HOST_BUILD, rows, findings);
   return findings || !rows;
}
