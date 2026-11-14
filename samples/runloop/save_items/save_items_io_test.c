/* save.c's side of the save items over real files: each item's file
 * read at load and written whole at a save of the files, through
 * content_save_image(). save.c and save_items.c are included, so their
 * allocations can fail on demand; the core's memory, the logger and
 * notices are stubbed. */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <file/file_path.h>
#include <lists/dir_list.h>
#include <vfs/vfs_implementation.h>
#include <errno.h>
#include <retro_timers.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* Mallocs of fail_malloc_size bytes (all but the first fail_malloc_after),
 * save.c's callocs and reallocs and save_items.c's reallocs fail while
 * these are set. */
static size_t fail_malloc_size;
static unsigned fail_malloc_after;
static bool fail_callocs;
static bool fail_save_reallocs;
static bool fail_items_reallocs;
/* save.c's reallocs to fail_realloc_size bytes fail */
static size_t fail_realloc_size;

static void *io_test_malloc(size_t len)
{
   if (fail_malloc_size && len == fail_malloc_size)
   {
      if (!fail_malloc_after)
         return NULL;
      fail_malloc_after--;
   }
   return malloc(len);
}

static void *io_test_calloc(size_t n, size_t len)
{
   if (fail_callocs)
      return NULL;
   return calloc(n, len);
}

static void *io_test_save_realloc(void *ptr, size_t len)
{
   if (fail_save_reallocs || (len && len == fail_realloc_size))
      return NULL;
   return realloc(ptr, len);
}

static void *io_test_items_realloc(void *ptr, size_t len)
{
   if (fail_items_reallocs)
      return NULL;
   return realloc(ptr, len);
}

/* Main thread: names save.c resolved */
static unsigned resolves;

static char *io_test_realpath(char *s, size_t len, bool symlinks)
{
   resolves++;
   return path_resolve_realpath(s, len, symlinks);
}

static char *io_test_realpath_weak(char *s, size_t len)
{
   resolves++;
   return path_resolve_realpath_weak(s, len);
}

#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <retro_atomic.h>

/* While set, the next thread save.c starts waits to run until it is
 * cleared: a copy job held before it takes its image. */
static retro_atomic_int_t thread_start_hold =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static void (*held_start_fn)(void*);

static void held_start(void *data)
{
   while (retro_atomic_load_acquire_int(&thread_start_hold))
      retro_sleep(1);
   held_start_fn(data);
}

/* While set, the next thread save.c starts has ended before
 * sthread_create() returns: a copy job closed before the save hands it
 * anything. */
static bool thread_start_run;
static retro_atomic_int_t thread_ran = RETRO_ATOMIC_INT_INITIALIZER(0);
static void (*ran_start_fn)(void*);

static void ran_start(void *data)
{
   ran_start_fn(data);
   retro_atomic_store_release_int(&thread_ran, 1);
}

static sthread_t *io_test_sthread_create(void (*fn)(void*), void *data)
{
   if (thread_start_run)
   {
      sthread_t *t;
      thread_start_run = false;
      ran_start_fn     = fn;
      retro_atomic_store_release_int(&thread_ran, 0);
      if ((t = sthread_create(ran_start, data)))
         while (!retro_atomic_load_acquire_int(&thread_ran))
            retro_sleep(1);
      return t;
   }
   if (retro_atomic_load_acquire_int(&thread_start_hold) && !held_start_fn)
   {
      held_start_fn = fn;
      return sthread_create(held_start, data);
   }
   return sthread_create(fn, data);
}
#define sthread_create io_test_sthread_create

/* Set at each join: the close has reached its join. */
static retro_atomic_int_t thread_joined = RETRO_ATOMIC_INT_INITIALIZER(0);

/* Run once, before the next join */
static void (*join_before)(void);

static void io_test_sthread_join(sthread_t *t)
{
   void (*before)(void) = join_before;
   join_before          = NULL;
   if (before)
      before();
   retro_atomic_store_release_int(&thread_joined, 1);
   sthread_join(t);
}
#define sthread_join io_test_sthread_join
#endif
#define malloc io_test_malloc
#define calloc io_test_calloc
#define realloc io_test_save_realloc
#define path_resolve_realpath io_test_realpath
#define path_resolve_realpath_weak io_test_realpath_weak
#define filestream_atomic_in_place test_atomic_in_place
#define filestream_write_file_atomic_synced test_write_atomic_synced
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
void test_commit_wait(retro_eventcount_t *ec, int key);
bool test_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us);
int64_t test_time_usec(void);
#define retro_eventcount_commit_wait test_commit_wait
#define retro_eventcount_commit_wait_timeout test_commit_wait_timeout
#define cpu_features_get_time_usec test_time_usec
#include <retro_atomic.h>
/* A swap of cas_watch runs cas_before once before it */
static retro_atomic_int_t cas_before_armed =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t *cas_watch;
static void (*cas_before)(void);
static bool io_test_cas(retro_atomic_int_t *p, int expected, int desired)
{
   if (     retro_atomic_load_acquire_int(&cas_before_armed)
         && p == cas_watch
         && retro_atomic_cas_int(&cas_before_armed, 1, 0))
      cas_before();
   return retro_atomic_cas_int(p, expected, desired) != 0;
}
/* A count of add_watch runs add_after once, just after it */
static retro_atomic_int_t add_armed = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t *add_watch;
static void (*add_after)(void);
static int io_test_fetch_add(retro_atomic_int_t *p, int v)
{
   int old = retro_atomic_fetch_add_int(p, v);
   if (     retro_atomic_load_acquire_int(&add_armed)
         && p == add_watch
         && retro_atomic_cas_int(&add_armed, 1, 0))
      add_after();
   return old;
}
#undef retro_atomic_fetch_add_int
#define retro_atomic_fetch_add_int(p, v) io_test_fetch_add((p), (v))
#undef retro_atomic_cas_int
#define retro_atomic_cas_int(p, expected, desired) \
   io_test_cas((p), (expected), (desired))
#endif
#include "../../../save.c"
#undef path_resolve_realpath
#undef path_resolve_realpath_weak
#ifdef HAVE_THREADS
#undef sthread_create
#endif
#undef filestream_atomic_in_place
#undef filestream_write_file_atomic_synced
#undef retro_eventcount_commit_wait
#undef retro_eventcount_commit_wait_timeout
#undef cpu_features_get_time_usec
#ifdef HAVE_THREADS
bool retro_eventcount_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us);
retro_time_t cpu_features_get_time_usec(void);
#endif
bool filestream_atomic_in_place(const char *path);
bool filestream_write_file_atomic_synced(const char *path, const void *data,
      int64_t size);
#undef calloc
#undef realloc
#define realloc io_test_items_realloc
#include "../../../save_items.c"
#undef malloc
#undef realloc

#define DIR_S   "s"
#define BACKUPS DIR_S "/backups"
#define BLK     DIR_S "/blk"
#define BIG     8192

static int failures;

#define CHECK(cond, msg) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); \
         failures++; \
      } \
   } while (0)

/* A subsystem ROM's memory, reported as save RAM is */
#define SUB_MEMORY 0x101

/* Save RAM, as the core reports it; RTC only with late_rtc. */
static unsigned char legacy_ram[16];
static unsigned char rtc_ram[8];
static size_t legacy_size;
static bool no_ram;
static bool late_rtc;

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   bool ram   =    (info->id == RETRO_MEMORY_SAVE_RAM
                || info->id == SUB_MEMORY)
             && !no_ram;
   bool rtc   = info->id == RETRO_MEMORY_RTC && late_rtc;
   info->data = ram ? legacy_ram : rtc ? rtc_ram : NULL;
   info->size = ram ? legacy_size : rtc ? sizeof(rtc_ram) : 0;
   return true;
}

#define MAX_LOG 128
static char log_lines[MAX_LOG][PATH_MAX_LENGTH * 2];
/* Copy jobs log at once: each line claims its slot */
static retro_atomic_int_t log_num = RETRO_ATOMIC_INT_INITIALIZER(0);

static void log_line(char level, const char *fmt, va_list ap)
{
   int i = retro_atomic_fetch_add_int(&log_num, 1);
   if (i < MAX_LOG)
   {
      log_lines[i][0] = level;
      vsnprintf(log_lines[i] + 1, sizeof(log_lines[0]) - 1, fmt, ap);
   }
}

void RARCH_LOG(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('I', fmt, ap);
   va_end(ap);
}

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   log_line('W', fmt, ap);
   va_end(ap);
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
   unsigned num  = (unsigned)retro_atomic_load_acquire_int(&log_num);
   CHECK(num < MAX_LOG, "the log filled up");
   for (i = 0; i < num && i < MAX_LOG; i++)
      if (log_lines[i][0] == level && strstr(log_lines[i] + 1, text))
         n++;
   return n;
}

/* Each message is "msg<n> %s|%s", so a notice tells which it was. */
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   static char ring[8][32];
   static unsigned next;
   char *s = ring[next++ & 7];
   snprintf(s, sizeof(ring[0]), "msg%d %%s|%%s", (int)msg);
   return s;
}

#define MAX_NOTICES 32
static int notice_ids[MAX_NOTICES];
static unsigned notice_num;
static char notice_last[256];

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)len;
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
   if (notice_num < MAX_NOTICES)
      notice_ids[notice_num++] = atoi(msg + 3);
   strlcpy(notice_last, msg, sizeof(notice_last));
}

/* runloop.c's notice of a left-out item */
void runloop_save_items_notice(const char *name)
{
   if (notice_num < MAX_NOTICES)
      notice_ids[notice_num++] = name ? MSG_SAVE_ITEM_LEFT_OUT
                                      : MSG_SAVE_ITEMS_REFUSED;
}

/* Notices of @msg shown */
static unsigned notices(enum msg_hash_enums msg)
{
   unsigned i, n = 0;
   for (i = 0; i < notice_num; i++)
      if (notice_ids[i] == (int)msg)
         n++;
   return n;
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

/* A frame the core ran at @fps, as runloop.c counts it */
static void ran(double fps)
{
   runloop_st.core_frames++;
   video_st.av_info.timing.fps = fps;
   event_save_items_ran();
}

bool content_finish_tmp(const char *path, bool ok, bool sync)
{
   return (sync
         ? filestream_finish_atomic_synced(path, ok)
         : filestream_finish_atomic(path, ok)) == 0;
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
   if (     io_test_realpath(s, len, true)
         && (_len = strlen(s)) + 1 >= len)
      _len = strlcpy(s, path, len);
   return _len;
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
   static unsigned char buf[BIG];
   size_t got;
   FILE *f = fopen(path, "rb");
#ifdef _WIN32
   /* Refused while a worker renames over it */
   unsigned i;
   for (i = 0; !f && errno == EACCES && i < 5000; i++)
   {
      retro_sleep(1);
      f = fopen(path, "rb");
   }
#endif
   if (!f)
      return false;
   got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return got == len && !memcmp(buf, data, len);
}

/* The file reads back (raw or rzip) as data. */
static bool reads_as(const char *path, const void *data, size_t len)
{
   void *buf   = NULL;
   int64_t got = 0;
   bool ok;
   if (!rzipstream_read_file(path, &buf, &got))
      return false;
   ok = got == (int64_t)len && !memcmp(buf, data, len);
   free(buf);
   return ok;
}

static bool is_rzip(const char *path)
{
   unsigned char buf[8];
   size_t got;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return got == sizeof(buf) && !memcmp(buf, "#RZIPv", 6);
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

/* The run folder "s", absolute: items name their files by absolute
 * paths. */
static char dir_s[PATH_MAX_LENGTH];
static char srm_path[PATH_MAX_LENGTH];
/* srm_path stands in for a save on smb:// or nfs:// (no rename): the
 * worker writes it in place. */
static bool in_place_srm;

bool test_atomic_in_place(const char *path)
{
   return   (in_place_srm && string_is_equal(path, srm_path))
         || filestream_atomic_in_place(path);
}
static char flash_path[PATH_MAX_LENGTH];
static char card_path[PATH_MAX_LENGTH];
static char cart_path[PATH_MAX_LENGTH];
static char sav_path[PATH_MAX_LENGTH];
static char size_path[PATH_MAX_LENGTH];
static char b_path[PATH_MAX_LENGTH];
static char core_path[PATH_MAX_LENGTH];
static char eep_path[PATH_MAX_LENGTH];
static char card2_path[PATH_MAX_LENGTH];
static char old_srm[PATH_MAX_LENGTH];
static char a_sav[PATH_MAX_LENGTH];
static char b_sav[PATH_MAX_LENGTH];
/* In a folder whose copies cannot be made while block_copies() */
static char blk_srm[PATH_MAX_LENGTH];
static char blk_flash[PATH_MAX_LENGTH];

/* wram then iram, as the item's file holds them */
static unsigned char wram[8];
static unsigned char iram[4];
static unsigned char card[6];
static struct retro_save_segment segs[2];
static struct retro_save_segment card_seg;
static unsigned loaded_calls;
static bool loaded_saw_file;

/* The blob the core keeps */
static unsigned char blob_state[64];
static size_t blob_len;
static size_t blob_short;
static bool blob_refuse;
static bool blob_fail_save;
/* A failing blob_save() writes part of the buffer first */
static bool blob_partial;
static unsigned blob_sizes;
static unsigned blob_saves;

/* Registrations from inside the core's callbacks */
#define REREG_SIZE     1
#define REREG_SAVE     2
#define REREG_SNAPSHOT 4
#define REREG_GENERATION 8
static const struct retro_save_item *rereg_items;
static unsigned rereg_n;
static unsigned rereg_inside;
static unsigned rereg_refusals;
static bool blob_reregister;
static bool in_set;
static unsigned core_calls_in_set;
/* The SET's savefile: the at-call and first-fill checks of save RAM
 * and RTC run with it. Neither is reported at the call. */
static const char *set_savefile;
/* The SET's subsystem content and save folder */
static const struct subsystem_paths *set_subsystem;
static const char *set_savefile_dir;
static bool use_legacy_load;
/* The SET leaves the blob callbacks NULL */
static bool no_blob_callbacks;
static unsigned legacy_refuse_below;
static unsigned legacy_calls;
static unsigned legacy_last_index;
static size_t legacy_last_len;
static bool legacy_reregister;
static bool loaded_reregister;
static bool loaded_reports_rtc;
static unsigned loaded_in_set;
/* get_generation()'s answer when used; can_snapshot()'s, and its calls */
static uint64_t generation;
static bool use_generation;
static bool use_can_snapshot;
static bool snapshot_ready;
static unsigned snapshot_calls;

static bool set_items(const struct retro_save_item *items, unsigned n,
      bool tell);
/* Asked between a registration and its event */
static const char *live_at_register_path;
static bool live_at_register;
static void register_items(const struct retro_save_item *items,
      unsigned n);

static void reregister_inside(unsigned which)
{
   if (rereg_inside != which)
      return;
   rereg_inside = 0;
   if (!set_items(rereg_items, rereg_n, true))
      rereg_refusals++;
}

static size_t RETRO_CALLCONV blob_size(unsigned item)
{
   (void)item;
   if (in_set)
      core_calls_in_set++;
   blob_sizes++;
   reregister_inside(REREG_SIZE);
   return blob_len;
}

static bool RETRO_CALLCONV blob_save(unsigned item, void *buf, size_t len)
{
   (void)item;
   if (in_set)
      core_calls_in_set++;
   blob_saves++;
   reregister_inside(REREG_SAVE);
   if (blob_fail_save)
   {
      if (blob_partial)
         memcpy(buf, "PART", len < 4 ? len : 4);
      return false;
   }
   memcpy(buf, blob_state, blob_short && blob_short < len ? blob_short : len);
   return true;
}

static bool RETRO_CALLCONV blob_load(unsigned item, const void *buf,
      size_t len)
{
   (void)item;
   if (in_set)
      core_calls_in_set++;
   if (blob_reregister)
   {
      blob_reregister = false;
      register_items(rereg_items, rereg_n);
   }
   if (blob_refuse || len > sizeof(blob_state))
      return false;
   memcpy(blob_state, buf, len);
   blob_len = len;
   return true;
}

static uint64_t RETRO_CALLCONV item_generation(unsigned item)
{
   (void)item;
   reregister_inside(REREG_GENERATION);
   return generation;
}

static bool RETRO_CALLCONV item_can_snapshot(unsigned item)
{
   (void)item;
   snapshot_calls++;
   reregister_inside(REREG_SNAPSHOT);
   return snapshot_ready;
}

/* What the core sees when told its buffer is filled */
static void RETRO_CALLCONV item_loaded(unsigned item)
{
   (void)item;
   loaded_calls++;
   if (in_set)
      loaded_in_set++;
   loaded_saw_file = wram[0] == 0x5a && iram[3] == 0xa5;
   if (loaded_reregister)
   {
      loaded_reregister = false;
      register_items(rereg_items, rereg_n);
      if (loaded_reports_rtc)
         late_rtc = true;
   }
}

/* Converts by filling wram with 0x33. */
static bool RETRO_CALLCONV item_legacy_load(unsigned item, unsigned index,
      const char *format, const void *buf, size_t len)
{
   (void)item;
   (void)format;
   (void)buf;
   legacy_calls++;
   legacy_last_index = index;
   legacy_last_len   = len;
   if (index < legacy_refuse_below)
      return false;
   memset(wram, 0x33, sizeof(wram));
   if (legacy_reregister)
   {
      legacy_reregister = false;
      register_items(rereg_items, rereg_n);
   }
   return true;
}

static const unsigned char *image(void)
{
   static unsigned char buf[sizeof(wram) + sizeof(iram)];
   memcpy(buf, wram, sizeof(wram));
   memcpy(buf + sizeof(wram), iram, sizeof(iram));
   return buf;
}

static struct retro_save_item buffer_item(const char *id, const char *path)
{
   struct retro_save_item it;
   memset(&it, 0, sizeof(it));
   it.id            = id;
   it.path          = path;
   it.storage       = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   it.root          = RETRO_SAVE_ROOT_ABSOLUTE;
   it.segments      = segs;
   it.num_segments  = 2;
   it.legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   return it;
}

/* Its own six bytes, to tell a fill of it from one of the others */
static struct retro_save_item card_item(const char *id, const char *path)
{
   struct retro_save_item it = buffer_item(id, path);
   it.segments               = &card_seg;
   it.num_segments           = 1;
   return it;
}

static struct retro_save_item core_item(const char *id, const char *path)
{
   struct retro_save_item it = card_item(id, path);
   it.storage                = RETRO_SAVE_STORAGE_CORE_FILE;
   it.segments               = NULL;
   it.num_segments           = 0;
   return it;
}

static struct retro_save_item blob_item(const char *id, const char *path)
{
   struct retro_save_item it;
   memset(&it, 0, sizeof(it));
   it.id            = id;
   it.path          = path;
   it.storage       = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   it.root          = RETRO_SAVE_ROOT_ABSOLUTE;
   it.legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   return it;
}

/* As runloop.c's SET_SAVE_INTERFACE case does it; false when refused
 * before anything changed. With @tell, the left-out items are taken. */
static bool set_items(const struct retro_save_item *items, unsigned n,
      bool tell)
{
   struct retro_save_interface iface;
   struct retro_save_frontend_interface fi;
   struct save_items_paths paths;
   if (!save_items_can_register())
      return false;
   /* Inside retro_unload_game(): changes nothing (libretro.h) */
   if (save_items_state_get_ptr()->unloading)
      return true;
   memset(&iface, 0, sizeof(iface));
   memset(&paths, 0, sizeof(paths));
   paths.savefile          = set_savefile;
   paths.subsystem         = set_subsystem;
   paths.savefile_dir      = set_savefile_dir;
   iface.interface_version = 1;
   iface.num_items         = n;
   iface.item_size         = sizeof(struct retro_save_item);
   iface.items             = items;
   iface.blob_size         = blob_size;
   iface.blob_save         = blob_save;
   iface.blob_load         = blob_load;
   if (no_blob_callbacks)
   {
      iface.blob_size      = NULL;
      iface.blob_save      = NULL;
      iface.blob_load      = NULL;
   }
   iface.loaded            = item_loaded;
   iface.legacy_load       = use_legacy_load ? item_legacy_load : NULL;
   iface.get_generation    = use_generation ? item_generation : NULL;
   iface.can_snapshot      = use_can_snapshot ? item_can_snapshot : NULL;
   memset(&fi, 0, sizeof(fi));
   fi.interface_version    = 1;
   fi.features             = RETRO_SAVE_FEATURE_LEGACY_LOAD;
   CHECK(save_items_get_frontend_interface(&fi,
            RETRO_SAVE_INSTANCE_PRIMARY), "the frontend interface");
   in_set                  = true;
   CHECK(save_items_register(&iface, &paths), "registration refused");
   if (live_at_register_path)
      live_at_register = content_savefile_is_live(live_at_register_path);
   while (tell && save_items_take_left_out())
      ;
   event_save_items_registered();
   save_items_drop_previous();
   in_set                  = false;
   return true;
}

static void register_items(const struct retro_save_item *items,
      unsigned n)
{
   CHECK(set_items(items, n, true), "cannot register");
}

/* A content load with an empty save file list: lanes that need the
 * .srm and .rtc add them. */
static void relaunch(void)
{
#ifdef HAVE_THREADS
   /* As the frontend's close: writers and copy jobs end first */
   autosave_deinit();
#endif
   event_save_items_deinit();
   save_items_clear();
   path_deinit_savefile();
   save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   memset(legacy_ram, 0, sizeof(legacy_ram));
   legacy_size    = sizeof(legacy_ram);
   no_ram         = false;
   late_rtc       = false;
   set_savefile   = NULL;
   set_subsystem  = NULL;
   set_savefile_dir = NULL;
   use_legacy_load     = false;
   no_blob_callbacks   = false;
   legacy_refuse_below = 0;
   legacy_calls        = 0;
   legacy_last_index   = 0;
   legacy_last_len     = 0;
   legacy_reregister   = false;
   loaded_reregister   = false;
   loaded_reports_rtc  = false;
   loaded_in_set       = 0;
   generation          = 0;
   use_generation      = false;
   use_can_snapshot    = false;
   snapshot_ready      = true;
   snapshot_calls      = 0;
   notice_num     = 0;
   retro_atomic_store_release_int(&log_num, 0);
   loaded_calls   = 0;
   loaded_saw_file = false;
   memset(card, 0, sizeof(card));
   memset(blob_state, 0, sizeof(blob_state));
   blob_len       = 0;
   blob_short     = 0;
   blob_refuse    = false;
   blob_fail_save = false;
   blob_sizes     = 0;
   blob_saves     = 0;
   rereg_items    = NULL;
   rereg_n        = 0;
   rereg_inside   = 0;
   rereg_refusals = 0;
   blob_reregister   = false;
   core_calls_in_set = 0;
   fail_malloc_size  = 0;
   fail_malloc_after = 0;
   fail_callocs      = false;
   card_seg.data  = card;
   card_seg.size  = sizeof(card);
   segs[0].data   = wram;
   segs[0].size   = sizeof(wram);
   segs[1].data   = iram;
   segs[1].size   = sizeof(iram);
   save_items_loading();
   path_init_savefile_new();
}

static void unhook_vfs(void);

/* As relaunch(), with no file left from an earlier lane */
static void start(void)
{
#ifdef HAVE_THREADS
   autosave_deinit();
#endif
   unhook_vfs();
   clear_dir(BACKUPS);
   clear_dir(BLK "/backups");
   /* A file there blocks the folder's copies (block_copies()). */
   path_rmdir(BLK "/backups");
   clear_dir(BLK);
   clear_dir(DIR_S);
   clear_dir("cfg/recovery");
   relaunch();
}

static bool save_files(void)
{
   return event_save_files(true, false, true, true, NULL, NULL);
}

/* Written only when the bytes differ from the file; with no file,
 * only once they differ from what the item held at load. */
static void test_write_on_difference(void)
{
   struct retro_save_item items[1];
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "on_difference: loaded");

   CHECK(save_files(), "on_difference: untouched save failed");
   CHECK(!exists(srm_path), "on_difference: untouched buffer written");

   wram[0] = 1;
   iram[3] = 2;
   CHECK(save_files(), "on_difference: save failed");
   CHECK(holds(srm_path, image(), 12), "on_difference: not written");
   CHECK(logged('I', "unchanged, skipping write") == 0,
         "on_difference: skipped a change");

   CHECK(save_files(), "on_difference: second save failed");
   CHECK(logged('I', "unchanged, skipping write") == 1,
         "on_difference: an unchanged item written again");

   /* An erase back to the bytes it started with still reaches disk. */
   wram[0] = 0;
   iram[3] = 0;
   CHECK(save_files(), "on_difference: erase save failed");
   CHECK(holds(srm_path, image(), 12), "on_difference: erase not written");
   CHECK(notice_num == 0, "on_difference: a notice");
}

/* No file appears for a buffer the game never touched, even at the
 * close; one changed byte writes it. */
static void test_untouched_buffer_no_file(void)
{
   struct retro_save_item items[1];
   start();
   memset(wram, 0xff, sizeof(wram));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "untouched: loaded");
   CHECK(save_files(), "untouched: save failed");
   CHECK(!exists(srm_path), "untouched: a file for an untouched buffer");
   iram[0] = 7;
   CHECK(save_files(), "untouched: save failed after a change");
   CHECK(holds(srm_path, image(), 12), "untouched: change not written");
}

/* Compressed when the user asks, unless the core keeps the file raw;
 * rzip reads a raw file either way. */
static void test_raw_by_default(void)
{
   static const unsigned char zeros[12] = {0};
   struct retro_save_item items[1];
   start();
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_RAW_ONLY;
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 9;
   CHECK(event_save_files(true, true, true, true, NULL, NULL),
         "raw: save failed");
   CHECK(holds(srm_path, image(), 12), "raw: RAW_ONLY compressed");

   start();
   items[0] = buffer_item("srm", srm_path);
   put(srm_path, zeros, sizeof(zeros));
   register_items(items, 1);
   CHECK(event_load_save_files(false), "raw: the raw file not read");
   wram[1] = 9;
   CHECK(event_save_files(true, true, true, true, NULL, NULL),
         "raw: compressed save failed");
   CHECK(is_rzip(srm_path) && reads_as(srm_path, image(), 12),
         "raw: not compressed by default");
   relaunch();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && wram[1] == 9,
         "raw: the compressed file not read back");
}

/* An item at the .srm that names save RAM as its legacy memory: the
 * frontend's own .srm handling neither reads, writes nor autosaves
 * it. */
static void test_legacy_retired(void)
{
   static const unsigned char on_disk[12] = {1, 2, 3, 4, 5, 6, 7, 8,
      9, 10, 11, 12};
   struct retro_save_item items[1];
   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, on_disk, sizeof(on_disk));
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "legacy_retired: save RAM not retired");

   CHECK(event_load_save_files(false), "legacy_retired: not loaded");
   CHECK(!memcmp(image(), on_disk, 12), "legacy_retired: item not filled");
   CHECK(legacy_ram[0] == 0, "legacy_retired: save RAM read the file");

   wram[0]       = 0x42;
   legacy_ram[0] = 0x99;
   save_files();
   CHECK(holds(srm_path, image(), 12),
         "legacy_retired: the file is not the item's image");

#ifdef HAVE_THREADS
   CHECK(autosave_init(false, 1), "legacy_retired: autosave_init");
   CHECK(!autosave_state.list[0], "legacy_retired: a save RAM worker");
   autosave_deinit();
#endif
}

static void fill_bytes(unsigned char *buf, size_t len, unsigned char from)
{
   size_t i;
   for (i = 0; i < len; i++)
      buf[i] = (unsigned char)(from + i);
}

/* Copies in @dir with @reason (or any, with SAVE_BACKUP_REASON_LAST);
 * the last one listed in @newest. */
static unsigned copies(const char *dir, enum save_backup_reason reason,
      char *newest, size_t len)
{
   size_t i;
   unsigned n = 0;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
   {
      struct save_backup_name name;
      if (     !save_backups_parse(path_basename(list->entries[i].name), &name)
            || (reason != SAVE_BACKUP_REASON_LAST && name.reason != reason))
         continue;
      if (newest)
         strlcpy(newest, list->entries[i].name, len);
      n++;
   }
   if (list)
      dir_listing_free(list);
   return n;
}

static unsigned recovered(void)
{
   return copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, NULL, 0);
}

/* Files in @dir (copies or recovery files) holding @data */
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

/* Writes of @path that reached the disk */
static unsigned saved(const char *path)
{
   char line[PATH_MAX_LENGTH + 16];
   snprintf(line, sizeof(line), "Saving \"%s\"", path);
   return logged('I', line);
}

/* Whole files written synced, the workers' included */
static retro_atomic_int_t synced_writes = RETRO_ATOMIC_INT_INITIALIZER(0);

/* What this file owed when its last synced write began */
static struct save_file *write_watched;
static int write_watched_owed;

bool test_write_atomic_synced(const char *path, const void *data,
      int64_t size)
{
   retro_atomic_fetch_add_seq_cst_int(&synced_writes, 1);
   if (write_watched)
      write_watched_owed = retro_atomic_load_acquire_int(
            &write_watched->owed);
   if (test_atomic_in_place(path) && !filestream_atomic_in_place(path))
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

static int syncs(void)
{
   return retro_atomic_load_acquire_int(&synced_writes);
}

static unsigned errors(void)
{
   return logged('E', "");
}

/* No copy of a file in BLK can be made while on. */
static void block_copies(bool on)
{
   if (on)
      put(BLK "/backups", "x", 1);
   else
      filestream_delete(BLK "/backups");
}

/* A short file loads into the item's front; a long one is cut to it.
 * Once a load; with loading off, the item is taken up as it is. */
static void test_load_prefix_and_cut(void)
{
   static const unsigned char shorter[5] = {9, 9, 9, 9, 9};
   unsigned char longer[20];
   struct retro_save_item items[1];
   unsigned i;

   start();
   memset(wram, 0x11, sizeof(wram));
   memset(iram, 0x22, sizeof(iram));
   put(srm_path, shorter, sizeof(shorter));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "prefix: not loaded");
   for (i = 0; i < 5; i++)
      CHECK(wram[i] == 9, "prefix: the short file not loaded");
   CHECK(wram[5] == 0x11 && wram[7] == 0x11 && iram[0] == 0x22,
         "prefix: bytes past the short file changed");

   start();
   fill_bytes(longer, sizeof(longer), 1);
   put(srm_path, longer, sizeof(longer));
   register_items(items, 1);
   CHECK(event_load_save_files(false), "prefix: long file not loaded");
   CHECK(!memcmp(image(), longer, 12), "prefix: long file not cut");
   wram[0] = 0x77;
   event_load_save_files(false);
   CHECK(wram[0] == 0x77, "prefix: read again at a later load");

   start();
   put(srm_path, longer, sizeof(longer));
   register_items(items, 1);
   CHECK(!event_load_save_files(true), "prefix: loaded with loading off");
   CHECK(wram[0] == 0 && save_item_files.files[0].taken_up,
         "prefix: not taken up as it was");
}

/* A blob is read through blob_load() and written from blob_save();
 * a refusal leaves the core's bytes; one over its max_size is never
 * written, an error each time. */
static void test_blob(void)
{
   struct retro_save_item items[1];
   unsigned sizes;

   start();
   items[0] = blob_item("flash", flash_path);
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "blob: loaded with no file");
   CHECK(save_files() && !exists(flash_path), "blob: untouched written");
   blob_state[0] = 'z';
   CHECK(save_files() && holds(flash_path, "zbcdef", 6),
         "blob: change not written");

   start();
   put(flash_path, "LOADED!", 7);
   register_items(items, 1);
   CHECK(event_load_save_files(false)
         && blob_len == 7 && !memcmp(blob_state, "LOADED!", 7),
         "blob: file not loaded");

   start();
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   put(flash_path, "other", 5);
   register_items(items, 1);
   CHECK(!event_load_save_files(false)
         && blob_len == 4 && !memcmp(blob_state, "keep", 4),
         "blob: a refusal changed the core's bytes");

   start();
   items[0].max_size = 4;
   memcpy(blob_state, "toolong", 7);
   blob_len = 7;
   register_items(items, 1);
   event_load_save_files(false);
   blob_state[0] = 'T';
   sizes         = blob_sizes;
   CHECK(!save_files() && blob_sizes == sizes + 1,
         "blob: over max_size saved, or its size asked twice");
   CHECK(!save_files() && !save_files() && !exists(flash_path),
         "blob: over max_size written");
   CHECK(logged('E', flash_path) == 3, "blob: not an error each time");
}

/* blob_load() registers again and refuses: the file is named once and
 * copied before the first write over it. */
static void test_blob_reregister_refused(void)
{
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   start();
   items[0] = blob_item("flash", flash_path);
   put(flash_path, "other", 5);
   blob_refuse     = true;
   blob_reregister = true;
   rereg_items     = items;
   rereg_n         = 1;
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "blob_refused: loaded");
   CHECK(notice_num == 1 && notice_ids[0] == MSG_SAVE_FILE_UNREADABLE,
         "blob_refused: the refused file not named once");
   memcpy(blob_state, "newer", 5);
   blob_len = 5;
   CHECK(save_files() && holds(flash_path, "newer", 5),
         "blob_refused: not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_UNREADABLE, newest, sizeof(newest))
         == 1 && holds(newest, "other", 5),
         "blob_refused: written over without its copy");
}

/* A core that leaves the blob callbacks NULL: its blob item is left out
 * and the item beside it is loaded and saved. */
static void test_blob_no_callbacks(void)
{
   unsigned char file[12];
   struct retro_save_item items[2];
   start();
   fill_bytes(file, sizeof(file), 0x40);
   put(srm_path, file, sizeof(file));
   no_blob_callbacks = true;
   items[0] = blob_item("flash", flash_path);
   items[1] = buffer_item("srm", srm_path);
   register_items(items, 2);
   CHECK(save_items_state_get_ptr()->current->items[0].left_out,
         "no_callbacks: the blob not left out");
   CHECK(event_load_save_files(false) && !memcmp(image(), file, 12),
         "no_callbacks: the other item not loaded");
   wram[0] ^= 1;
   CHECK(save_files() && holds(srm_path, image(), 12)
         && !exists(flash_path),
         "no_callbacks: the other item not saved");
}

/* With no memory to remember an item was told of, it is not told of
 * again and again. */
static void test_told_no_memory(void)
{
   unsigned n = 0;
   struct retro_save_item items[1];
   start();
   items[0]      = buffer_item("srm", ".sav");
   items[0].root = RETRO_SAVE_ROOT_FRONTEND;
   fail_items_reallocs = true;
   set_items(items, 1, false);
   while (n < 100 && save_items_take_left_out())
      n++;
   fail_items_reallocs = false;
   CHECK(n == 0, "told_no_memory: told again and again");
   CHECK(save_items_state_get_ptr()->current->items[0].left_out,
         "told_no_memory: not left out");
}

/* A buffer replacing a legacy memory of another size is logged once,
 * at its first fill; at that memory's size, not at all. */
static void test_memory_size(void)
{
   struct retro_save_item items[1];
   struct retro_save_segment seg;
   start();
   items[0]               = buffer_item("srm", size_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(logged('W', "\"srm\": legacy_memory = 0: that memory is 16 bytes "
         "and the item 12, and an item that replaces a memory keeps its "
         "bytes there too, for netplay's save sync. See libretro.h, "
         "SET_SAVE_INTERFACE, \"Layout changes\".") == 1,
         "memory_size: not logged");
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(logged('W', "that memory is 16 bytes and the item 12") == 1,
         "memory_size: logged again");

   start();
   seg.data              = legacy_ram;
   seg.size              = sizeof(legacy_ram);
   items[0].segments     = &seg;
   items[0].num_segments = 1;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(!logged('W', "that memory is"), "memory_size: same size logged");
}

/* A blob over its max_size names the sizes, a false blob_save() says
 * so, once each, and the save says it is only in memory; a short
 * blob_save() leaves zeros. */
static void test_blob_unsaved_logged(void)
{
   struct retro_save_item items[1];

   start();
   items[0]          = blob_item("flash", flash_path);
   items[0].max_size = 4;
   memcpy(blob_state, "toolong", 7);
   blob_len = 7;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(     !save_files() && event_save_files_in_memory()
         && !event_save_files_held() && !save_files(),
         "unsaved: over max_size saved, or not said only in memory");
   CHECK(logged('W', "\"flash\": blob_size = 7: over its max_size 4. See "
         "libretro.h, retro_save_item::max_size.") == 1
         && logged('W', "is not saved") == 1,
         "unsaved: over max_size not logged once");

   start();
   items[0].max_size = 0;
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   register_items(items, 1);
   event_load_save_files(false);
   blob_fail_save = true;
   CHECK(     !save_files() && event_save_files_in_memory()
         && !event_save_files_held() && !save_files(),
         "unsaved: a false blob_save(), or not said only in memory");
   CHECK(logged('W', "\"flash\": blob_save = false for 6 bytes. See "
         "libretro.h, retro_save_blob_save_t.") == 1,
         "unsaved: a false blob_save() not logged once");

   start();
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   register_items(items, 1);
   event_load_save_files(false);
   blob_short = 2;
   CHECK(save_files() && holds(flash_path, "ab\0\0\0\0", 6),
         "unsaved: a short blob_save() not padded with zeros");
   CHECK(!logged('W', "is not saved"), "unsaved: a short blob logged");
}

/* The bytes past the item come back with every write, and with an
 * orphan's last image. */
static void test_tail_written_back(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x40);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), file, 12),
         "tail_back: not loaded");
   CHECK(save_items_state_get_ptr()->current->items[0].tail_size == 4,
         "tail_back: no tail");
   CHECK(save_files() && !saved(srm_path), "tail_back: unchanged written");
   memcpy(want, file, sizeof(want));
   wram[0] = want[0] = 1;
   CHECK(save_files() && saved(srm_path) == 1
         && holds(srm_path, want, 16), "tail_back: the end not written");

   wram[3] = want[3] = 4;
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   CHECK(save_files() && holds(srm_path, want, 16),
         "tail_back: the orphan dropped the end");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "tail_back: a copy");
}

/* A cart moving port keeps the bytes its file holds past it. */
static void test_port_move_tail(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];
   const save_item_t *it;

   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(cart_path, file, sizeof(file));
   items[0] = buffer_item("tpak1", cart_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "port_tail: not loaded");
   items[0].id = "tpak2";
   register_items(items, 1);
   it = &save_items_state_get_ptr()->current->items[0];
   CHECK(it->tail_size == 4 && !memcmp(it->tail, file + 12, 4),
         "port_tail: the tail not carried");
   CHECK(save_item_files.files[0].taken_up, "port_tail: record dropped");
   memcpy(want, file, sizeof(want));
   wram[0] = want[0] = 1;
   CHECK(save_files() && saved(cart_path) == 1
         && holds(cart_path, want, 16), "port_tail: the end lost");
}

/* An id that stops being a buffer leaves its tail with the buffer's
 * last image; a buffer again reads the file's current one, or none
 * when it is taken up without a read. */
static void test_storage_change_tail(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x80);
   put(sav_path, file, sizeof(file));
   items[0] = buffer_item("sav", sav_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "storage: not loaded");

   items[0].storage      = RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   items[0].segments     = NULL;
   items[0].num_segments = 0;
   register_items(items, 1);
   CHECK(!save_items_state_get_ptr()->current->items[0].tail_size,
         "storage: a blob with a tail");
   event_save_items_fill(false);
   CHECK(blob_len == 16 && !memcmp(blob_state, file, 16),
         "storage: the blob not filled with the end");
   CHECK(save_files() && !saved(sav_path) && holds(sav_path, file, 16),
         "storage: the file changed");
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   CHECK(save_files() && holds(sav_path, "abcdef", 6),
         "storage: the blob not written");

   items[0] = buffer_item("sav", sav_path);
   register_items(items, 1);
   CHECK(!save_items_state_get_ptr()->current->items[0].tail_size,
         "storage: a tail from the blob");
   event_save_items_fill(true);
   wram[0] = 1;
   CHECK(save_files() && holds(sav_path, image(), 12),
         "storage: the buffer not written");
}

/* A successor at the file that took the tail but not the record
 * (RAW_ONLY flips): the closed record's last image
 * keeps the end, written before the successor's fill or taken by it.
 * Pass 1: the fill first; 2: cut too; 3: a moved id; 4: a grow
 * pending. */
static void test_flag_change_tail(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x90);
   for (pass = 0; pass < 5; pass++)
   {
      start();
      put(srm_path, file, sizeof(file));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "flag_tail: not loaded");
      if (pass == 4)
      {
         items[0].num_segments = 1;
         register_items(items, 1);
         memset(iram, 0xee, sizeof(iram));
         items[0].num_segments = 2;
         register_items(items, 1);
         CHECK(save_item_files.files[0].grow_from == 8,
               "flag_tail: no grow pending");
      }
      memcpy(want, file, sizeof(want));
      wram[0] = want[0] = 1;
      if (pass == 2)
         items[0].num_segments = 1;
      if (pass == 3)
         items[0].id = "srm2";
      items[0].flags = RETRO_SAVE_FLAG_RAW_ONLY;
      register_items(items, 1);
      CHECK(save_item_files.num_orphans == 1, "flag_tail: no orphan");
      if (pass == 1)
         event_save_items_fill(false);
      CHECK(save_files() && holds(srm_path, want, 16),
            "flag_tail: the orphan lost the end");
      event_save_items_fill(false);
      wram[1] = want[1] = 2;
      CHECK(save_files() && holds(srm_path, want, 16),
            "flag_tail: the successor lost the end");
   }
}

/* No memory for the new set's records: a closed record's last image
 * still keeps the end; shown once. */
static void test_close_no_memory_tail(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0xb0);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "close_no_memory: not loaded");
   memcpy(want, file, sizeof(want));
   wram[0] = want[0] = 1;
   fail_callocs = true;
   register_items(items, 1);
   fail_callocs = false;
   CHECK(!save_item_files.num && save_item_files.num_orphans == 1,
         "close_no_memory: no orphan");
   CHECK(notice_num == 1 && errors() == 1, "close_no_memory: not shown");
   CHECK(save_files() && holds(srm_path, want, 16),
         "close_no_memory: the end lost");
   CHECK(notice_num == 1 && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST,
            NULL, 0), "close_no_memory: a copy or a second notice");
}

/* No memory to keep what a cut takes off: the closed record's last
 * image keeps the whole end, and its successor reads it back. */
static void test_cut_no_memory_tail(void)
{
   unsigned char file[20];
   unsigned char want[20];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0xc0);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "cut_tail: not loaded");
   memcpy(want, file, sizeof(want));
   wram[0] = want[0] = 1;
   items[0].num_segments = 1;
   items[0].flags        = RETRO_SAVE_FLAG_RAW_ONLY;
   /* The 4 cut bytes and the 8 past the item */
   fail_malloc_size = 12;
   register_items(items, 1);
   fail_malloc_size = 0;
   CHECK(errors() == 1 && logged('E', "cut by"), "cut_tail: no error");
   CHECK(save_item_files.num_orphans == 1, "cut_tail: no orphan");
   CHECK(save_files() && holds(srm_path, want, 20),
         "cut_tail: the orphan lost the end");
   event_save_items_fill(false);
   wram[1] = want[1] = 2;
   CHECK(save_files() && holds(srm_path, want, 20),
         "cut_tail: the successor lost the end");
}

/* The same for an item that keeps its file and record, with an end
 * past it (passes 0-1) or none (2-3): the write that drops the end
 * copies the file first, and without the copy leaves it as it is (odd
 * passes). */
static void test_cut_no_memory_kept(void)
{
   unsigned char file[20];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xd0);
   for (pass = 0; pass < 4; pass++)
   {
      size_t size      = pass < 2 ? 20 : 12;
      const char *path = (pass & 1) ? blk_srm : srm_path;

      start();
      path_mkdir(BLK);
      put(path, file, size);
      items[0] = buffer_item("srm", path);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "cut_kept: not loaded");
      wram[0]               = 1;
      items[0].num_segments = 1;
      block_copies((pass & 1) != 0);
      /* The 4 cut bytes and the end past the item */
      fail_malloc_size = size - 8;
      register_items(items, 1);
      fail_malloc_size = 0;
      CHECK(errors() == 1 && logged('E', "cut by"), "cut_kept: no error");
      CHECK(     save_item_files.files[0].taken_up
            && !save_item_files.num_orphans, "cut_kept: record dropped");
      CHECK(save_files() == !(pass & 1), "cut_kept: save result");
      if (pass & 1)
      {
         CHECK(holds(path, file, size), "cut_kept: cut without its copy");
         CHECK(recovered() == 1, "cut_kept: no recovery file");
         block_copies(false);
         CHECK(save_files(), "cut_kept: not written once copied");
      }
      CHECK(copies((pass & 1) ? BLK "/backups" : BACKUPS, SAVE_BACKUP_CUT,
               newest, sizeof(newest)) == 1 && holds(newest, file, size),
            "cut_kept: no copy of the file before the cut");
      CHECK(holds(path, image(), 8), "cut_kept: not cut");
      if (!(pass & 1))
      {
         /* A second cut in the session owes its own copy. */
         segs[0].size     = 4;
         fail_malloc_size = 4;
         register_items(items, 1);
         fail_malloc_size = 0;
         CHECK(save_files() && holds(path, image(), 4),
               "cut_kept: second cut not written");
         CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 2,
               "cut_kept: second cut without its copy");
      }
   }
}

/* A re-registration that keeps the file cuts into the tail or grows
 * from it, writing nothing into the core's buffers during the call. */
static void test_reshape(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   const save_item_t *it;

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "reshape: not loaded");

   items[0].num_segments = 1;
   register_items(items, 1);
   it = &save_items_state_get_ptr()->current->items[0];
   CHECK(it->tail_size == 8 && !memcmp(it->tail, file + 8, 8),
         "reshape: the cut bytes not kept");
   CHECK(save_files() && !saved(srm_path), "reshape: cut rewrote");

   memset(iram, 0xee, sizeof(iram));
   items[0].num_segments = 2;
   register_items(items, 1);
   CHECK(iram[0] == 0xee && save_item_files.files[0].grow_from == 8,
         "reshape: grown inside the call");
   event_save_items_fill(false);
   it = &save_items_state_get_ptr()->current->items[0];
   CHECK(!memcmp(iram, file + 8, 4) && it->tail_size == 4,
         "reshape: the grow not filled from the tail");
   CHECK(!save_item_files.files[0].grow_from, "reshape: grow left");
   CHECK(save_files() && !saved(srm_path), "reshape: grow rewrote");
}

/* EXACT_SIZE: the file is copied, then cut to the item; while the copy
 * fails the progress lands with the end kept. */
static void test_exact_size_cut_after_copy(void)
{
   unsigned char file[16];
   unsigned char want[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   fill_bytes(file, sizeof(file), 0x20);
   start();
   put(srm_path, file, sizeof(file));
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "exact: not loaded");
   CHECK(save_files(), "exact: not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, file, 16), "exact: cut without its copy");
   CHECK(holds(srm_path, file, 12)
         && !save_items_state_get_ptr()->current->items[0].tail_size,
         "exact: not cut once copied");
   CHECK(save_files() && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         == 1, "exact: copied again");
   /* A later cut in the session owes its own copy. */
   items[0].num_segments = 1;
   register_items(items, 1);
   CHECK(save_files() && holds(srm_path, file, 8),
         "exact: second cut not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 2,
         "exact: second cut without its copy");

   start();
   path_mkdir(BLK);
   block_copies(true);
   put(blk_srm, file, sizeof(file));
   items[0]       = buffer_item("srm", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 0x55;
   CHECK(save_files(), "exact: progress not written while the copy fails");
   memcpy(want, image(), 12);
   memcpy(want + 12, file + 12, 4);
   CHECK(holds(blk_srm, want, 16) && !recovered(),
         "exact: the end dropped without its copy");
   CHECK(logged('W', "its last 4 bytes stay") == 1, "exact: not logged");
   block_copies(false);
   CHECK(save_files() && holds(blk_srm, image(), 12),
         "exact: not cut once copied");
   CHECK(copies(BLK "/backups", SAVE_BACKUP_CUT, newest, sizeof(newest))
         == 1 && holds(newest, want, 16), "exact: no copy after the retry");

   /* A re-registration that cuts the item owes a copy too. */
   start();
   put(srm_path, file, 12);
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   items[0].num_segments = 1;
   register_items(items, 1);
   CHECK(save_files(), "exact: cut item not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, file, 12), "exact: reshaped without its copy");
   CHECK(holds(srm_path, file, 8), "exact: reshape not cut");
}

/* Every read goes through rzip: a compressed file from before the core
 * registered loads whatever the flags say. */
static void test_rzip_read(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];
   start();
   fill_bytes(file, sizeof(file), 1);
   rzipstream_write_file(srm_path, file, sizeof(file));
   CHECK(is_rzip(srm_path), "rzip_read: not compressed");
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), file, 12),
         "rzip_read: not read as its bytes");
}

/* SAVE_FILES before the frame start fills a grow: the grow is filled
 * first, so the file keeps what lies past the head. */
static void test_save_files_pending_grow(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   memcpy(want, file, sizeof(want));
   want[0] = 0x99;
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "pending_grow: not loaded");
   items[0].num_segments = 1;
   register_items(items, 1);
   memset(iram, 0xee, sizeof(iram));
   items[0].num_segments = 2;
   register_items(items, 1);
   CHECK(save_item_files.files[0].grow_from == 8,
         "pending_grow: no grow");
   wram[0] = 0x99;
   CHECK(save_files() && holds(srm_path, want, 16),
         "pending_grow: written before the grow was filled");
   CHECK(!memcmp(iram, file + 8, sizeof(iram)),
         "pending_grow: grow not filled");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) && !errors(),
         "pending_grow: a copy or an error");
}

/* No file, all zeros: cut while EXACT_SIZE, cut again without it, then
 * grown with "+" past what its tag gave up. Until the fill the image is
 * as long as and the same as at load; the save fills the grow first and
 * writes it. */
static void test_untouched_pending_grow(void)
{
   static unsigned char mem[8];
   static struct retro_save_segment seg;
   struct retro_save_item items[1];
   start();
   memset(mem, 0, sizeof(mem));
   seg.data              = mem;
   seg.size              = 8;
   items[0]              = buffer_item("srm", srm_path);
   items[0].segments     = &seg;
   items[0].num_segments = 1;
   items[0].flags        = RETRO_SAVE_FLAG_EXACT_SIZE;
   items[0].format       = "t:a";
   register_items(items, 1);
   event_load_save_files(false);
   seg.size = 4;
   register_items(items, 1);
   seg.size       = 2;
   items[0].flags = 0;
   register_items(items, 1);
   seg.size        = 6;
   items[0].format = "t:a+b";
   register_items(items, 1);
   CHECK(     save_item_files.files[0].grow_from == 2
         && save_items_size(save_items_state_get_ptr()->current, 0) == 8,
         "untouched_grow: no grow as long as the load");
   CHECK(save_files() && exists(srm_path), "untouched_grow: not written");
   CHECK(!save_item_files.files[0].grow_from, "untouched_grow: not filled");
}

/* No memory to keep a file's end: the file is copied before the first
 * write cuts it, or kept with the image in a recovery file. */
static void test_tail_no_memory(void)
{
   unsigned char file[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x50);
   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? blk_srm : srm_path;
      start();
      path_mkdir(BLK);
      block_copies(pass != 0);
      put(path, file, sizeof(file));
      items[0] = buffer_item("srm", path);
      register_items(items, 1);
      fail_malloc_size = 4;
      CHECK(event_load_save_files(false), "tail_no_memory: not loaded");
      fail_malloc_size = 0;
      CHECK(!save_items_state_get_ptr()->current->items[0].tail_size
            && errors() == 1, "tail_no_memory: kept or not told");
      wram[0] = 1;
      CHECK(save_files() == !pass, "tail_no_memory: save result");
      if (pass)
         CHECK(holds(path, file, 16) && recovered() == 1,
               "tail_no_memory: cut without its copy");
      else
         CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest))
               == 1 && holds(newest, file, 16)
               && holds(path, image(), 12),
               "tail_no_memory: not copied, then cut");
      block_copies(false);
   }
}

/* Grown, then closed before the fill: the file as it was, with the
 * current head, so nothing past it moves; EXACT_SIZE (pass 1) copies,
 * then cuts to the item. */
static void test_close_pending_grow(void)
{
   unsigned char file[16];
   unsigned char want[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x60);
   memcpy(want, file, sizeof(want));
   want[0] = 0x99;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = pass ? RETRO_SAVE_FLAG_EXACT_SIZE : 0;
      register_items(items, 1);
      CHECK(event_load_save_files(false), "close_grow: not loaded");
      items[0].num_segments = 1;
      register_items(items, 1);
      memset(iram, 0xee, sizeof(iram));
      items[0].num_segments = 2;
      register_items(items, 1);
      CHECK(save_item_files.files[0].grow_from == 8, "close_grow: no grow");
      wram[0] = 0x99;
      register_items(NULL, 0);
      CHECK(save_files(), "close_grow: not written");
      if (pass)
         CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest))
               == 1 && holds(newest, file, 16)
               && holds(srm_path, want, 12), "close_grow: exact not cut");
      else
         CHECK(holds(srm_path, want, 16), "close_grow: the end moved");
   }
}

/* Several re-registrations before the fill: the new bytes come from
 * the tail's front where the first grow began, and a cut drops the
 * bytes the fill never wrote. */
static void test_reshapes_before_fill(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   unsigned i;

   fill_bytes(file, sizeof(file), 0x60);
   for (i = 0; i < 3; i++)
   {
      start();
      put(srm_path, file, sizeof(file));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "reshapes: not loaded");
      items[0].num_segments = 1;
      register_items(items, 1);
      memset(iram, 0xee, sizeof(iram));
      segs[1].size          = 2;
      items[0].num_segments = 2;
      register_items(items, 1);
      if (i == 0)
         segs[1].size = 4;
      else if (i == 1)
         segs[1].size = 1;
      else
      {
         segs[0].size          = 6;
         items[0].num_segments = 1;
      }
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!save_item_files.files[0].grow_from, "reshapes: grow left");
      CHECK(save_files() && !saved(srm_path) && holds(srm_path, file, 16),
            "reshapes: the file changed");
   }
}

/* A cut before the first fill keeps none of the core's bytes past the
 * item: with no file (pass 0), loading off (1), or a flag change that
 * closes the record (2). */
static void test_cut_before_fill(void)
{
   unsigned char file[8];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x40);
   for (pass = 0; pass < 3; pass++)
   {
      start();
      if (pass == 1)
         put(srm_path, file, sizeof(file));
      memset(wram, 0x11, sizeof(wram));
      memset(iram, 0x22, sizeof(iram));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      items[0].num_segments = 1;
      if (pass == 2)
         items[0].flags |= RETRO_SAVE_FLAG_RAW_ONLY;
      register_items(items, 1);
      event_load_save_files(pass == 1);
      wram[0] = 1;
      CHECK(     save_files() && path_get_size(srm_path) == 8
            && holds(srm_path, wram, sizeof(wram)),
            "cut_before_fill: the core's bytes past the item written");
   }
}

/* A grow over a kept tail is filled at the frame start, then told. */
static void test_grow_told(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0]              = buffer_item("srm", srm_path);
   items[0].num_segments = 1;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && loaded_calls == 1,
         "grow_told: load not told");
   items[0].num_segments = 2;
   register_items(items, 1);
   CHECK(loaded_calls == 1, "grow_told: told inside the call");
   event_save_items_fill(false);
   CHECK(loaded_calls == 2 && !memcmp(iram, file + 8, 4),
         "grow_told: grow not filled and told");
}

/* loaded() once per frontend item, after its bytes are in, also when
 * there is nothing to read; an empty file is taken up as it is. */
static void test_loaded(void)
{
   const char *legacy[2] = { NULL, NULL };
   unsigned char file[12];
   struct retro_save_item items[2];
   start();
   memset(file, 0, sizeof(file));
   file[0]  = 0x5a;
   file[11] = 0xa5;
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   memset(&items[1], 0, sizeof(items[1]));
   items[1].id            = "core";
   items[1].path          = core_path;
   items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   register_items(items, 2);
   CHECK(loaded_calls == 0, "loaded: told before the load");
   CHECK(event_load_save_files(false), "loaded: not loaded");
   CHECK(loaded_calls == 1 && loaded_saw_file,
         "loaded: not told once after the bytes");

   start();
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "loaded: loaded with no file");
   CHECK(loaded_calls == 1 && !loaded_saw_file,
         "loaded: not told without a file");

   /* An empty file of its own: taken up as it is, no earlier name
    * tried. */
   start();
   put(srm_path, file, 0);
   put(old_srm, file, sizeof(file));
   wram[0]               = 0x11;
   legacy[0]             = old_srm;
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "loaded: empty file loaded");
   CHECK(loaded_calls == 1 && wram[0] == 0x11, "loaded: empty file read");
   CHECK(     save_item_files.files[0].initial
         && save_item_files.files[0].initial_size == 12
         && save_item_files.files[0].initial_crc
            == encoding_crc32(0, image(), 12),
         "loaded: empty file not taken up as it was");
}

/* A cart moving port, same file and format: the record is carried, so
 * nothing is filled or told and the bytes written since are kept. */
static void test_port_move(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   put(cart_path, image(), 12);
   items[0]        = buffer_item("tpak1", cart_path);
   items[0].format = "gb:sram";
   items[0].port   = 1;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(loaded_calls == 1, "port_move: not told");
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id   = "tpak2";
   items[0].port = 2;
   register_items(items, 1);
   CHECK(     save_item_files.files[0].taken_up
         && !save_item_files.fill_pending
         && !save_item_files.num_orphans, "port_move: record not carried");
   event_save_items_fill(false);
   CHECK(loaded_calls == 1 && !memcmp(image(), want, sizeof(want)),
         "port_move: filled again");
   CHECK(save_files() && holds(cart_path, want, sizeof(want)),
         "port_move: not written");
}

/* A blob that registers again from inside blob_load() and takes the
 * image owes no copy: written with none, also when copies fail. */
static void test_blob_reregister_taken(void)
{
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? blk_flash : flash_path;
      start();
      path_mkdir(BLK);
      block_copies(pass != 0);
      items[0] = blob_item("flash", path);
      put(path, "other", 5);
      blob_reregister = true;
      rereg_items     = items;
      rereg_n         = 1;
      register_items(items, 1);
      CHECK(event_load_save_files(false)
            && blob_len == 5 && !memcmp(blob_state, "other", 5),
            "blob_taken: not loaded");
      memcpy(blob_state, "newer", 5);
      CHECK(save_files() && holds(path, "newer", 5),
            "blob_taken: not written");
      CHECK(!copies(pass ? BLK : BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
            && !recovered() && !errors(), "blob_taken: copied or failed");
      block_copies(false);
   }
}

/* A registration from inside blob_size() or blob_save() is refused
 * with one error: the set they read stays, and the write that called
 * them goes on. */
static void test_reregister_in_callback(void)
{
   static const char *const names[2] = { "blob_size()", "blob_save()" };
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[1];
   struct retro_save_item other[1];
   unsigned pass;
   other[0] = buffer_item("b", b_path);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      items[0] = blob_item("flash", flash_path);
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "in_callback: not loaded");
      memcpy(blob_state, "zbcdef", 6);
      rereg_items  = other;
      rereg_n      = 1;
      rereg_inside = pass + 1;
      CHECK(save_files(), "in_callback: the write stopped");
      CHECK(rereg_inside == 0 && rereg_refusals == 1,
            "in_callback: not refused");
      CHECK(errors() == 1 && logged('E', names[pass]) == 1,
            "in_callback: not one error naming the call");
      CHECK(st->current->num_items == 1, "in_callback: the set changed");
      CHECK(     st->num_issues == 1
            && st->issues[0].verdict == RETRO_SAVE_VERDICT_REFUSED,
            "in_callback: the refusal not listed");
      CHECK(holds(flash_path, "zbcdef", 6) && !exists(b_path),
            "in_callback: wrong files");
      blob_state[0] = 'y';
      CHECK(save_files() && holds(flash_path, "ybcdef", 6)
            && errors() == 1, "in_callback: the set not written");
   }
}

/* A blob leaving the set is saved during that SET and written at the
 * next save of the files; a registration inside that blob_save() is
 * refused (pass 1). */
static void test_blob_leaves(void)
{
   struct retro_save_item items[1];
   struct retro_save_item other[1];
   unsigned pass;
   other[0] = buffer_item("b", b_path);
   for (pass = 0; pass < 2; pass++)
   {
      unsigned saves;
      start();
      items[0] = blob_item("flash", flash_path);
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "blob_leaves: not loaded");
      memcpy(blob_state, "zbcdef", 6);
      if (pass)
      {
         rereg_items  = other;
         rereg_n      = 1;
         rereg_inside = REREG_SAVE;
      }
      saves = blob_saves;
      register_items(NULL, 0);
      CHECK(core_calls_in_set == 2 && blob_saves == saves + 1,
            "blob_leaves: not saved during the call");
      CHECK(!save_items_state_get_ptr()->current->num_items,
            "blob_leaves: a set left");
      CHECK(save_item_files.num_orphans == 1
            && holds(flash_path, "abcdef", 6), "blob_leaves: no orphan");
      CHECK(rereg_refusals == pass && errors() == pass,
            "blob_leaves: refusals");
      CHECK(save_files() && !save_item_files.num_orphans
            && holds(flash_path, "zbcdef", 6) && !exists(b_path),
            "blob_leaves: the last image not written");
      CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
            && errors() == pass, "blob_leaves: a copy or an error");
   }
}

/* A registration from inside a blob's own blob_load() that drops it
 * leaves its file as it was. Passes: nothing takes the file; a new
 * item of another type does, filled from it, and the file is copied
 * before that item first writes it. */
static void test_blob_load_drops(void)
{
   struct retro_save_item items[1];
   struct retro_save_item other[1];
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      items[0] = blob_item("flash", flash_path);
      other[0] = card_item("card", flash_path);
      put(flash_path, "abcdef", 6);
      memcpy(blob_state, "zzzzzz", 6);
      blob_len        = 6;
      blob_reregister = true;
      rereg_items     = other;
      rereg_n         = pass;
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(!blob_reregister && !save_item_files.num_orphans
            && holds(flash_path, "abcdef", 6), "load_drops: saved");
      if (pass)
         CHECK(!memcmp(card, "abcdef", 6), "load_drops: not filled");
      CHECK(save_files() && holds(flash_path, "abcdef", 6),
            "load_drops: written");
      if (pass)
      {
         card[0] = 'Z';
         CHECK(save_files() && holds(flash_path, card, sizeof(card)),
               "load_drops: the new item not written");
         CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holding(BACKUPS, "abcdef", 6) == 1
               && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
               "load_drops: the type change not copied or shown");
      }
      CHECK(!errors(), "load_drops: an error");
   }
}

/* An item at the .srm replacing save RAM leaves the set: its last
 * image is written first, then save RAM's own writer takes the file
 * back, copying that image once, at a save of the files or a menu
 * flush alike. */
static void test_given_back_saved(void)
{
   struct retro_save_segment seg;
   struct retro_save_item items[1];
   unsigned char older[4];
   unsigned char last[4];
   unsigned k;

   start();
   path_init_savefile_rtc(srm_path);
   seg.data               = iram;
   seg.size               = sizeof(iram);
   items[0]               = buffer_item("srm", srm_path);
   items[0].segments      = &seg;
   items[0].num_segments  = 1;
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   iram[0] = 1;
   save_files();
   memcpy(older, iram, sizeof(older));
   CHECK(holds(srm_path, older, sizeof(older)),
         "given_back_saved: item not written");
   iram[0] = 2;
   memcpy(last, iram, sizeof(last));
   memset(legacy_ram, 9, sizeof(legacy_ram));
   register_items(NULL, 0);
   CHECK(save_item_files.num_orphans == 1,
         "given_back_saved: no last image kept");
   /* Killed here. */
   CHECK(holds(srm_path, older, sizeof(older)),
         "given_back_saved: the file changed at the leave");
   event_flush_kept_save_files(true, false);
   CHECK(     save_item_files.num_orphans == 0
         && holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "given_back_saved: save RAM flushed before the last image");
   for (k = 0; k < 3; k++)
   {
      memset(legacy_ram, 9 + k, sizeof(legacy_ram));
      save_files();
      CHECK(save_item_files.num_orphans == 0,
            "given_back_saved: the last image still waits");
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "given_back_saved: save RAM not written");
   }
   CHECK(saved(srm_path) == 2,
         "given_back_saved: the last image not written once");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1,
         "given_back_saved: the last image not copied once");
   CHECK(notice_num == 0 && errors() == 0,
         "given_back_saved: a notice or error");
}

/* The same with an item longer than save RAM: its last image is
 * copied once, before save RAM's first write cuts the file. */
static void test_given_back_shorter(void)
{
   char newest[PATH_MAX_LENGTH];
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   start();
   legacy_size = 4;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   memcpy(older, image(), sizeof(older));
   CHECK(holds(srm_path, older, sizeof(older)),
         "given_back_shorter: item not written");
   wram[0] = 2;
   memcpy(last, image(), sizeof(last));
   register_items(NULL, 0);
   /* Killed here. */
   CHECK(holds(srm_path, older, sizeof(older))
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_shorter: the file changed at the leave");
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(holds(srm_path, legacy_ram, 4),
         "given_back_shorter: save RAM not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, last, sizeof(last)),
         "given_back_shorter: the last image cut without a copy");
   legacy_ram[0] = 10;
   save_files();
   CHECK(holds(srm_path, legacy_ram, 4)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "given_back_shorter: copied again");
   CHECK(errors() == 0, "given_back_shorter: an error");
}

/* The same with save RAM reporting no size as the item leaves: the
 * file is copied when save RAM reports a size again, before its first
 * write cuts the file. */
static void test_given_back_unsized(void)
{
   char newest[PATH_MAX_LENGTH];
   unsigned char last[12];
   struct retro_save_item items[1];

   start();
   legacy_size = 4;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   wram[0] = 2;
   memcpy(last, image(), sizeof(last));
   no_ram = true;
   register_items(NULL, 0);
   save_files();
   CHECK(holds(srm_path, last, sizeof(last))
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_unsized: the last image not written alone");
   no_ram = false;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(holds(srm_path, legacy_ram, 4),
         "given_back_unsized: save RAM not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, last, sizeof(last)),
         "given_back_unsized: the last image cut without a copy");
   legacy_ram[0] = 10;
   save_files();
   CHECK(holds(srm_path, legacy_ram, 4)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "given_back_unsized: copied again");
}

/* An item replacing save RAM that a later call leaves out keeps save
 * RAM retired until its last image is written; then save RAM's own
 * writer takes the file, copying that image once, with no notice. A
 * menu flush writes the item, and save RAM only once given back. Left
 * out before its first fill, it gives save RAM back at once, and the
 * file save RAM then reads is not copied. */
static void test_left_out_item_gives_back(void)
{
   struct retro_save_item items[1];
   unsigned char older[12];
   unsigned char last[12];
   unsigned char on_disk[16];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_flush_kept_save_files(true, false);
   CHECK(holds(srm_path, image(), 12),
         "gives_back: save RAM flushed while retired, or the item not");
   save_files();
   memcpy(older, image(), sizeof(older));
   CHECK(holds(srm_path, older, sizeof(older)),
         "gives_back: item not written");
   wram[0]       = 2;
   memcpy(last, image(), sizeof(last));
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(save_item_files.num_orphans == 1
         && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "gives_back: given back before the last image is written");
   event_flush_kept_save_files(true, false);
   CHECK(save_item_files.num_orphans == 0,
         "gives_back: the last image not flushed first");
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "gives_back: save RAM still retired");
   CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "gives_back: save RAM not written");
   save_files();
   CHECK(saved(srm_path) == 2,
         "gives_back: the last image not written");
   legacy_ram[0] = 3;
   save_files();
   CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "gives_back: save RAM's next write");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1,
         "gives_back: the last image not copied once");
   CHECK(notice_num == 0, "gives_back: a notice");

   start();
   path_init_savefile_rtc(srm_path);
   fill_bytes(on_disk, sizeof(on_disk), 0x20);
   put(srm_path, on_disk, sizeof(on_disk));
   items[0].path = srm_path;
   register_items(items, 1);
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "gives_back: kept by an item never filled");
   CHECK(event_load_save_files(false)
         && !memcmp(legacy_ram, on_disk, sizeof(on_disk)),
         "gives_back: save RAM not loaded");
   legacy_ram[0] ^= 1;
   save_files();
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "gives_back: a file save RAM read copied");
}

/* A filled blob replacing save RAM left out when its image cannot be
 * taken: blob_save fails (pass 0, and 3 with saves off), it is over its
 * max_size (1) or empty (2). The failure is logged once, and save RAM is
 * given back at once. Pass 4: an item at the .srm, which a core file
 * item now names, keeps save RAM retired, its image in the file. */
static void test_left_out_no_image(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[2];
   unsigned pass;

   for (pass = 0; pass < 5; pass++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      blob_len = 4;
      memcpy(blob_state, "abcd", 4);
      items[0]               = blob_item("flash", flash_path);
      items[0].label         = "Flash";
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      items[0].max_size      = 4;
      if (pass == 4)
      {
         items[0]               = buffer_item("srm", srm_path);
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
         items[1]               = items[0];
         items[1].id            = "core";
         items[1].label         = "Core";
         items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
         items[1].segments      = NULL;
         items[1].num_segments  = 0;
         items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
         runloop_st.flags      |= RUNLOOP_FLAG_USE_SRAM;
      }
      register_items(items, 1);
      event_load_save_files(false);
      blob_fail_save = pass == 0 || pass == 3;
      if (pass == 1)
      {
         memcpy(blob_state, "toolong", 7);
         blob_len = 7;
      }
      else if (pass == 2)
         blob_len = 0;
      wram[0]       = 1;
      items[0].path = NULL;
      register_items(items, pass == 4 ? 2 : 1);
      blob_fail_save = false;
      CHECK(!save_item_files.num_orphans && !st->current->items[0].path,
            "left_out_no_image: an image kept");
      CHECK(     logged('E', msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM))
               == (pass < 2 || pass == 3)
            && logged('W', "blob_save = false") == (pass == 0 || pass == 3)
            && logged('W', "over its max_size") == (pass == 1),
            "left_out_no_image: not logged once");
      CHECK(     save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
            == (pass == 4),
            "left_out_no_image: save RAM not given back");
      memset(legacy_ram, 9, sizeof(legacy_ram));
      if (pass == 3)
      {
         event_seed_recovered_save_files();
         legacy_ram[0] = 1;
         event_recover_save_files(true);
         CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
               "left_out_no_image: save RAM not recovered");
      }
      else if (pass == 4)
      {
         runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
         CHECK(holds(srm_path, image(), 12),
               "left_out_no_image: the image not in the core's file");
         put(srm_path, "CORE!!!", 7);
         save_files();
         CHECK(     holds(srm_path, "CORE!!!", 7)
               && !logged('W', "reported only now"),
               "left_out_no_image: save RAM written over the core's file");
      }
      else
      {
         save_files();
         CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
               "left_out_no_image: save RAM not written");
      }
   }
}

/* The item leaves with no image: left out (@how 0), gone from the set
 * (1) or replaced by another id (2). */
static void leave_no_image(struct retro_save_item *items, unsigned how)
{
   blob_fail_save = true;
   if (how == 1)
      register_items(NULL, 0);
   else
   {
      if (how == 2)
         items[0] = buffer_item("other", a_sav);
      else
         items[0].path = NULL;
      register_items(items, 1);
   }
   blob_fail_save = false;
}

/* An item leaving with no image, its last one in the held recovery
 * file: save RAM, given back, is held in a file of its own. */
static void left_out_keeps_held(unsigned how)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0]               = blob_item("flash", blk_srm);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   block_copies(true);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "left_out_held: the image not held");
   leave_no_image(items, how);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "left_out_held: save RAM not given back");
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "left_out_held: save RAM's write replaced the held image");
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "left_out_held: save RAM not held");
   CHECK(holds(blk_srm, other, sizeof(other)),
         "left_out_held: the file written with its copy owed");
   block_copies(false);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "left_out_held: the held image gone once copies work");
}

static void test_left_out_keeps_held(void)
{
   unsigned how;
   for (how = 0; how < 3; how++)
      left_out_keeps_held(how);
}

/* An item replacing save RAM after the load, left out by the fill's
 * check for the RTC reported late at its file (how 0) or in its folder
 * (1): the .srm save RAM never read is copied once before its first
 * write. Left out at the load (2), save RAM reads the file: no copy. */
static void test_left_out_at_fill_copies_srm(void)
{
   static const char *const rtc_inc[] = { "*.rtc", NULL };
   unsigned how;

   for (how = 0; how < 3; how++)
   {
      char rtc[PATH_MAX_LENGTH];
      unsigned char old[12];
      struct retro_save_item items[1];

      fill_bytes(old, sizeof(old), 0x31);
      start();
      path_init_savefile_rtc(srm_path);
      set_savefile = srm_path;
      fill_pathname(rtc, srm_path, ".rtc", sizeof(rtc));
      put(srm_path, old, sizeof(old));
      put(flash_path, "abcd", 4);
      items[0]               = blob_item("flash", flash_path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      if (how < 2)
      {
         register_items(items, 1);
         event_load_save_files(false);
      }
      items[0]               = buffer_item("late", rtc);
      if (how == 1)
      {
         items[0].path         = dir_s;
         items[0].storage      = RETRO_SAVE_STORAGE_CORE_FOLDER;
         items[0].segments     = NULL;
         items[0].num_segments = 0;
         items[0].include      = rtc_inc;
      }
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      late_rtc = true;
      if (how == 2)
      {
         event_load_save_files(false);
         CHECK(!memcmp(legacy_ram, old, sizeof(old)),
               "left_out_fill: save RAM did not read its file");
      }
      else
         event_save_items_fill(false);
      CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "left_out_fill: save RAM not given back");
      memset(legacy_ram, 9, sizeof(legacy_ram));
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "left_out_fill: save RAM not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0)
               == (how < 2 ? 1u : 0u)
            && holding(BACKUPS, old, sizeof(old)) == (how < 2 ? 1u : 0u),
            "left_out_fill: the .srm not copied once");
      legacy_ram[0] ^= 1;
      save_files();
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0)
               == (how < 2 ? 1u : 0u),
            "left_out_fill: copied again");
   }
}

/* An item registered from loaded() and left out by the load's next
 * fill pass: save RAM reads the .srm right after, so no copy is owed. */
static void test_left_out_in_load_no_copy(void)
{
   char rtc[PATH_MAX_LENGTH];
   unsigned char old[12];
   struct retro_save_item items[1];
   static struct retro_save_item late[1];

   fill_bytes(old, sizeof(old), 0x31);
   start();
   path_init_savefile_rtc(srm_path);
   set_savefile = srm_path;
   fill_pathname(rtc, srm_path, ".rtc", sizeof(rtc));
   put(srm_path, old, sizeof(old));
   items[0] = buffer_item("first", flash_path);
   register_items(items, 1);
   late[0]               = buffer_item("late", rtc);
   late[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   rereg_items           = late;
   rereg_n               = 1;
   loaded_reregister     = true;
   loaded_reports_rtc    = true;
   event_load_save_files(false);
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "left_out_in_load: save RAM not given back");
   CHECK(!memcmp(legacy_ram, old, sizeof(old)),
         "left_out_in_load: save RAM did not read its file");
   legacy_ram[0] ^= 1;
   save_files();
   CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "left_out_in_load: save RAM not written");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0),
         "left_out_in_load: a copy of a file save RAM read");
}

/* Save RAM never read the .srm while an item replaced it: its first
 * write after the item leaves, with an image (pass 1) or without one,
 * copies the file once. How: 0 the item was at another file, 1 at the
 * .srm, 2 another item waits for its fill at the .srm. */
static void test_left_out_copies_srm(void)
{
   unsigned how, pass;
   unsigned char old[12];
   struct retro_save_item items[2];

   for (how = 0; how < 3; how++)
      for (pass = 0; pass < 2; pass++)
      {
         start();
         path_init_savefile_rtc(srm_path);
         fill_bytes(old, sizeof(old), 0x31);
         put(srm_path, old, sizeof(old));
         put(flash_path, "abcd", 4);
         items[0] = blob_item("flash", how == 1 ? srm_path : flash_path);
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
         register_items(items, 1);
         event_load_save_files(false);
         memset(legacy_ram, 9, sizeof(legacy_ram));
         blob_fail_save = !pass;
         items[0].path  = NULL;
         items[1]       = buffer_item("y", srm_path);
         register_items(items, how == 2 ? 2 : 1);
         blob_fail_save = false;
         save_files();
         CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
               "left_out_copies: save RAM not given back");
         CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
               && holding(BACKUPS, old, sizeof(old)) == 1,
               "left_out_copies: the file not copied once");
         legacy_ram[0] ^= 1;
         save_files();
         CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
               "left_out_copies: copied again");
      }

   /* No file: nothing is owed, so a save making no copies writes it */
   start();
   path_init_savefile_rtc(srm_path);
   put(flash_path, "abcd", 4);
   items[0]               = blob_item("flash", flash_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   blob_fail_save = true;
   items[0].path  = NULL;
   register_items(items, 1);
   blob_fail_save = false;
   event_save_files(true, false, false, false, NULL, NULL);
   CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "left_out_copies: a copy owed with no file");
}

/* An image a filled item took from the one that left gives save RAM
 * back too: the file is still copied before it is written over. */
static void test_left_out_taken_copies_srm(void)
{
   unsigned char old[12];
   struct retro_save_item items[2];

   start();
   path_init_savefile_rtc(srm_path);
   fill_bytes(old, sizeof(old), 0x41);
   put(srm_path, old, sizeof(old));
   items[0]               = blob_item("flash", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   blob_state[0] ^= 1;
   items[0].path  = NULL;
   register_items(items, 1);
   items[1]       = blob_item("y", srm_path);
   register_items(items, 2);
   event_save_items_fill(false);
   CHECK(     !save_item_files.num_orphans
         && !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "left_out_taken: the image not taken, or save RAM kept");
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, old, sizeof(old)) == 1,
         "left_out_taken: the file not copied once");
}

/* An item gone from the set, or no longer naming save RAM, gives it
 * back: the .srm save RAM never read is copied once before its first
 * write, with the item's image (pass 1) or without one. How: 0 no
 * items, 1 another id, 2 the memory dropped, 3 and another file. Given
 * back before the load, save RAM reads the file. */
static void test_given_back_copies_srm(void)
{
   unsigned how, pass;
   unsigned char old[12];
   struct retro_save_item items[1];

   fill_bytes(old, sizeof(old), 0x31);
   for (how = 0; how < 4; how++)
      for (pass = 0; pass < 2; pass++)
      {
         start();
         path_init_savefile_rtc(srm_path);
         put(srm_path, old, sizeof(old));
         put(flash_path, "abcd", 4);
         items[0]               = blob_item("flash", flash_path);
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
         register_items(items, 1);
         event_load_save_files(false);
         memset(legacy_ram, 9, sizeof(legacy_ram));
         blob_fail_save = !pass;
         if (how == 1)
            items[0] = buffer_item("other", a_sav);
         items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
         if (how == 3)
            items[0].path = a_sav;
         register_items(how ? items : NULL, how ? 1 : 0);
         blob_fail_save = false;
         save_files();
         CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
               "given_back_copies: save RAM not written");
         CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
               && holding(BACKUPS, old, sizeof(old)) == 1,
               "given_back_copies: the file not copied once");
         legacy_ram[0] ^= 1;
         save_files();
         CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
               "given_back_copies: copied again");
      }

   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, old, sizeof(old));
   items[0]               = blob_item("flash", flash_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   register_items(NULL, 0);
   CHECK(event_load_save_files(false)
         && !memcmp(legacy_ram, old, sizeof(old)),
         "given_back_copies: save RAM not loaded");
   legacy_ram[0] ^= 1;
   save_files();
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_copies: a file save RAM read copied");

   /* Still retired by the item that follows, which read the file */
   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, old, sizeof(old));
   put(flash_path, "abcd", 4);
   items[0]               = blob_item("flash", flash_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   items[0]               = buffer_item("y", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] ^= 0xff;
   save_files();
   CHECK(     holds(srm_path, image(), 12)
         && !copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0),
         "given_back_copies: copied with save RAM still retired");
}

/* The item that took over from a filled one, left out before its own
 * fill: a new id, or the same id moved to another file (pass 1). */
static void test_given_back_before_fill(void)
{
   unsigned pass;
   unsigned char old[12];
   struct retro_save_item items[1];

   fill_bytes(old, sizeof(old), 0x51);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, old, sizeof(old));
      put(flash_path, "abcd", 4);
      items[0]               = blob_item("flash", flash_path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      memset(legacy_ram, 9, sizeof(legacy_ram));
      if (pass)
         items[0].path = a_sav;
      else
      {
         items[0]               = blob_item("b", a_sav);
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      }
      register_items(items, 1);
      items[0].path = NULL;
      register_items(items, 1);
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "given_back_before_fill: save RAM not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && holding(BACKUPS, old, sizeof(old)) == 1,
            "given_back_before_fill: the file not copied once");
   }
}

/* An item at the .srm itself gone from the set: its last image lands
 * first and that image is what save RAM's first write copies; with no
 * image (pass 1), the file as it was. */
static void test_given_back_at_srm(void)
{
   unsigned pass;
   unsigned char old[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   fill_bytes(old, sizeof(old), 0x31);
   fill_bytes(last, sizeof(last), 0x77);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, old, sizeof(old));
      items[0]               = blob_item("flash", srm_path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      memcpy(blob_state, last, sizeof(last));
      blob_len = sizeof(last);
      memset(legacy_ram, 9, sizeof(legacy_ram));
      blob_fail_save = pass != 0;
      register_items(NULL, 0);
      blob_fail_save = false;
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "given_back_at_srm: save RAM not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && holding(BACKUPS, pass ? old : last, sizeof(old)) == 1,
            "given_back_at_srm: the file not copied once");
      legacy_ram[0] ^= 1;
      save_files();
      CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
            "given_back_at_srm: copied again");
   }
}

/* The item at the .srm gone and back before its last image is written:
 * it takes that image and save RAM stays retired, so nothing is copied
 * until it leaves for good. */
static void test_given_back_item_returns(void)
{
   unsigned char last[12];
   struct retro_save_item items[1];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!save_item_files.num_orphans && wram[0] == 2,
         "given_back_returns: the waiting image not taken");
   wram[0] = 3;
   save_files();
   CHECK(     holds(srm_path, image(), 12)
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_returns: copied with save RAM retired again");
   wram[0] = 4;
   memcpy(last, image(), sizeof(last));
   register_items(NULL, 0);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "given_back_returns: save RAM not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1,
         "given_back_returns: the last image not copied once");
}

/* Save RAM the core reports only after it registered: an item at the
 * .srm, or a folder holding it, is left out at the first fill, before
 * it is read, told or written, and the frontend's own .srm handling
 * keeps the file, copied first when the item may have written it in
 * an earlier session. A folder registered after the load gives back no
 * file read since. */
static void test_reported_at_fill(void)
{
   static const unsigned char on_disk[4] = { 7, 7, 7, 7 };
   static const char *const srm[]        = { "*.srm", NULL };
   const save_items_state_t *st = save_items_state_get_ptr();
   char newest[PATH_MAX_LENGTH];
   unsigned char older[12];
   struct retro_save_item items[2];
   unsigned i;

   for (i = 0; i < 3; i++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, on_disk, sizeof(on_disk));
      set_savefile   = srm_path;
      items[0]       = buffer_item("srm", srm_path);
      items[0].label = "Battery";
      if (i)
      {
         items[0].id           = "cards";
         items[0].path         = dir_s;
         items[0].storage      = RETRO_SAVE_STORAGE_CORE_FOLDER;
         items[0].segments     = NULL;
         items[0].num_segments = 0;
         items[0].include      = srm;
      }
      /* The third registers the folder once the game runs. */
      items[1]       = buffer_item("eep", eep_path);
      items[1].label = "EEPROM";
      if (i == 2)
      {
         register_items(&items[1], 1);
         CHECK(event_load_save_files(false) && loaded_calls == 1,
               "reported_at_fill: not loaded");
      }
      register_items(items, i == 2 ? 2 : 1);
      CHECK(st->num_issues == 0 && st->current->items[0].path,
            "reported_at_fill: left out at the call");
      if (i == 2)
         event_save_items_fill(false);
      else
         CHECK(event_load_save_files(false),
               "reported_at_fill: the .srm not loaded");
      CHECK(     st->num_issues == 1 && st->issues[0].item == 0
            && st->issues[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT
            && st->issues[0].field == (i ? RETRO_SAVE_FIELD_PATH
               : RETRO_SAVE_FIELD_LEGACY_MEMORY),
            "reported_at_fill: not left out at the fill");
      /* Told only of the item the frontend would write. */
      CHECK(notices(MSG_SAVE_ITEM_LEFT_OUT) == (i ? 0u : 1u),
            "reported_at_fill: the notice");
      CHECK(     !st->current->items[0].path
            && loaded_calls == (i == 2 ? 1u : 0u),
            "reported_at_fill: the item told");
      CHECK(!memcmp(legacy_ram, on_disk, sizeof(on_disk)),
            "reported_at_fill: the .srm not loaded into save RAM");
      /* Killed here. */
      CHECK(holds(srm_path, on_disk, sizeof(on_disk))
            && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
            "reported_at_fill: the .srm changed at the load");
      legacy_ram[0] = 9;
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "reported_at_fill: not written as without the item");
      CHECK(copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, newest,
               sizeof(newest)) == (i == 2 ? 0u : 1u)
            && (i == 2 || holds(newest, on_disk, sizeof(on_disk))),
            "reported_at_fill: the copy of what the file held");
   }

   /* Still not reported at the fill: kept and not checked again. Once
    * it reports a size, its writer leaves the item's file alone. */
   start();
   path_init_savefile_rtc(srm_path);
   set_savefile = srm_path;
   no_ram         = true;
   items[0]       = buffer_item("srm", srm_path);
   items[0].label = "Battery";
   register_items(items, 1);
   event_load_save_files(false);
   no_ram         = false;
   event_save_items_fill(false);
   CHECK(     st->num_issues == 0 && notice_num == 0
         && st->current->items[0].path && loaded_calls == 1,
         "reported_at_fill: a kept item checked again");
   wram[0] = 1;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   save_files();
   CHECK(holds(srm_path, image(), 12),
         "reported_at_fill: save RAM written over the item's file");
   CHECK(     save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
         && logged('W', "reported only now") == 1,
         "reported_at_fill: save RAM not retired once");

   /* The same, registered again before save RAM reports a size: the
    * record carries that it was checked. */
   start();
   path_init_savefile_rtc(srm_path);
   fill_bytes(older, sizeof(older), 0x30);
   put(srm_path, older, sizeof(older));
   set_savefile   = srm_path;
   no_ram         = true;
   items[0]       = buffer_item("srm", srm_path);
   items[0].label = "Battery";
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(!memcmp(image(), older, sizeof(older)), "reported_at_fill: not filled");
   wram[0] = 0x42;
   register_items(items, 1);
   no_ram  = false;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_save_items_fill(false);
   save_files();
   CHECK(     st->num_issues == 0 && st->current->items[0].path
         && holds(srm_path, image(), sizeof(older)),
         "reported_at_fill: a carried item left out after its fill");
}

/* An earlier session kept the item at the .srm; left out at its first
 * fill now, the file goes back to save RAM's own handling, which reads
 * it as save RAM and copies it before its first write. Pass 1 is a
 * first session, with no file. */
static void test_left_late_copied(void)
{
   static const unsigned char srm[4] = { 5, 6, 7, 8 };
   const save_items_state_t *st = save_items_state_get_ptr();
   char newest[PATH_MAX_LENGTH];
   struct retro_save_segment seg;
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      seg.data              = iram;
      seg.size              = sizeof(iram);
      items[0]              = buffer_item("srm", srm_path);
      items[0].label        = "Battery";
      items[0].segments     = &seg;
      items[0].num_segments = 1;
      if (!pass)
      {
         path_init_savefile_rtc(srm_path);
         set_savefile = srm_path;
         no_ram       = true;
         register_items(items, 1);
         event_load_save_files(false);
         CHECK(st->num_issues == 0 && st->current->items[0].path,
               "left_late: left out in the earlier session");
         memcpy(iram, srm, sizeof(srm));
         save_files();
         CHECK(holds(srm_path, srm, sizeof(srm)),
               "left_late: the earlier session's write");
         relaunch();
      }
      legacy_size  = 4;
      path_init_savefile_rtc(srm_path);
      set_savefile = srm_path;
      no_ram       = true;
      register_items(items, 1);
      no_ram       = false;
      event_load_save_files(false);
      CHECK(     st->num_issues == 1 && !st->current->items[0].path
            && notices(MSG_SAVE_ITEM_LEFT_OUT) == 1,
            "left_late: not left out at the first fill");
      legacy_ram[0] = 1;
      if (pass)
      {
         save_files();
         CHECK(holds(srm_path, legacy_ram, 4)
               && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
               "left_late: a copy with no file");
         continue;
      }
      CHECK(legacy_ram[1] == srm[1] && legacy_ram[3] == srm[3],
            "left_late: the file not read as save RAM");
      /* Killed here. */
      CHECK(holds(srm_path, srm, sizeof(srm))
            && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
            "left_late: the file changed at the load");
      save_files();
      CHECK(holds(srm_path, legacy_ram, 4),
            "left_late: save RAM not written");
      CHECK(copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, newest,
               sizeof(newest)) == 1 && holds(newest, srm, sizeof(srm)),
            "left_late: written over without a copy");
      legacy_ram[0] = 2;
      save_files();
      CHECK(holds(srm_path, legacy_ram, 4)
            && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
            "left_late: copied again");
   }
}

/* An item replacing save RAM at a new name starts empty; the old .srm
 * it does not list is named in the log. Listed, it is loaded. */
static void test_old_file_unlisted(void)
{
   static const unsigned char on_disk[12] = {9, 8, 7, 6, 5, 4, 3, 2, 1,
      0, 1, 2};
   const char *old[2];
   char want[PATH_MAX_LENGTH + 128];
   struct retro_save_item items[1];

   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, on_disk, sizeof(on_disk));
   items[0]               = buffer_item("srm", sav_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(wram[0] == 0, "old_file: an unlisted file loaded");
   snprintf(want, sizeof(want), "legacy_paths = NULL: \"%s\", where the "
         "frontend saved this memory before, is not among them", srm_path);
   CHECK(logged('W', want) == 1, "old_file: the old file not named");

   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, on_disk, sizeof(on_disk));
   old[0]                = srm_path;
   old[1]                = NULL;
   items[0].legacy_paths = old;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), on_disk, 12),
         "old_file: a listed file not loaded");
   CHECK(!logged('W', "was not loaded"), "old_file: a listed file named");
}

/* An old-layout file goes whole to legacy_load(): no tail, the old
 * file stays, the first write makes the new one, and the conversion
 * is logged. A refusal moves to the next name; with every name refused
 * the item is as the core left it, still told, and the notice names
 * the first. */
static void test_legacy_load(void)
{
   const char *legacy[3];
   unsigned char old[16];
   struct retro_save_item items[1];

   legacy[0] = a_sav;
   legacy[1] = b_sav;
   legacy[2] = NULL;
   fill_bytes(old, sizeof(old), 0x70);
   start();
   put(b_sav, old, sizeof(old));
   use_legacy_load       = true;
   items[0]              = buffer_item("srm", srm_path);
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "legacy_load: not loaded");
   CHECK(     legacy_calls == 1 && legacy_last_index == 1
         && legacy_last_len == 16 && wram[0] == 0x33 && loaded_calls == 1,
         "legacy_load: not converted");
   CHECK(     !save_items_state_get_ptr()->current->items[0].tail_size
         && save_item_files.files[0].initial,
         "legacy_load: a tail, or not taken up first");
   CHECK(logged('I', "Converted") == 1, "legacy_load: not logged");
   CHECK(save_files() && holds(srm_path, image(), 12)
         && holds(b_sav, old, sizeof(old)),
         "legacy_load: not written to its own name");

   start();
   put(a_sav, old, 12);
   put(b_sav, old, 16);
   use_legacy_load     = true;
   legacy_refuse_below = 1;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "legacy_load: second not loaded");
   CHECK(legacy_calls == 2 && legacy_last_index == 1 && notice_num == 0,
         "legacy_load: the next name not tried");

   start();
   put(a_sav, old, 12);
   put(b_sav, old, 16);
   use_legacy_load     = true;
   legacy_refuse_below = 2;
   register_items(items, 1);
   CHECK(!event_load_save_files(false), "legacy_load: loaded when refused");
   CHECK(legacy_calls == 2 && wram[0] == 0 && loaded_calls == 1,
         "legacy_load: the refused item");
   CHECK(     notices(MSG_SAVE_ITEM_LEGACY_REFUSED) == 1
         && logged('W', a_sav) == 1,
         "legacy_load: the refusal not shown with the first name");
   CHECK(save_files() && !exists(srm_path) && holds(a_sav, old, 12),
         "legacy_load: written after a refusal");
}

/* An earlier name that can't be read is shown: an rzip file no reader
 * takes (pass 0), also when the next name loads (pass 1); an empty file
 * is passed over without a word (pass 2). Its file stays as it is. */
static void test_legacy_unreadable(void)
{
   const char *legacy[3];
   unsigned char bad[32];
   unsigned char old[12];
   struct retro_save_item items[1];
   unsigned pass;

   legacy[0] = a_sav;
   legacy[1] = b_sav;
   legacy[2] = NULL;
   memset(bad, 0, sizeof(bad));
   memcpy(bad, "#RZIPv\001#", 8);
   bad[10] = 1;
   bad[12] = 16;
   bad[20] = 8;
   memset(bad + 24, 0xee, 8);
   fill_bytes(old, sizeof(old), 0x10);
   for (pass = 0; pass < 3; pass++)
   {
      size_t len = pass < 2 ? sizeof(bad) : 0;
      start();
      put(a_sav, bad, len);
      if (pass == 1)
         put(b_sav, old, sizeof(old));
      items[0]              = buffer_item("srm", srm_path);
      items[0].legacy_paths = legacy;
      register_items(items, 1);
      CHECK(event_load_save_files(false) == (pass == 1),
            "legacy_unreadable: the next name not tried");
      CHECK(     notices(MSG_SAVE_ITEM_LEGACY_UNREADABLE) == (len ? 1u : 0u)
            && logged('W', a_sav) == (len ? 1u : 0u)
            && notice_num == (len ? 1u : 0u),
            "legacy_unreadable: not shown with its name, or an empty one");
      wram[0] = 0x5a;
      CHECK(     save_files() && holds(srm_path, image(), 12)
            && holds(a_sav, bad, len)
            && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
            "legacy_unreadable: the old file written");
   }
}

/* Without legacy_load() a buffer reads an earlier name raw, its tail
 * following it to the new name, a size that differs shown; a blob gets
 * it through blob_load(). */
static void test_legacy_raw(void)
{
   const char *legacy[2];
   unsigned char old[16];
   struct retro_save_item items[1];

   legacy[0] = a_sav;
   legacy[1] = NULL;
   fill_bytes(old, sizeof(old), 0x10);
   start();
   put(a_sav, old, sizeof(old));
   items[0]              = buffer_item("srm", srm_path);
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), old, 12),
         "legacy_raw: not read raw");
   CHECK(     notices(MSG_SAVE_ITEM_LEGACY_SIZE) == 1
         && logged('W', a_sav) == 1, "legacy_raw: the size not shown");
   CHECK(save_files() && holds(srm_path, old, sizeof(old)),
         "legacy_raw: the tail did not follow");

   start();
   put(a_sav, old, 12);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && notice_num == 0,
         "legacy_raw: the same size shown");

   start();
   put(a_sav, old, 4);
   items[0]              = blob_item("flash", flash_path);
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && blob_len == 4
         && !memcmp(blob_state, old, 4), "legacy_raw: blob not loaded");
}

/* An earlier name newer than the own file is shown once. */
static void test_legacy_newer(void)
{
   const char *legacy[2];
   unsigned char file[12];
   int64_t mtime = 0;
   struct retro_save_item items[1];

   legacy[0] = a_sav;
   legacy[1] = NULL;
   fill_bytes(file, sizeof(file), 1);
   start();
   put(srm_path, file, sizeof(file));
   put(a_sav, file, sizeof(file));
   CHECK(path_get_mtime(srm_path, &mtime)
         && path_set_mtime(a_sav, mtime - 60), "legacy_newer: mtime");
   items[0]              = buffer_item("srm", srm_path);
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && notice_num == 0,
         "legacy_newer: an older name shown");

   start();
   put(srm_path, file, sizeof(file));
   put(a_sav, file, sizeof(file));
   CHECK(path_get_mtime(srm_path, &mtime)
         && path_set_mtime(a_sav, mtime + 60), "legacy_newer: mtime");
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), file, 12),
         "legacy_newer: its own file not read");
   CHECK(     notices(MSG_SAVE_ITEM_LEGACY_NEWER) == 1
         && logged('W', a_sav) == 1, "legacy_newer: the newer not shown");
}

/* An item at the .srm reads it; save RAM's load leaves it alone. */
static void test_item_at_srm_load(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];

   fill_bytes(file, sizeof(file), 0x30);
   start();
   no_ram = true;
   path_init_savefile_rtc(srm_path);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), file, 12),
         "item_at_srm: not filled");
   wram[0] ^= 0xff;
   save_files();
   CHECK(holds(srm_path, image(), 12), "item_at_srm: the change not written");
   CHECK(     logged('I', "left unread") == 0
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 0,
         "item_at_srm: save RAM left the item's file unread");

   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, file, 0);
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_FILE_EMPTY) == 1,
         "item_at_srm: the empty file not shown once");
}

/* A subsystem session keeps an item at a memory's own file. The memory
 * the core reports is still loaded, so a save while another item waits
 * for its fill does not blank the file; an empty file is told once. */
static void test_item_at_memory_file(void)
{
   char content[PATH_MAX_LENGTH];
   char slot[PATH_MAX_LENGTH];
   unsigned char file[12];
   struct retro_save_item items[2];
   union string_list_elem_attr attr;
   struct subsystem_paths *subs = NULL;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x30);
   fill_pathname_join(content, dir_s, "game.gb", sizeof(content));
   fill_pathname_join(slot, dir_s, "game.sav", sizeof(slot));
   subsystem_paths_append(&subs, content);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      attr.i = SUB_MEMORY;
      string_list_append(task_save_files, slot, attr);
      set_subsystem    = subs;
      set_savefile_dir = dir_s;
      legacy_size      = sizeof(file);
      put(slot, file, pass ? 0 : sizeof(file));
      items[0]               = buffer_item("sav", "sav");
      items[0].root          = RETRO_SAVE_ROOT_FRONTEND;
      items[0].content_index = 0;
      register_items(items, 1);
      CHECK(     save_items_state_get_ptr()->current->items[0].path
            && string_is_equal(
               save_items_state_get_ptr()->current->items[0].path, slot),
            "item_at_memory: the item not at the memory's file");
      event_load_save_files(false);
      if (pass)
      {
         CHECK(notices(MSG_SAVE_FILE_EMPTY) == 1,
               "item_at_memory: the empty file not shown once");
         continue;
      }
      CHECK(     !memcmp(legacy_ram, file, sizeof(file))
            && !memcmp(image(), file, sizeof(file)),
            "item_at_memory: the memory or the item not loaded");
      items[1] = buffer_item("b", a_sav);
      register_items(items, 2);
      save_files();
      CHECK(     holds(slot, file, sizeof(file))
            && !copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0),
            "item_at_memory: the file blanked");
   }
   free(subs);
}

/* A newer earlier name is not shown while the frontend still writes
 * it: the .srm of save RAM, reported and not replaced. */
static void test_legacy_newer_written(void)
{
   unsigned pass;
   const char *legacy[2];
   unsigned char file[12];
   int64_t mtime = 0;
   struct retro_save_item items[1];

   legacy[0] = srm_path;
   legacy[1] = NULL;
   fill_bytes(file, sizeof(file), 0x40);
   for (pass = 0; pass < 3; pass++)
   {
      start();
      no_ram = pass == 1;
      path_init_savefile_rtc(srm_path);
      put(a_sav, file, sizeof(file));
      put(srm_path, file, sizeof(file));
      CHECK(path_get_mtime(a_sav, &mtime)
            && path_set_mtime(srm_path, mtime + 60),
            "legacy_written: mtime");
      items[0]              = buffer_item("sav", a_sav);
      items[0].legacy_paths = legacy;
      if (pass == 2)
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      CHECK(event_load_save_files(false), "legacy_written: not loaded");
      CHECK(notices(MSG_SAVE_ITEM_LEGACY_NEWER) == (pass ? 1u : 0u),
            pass ? "legacy_written: a newer name not shown"
            : "legacy_written: the live .srm shown as newer");
   }
}

/* The core registers again from inside legacy_load() and loaded(): no
 * item is filled or told twice. */
static void test_legacy_reregister(void)
{
   const char *legacy[2];
   unsigned char old[12];
   struct retro_save_item items[1];

   legacy[0] = a_sav;
   legacy[1] = NULL;
   fill_bytes(old, sizeof(old), 0x50);
   start();
   put(a_sav, old, sizeof(old));
   use_legacy_load       = true;
   legacy_reregister     = true;
   items[0]              = buffer_item("srm", srm_path);
   items[0].legacy_paths = legacy;
   rereg_items           = items;
   rereg_n               = 1;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "legacy_rereg: not loaded");
   CHECK(legacy_calls == 1 && loaded_calls == 1 && wram[0] == 0x33,
         "legacy_rereg: not converted and told once");
   event_save_items_fill(false);
   CHECK(legacy_calls == 1 && loaded_calls == 1,
         "legacy_rereg: filled or told twice");

   start();
   put(a_sav, old, sizeof(old));
   use_legacy_load   = true;
   loaded_reregister = true;
   rereg_items       = items;
   rereg_n           = 1;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "legacy_rereg: second not loaded");
   CHECK(legacy_calls == 1 && loaded_calls == 1,
         "legacy_rereg: not told once");
   event_save_items_fill(false);
   CHECK(legacy_calls == 1 && loaded_calls == 1,
         "legacy_rereg: filled or told twice from loaded()");
   CHECK(errors() == 0, "legacy_rereg: an error");
}

/* The first earlier name that exists fills the item; the next write
 * goes to its own name and the old file stays. Its own name wins once
 * it exists. */
static void test_legacy_paths(void)
{
   static const unsigned char zeros[12] = {0};
   const char *legacy[3];
   unsigned char old[12];
   struct retro_save_item items[1];

   legacy[0] = a_sav;
   legacy[1] = b_sav;
   legacy[2] = NULL;
   memset(old, 7, sizeof(old));
   start();
   put(b_sav, old, sizeof(old));
   items[0]              = buffer_item("srm", srm_path);
   items[0].legacy_paths = legacy;
   register_items(items, 1);
   CHECK(event_load_save_files(false) && !memcmp(image(), old, 12),
         "legacy_paths: the oldest name not read");
   wram[0] = 1;
   CHECK(save_files() && holds(srm_path, image(), 12)
         && holds(b_sav, old, sizeof(old)),
         "legacy_paths: not written to its own name");

   start();
   put(b_sav, old, sizeof(old));
   put(srm_path, zeros, sizeof(zeros));
   register_items(items, 1);
   CHECK(event_load_save_files(false) && wram[0] == 0 && errors() == 0,
         "legacy_paths: an earlier name read over its own file");
}

/* An item added after the load is filled and told at the next frame
 * start, never inside the call that registered it, and once; a kept id
 * moved to another file is filled and told again. */
static void test_late_loaded(void)
{
   static const unsigned char on_card[6] = {'S', 'A', 'V', 'E', 'D', '!'};
   struct retro_save_item items[2];

   start();
   put(card_path, on_card, sizeof(on_card));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(loaded_calls == 1, "late_loaded: not told at the load");
   items[1] = card_item("card", card_path);
   register_items(items, 2);
   CHECK(loaded_calls == 1, "late_loaded: told inside the call");
   event_save_items_fill(false);
   CHECK(     loaded_calls == 2 && loaded_in_set == 0
         && !memcmp(card, on_card, sizeof(card)),
         "late_loaded: not filled and told at the frame start");
   event_save_items_fill(false);
   CHECK(loaded_calls == 2, "late_loaded: told twice");
   items[1].path = card2_path;
   register_items(items, 2);
   CHECK(loaded_calls == 2, "late_loaded: told inside the moving call");
   event_save_items_fill(false);
   CHECK(loaded_calls == 3 && loaded_in_set == 0,
         "late_loaded: a moved item not told again");
}

/* loaded() registers again without the item it was told: the items
 * that moved to the indices already passed are still told. */
static void test_loaded_reregister_moves(void)
{
   struct retro_save_item items[3];

   start();
   items[0]          = blob_item("flash", flash_path);
   items[1]          = buffer_item("srm", srm_path);
   items[2]          = card_item("card", card_path);
   loaded_reregister = true;
   rereg_items       = items + 1;
   rereg_n           = 2;
   register_items(items, 3);
   event_load_save_files(false);
   CHECK(loaded_calls == 3, "loaded_moves: a moved item not told");
   event_save_items_fill(false);
   CHECK(loaded_calls == 3 && errors() == 0,
         "loaded_moves: told twice, or an error");
}

/* As runloop.c does with a refused SET_SAVE_INTERFACE */
static void register_refused(const struct retro_save_item *items,
      unsigned n)
{
   struct retro_save_interface iface;
   struct save_items_paths paths;
   memset(&iface, 0, sizeof(iface));
   memset(&paths, 0, sizeof(paths));
   iface.interface_version = 1;
   iface.num_items         = n;
   iface.item_size         = sizeof(struct retro_save_item);
   iface.items             = items;
   CHECK(!save_items_register(&iface, &paths), "register_refused: taken");
   if (save_items_state_get_ptr()->dropped)
      event_save_items_registered();
   save_items_drop_previous();
}

/* An item left out, then back at its file before the next save of the
 * files: filled from its last image, which is newer than the file.
 * Another item leaves at the same time. */
static void test_left_out_back(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[2];
   unsigned char older[12];
   unsigned char newest[12];

   start();
   items[0]       = buffer_item("srm", srm_path);
   items[0].label = "Battery";
   items[1]       = card_item("card", card_path);
   register_items(items, 2);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   memcpy(older, image(), sizeof(older));
   CHECK(holds(srm_path, older, sizeof(older)),
         "left_out_back: not written");
   wram[0] = 2;
   memcpy(newest, image(), sizeof(newest));
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(     st->num_issues == 1
         && st->issues[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT
         && save_item_files.num_orphans == 2,
         "left_out_back: not left out");
   wram[0]       = 3;
   items[0].path = srm_path;
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), newest, sizeof(newest)),
         "left_out_back: not filled from the last image");
   /* Killed here: the file as last written. */
   CHECK(holds(srm_path, older, sizeof(older)),
         "left_out_back: the file changed at the fill");
   CHECK(     save_files() && !save_item_files.num_orphans
         && holds(srm_path, newest, sizeof(newest)) && !exists(card_path),
         "left_out_back: the last image not written");
   CHECK(saved(srm_path) == 2, "left_out_back: written twice");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !recovered(), "left_out_back: a copy");
}

/* An item that leaves after its fill: its last image, as it left, is
 * written at the next save of the files. One never filled leaves
 * nothing. */
static void test_orphans(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("a", a_sav);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 3;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   CHECK(save_item_files.num_orphans == 1 && !exists(a_sav),
         "orphans: not kept");
   wram[0] = 4;
   CHECK(     save_files() && !save_item_files.num_orphans
         && holds(a_sav, want, sizeof(want)),
         "orphans: the last image not written");

   start();
   register_items(items, 1);
   wram[0] = 5;
   register_items(NULL, 0);
   CHECK(!save_item_files.num_orphans, "orphans: an unfilled item kept");
   CHECK(save_files() && !exists(a_sav), "orphans: an unfilled item written");
}

/* A card whose folder a core folder item now selects: the card's last
 * image is in its file for the core, and never over what the core
 * writes there. */
static void test_orphan_core_folder(void)
{
   char dir[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   static const char *const inc[] = { "*.bin", NULL };
   struct retro_save_item items[1];
   struct retro_save_item core[1];
   unsigned w;

   fill_pathname_join(dir, dir_s, "cards", sizeof(dir));
   fill_pathname_join(file, dir, "card.bin", sizeof(file));
   start();
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   clear_dir(dir);
   path_mkdir(dir);
   put(file, "ABCDEF", 6);
   items[0] = card_item("card", file);
   register_items(items, 1);
   event_load_save_files(false);
   card[0] = 'z';
   memset(&core[0], 0, sizeof(core[0]));
   core[0].id            = "cards";
   core[0].label         = "Cards";
   core[0].path          = dir;
   core[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   core[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   core[0].include       = inc;
   core[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   w = logged('W', "");
   register_items(core, 1);
   CHECK(     !save_item_files.num_orphans && holds(file, "zBCDEF", 6)
         && logged('W', "") == w,
         "orphan_core_folder: the last image not in the core's file");
   put(file, "CORE!!!", 7);
   CHECK(save_files() && holds(file, "CORE!!!", 7) && notice_num == 0,
         "orphan_core_folder: written over the core's file");
   fill_pathname_join(file, dir, "backups", sizeof(file));
   clear_dir(file);
   path_rmdir(file);
   clear_dir(dir);
   path_rmdir(dir);
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
}

#if !defined(_WIN32) && !defined(__APPLE__)
/* Names that differ by case are two files here: the card's last image
 * is written though a core file (pass 0) or folder (1) has the other. */
static void test_orphan_core_other_case(void)
{
   char dir[PATH_MAX_LENGTH];
   char upper[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   static const char *const inc[] = { "*.bin", NULL };
   struct retro_save_item items[1];
   struct retro_save_item core[1];
   unsigned pass;

   fill_pathname_join(dir, dir_s, "cards", sizeof(dir));
   fill_pathname_join(upper, dir_s, "CARDS", sizeof(upper));
   fill_pathname_join(other, dir, "card.bin", sizeof(other));
   for (pass = 0; pass < 2; pass++)
   {
      fill_pathname_join(file, dir, pass ? "card.bin" : "Card.bin",
            sizeof(file));
      start();
      clear_dir(dir);
      path_mkdir(dir);
      put(file, "ABCDEF", 6);
      items[0] = card_item("card", file);
      register_items(items, 1);
      event_load_save_files(false);
      card[0] = 'z';
      memset(&core[0], 0, sizeof(core[0]));
      core[0].id            = "cards";
      core[0].label         = "Cards";
      core[0].path          = pass ? upper : other;
      core[0].storage       = pass ? RETRO_SAVE_STORAGE_CORE_FOLDER
                                   : RETRO_SAVE_STORAGE_CORE_FILE;
      core[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
      core[0].include       = pass ? inc : NULL;
      core[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      register_items(core, 1);
      CHECK(     save_item_files.num_orphans == 1
            && !logged('W', "core-owned"),
            "orphan_other_case: the image dropped");
      save_files();
      CHECK(holds(file, "zBCDEF", 6),
            "orphan_other_case: the last image not written");
      fill_pathname_join(file, dir, "backups", sizeof(file));
      clear_dir(file);
      path_rmdir(file);
      clear_dir(dir);
      path_rmdir(dir);
   }
}
#endif

/* A core-owned item registered after the card left, before the card's
 * last image is written: the image is in the file for the core, at the
 * same file (pass 0) or in a folder selecting it (1). Names that differ
 * by case (2, 3) are one file on Windows, two where case keeps them
 * apart, and there the image is written at the next save. */
static void test_orphan_core_after_close(void)
{
   char dir[PATH_MAX_LENGTH];
   char upper_dir[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   static const char *const inc[] = { "*.bin", NULL };
   struct retro_save_item items[1];
   struct retro_save_item core[1];
   unsigned pass;
#if defined(__APPLE__)
   unsigned passes = 2;
#else
   unsigned passes = 4;
#endif
#if defined(_WIN32)
   bool apart      = false;
#else
   bool apart      = true;
#endif

   fill_pathname_join(dir, dir_s, "cards", sizeof(dir));
   fill_pathname_join(upper_dir, dir_s, "CARDS", sizeof(upper_dir));
   fill_pathname_join(other, dir, "card.bin", sizeof(other));
   for (pass = 0; pass < passes; pass++)
   {
      bool taken = pass < 2 || !apart;
      fill_pathname_join(file, dir, pass == 2 ? "Card.bin" : "card.bin",
            sizeof(file));
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      clear_dir(dir);
      path_mkdir(dir);
      put(file, "ABCDEF", 6);
      items[0] = card_item("card", file);
      register_items(items, 1);
      event_load_save_files(false);
      card[0] = 'z';
      register_items(NULL, 0);
      CHECK(save_item_files.num_orphans == 1,
            "orphan_core_after: no last image waiting");
      memset(&core[0], 0, sizeof(core[0]));
      core[0].id            = "core";
      core[0].label         = "Core";
      core[0].path          = (pass & 1) ? (pass == 3 ? upper_dir : dir)
                                         : other;
      core[0].storage       = (pass & 1) ? RETRO_SAVE_STORAGE_CORE_FOLDER
                                         : RETRO_SAVE_STORAGE_CORE_FILE;
      core[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
      core[0].include       = (pass & 1) ? inc : NULL;
      core[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      register_items(core, 1);
      CHECK(holds(file, taken ? "zBCDEF" : "ABCDEF", 6),
            "orphan_core_after: not in the core's file, or in another");
      if (taken)
         put(file, "CORE!!!", 7);
      save_files();
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      CHECK(!save_item_files.num_orphans,
            "orphan_core_after: the image still waits");
      if (taken)
         CHECK(holds(file, "CORE!!!", 7) && !logged('W', "core-owned"),
               "orphan_core_after: written over the core's file");
      else
         CHECK(     holds(file, "zBCDEF", 6)
               && !logged('W', "core-owned"),
               "orphan_core_after: another file's image not written");
      fill_pathname_join(file, dir, "backups", sizeof(file));
      clear_dir(file);
      path_rmdir(file);
      clear_dir(dir);
      path_rmdir(dir);
   }

   /* The memory a left-out item's image retired: given back, unless its
    * own file is the core's now; also with the saves off at the
    * registration (passes 2, 3) */
   for (pass = 0; pass < 4; pass++)
   {
      const char *path = (pass & 1) ? srm_path : a_sav;
      start();
      if (pass < 2)
         runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      legacy_size = 12;
      path_init_savefile_rtc(srm_path);
      items[0]               = buffer_item("srm", path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      wram[0]       = 1;
      items[0].path = NULL;
      register_items(items, 1);
      CHECK(     save_item_files.num_orphans == 1
            && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "orphan_core_after: the left-out image not waiting");
      memset(&core[0], 0, sizeof(core[0]));
      core[0].id            = "core";
      core[0].label         = "Core";
      core[0].path          = path;
      core[0].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
      core[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
      core[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
      register_items(core, 1);
      runloop_st.flags     &= ~RUNLOOP_FLAG_USE_SRAM;
      put(path, "CORE!!!", 7);
      memset(legacy_ram, 9, 12);
      save_files();
      save_files();
      CHECK(holds(path, "CORE!!!", 7),
            "orphan_core_after: the memory's image over the core's file");
      CHECK(     save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
                  == ((pass & 1) != 0)
            && !logged('W', "reported only now"),
            "orphan_core_after: the memory's retirement");
      if (!(pass & 1))
         CHECK(holds(srm_path, legacy_ram, 12),
               "orphan_core_after: the memory not given back");
   }
}

/* A card inserted while the game runs, its file on disk: a save of the
 * files before its fill leaves the file alone, the fill reads it. The
 * same id moved reads that file; with no file, the item is taken up as
 * it is and written once it changes. */
static void test_late_fill(void)
{
   static const unsigned char saved6[6] = {'S', 'A', 'V', 'E', 'D', '!'};
   static const unsigned char other[6]  = {'O', 'T', 'H', 'E', 'R', '!'};
   struct retro_save_item items[2];

   start();
   put(card_path, saved6, sizeof(saved6));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   items[1] = card_item("card", card_path);
   register_items(items, 2);
   CHECK(     event_save_items_fill_pending()
         && !save_item_files.files[1].taken_up,
         "late_fill: filled inside the call");
   CHECK(     save_files() && !saved(card_path)
         && holds(card_path, saved6, sizeof(saved6)),
         "late_fill: written before its fill");
   event_save_items_fill(false);
   CHECK(     !event_save_items_fill_pending()
         && save_item_files.files[1].taken_up
         && !memcmp(card, saved6, sizeof(card)),
         "late_fill: not filled");
   CHECK(save_files() && !saved(card_path),
         "late_fill: rewritten unchanged");

   put(card2_path, other, sizeof(other));
   items[1].path = card2_path;
   register_items(items, 2);
   CHECK(event_save_items_fill_pending(), "late_fill: the move not filled");
   event_save_items_fill(false);
   CHECK(!memcmp(card, other, sizeof(card)),
         "late_fill: the moved id not read");
   CHECK(     save_files() && holds(card_path, saved6, sizeof(saved6))
         && holds(card2_path, other, sizeof(other)),
         "late_fill: a file changed");

   start();
   register_items(items, 1);
   event_load_save_files(false);
   memcpy(card, "fresh!", 6);
   items[1].path = b_sav;
   register_items(items, 2);
   event_save_items_fill(false);
   CHECK(!memcmp(card, "fresh!", 6), "late_fill: changed at its fill");
   CHECK(save_files() && !exists(b_sav), "late_fill: written untouched");
   card[0] = 'F';
   CHECK(save_files() && holds(b_sav, card, sizeof(card)),
         "late_fill: not written once changed");
}

/* No memory to keep a closed item's image: it goes to a recovery file
 * at once, beside the file's copies. */
static void test_orphan_no_memory(void)
{
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   fail_save_reallocs = true;
   register_items(NULL, 0);
   fail_save_reallocs = false;
   CHECK(     !save_item_files.num_orphans
         && holding(BACKUPS, image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "orphan_no_memory: not recovered");
   CHECK(save_files() && !exists(srm_path) && !errors(),
         "orphan_no_memory: written later, or an error");
}

/* A departed item's last image whose file owes a copy that a save of
 * the files cannot make: an unsynced save leaves it waiting for the
 * next, as save RAM's memory waits; it is never dropped unwritten. */
static void test_orphan_waits_for_copy(void)
{
   unsigned char file[12], other[16], want[12];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   wram[0] = 1;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   CHECK(     !event_save_files(true, false, false, false, NULL, NULL)
         && save_item_files.num_orphans == 1
         && holds(blk_srm, other, sizeof(other)),
         "orphan_waits: dropped inside a frame");
   block_copies(true);
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && save_item_files.num_orphans == 1
         && holds(blk_srm, other, sizeof(other)) && recovered() == 1
         && holding("cfg/recovery", want, sizeof(want)) == 1,
         "orphan_waits: dropped at an unsynced save");
   block_copies(false);
   CHECK(     save_files() && !save_item_files.num_orphans
         && holds(blk_srm, want, sizeof(want))
         && holding(BLK "/backups", other, sizeof(other)) == 1,
         "orphan_waits: not written once copied");
}

/* Where save RAM's image goes to a recovery file when its owed copy
 * cannot be made (a synced save, the flush before a state load), so
 * does a departed item's: its file kept, the orphan gone. */
static void test_orphan_recovered_unwritten(void)
{
   unsigned char file[12], other[16], want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_mkdir(BLK);
      fill_bytes(file, sizeof(file), 0xb0);
      put(blk_srm, file, sizeof(file));
      items[0] = buffer_item("srm", blk_srm);
      register_items(items, 1);
      event_load_save_files(false);
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
      wram[0] = (unsigned char)(2 + pass);
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      block_copies(true);
      if (pass)
         save_files();
      else
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      block_copies(false);
      CHECK(     !save_item_files.num_orphans
            && holds(blk_srm, other, sizeof(other))
            && holding("cfg/recovery", want, sizeof(want)) == 1,
            pass ? "orphan_recovered: not recovered at a synced save"
                 : "orphan_recovered: not recovered before a state load");
      /* Its own recovery file, not the held one beside it */
      if (!pass)
      {
         struct save_file *f = save_file_at(blk_srm);
         CHECK(     f
               && retro_atomic_load_acquire_int(&f->held)
                  == SAVE_FILE_HELD_NONE
               && logged('W', "Unsaved progress:") == 1,
               "orphan_recovered: held before a state load");
      }
   }
}

/* A failed write at a synced save or kept flush can land in the
 * session's held file as the orphan goes: no later hold replaces it. */
static void test_orphan_held_file_kept(void)
{
   unsigned char file[12], other[16], want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_mkdir(BLK);
      fill_bytes(file, sizeof(file), 0xb0);
      put(blk_srm, file, sizeof(file));
      items[0] = buffer_item("srm", blk_srm);
      register_items(items, 1);
      event_load_save_files(false);
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
      wram[0] = (unsigned char)(4 + pass);
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      block_copies(true);
      event_save_files(true, false, false, true, NULL, NULL);
      if (pass)
         event_flush_kept_save_files(true, false);
      else
         save_files();
      CHECK(     !save_item_files.num_orphans
            && holding("cfg/recovery", want, sizeof(want)) == 1,
            "orphan_held: the image not held as the orphan went");
      register_items(items, 1);
      event_save_items_fill(false);
      wram[0] = 7;
      event_save_files(true, false, false, true, NULL, NULL);
      block_copies(false);
      CHECK(holding("cfg/recovery", want, sizeof(want)) == 1,
            pass ? "orphan_held: replaced after a kept flush"
                 : "orphan_held: replaced after a synced save");
   }
}

/* A departed item's image held or recovered after a failed write:
 * save RAM gets its memory back, its first write pays the copy of the
 * .srm it never read, and the image stays in its file (pass 1: the
 * session's held file, which save RAM's own failed write must spare). */
static void test_orphan_failed_gives_back(void)
{
   unsigned char file[12], other[16], want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_mkdir(BLK);
      path_init_savefile_rtc(blk_srm);
      fill_bytes(file, sizeof(file), 0xb0);
      put(blk_srm, file, sizeof(file));
      items[0]               = buffer_item("srm", blk_srm);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
      memset(wram, 0x40 + pass, sizeof(wram));
      memset(iram, 0x50, sizeof(iram));
      memcpy(want, image(), sizeof(want));
      block_copies(true);
      items[0].path = NULL;
      register_items(items, 1);
      if (pass)
      {
         event_save_files(true, false, false, true, NULL, NULL);
         CHECK(     save_item_files.num_orphans == 1
               && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
               "failed_gives_back: given back while the image waits");
      }
      memset(legacy_ram, 9, sizeof(legacy_ram));
      save_files();
      block_copies(false);
      CHECK(     !save_item_files.num_orphans
            && !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "failed_gives_back: save RAM still retired");
      CHECK(holds(blk_srm, other, sizeof(other)),
            "failed_gives_back: written without the copy");
      CHECK(     retro_atomic_load_acquire_int(&save_file_at(blk_srm)->owed)
               & (1 << SAVE_BACKUP_NOT_LOADED),
            "failed_gives_back: the .srm's copy not owed");
      CHECK(holding("cfg/recovery", want, sizeof(want)) == 1,
            "failed_gives_back: save RAM's write took the image's file");
      legacy_ram[0] = 1;
      save_files();
      save_files();
      CHECK(holds(blk_srm, legacy_ram, sizeof(legacy_ram)),
            "failed_gives_back: save RAM never written");
      CHECK(holding(BLK "/backups", other, sizeof(other)) == 1,
            "failed_gives_back: the .srm not copied once");
      CHECK(holding("cfg/recovery", want, sizeof(want)) == 1,
            "failed_gives_back: the image's file lost");
   }

   /* In no file: the memory stays retired */
   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   put(blk_srm, file, sizeof(file));
   items[0]               = buffer_item("srm", blk_srm);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   put(blk_srm, other, sizeof(other));
   wram[0] = 9;
   block_copies(true);
   path_rmdir("cfg/recovery");
   put("cfg/recovery", "x", 1);
   items[0].path = NULL;
   register_items(items, 1);
   save_files();
   filestream_delete("cfg/recovery");
   block_copies(false);
   CHECK(     save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
         && holds(blk_srm, other, sizeof(other)),
         "failed_gives_back: given back with its image in no file");
}

static void block_write(const char *path, bool on);
static void fail_writes_of(const char *bytes);

/* The files a departed item's image can be in */
static unsigned image_files(const void *data, size_t len)
{
   return   holding(DIR_S, data, len) + holding(BLK, data, len)
          + holding(BLK "/backups", data, len) + holding(BACKUPS, data, len)
          + holding("cfg/recovery", data, len) + holding("cfg", data, len);
}

/* The save's folder, its copies and every recovery location fail
 * together. @style 2: the write itself fails, no copy being owed. */
static void no_file_takes(unsigned style, bool on)
{
   block_copies(on);
   if (style == 2)
      block_write(blk_srm, on);
   path_mkdir("cfg");
   if (on)
   {
      path_rmdir("cfg/recovery");
      put("cfg/recovery", "x", 1);
   }
   else
      filestream_delete("cfg/recovery");
}

/* An item left with @want while no file takes it. @style 0: the core
 * registers without it. 1: left out, its memory retired. 2: as 0, the
 * file unchanged since the load. */
static void item_left_no_file(unsigned style, unsigned char *want)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   if (style == 1)
      path_init_savefile_rtc(blk_srm);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   if (style == 1)
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (style != 2)
   {
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
   }
   memset(wram, 0x71, sizeof(wram));
   memset(iram, 0x72, sizeof(iram));
   memcpy(want, image(), 12);
   if (style == 1)
   {
      items[0].path = NULL;
      register_items(items, 1);
   }
   else
      register_items(NULL, 0);
   no_file_takes(style, true);
}

/* 0: unsynced save. 1: synced save. 2: kept flush (menu, pause).
 * 3: the flush before a state load. */
static void save_by(unsigned how)
{
   switch (how)
   {
      case 0:
         event_save_files(true, false, false, true, NULL, NULL);
         break;
      case 1:
         save_files();
         break;
      case 2:
         event_flush_kept_save_files(true, false);
         break;
      default:
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         break;
   }
}

static void no_file_check(bool ok, unsigned style, unsigned how,
      const char *what)
{
   char msg[96];
   snprintf(msg, sizeof(msg), "no_file style %u how %u: %s", style, how,
         what);
   CHECK(ok, msg);
}

/* No file can take a departed item's image: it waits, its memory stays
 * retired, and it lands at the next save that can write. */
static void test_orphan_no_file_waits(void)
{
   unsigned char want[12];
   unsigned style, how;

   for (style = 0; style < 3; style++)
      for (how = 0; how < 4; how++)
      {
         item_left_no_file(style, want);
         save_by(how);
         no_file_check(save_item_files.num_orphans == 1, style, how,
               "the image dropped");
         no_file_check(!image_files(want, sizeof(want)), style, how,
               "the image in a file");
         if (how == 1)
            no_file_check(event_save_files_in_memory(), style, how,
                  "the reply does not say memory");
         if (style == 1)
            no_file_check(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
                  style, how, "given back with its image in no file");
         no_file_takes(style, false);
         memset(legacy_ram, 0x7a, sizeof(legacy_ram));
         save_files();
         save_files();
         no_file_check(!save_item_files.num_orphans, style, how,
               "still waiting");
         no_file_check(image_files(want, sizeof(want)) >= 1, style, how,
               "the image lost");
         if (style == 1)
            no_file_check(
                     !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
                  && holds(blk_srm, legacy_ram, sizeof(legacy_ram)),
                  style, how, "save RAM not given back");
         if (style == 1)
            no_file_check(holding(BLK "/backups", want, sizeof(want)) == 1,
                  style, how, "the .srm not copied before save RAM's write");
         if (style != 1)
            no_file_check(holds(blk_srm, want, sizeof(want)), style, how,
                  "not landed");
      }
}

/* The close is the last chance: told when nothing takes the image,
 * written when the disk is back. */
static void test_orphan_no_file_close(void)
{
   unsigned char want[12];
   unsigned style, how;

   for (style = 0; style < 3; style++)
      for (how = 0; how < 4; how++)
      {
         unsigned before;
         item_left_no_file(style, want);
         save_by(how);
         before = notices(MSG_SAVE_WRITE_FAILED);
         event_save_items_unloading(true, false);
         event_save_items_final(true, false, false);
         no_file_check(notices(MSG_SAVE_WRITE_FAILED) > before, style, how,
               "lost at the close, not told");
         no_file_takes(style, false);

         item_left_no_file(style, want);
         save_by(how);
         no_file_takes(style, false);
         event_save_items_unloading(true, false);
         event_save_items_final(true, false, false);
         no_file_check(holds(blk_srm, want, sizeof(want)), style, how,
               "not written at the close");
      }
}

/* Each menu or pause retries the write and says nothing new; a save
 * asked for still answers. */
static void test_orphan_no_file_told(void)
{
   unsigned char want[12];
   unsigned style;

   for (style = 0; style < 3; style += 2)
   {
      unsigned i;
      item_left_no_file(style, want);
      for (i = 0; i < 5; i++)
         event_flush_kept_save_files(true, false);
      CHECK(     notices(MSG_SAVE_WRITE_FAILED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "no_file_told: told at each retry");
      CHECK(save_item_files.num_orphans == 1, "no_file_told: dropped");
      save_files();
      CHECK(notices(MSG_SAVE_WRITE_FAILED) == 2,
            "no_file_told: a failed save not told");
      no_file_takes(style, false);
      event_flush_kept_save_files(true, false);
      CHECK(     !save_item_files.num_orphans
            && holds(blk_srm, want, sizeof(want)),
            "no_file_told: a kept flush did not land it");
   }
}

/* One image waits at a path: a newer one takes over only once the
 * older has landed or is in a recovery file. */
static void test_orphan_no_file_one_image(void)
{
   unsigned char file[12], first[12], newest[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      unsigned before;
      start();
      path_mkdir(BLK);
      put(blk_srm, "abcd", 4);
      items[0] = blob_item("b", blk_srm);
      register_items(items, 1);
      event_load_save_files(false);
      memcpy(blob_state, "old!", 4);
      blob_len = 4;
      register_items(NULL, 0);
      no_file_takes(2, true);
      save_files();
      CHECK(save_item_files.num_orphans == 1, "one_image: older dropped");
      /* A core refusing the waiting image plays on from its own */
      register_items(items, 1);
      memcpy(blob_state, "new!", 4);
      blob_len    = 4;
      blob_refuse = true;
      event_save_items_fill(false);
      blob_refuse = false;
      register_items(NULL, 0);
      CHECK(save_item_files.num_orphans == 2, "one_image: no second image");
      before = notices(MSG_SAVE_WRITE_FAILED);
      if (pass == 0)
      {
         save_files();
         CHECK(save_item_files.num_orphans == 2,
               "one_image: the newer dropped for the refused image");
         CHECK(notices(MSG_SAVE_WRITE_FAILED) == before + 2,
               "one_image: not told");
         no_file_takes(2, false);
         save_files();
         CHECK(     !save_item_files.num_orphans
               && holds(blk_srm, "new!", 4)
               && image_files("old!", 4) == 1,
               "one_image: the newer not landed last");
      }
      else if (pass == 1)
      {
         block_copies(false);
         filestream_delete("cfg/recovery");
         save_files();
         block_write(blk_srm, false);
         CHECK(     !save_item_files.num_orphans
               && image_files("old!", 4) == 1
               && image_files("new!", 4) == 1,
               "one_image: not both recovered");
      }
      else
      {
         no_file_takes(2, false);
         save_files();
         CHECK(     !save_item_files.num_orphans
               && holds(blk_srm, "new!", 4),
               "one_image: the newer did not land last");
      }
   }

   /* Both retired save RAM: the older still does */
   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   put(blk_srm, "abcd", 4);
   items[0]               = blob_item("b", blk_srm);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   memcpy(blob_state, "old!", 4);
   blob_len      = 4;
   items[0].path = NULL;
   register_items(items, 1);
   no_file_takes(2, true);
   save_files();
   items[0].path = blk_srm;
   register_items(items, 1);
   memcpy(blob_state, "new!", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse   = false;
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(save_item_files.num_orphans == 2, "one_image: no second retired");
   save_files();
   CHECK(     save_item_files.num_orphans == 2
         && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "one_image: given back while the images wait");
   no_file_takes(2, false);
   save_files();
   CHECK(     !save_item_files.num_orphans
         && !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM)
         && image_files("new!", 4) == 1,
         "one_image: not given back once both landed");

   /* The older's write fails where the newer's would not: the newer
    * waits, so the refused image never lands over it */
   start();
   path_mkdir(BLK);
   put(blk_srm, "abcd", 4);
   items[0] = blob_item("b", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   memcpy(blob_state, "old!", 4);
   blob_len = 4;
   register_items(NULL, 0);
   no_file_takes(0, true);
   fail_writes_of("old!");
   save_files();
   register_items(items, 1);
   memcpy(blob_state, "new!", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   register_items(NULL, 0);
   save_files();
   CHECK(     save_item_files.num_orphans == 2
         && holds(blk_srm, "abcd", 4),
         "one_image: the newer landed before the older");
   fail_writes_of(NULL);
   no_file_takes(0, false);
   save_files();
   CHECK(     !save_item_files.num_orphans
         && holds(blk_srm, "new!", 4),
         "one_image: the refused image landed over the newer");

   /* Refused again and again: past the bound the oldest goes, told,
    * and the newest images wait, their memory retired */
   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   put(blk_srm, "abcd", 4);
   items[0]               = blob_item("b", blk_srm);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   no_file_takes(2, true);
   for (pass = 0; pass <= SAVE_ITEM_WAITING_MAX; pass++)
   {
      unsigned before;
      if (pass)
      {
         items[0].path = blk_srm;
         register_items(items, 1);
         blob_refuse = true;
         event_save_items_fill(false);
         blob_refuse = false;
      }
      memcpy(blob_state, "img0", 4);
      blob_state[3] = (char)('0' + pass);
      blob_len      = 4;
      items[0].path = NULL;
      register_items(items, 1);
      before        = notices(MSG_SAVE_WRITE_FAILED);
      save_files();
      if (pass == SAVE_ITEM_WAITING_MAX)
         CHECK(notices(MSG_SAVE_WRITE_FAILED)
               == before + SAVE_ITEM_WAITING_MAX + 2,
               "one_image: the oldest let go untold");
   }
   CHECK(     save_item_files.num_orphans == SAVE_ITEM_WAITING_MAX
         && !memcmp(save_item_files.orphans[0].data, "img1", 4)
         && !memcmp(save_item_files.orphans[SAVE_ITEM_WAITING_MAX - 1].data,
            "img4", 4),
         "one_image: not the newest images kept");
   CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "one_image: given back while newer images wait");
   no_file_takes(2, false);
   save_files();
   CHECK(     !save_item_files.num_orphans
         && image_files("img4", 4) == 1
         && !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "one_image: the newest lost");

   /* An older type's image, only to be copied, keeps no place */
   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(first, image(), sizeof(first));
   no_file_takes(0, true);
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 0x55;
   memcpy(newest, image(), sizeof(newest));
   register_items(NULL, 0);
   save_files();
   CHECK(save_item_files.num_orphans == 2,
         "one_image: a copy-only image cost the newer its place");
   no_file_takes(0, false);
   save_files();
   CHECK(     !save_item_files.num_orphans
         && holds(blk_srm, newest, sizeof(newest))
         && holding(BLK "/backups", first, sizeof(first)) == 1,
         "one_image: the newer or the older type's copy lost");
}

/* Files in @dir holding @data are dated @when */
static void date_files(const char *dir, const void *data, size_t len,
      int64_t when)
{
   size_t i;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      if (holds(list->entries[i].name, data, len))
         path_set_mtime(list->entries[i].name, when);
   if (list)
      dir_listing_free(list);
}

/* An image that left for a recovery file is announced at the next
 * load, though save RAM, given back, wrote the .srm after it. Routes:
 * held then a synced save (0) or kept flush (2); recovered at a synced
 * save (1) or the flush before a state load (3). */
static void test_orphan_left_told_next_load(void)
{
   unsigned char file[12], other[16], want[12];
   struct retro_save_item items[1];
   int64_t now = (int64_t)time(NULL);
   unsigned route;

   for (route = 0; route < 4; route++)
   {
      char msg[64];
      start();
      path_mkdir(BLK);
      path_init_savefile_rtc(blk_srm);
      fill_bytes(file, sizeof(file), 0xb0);
      put(blk_srm, file, sizeof(file));
      items[0]               = buffer_item("srm", blk_srm);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
      path_set_mtime(blk_srm, now - 200);
      memset(wram, 0x21, sizeof(wram));
      memset(iram, 0x22, sizeof(iram));
      memcpy(want, image(), sizeof(want));
      block_copies(true);
      items[0].path = NULL;
      register_items(items, 1);
      if (route == 0 || route == 2)
         save_by(0);
      save_by(route < 2 ? 1 : route);
      block_copies(false);
      date_files("cfg/recovery", want, sizeof(want), now - 100);
      date_files(BLK "/backups", want, sizeof(want), now - 100);
      memset(legacy_ram, 0x2a, sizeof(legacy_ram));
      save_files();
      save_files();
      snprintf(msg, sizeof(msg), "left_told route %u: image lost", route);
      CHECK(image_files(want, sizeof(want)) >= 1, msg);

      relaunch();
      path_init_savefile_rtc(blk_srm);
      items[0].path = blk_srm;
      register_items(items, 1);
      event_load_save_files(false);
      snprintf(msg, sizeof(msg), "left_told route %u: not announced", route);
      CHECK(logged('W', "Unsaved progress:") == 1, msg);
   }
}

/* An item filled from the image waiting at its file gives that image's
 * memory back, unless a core-owned item holds the memory's file now. */
static void test_waiting_taken_core_owned(void)
{
   struct retro_save_item items[2];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = card_item("card", card_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   card[0]       = 7;
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(     save_item_files.num_orphans == 1
         && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "waiting_core: no image waits");
   items[0] = card_item("card", card_path);
   memset(&items[1], 0, sizeof(items[1]));
   items[1].id            = "core";
   items[1].label         = "Core";
   items[1].path          = srm_path;
   items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   register_items(items, 2);
   event_save_items_fill(false);
   CHECK(     !save_item_files.num_orphans
         && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "waiting_core: save RAM given back with the core's file");
   put(srm_path, "CORE!!!", 7);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(     holds(srm_path, "CORE!!!", 7)
         && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "waiting_core: save RAM written over the core's file");
}

/* Saves off gave save RAM back, and the left-out item's image lands
 * only after save RAM's first write: the .srm is still copied once. */
static void test_orphan_lands_after_given_back(void)
{
   struct retro_save_item items[1];

   start();
   path_init_savefile_rtc(srm_path);
   put(srm_path, "oldoldoldold", 12);
   items[0]               = card_item("card", card_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   card[0]       = 3;
   items[0].path = NULL;
   register_items(items, 1);
   event_recover_save_files(true);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   path_mkdir(card_path);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(     save_item_files.num_orphans == 1
         && holds(srm_path, legacy_ram, sizeof(legacy_ram)),
         "lands_after: save RAM did not write before the image");
   path_rmdir(card_path);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(!save_item_files.num_orphans && holds(card_path, card, sizeof(card)),
         "lands_after: the image did not land");
   legacy_ram[0] ^= 1;
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
         "lands_after: copied again once the image landed");
}

#ifdef HAVE_THREADS
static autosave_t *start_autosave(bool compress);
static void capture(autosave_t *h);
static bool serve_until_requested(autosave_t *h);
static bool wait_holds(const char *path, const void *data, size_t len);
static void close_items(void);
#endif

/* The close as runloop.c makes it: the image just before
 * retro_unload_game(), written after it, so a buffer the core frees
 * while unloading is never read; an item flagged UNLOAD_WRITES is
 * taken after it, so an emulated power-off reaches its file. */
static void test_final_write(void)
{
   unsigned char before[12], file[12], other[16], want[12];
   struct retro_save_item items[1];
   unsigned writes;

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "final_write: the close's save");
   /* A state task ends after the close's save. */
   wram[0] = 2;
   memcpy(before, image(), sizeof(before));
   event_save_items_unloading(true, false);
   /* retro_unload_game() */
   wram[0] = 3;
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, before, 12),
         "final_write: not the image before the unload");
   event_save_items_deinit();
   CHECK(!save_item_files.num && !save_item_files.files,
         "final_write: records kept after the close");

   start();
   items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   event_save_items_unloading(true, false);
   wram[0] = 4;
   iram[0] = 5;
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, image(), 12),
         "final_write: an UNLOAD_WRITES item's power-off lost");
   event_save_items_deinit();

   /* Unchanged since the close's save: not written again. */
   for (writes = 0; writes < 2; writes++)
   {
      unsigned n;
      start();
      items[0].flags = writes ? RETRO_SAVE_FLAG_UNLOAD_WRITES : 0;
      register_items(items, 1);
      event_load_save_files(false);
      wram[0] = 1;
      save_files();
      n = saved(srm_path);
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(saved(srm_path) == n, "final_write: an unchanged image written");
      event_save_items_deinit();
   }

   /* Save RAM not in use, saves on: nothing. */
   start();
   items[0].flags = 0;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   event_save_items_unloading(false, false);
   event_save_items_final(false, false, false);
   CHECK(!exists(srm_path) && !recovered(),
         "final_write: written with save RAM not in use");
   event_save_items_deinit();

#ifdef HAVE_THREADS
   /* Its worker is stopped first: one writer for the file. */
   start();
   register_items(items, 1);
   event_load_save_files(false);
   start_autosave(false);
   wram[0] = 6;
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
   CHECK(     !save_item_files.files[0].autosave
         && !autosave_state.num_retired && holds(srm_path, image(), 12),
         "final_write: written beside its worker");
   event_save_items_deinit();
   autosave_deinit();
#endif

   /* A departed item's image whose copy cannot be made: recovered. */
   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   wram[0] = 7;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   block_copies(true);
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
   block_copies(false);
   CHECK(     !save_item_files.num_orphans
         && holds(blk_srm, other, sizeof(other))
         && holding("cfg/recovery", want, sizeof(want)) == 1,
         "final_write: a departed item's image dropped");
   event_save_items_deinit();

   /* A SET from inside retro_unload_game() changes nothing: the image
    * from before the unload is written. */
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 8;
   memcpy(before, image(), sizeof(before));
   event_save_items_unloading(true, false);
   wram[0] = 9;
   register_items(NULL, 0);
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, before, 12) && !save_item_files.num_orphans,
         "final_write: an item left inside the unload not written");
   event_save_items_deinit();
}

/* The final write is synced: a change, and bytes an unsynced save
 * left, unchanged or not, are written synced. */
static void test_final_write_synced(void)
{
   struct retro_save_item items[1];
   unsigned pass;
   int n;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[0] = 1;
      /* An explicit save, unsynced; then the close's, synced */
      CHECK(event_save_files(true, false, false, true, NULL, NULL),
            "final_write_synced: the unsynced save");
      if (pass == 2)
         save_files();
      if (pass == 1)
         wram[0] = 2;
      n = syncs();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(syncs() == n + (pass < 2) && holds(srm_path, image(), 12),
            pass == 0 ? "final_write_synced: unsynced bytes not synced"
            : pass == 1 ? "final_write_synced: a change not synced"
            : "final_write_synced: synced bytes written again");
      event_save_items_deinit();
   }
}

/* Held (a sync still fetching): the final write writes and recovers
 * nothing, saves on or off. */
static void test_close_while_held_writes_nothing(void)
{
   unsigned char file[12];
   struct retro_save_item items[2];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      fill_bytes(file, sizeof(file), 0x40);
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[1]       = card_item("card", card_path);
      items[1].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 2);
      event_load_save_files(false);
      event_seed_recovered_save_files();
      wram[0] = 1;
      card[0] = 2;
      runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC
         | SAVE_LOAD_HOLD_PENDING;
      event_save_items_unloading(!pass, pass == 1);
      card[0] = 3;
      event_save_items_final(!pass, false, pass == 1);
      runloop_st.save_load_hold = 0;
      CHECK(     holds(srm_path, file, sizeof(file)) && !exists(card_path)
            && !recovered(),
            pass ? "close_while_held: recovered while held"
                 : "close_while_held: written while held");
      event_save_items_deinit();
   }
}

/* Saves off: the final image goes to a recovery file, never the item's
 * file; an UNLOAD_WRITES item's is the one after the unload. */
static void test_final_write_saves_off(void)
{
   unsigned char before[12];
   struct retro_save_item items[2];

   start();
   items[0]       = buffer_item("srm", srm_path);
   items[1]       = card_item("card", card_path);
   items[1].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
   register_items(items, 2);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   wram[0] = 1;
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", image(), 12) == 1,
         "final_write_saves_off: the close's recovery");
   wram[0] = 2;
   memcpy(before, image(), sizeof(before));
   event_save_items_unloading(false, true);
   wram[0] = 3;
   card[0] = 4;
   event_save_items_final(false, false, true);
   CHECK(     holding("cfg/recovery", before, 12) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && !exists(srm_path) && !exists(card_path),
         "final_write_saves_off: the last images not recovered");
   event_save_items_deinit();
}

/* Saves off: the final write also recovers each departed item's last
 * image; not one that left before the first frame. A SET inside
 * retro_unload_game() changes nothing: the item's image from before the
 * unload is recovered. */
static void test_final_write_saves_off_departed(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char want[12];
      struct retro_save_item items[1];

      start();
      items[0] = pass == 1 ? buffer_item("srm", srm_path)
                           : card_item("card", card_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (pass < 2)
         event_seed_recovered_save_files();
      wram[0] = 4;
      card[0] = 5;
      if (pass == 1)
         memcpy(want, image(), sizeof(want));
      else
         memcpy(want, card, sizeof(card));
      if (pass != 1)
         register_items(NULL, 0);
      event_save_items_unloading(false, true);
      if (pass == 1)
      {
         wram[0] = 6;
         register_items(NULL, 0);
      }
      event_save_items_final(false, false, true);
      if (pass == 2)
         CHECK(!recovered(),
               "final_write_saves_off_departed: left before the first "
               "frame, recovered");
      else if (pass == 1)
         CHECK(     recovered() == 1 && !save_item_files.num_orphans
               && !(save_item_files.files[0].file->rec_flags
                  & SAVE_FILE_REC_UNSYNCED)
               && holding("cfg/recovery", want, sizeof(want)) == 1,
               "final_write_saves_off_departed: a SET inside the unload "
               "changed what was recovered");
      else
         CHECK(     recovered() == 1
               && save_item_files.num_orphans == 1
               && !(save_item_files.orphans[0].file->rec_flags
                  & SAVE_FILE_REC_UNSYNCED)
               && holding("cfg/recovery", want, sizeof(card)) == 1,
               "final_write_saves_off_departed: the last image not "
               "recovered");
      CHECK(!exists(srm_path) && !exists(card_path),
            "final_write_saves_off_departed: written with saves off");
      event_save_items_deinit();
   }
}

/* Saves off, closed before the first frame: an UNLOAD_WRITES item's
 * power-off write is recovered, synced. Pass 1: it changed nothing;
 * 2: a frame ran and changed it, the unload did not. */
static void test_final_write_saves_off_no_frame(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char want[sizeof(card)];
      struct retro_save_item items[1];

      start();
      items[0]       = card_item("card", card_path);
      items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      if (pass == 2)
      {
         event_seed_recovered_save_files();
         card[1] = 8;
      }
      event_save_items_unloading(false, true);
      if (!pass)
         card[0] = 7;
      memcpy(want, card, sizeof(want));
      event_save_items_final(false, false, true);
      if (pass == 1)
         CHECK(!recovered(),
               "final_write_saves_off_no_frame: an unchanged image "
               "recovered");
      else
         CHECK(     recovered() == 1
               && holding("cfg/recovery", want, sizeof(want)) == 1
               && !(save_item_files.files[0].file->rec_flags
                  & SAVE_FILE_REC_UNSYNCED),
               pass ? "final_write_saves_off_no_frame: a frame's change "
                      "not recovered"
                    : "final_write_saves_off_no_frame: the power-off write "
                      "not recovered");
      CHECK(!exists(card_path),
            "final_write_saves_off_no_frame: written with saves off");
      event_save_items_deinit();
   }
}

/* As final_write_saves_off_no_frame, a SET having put the flagged item,
 * of another type, at a filled item's file: what that item left before
 * the first frame is not recovered. Pass 1: the power-off write is. */
static void test_final_write_saves_off_type_no_frame(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      struct retro_save_item items[1];

      start();
      memset(card, 0, sizeof(card));
      put(card_path, "abcdef", 6);
      items[0]        = card_item("a", card_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      card[1]         = 0x44;
      items[0]        = buffer_item("b", card_path);
      items[0].format = "core:b";
      items[0].flags  = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_save_items_fill(false);
      event_save_items_unloading(false, true);
      if (pass)
         wram[0] = 0x5a;
      event_save_items_final(false, false, true);
      CHECK(     recovered() + copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0)
                 == pass
            && (!pass || holding("cfg/recovery", image(), 12) == 1),
            pass ? "final_write_saves_off_type_no_frame: the power-off "
                   "write not recovered alone"
                 : "final_write_saves_off_type_no_frame: recovered with "
                   "nothing run");
      CHECK(holds(card_path, "abcdef", 6),
            "final_write_saves_off_type_no_frame: written with saves off");
      event_save_items_deinit();
   }
}

/* A SET from inside retro_unload_game() changes nothing, and reads no
 * item not flagged UNLOAD_WRITES, as the core may have freed it: the
 * item is written from its image before the unload, or its file keeps
 * its last finished save and the image then goes aside. A flagged item
 * is read after the unload. */
static void test_set_in_unload(void)
{
   unsigned pass;
   for (pass = 0; pass < 7; pass++)
   {
      unsigned char before[12], settled[12], file[16];
      struct retro_save_item items[1];
      struct retro_save_segment seg;
      unsigned char *heap = NULL;
      bool sram           = pass != 2;

      start();
      items[0] = buffer_item("srm", srm_path);
      if (pass == 0)
      {
         heap = (unsigned char*)malloc(12);
         memset(heap, 0x11, 12);
         seg.data              = heap;
         seg.size              = 12;
         items[0].segments     = &seg;
         items[0].num_segments = 1;
      }
      if (pass == 1 || pass == 2)
      {
         put(flash_path, "abcd", 4);
         items[0] = blob_item("flash", flash_path);
      }
      if (pass == 3)
         use_can_snapshot = true;
      if (pass == 5)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      if (pass == 6)
      {
         fill_bytes(file, sizeof(file), 0x40);
         put(srm_path, file, sizeof(file));
         items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      }
      register_items(items, 1);
      event_load_save_files(false);
      wram[0]       = 1;
      blob_state[0] = 'b';
      memcpy(settled, image(), sizeof(settled));
      if (pass == 3 || pass == 4)
         save_files();
      if (pass == 3)
         snapshot_ready = false;
      if (pass == 4)
         fail_malloc_size = 12;
      wram[1] = 2;
      if (pass == 0)
         memset(heap, 0x22, 12);
      memcpy(before, pass ? image() : heap, sizeof(before));
      event_save_items_unloading(sram, false);
      fail_malloc_size = 0;
      /* retro_unload_game(): frees or changes its buffers, then SETs */
      free(heap);
      wram[2]           = 3;
      blob_state[1]     = 'c';
      core_calls_in_set = 0;
      register_items(NULL, 0);
      if (pass == 1 || pass == 2)
         CHECK(!core_calls_in_set, "set_in_unload: the blob saved in the SET");
      event_save_items_final(sram, false, false);
      switch (pass)
      {
         case 0:
            CHECK(holds(srm_path, before, 12) && !save_item_files.num_orphans,
                  "set_in_unload: not the image before the unload");
            break;
         case 1:
            CHECK(holds(flash_path, "bbcd", 4),
                  "set_in_unload: not the blob's image before the unload");
            break;
         case 2:
            CHECK(holds(flash_path, "abcd", 4) && !recovered(),
                  "set_in_unload: written with save RAM not in use");
            break;
         case 3:
            CHECK(     holds(srm_path, settled, 12)
                  && holding("cfg/recovery", before, 12) == 1
                  && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
                  "set_in_unload: the kept image's aside lost");
            break;
         case 4:
            CHECK(     holds(srm_path, settled, 12) && errors() == 1
                  && !recovered(),
                  "set_in_unload: read after a failed take");
            break;
         case 5:
            CHECK(holds(srm_path, image(), 12),
                  "set_in_unload: a flagged item not read after the unload");
            break;
         default:
            CHECK(holds(srm_path, before, 12),
                  "set_in_unload: an EXACT_SIZE item's end written");
            break;
      }
      event_save_items_deinit();
   }
}

/* A SET inside retro_unload_game() that cuts an item changes nothing:
 * no cut bytes are kept; an item not flagged UNLOAD_WRITES is written
 * from its image before the unload, never from the buffer the core
 * freed. Pass 1: flagged, written from the buffer it registered, after
 * the unload; 2: no image was taken; 3: never filled. */
static void test_cut_in_unload(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char before[12], want[12];
      struct retro_save_item items[1];
      struct retro_save_segment seg;
      const save_item_t *it;
      unsigned char *heap = (unsigned char*)malloc(12);
      unsigned char *head = (unsigned char*)malloc(8);
      bool sram           = pass != 2;

      start();
      memset(heap, 0x11, 12);
      memset(head, 0x55, 8);
      seg.data              = heap;
      seg.size              = 12;
      items[0]              = buffer_item("srm", srm_path);
      items[0].segments     = &seg;
      items[0].num_segments = 1;
      if (pass == 1)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      if (pass != 3)
         event_load_save_files(false);
      memset(heap, 0x22, 12);
      memcpy(before, heap, sizeof(before));
      event_save_items_unloading(sram, false);
      /* retro_unload_game(): a power-off write; the buffer is freed,
       * unless flagged, and a shorter one registers */
      memset(heap + 8, 0x33, 4);
      memcpy(want, heap, sizeof(want));
      if (pass != 1)
      {
         free(heap);
         heap = NULL;
      }
      seg.data = head;
      seg.size = 8;
      register_items(items, 1);
      it = &save_items_state_get_ptr()->current->items[0];
      CHECK(!it->tail_size && it->item.segments[0].size == 12,
            "cut_in_unload: the SET changed the item");
      event_save_items_final(sram, false, false);
      if (pass == 0)
         CHECK(holds(srm_path, before, 12),
               "cut_in_unload: not the image before the unload");
      else if (pass == 1)
         CHECK(holds(srm_path, want, 12),
               "cut_in_unload: a flagged item's registered buffer not "
               "written after the unload");
      else
         CHECK(!exists(srm_path), "cut_in_unload: written");
      event_save_items_deinit();
      free(heap);
      free(head);
   }
}

/* SETs inside retro_unload_game() change nothing: they drop srm's
 * UNLOAD_WRITES, then srm; add card's; remove heap, which the core
 * freed; and add an item. Each is written as registered when the
 * unload began: srm after it, card and heap from their images before
 * it. Pass 1: saves off, each recovered. Pass 2: can_snapshot() false
 * from the unload start: the files keep the last save, those images go
 * aside. */
static void test_unload_set_frozen(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char srm_old[12], card_old[sizeof(card)], heap_old[4];
      unsigned char card_was[sizeof(card)], heap_was[4], added[4];
      struct retro_save_item items[3];
      struct retro_save_segment heap_seg, added_seg;
      unsigned char *heap = (unsigned char*)malloc(4);
      bool sram           = pass != 1;

      if (!heap)
         return;
      start();
      memset(heap, 0x11, 4);
      memset(added, 0x66, sizeof(added));
      heap_seg.data         = heap;
      heap_seg.size         = 4;
      added_seg.data        = added;
      added_seg.size        = sizeof(added);
      items[0]              = buffer_item("srm", srm_path);
      items[0].flags        = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      items[1]              = card_item("card", card_path);
      items[2]              = buffer_item("heap", eep_path);
      items[2].segments     = &heap_seg;
      items[2].num_segments = 1;
      use_can_snapshot      = pass == 2;
      register_items(items, 3);
      event_load_save_files(false);
      if (pass == 1)
         event_seed_recovered_save_files();
      wram[0] = 1;
      card[0] = 2;
      heap[0] = 3;
      if (pass == 2)
         save_files();
      memcpy(srm_old, image(), sizeof(srm_old));
      memcpy(card_old, card, sizeof(card_old));
      memcpy(heap_old, heap, sizeof(heap_old));
      snapshot_ready = pass != 2;
      wram[1]        = 4;
      card[1]        = 5;
      heap[1]        = 6;
      memcpy(card_was, card, sizeof(card_was));
      memcpy(heap_was, heap, sizeof(heap_was));
      event_save_items_unloading(sram, !sram);
      /* retro_unload_game(): heap freed, the SETs, power-off writes */
      memset(heap, 0xdd, 4);
      free(heap);
      items[0].flags        = 0;
      items[1].flags        = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      items[2]              = buffer_item("added", sav_path);
      items[2].segments     = &added_seg;
      items[2].num_segments = 1;
      register_items(items, 3);
      wram[2]  = 0x5a;
      card[2]  = 0x5b;
      added[0] = 0x5c;
      register_items(items + 1, 2);
      event_save_items_final(sram, false, !sram);
      if (pass == 1)
         CHECK(     recovered() == 3
               && holding("cfg/recovery", image(), 12) == 1
               && holding("cfg/recovery", card_was, sizeof(card_was)) == 1
               && holding("cfg/recovery", heap_was, sizeof(heap_was)) == 1
               && !exists(srm_path) && !exists(card_path)
               && !exists(eep_path),
               "unload_set_frozen: saves off, not each image as "
               "registered at the unload start recovered");
      else
      {
         CHECK(holds(srm_path, pass ? srm_old : image(), 12),
               "unload_set_frozen: srm not taken after the unload");
         CHECK(     holds(card_path, pass ? card_old : card_was,
                     sizeof(card))
               && holds(eep_path, pass ? heap_old : heap_was, 4),
               "unload_set_frozen: card or heap not taken before the "
               "unload");
         CHECK(     recovered() == (pass ? 3u : 0u)
               && (!pass
                  || (   holding("cfg/recovery", image(), 12) == 1
                      && holding("cfg/recovery", card_was,
                         sizeof(card_was)) == 1
                      && holding("cfg/recovery", heap_was,
                         sizeof(heap_was)) == 1)),
               "unload_set_frozen: not each later image set aside");
      }
      CHECK(!exists(sav_path), "unload_set_frozen: the added item written");
      event_save_items_deinit();
   }
}

/* A SET inside retro_unload_game() that moves a flagged item to another
 * buffer: the core keeps the old one until retro_deinit, as libretro.h
 * asks, and the frontend writes the item from it, as registered when the
 * unload began. */
static void test_unload_set_keeps_buffer(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];
   struct retro_save_segment seg;
   unsigned char *old   = (unsigned char*)malloc(12);
   unsigned char *moved = (unsigned char*)malloc(12);

   if (!old || !moved)
   {
      free(old);
      free(moved);
      return;
   }
   start();
   memset(old, 0x11, 12);
   seg.data              = old;
   seg.size              = 12;
   items[0]              = buffer_item("srm", srm_path);
   items[0].segments     = &seg;
   items[0].num_segments = 1;
   items[0].flags        = RETRO_SAVE_FLAG_UNLOAD_WRITES;
   register_items(items, 1);
   event_load_save_files(false);
   old[0] = 0x22;
   event_save_items_unloading(true, false);
   /* retro_unload_game(): the power-off write, then the move */
   old[1] = 0x5a;
   memcpy(want, old, sizeof(want));
   memset(moved, 0x33, 12);
   seg.data = moved;
   register_items(items, 1);
   moved[0] = 0x44;
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, want, sizeof(want)),
         "unload_set_keeps_buffer: not the buffer registered when the "
         "unload began");
   event_save_items_deinit();
   /* retro_deinit() */
   free(old);
   free(moved);
}

/* A SET from retro_deinit() changes nothing: the set would outlive the
 * core's library. The next core's .srm is its save RAM's again. */
static void test_deinit_set_ignored(void)
{
   unsigned char on_disk[sizeof(legacy_ram)];
   struct retro_save_item items[1];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_save_items_unloading(true, false);
   /* retro_unload_game() */
   event_save_items_final(true, false, false);
   event_save_items_deinit();
   save_items_clear();
   /* retro_deinit() */
   register_items(items, 1);
   CHECK(!save_items_state_get_ptr()->current,
         "deinit_set: a set registered from retro_deinit()");

   /* The next core keeps its save RAM the legacy way */
   save_items_loading();
   path_deinit_savefile();
   path_init_savefile_new();
   path_init_savefile_rtc(srm_path);
   fill_bytes(on_disk, sizeof(on_disk), 0x30);
   put(srm_path, on_disk, sizeof(on_disk));
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "deinit_set: the next core's save RAM retired");
   CHECK(event_load_save_files(false)
         && !memcmp(legacy_ram, on_disk, sizeof(on_disk)),
         "deinit_set: the next core's .srm not loaded");
}

#define KEPT "Kept the last finished save"

/* No worker: the close's save writes the image while can_snapshot()
 * says true, and the final write, the game still saving it, keeps that
 * image, logged once. Pass 1: a frame runs between them. */
static void test_snapshot_close_unthreaded(void)
{
   unsigned char settled[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[0] = 1;
      memcpy(settled, image(), sizeof(settled));
      CHECK(save_files() && holds(srm_path, settled, 12),
            "close_unthreaded: the close's save");
      if (pass)
         ran(60.0);
      snapshot_ready = false;
      wram[1]        = 2;
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(     holds(srm_path, settled, 12)
            && logged('I', KEPT) == 1 && snapshot_calls == 2,
            pass ? "close_unthreaded: not kept across a frame"
                 : "close_unthreaded: the settled image not kept");
      CHECK(     holding("cfg/recovery", image(), 12) == 1
            && recovered() == 1
            && notices(MSG_SAVE_RECOVERY_NEWER) == 1
            && notice_num == 1,
            "close_unthreaded: the image now not set aside once");
      event_save_items_deinit();
   }
}

/* No worker: frames after a finished save, then the game starts a
 * write and the content closes in the real order. The file keeps the
 * finished save; the image now goes to one recovery file. Pass 0: an
 * unsynced save; 1: a synced one; 2: a save while saving comes first. */
static void test_unthreaded_kept_across_frames(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char settled[12], torn[12];
      struct retro_save_item items[1];
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[0] = 1;
      memcpy(settled, image(), sizeof(settled));
      event_save_files(true, false, pass == 1, true, NULL, NULL);
      ran(60.0);
      snapshot_ready = false;
      wram[1]        = 2;
      memcpy(torn, image(), sizeof(torn));
      if (pass == 2)
      {
         event_save_files(true, false, false, true, NULL, NULL);
         CHECK(holds(srm_path, settled, 12),
               "unthreaded_frames: a save while saving wrote the image");
         ran(60.0);
      }
      save_files();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(holds(srm_path, settled, 12) && logged('I', KEPT),
            "unthreaded_frames: the finished save not kept");
      CHECK(     holding("cfg/recovery", torn, 12) == 1
            && recovered() == 1,
            "unthreaded_frames: the image now not set aside once");
      event_save_items_deinit();
   }
}

/* A file loaded, frames with nothing taken while the game said true,
 * then it starts a write: the loaded save is the last finished one.
 * Pass 0: the close keeps it and sets the image now aside; 1: a menu
 * save keeps it, then a close while true writes the image then. */
static void test_loaded_kept(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char loaded[12], torn[12];
      struct retro_save_item items[1];
      start();
      use_can_snapshot = true;
      fill_bytes(loaded, sizeof(loaded), 0x40);
      put(srm_path, loaded, sizeof(loaded));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      ran(60.0);
      ran(60.0);
      snapshot_ready = false;
      wram[1]        = 2;
      memcpy(torn, image(), sizeof(torn));
      if (pass)
      {
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && holds(srm_path, loaded, 12) && logged('I', KEPT) == 1,
               "loaded_kept: a save while saving wrote the image");
         ran(60.0);
         snapshot_ready = true;
         wram[1]        = 3;
      }
      save_files();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      if (pass)
         CHECK(holds(srm_path, image(), 12) && !recovered(),
               "loaded_kept: the image on true not written");
      else
      {
         CHECK(holds(srm_path, loaded, 12) && logged('I', KEPT),
               "loaded_kept: the loaded save lost");
         CHECK(     holding("cfg/recovery", torn, 12) == 1
               && recovered() == 1
               && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
               "loaded_kept: the image now not set aside once");
      }
      event_save_items_deinit();
   }
}

/* The image the close keeps from the file goes to a new recovery
 * file, unless the file or the newest recovery file holds it. Pass 0:
 * it is the file's; 1: an UNLOAD_WRITES item's, after the unload; 2:
 * nowhere takes it; 3: a held file exists; 4: a synced save set it
 * aside first; 5: the file is dated ahead, then a load. */
static void test_close_aside(void)
{
   unsigned pass;
   for (pass = 0; pass < 6; pass++)
   {
      unsigned char settled[12], file[12], other[16], held_img[12];
      char held[PATH_MAX_LENGTH];
      int64_t mtime = 0;
      struct retro_save_item items[1];
      const char *path = pass == 2 || pass == 3 ? blk_srm : srm_path;

      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", path);
      if (pass == 1)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      if (pass == 2 || pass == 3)
      {
         path_mkdir(BLK);
         fill_bytes(file, sizeof(file), 0xb0);
         put(blk_srm, file, sizeof(file));
      }
      register_items(items, 1);
      event_load_save_files(false);
      if (pass == 3)
      {
         fill_bytes(other, sizeof(other), 0xd0);
         put(blk_srm, other, sizeof(other));
         block_copies(true);
         wram[0] = 1;
         memcpy(held_img, image(), sizeof(held_img));
         CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
               && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, held,
                  sizeof(held)) == 1
               && holds(held, held_img, 12),
               "close_aside: not held");
         block_copies(false);
      }
      wram[0] = 2;
      memcpy(settled, image(), sizeof(settled));
      CHECK(save_files() && holds(path, settled, 12),
            "close_aside: the settled save");
      snapshot_ready = false;
      notice_num     = 0;
      if (pass)
         wram[1] = 3;
      if (pass == 2)
      {
         block_copies(true);
         save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL,
               "as_core");
      }
      if (pass == 4)
         CHECK(save_files() && recovered() == 1 && !notice_num,
               "close_aside: not set aside at the synced save, or told");
      if (pass == 5)
         CHECK(     path_get_mtime(srm_path, &mtime)
               && path_set_mtime(srm_path, mtime + 10),
               "close_aside: mtime");
      /* The close's synced save first. The save's mtime moves its aside
       * past the save and not the final write's, as when a clock second
       * passes between them. */
      if (pass == 1 || pass == 2)
         CHECK(     path_get_mtime(path, &mtime)
               && path_set_mtime(path, mtime + 5) && save_files()
               && path_set_mtime(path, mtime - 5),
               "close_aside: the close's save");
      event_save_items_unloading(true, false);
      if (pass == 1)
         wram[2] = 4;
      event_save_items_final(true, false, false);
      CHECK(holds(path, settled, 12) && logged('I', KEPT) == 1,
            "close_aside: the finished save not kept");
      switch (pass)
      {
         case 0:
            CHECK(!recovered() && !notice_num,
                  "close_aside: the file's image set aside");
            break;
         case 1:
            CHECK(     recovered() == 2
                  && holding("cfg/recovery", image(), 12) == 1
                  && save_backups_find_recovery(held, sizeof(held),
                     srm_path, INT64_MIN)
                  && holds(held, image(), 12),
                  "close_aside: the image after the unload not the newest");
            CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == 1
                  && notice_num == 1
                  && logged('W', "Unsaved progress") == 2,
                  "close_aside: not told once at the close");
            break;
         case 2:
            CHECK(     !recovered() && notice_num == 1
                  && notices(MSG_SAVE_WRITE_FAILED) == 1
                  && logged('W', "is lost") == 1,
                  "close_aside: a lost image not told once");
            save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL,
                  "as_core");
            block_copies(false);
            break;
         case 3:
            CHECK(     holds(held, held_img, 12) && recovered() == 2
                  && holding("cfg/recovery", image(), 12) == 1
                  && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
                  "close_aside: the held file not left as it was");
            break;
         default:
            CHECK(     recovered() == 1
                  && holding("cfg/recovery", image(), 12) == 1
                  && notices(MSG_SAVE_RECOVERY_NEWER) == 1
                  && notice_num == 1
                  && logged('W', "Unsaved progress") == 1,
                  pass == 1 ? "close_aside: not the image after the unload"
                            : "close_aside: not set aside once");
            break;
      }
      event_save_items_deinit();
      if (pass == 5)
      {
         relaunch();
         register_items(items, 1);
         event_load_save_files(false);
         CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
               "close_aside: not announced at the next load");
         event_save_items_deinit();
      }
   }
}

/* A kept item's image is copied once at a close when get_generation
 * says it did not change since the close's save sets it aside, and
 * twice without get_generation. */
static void test_close_aside_one_take(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned saves;
      char msg[96];
      struct retro_save_item items[1];

      start();
      use_can_snapshot = true;
      use_generation   = !pass;
      put(flash_path, "abcd", 4);
      items[0] = blob_item("flash", flash_path);
      register_items(items, 1);
      event_load_save_files(false);
      blob_state[0] = 'b';
      generation++;
      CHECK(save_files() && holds(flash_path, "bbcd", 4),
            "close_aside_one_take: the settled save");
      snapshot_ready = false;
      blob_state[1]  = 'c';
      generation++;
      saves          = blob_saves;
      save_files();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      snprintf(msg, sizeof(msg), "close_aside_one_take: %u copies, %s",
            blob_saves - saves, pass ? "no generation" : "a generation");
      CHECK(     blob_saves - saves == (pass ? 2u : 1u)
            && holds(flash_path, "bbcd", 4)
            && holding("cfg/recovery", "bccd", 4) == 1, msg);
      event_save_items_deinit();
   }
}

/* blob_save refusing the image the close sets aside: logged as that,
 * not as a failed save, as the finished save was kept. */
static void test_close_aside_refused(void)
{
   struct retro_save_item items[1];

   start();
   use_can_snapshot = true;
   put(flash_path, "abcd", 4);
   items[0] = blob_item("flash", flash_path);
   register_items(items, 1);
   event_load_save_files(false);
   blob_state[0] = 'b';
   CHECK(save_files() && holds(flash_path, "bbcd", 4),
         "close_aside_refused: the settled save");
   snapshot_ready = false;
   blob_state[1]  = 'c';
   blob_fail_save = true;
   save_files();
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
   blob_fail_save = false;
   CHECK(     holds(flash_path, "bbcd", 4) && !recovered() && !errors()
         && !logged('W', "is not saved")
         && logged('W', "the image now is not set aside"),
         "close_aside_refused: not logged as the aside's refusal");
   event_save_items_deinit();
}

/* No memory to copy the image a save that keeps the finished file sets
 * aside: told as lost, once a frame, at a state load (pass 0), a synced
 * save (1) and an unload (2). A blob the core refuses (3) is not. */
static void test_aside_no_copy(void)
{
   struct retro_save_item items[1];
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 4; pass++)
   {
      unsigned char settled[12];
      start();
      use_can_snapshot = true;
      if (pass == 3)
      {
         put(flash_path, "abcd", 4);
         items[0] = blob_item("flash", flash_path);
      }
      else
         items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[0]       = 1;
      blob_state[0] = 'b';
      memcpy(settled, image(), sizeof(settled));
      CHECK(save_files(), "aside_no_copy: the settled save");
      snapshot_ready = false;
      wram[0]        = 2;
      blob_state[1]  = 'c';
      notice_num     = 0;
      if (pass == 3)
         blob_fail_save = true;
      else
         fail_malloc_size = sizeof(settled);
      if (pass == 0 || pass == 3)
         event_flush_save_files(true, false, bsl);
      if (pass == 1 || pass == 3)
      {
         save_files();
         save_files();
      }
      if (pass >= 2)
      {
         event_save_items_unloading(true, false);
         event_save_items_final(true, false, false);
      }
      fail_malloc_size = 0;
      blob_fail_save   = false;
      CHECK(     !recovered()
            && (pass == 3 ? holds(flash_path, "bbcd", 4)
                          : holds(srm_path, settled, 12)),
            "aside_no_copy: not the finished file kept");
      CHECK(     notices(MSG_SAVE_WRITE_FAILED) == (pass == 3 ? 0u : 1u)
            && !notices(MSG_SAVE_RECOVERY_NEWER),
            "aside_no_copy: not told once, or a refusal told");
      event_save_items_deinit();
   }
}

/* A synced save of the files (a suspend's) sets aside the image it
 * keeps from the file, told at the next frame; an explicit save and a
 * kept flush do not. */
static void test_suspend_aside(void)
{
   unsigned char settled[12];
   struct retro_save_item items[1];

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   memcpy(settled, image(), sizeof(settled));
   CHECK(save_files() && holds(srm_path, settled, 12),
         "suspend_aside: the settled save");
   snapshot_ready = false;
   wram[1]        = 2;
   CHECK(     event_save_files(true, false, false, true, NULL, NULL)
         && holds(srm_path, settled, 12) && !recovered() && !notice_num,
         "suspend_aside: set aside at an explicit save");
   event_flush_kept_save_files(true, false);
   CHECK(holds(srm_path, settled, 12) && !recovered() && !notice_num,
         "suspend_aside: set aside at a kept flush");
   CHECK(     save_files() && holds(srm_path, settled, 12)
         && holding("cfg/recovery", image(), 12) == 1 && !notice_num,
         "suspend_aside: not set aside at a synced save, or told");
   CHECK(save_files() && recovered() == 1 && !notice_num,
         "suspend_aside: set aside twice");
   /* Resumed: told at its first frame */
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1 && notice_num == 1,
         "suspend_aside: not told once at the next frame");
   event_save_items_deinit();

   /* Resumed, a SET leaves the item out before its first frame ends:
    * told then */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   save_files();
   snapshot_ready = false;
   wram[1]        = 2;
   CHECK(save_files() && recovered() == 1 && !notice_num,
         "suspend_aside: told at the synced save");
   register_items(NULL, 0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "suspend_aside: not told as the item leaves");
   event_save_items_deinit();

#ifdef HAVE_THREADS
   /* A settled copy its live worker still waits to write: the synced
    * save writes it, and sets the image now aside. */
   {
      autosave_t *h;
      start();
      use_can_snapshot = true;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      capture(h);
      wram[0] = 2;
      capture(h);
      memcpy(settled, image(), sizeof(settled));
      snapshot_ready = false;
      wram[0]        = 3;
      CHECK(     save_files() && holds(srm_path, settled, 12)
            && holding("cfg/recovery", image(), 12) == 1,
            "suspend_aside: the worker's settled copy not written");
      autosave_deinit();
      event_save_items_deinit();
   }
#endif
}

/* The core gives no image to write: logged at each save of the files,
 * the file as it was, nothing copied or recovered. */
static void test_save_no_image(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x40);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "save_no_image: not loaded");
   wram[0] = 1;
   fail_malloc_size = 12;
   CHECK(!save_files() && errors() == 1, "save_no_image: not failed");
   CHECK(!save_files() && errors() == 2,
         "save_no_image: not failed again");
   fail_malloc_size = 0;
   CHECK(     holds(srm_path, file, sizeof(file)) && !recovered()
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "save_no_image: the file changed");

   start();
   put(flash_path, "abcd", 4);
   items[0] = blob_item("flash", flash_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "save_no_image: blob not loaded");
   blob_state[0]  = 'z';
   blob_fail_save = true;
   CHECK(!save_files() && errors() == 1, "save_no_image: blob not failed");
   blob_fail_save = false;
   CHECK(holds(flash_path, "abcd", 4) && !recovered(),
         "save_no_image: the blob's file changed");
}

/* An item closed before its fill writes nothing: removed, or ended by
 * a refused set. */
static void test_close_unfilled(void)
{
   static const unsigned char saved6[6] = {'S', 'A', 'V', 'E', 'D', '!'};
   struct retro_save_item items[2];
   struct retro_save_item twice[2];

   start();
   put(card_path, saved6, sizeof(saved6));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   items[1] = card_item("card", card_path);
   register_items(items, 2);
   register_items(items, 1);
   CHECK(!save_item_files.num_orphans, "close_unfilled: removed, kept");
   CHECK(     save_files() && !saved(card_path)
         && holds(card_path, saved6, sizeof(saved6)),
         "close_unfilled: removed, written");

   register_items(items, 2);
   twice[0] = buffer_item("a", a_sav);
   twice[1] = card_item("a", b_sav);
   register_refused(twice, 2);
   CHECK(save_item_files.num_orphans == 1,
         "close_unfilled: the filled item not kept");
   CHECK(     save_files() && !saved(card_path)
         && holds(card_path, saved6, sizeof(saved6)),
         "close_unfilled: ended by a refusal, written");
}

/* A type change's copy beside an older one: the notice names the
 * folder it is in. */
static void test_type_change_copy_named(void)
{
   static const unsigned char stale[4] = {9, 9, 9, 9};
   unsigned char file[12];
   char dir[PATH_MAX_LENGTH];
   char line[2 * PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(srm_path, file, sizeof(file));
   CHECK(save_backups_copy_image(srm_path, SAVE_BACKUP_CORE_CHANGED,
            stale, sizeof(stale), true, NULL) == SAVE_BACKUP_MADE,
         "copy_named: no older copy");
   items[0] = card_item("a", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   items[0] = buffer_item("b", srm_path);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] ^= 0xff;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "copy_named: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
         && holding(BACKUPS, file, sizeof(file)) == 1
         && holding(BACKUPS, stale, sizeof(stale)) == 1,
         "copy_named: no copy of the old type");
   save_backups_place_dir(dir, sizeof(dir), srm_path,
         SAVE_BACKUPS_PLACE_COPIES, true);
   snprintf(line, sizeof(line), "%s|%s", srm_path, dir);
   CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
         && logged('W', line) == 1, "copy_named: not named");
}

/* Two items of one name in two folders: each file's copy, owed for a
 * cut, in its own folder, both at one save of the files. */
static void test_same_name_two_folders(void)
{
   unsigned char a[16];
   unsigned char b[10];
   char dir[2][PATH_MAX_LENGTH];
   char path[2][PATH_MAX_LENGTH];
   char copy_dir[2][PATH_MAX_LENGTH];
   struct retro_save_item items[2];
   unsigned k;

   start();
   for (k = 0; k < 2; k++)
   {
      fill_pathname_join(dir[k], dir_s, k ? "b" : "a", sizeof(dir[k]));
      path_mkdir(dir[k]);
      fill_pathname_join(path[k], dir[k], "g.srm", sizeof(path[k]));
      save_backups_dir(copy_dir[k], sizeof(copy_dir[k]), path[k]);
      clear_dir(copy_dir[k]);
   }
   CHECK(!string_is_equal(copy_dir[0], copy_dir[1]),
         "two_folders: one copy folder");
   fill_bytes(a, sizeof(a), 0x20);
   fill_bytes(b, sizeof(b), 0x90);
   put(path[0], a, sizeof(a));
   put(path[1], b, sizeof(b));
   items[0]       = buffer_item("a", path[0]);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   items[1]       = card_item("b", path[1]);
   items[1].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 2);
   event_load_save_files(false);
   wram[0] = 1;
   card[0] = 1;
   CHECK(save_files(), "two_folders: not written");
   CHECK(     copies(copy_dir[0], SAVE_BACKUP_CUT, NULL, 0) == 1
         && holding(copy_dir[0], a, sizeof(a)) == 1
         && copies(copy_dir[1], SAVE_BACKUP_CUT, NULL, 0) == 1
         && holding(copy_dir[1], b, sizeof(b)) == 1,
         "two_folders: a file's copy lost");
   CHECK(     holds(path[0], image(), 12)
         && holds(path[1], card, sizeof(card)) && !errors(),
         "two_folders: not written whole");
   for (k = 0; k < 2; k++)
   {
      clear_dir(copy_dir[k]);
      path_rmdir(copy_dir[k]);
      clear_dir(dir[k]);
      path_rmdir(dir[k]);
   }
}

/* A blob at a file refuses the image waiting for it: that image is
 * still written, and copied before the blob's own write. Pass 1
 * registers again from inside blob_load(); pass 2 drops a filled card
 * there too, so the waiting images move while the refused one is
 * read. */
static void test_waiting_refused(void)
{
   unsigned char old[12];
   unsigned char a[12];
   struct retro_save_item items[2];
   struct retro_save_item two[2];
   unsigned pass;

   memset(old, 0x21, sizeof(old));
   for (pass = 0; pass < 2; pass++)
   {
      start();
      put(sav_path, old, sizeof(old));
      items[0] = buffer_item("a", sav_path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(a, image(), sizeof(a));
      register_items(NULL, 0);
      CHECK(save_item_files.num_orphans == 1, "waiting_refused: no orphan");
      items[1] = blob_item("b", sav_path);
      register_items(items + 1, 1);
      memcpy(blob_state, "keep", 4);
      blob_len    = 4;
      blob_refuse = true;
      if (pass)
      {
         blob_reregister = true;
         rereg_items     = items + 1;
         rereg_n         = 1;
      }
      event_save_items_fill(false);
      CHECK(blob_len == 4 && !memcmp(blob_state, "keep", 4),
            "waiting_refused: taken");
      blob_refuse = false;
      CHECK(     save_files() && holds(sav_path, "keep", 4)
            && !save_item_files.num_orphans,
            "waiting_refused: the blob not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
            && holding(BACKUPS, a, sizeof(a)) == 1,
            "waiting_refused: the refused image not copied");
      CHECK(     notices(MSG_SAVE_FILE_UNREADABLE) == 1 && !recovered()
            && !errors(), "waiting_refused: not shown once");
   }

   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   items[1] = card_item("c", card_path);
   register_items(items, 2);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(a, image(), sizeof(a));
   two[0] = items[1];
   two[1] = blob_item("b", sav_path);
   register_items(two, 2);
   memcpy(blob_state, "keep", 4);
   blob_len        = 4;
   blob_refuse     = true;
   blob_reregister = true;
   rereg_items     = two + 1;
   rereg_n         = 1;
   event_save_items_fill(false);
   blob_refuse     = false;
   CHECK(save_item_files.num_orphans == 2, "waiting_refused: card not kept");
   CHECK(     save_files() && holds(sav_path, "keep", 4)
         && !save_item_files.num_orphans,
         "waiting_refused: moved, the blob not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
         && holding(BACKUPS, a, sizeof(a)) == 1
         && notices(MSG_SAVE_FILE_UNREADABLE) == 1,
         "waiting_refused: moved, the refused image not copied");
}

/* The refusing blob leaves and registers again, filling from its own
 * last image: the refused one is still copied (unreadable), not
 * dropped. */
static void test_refused_kept(void)
{
   char newest[PATH_MAX_LENGTH];
   unsigned char old[12];
   unsigned char a[12];
   struct retro_save_item items[2];

   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(a, image(), sizeof(a));
   register_items(NULL, 0);
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   register_items(NULL, 0);
   register_items(items + 1, 1);
   event_save_items_fill(false);
   CHECK(     save_files() && holds(sav_path, "keep", 4)
         && !save_item_files.num_orphans,
         "refused_kept: the blob not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, newest,
               sizeof(newest)) == 1
         && holds(newest, a, sizeof(a))
         && !copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0),
         "refused_kept: the refused image not copied");
   CHECK(     notices(MSG_SAVE_FILE_UNREADABLE) == 1 && !recovered()
         && !errors(), "refused_kept: not shown once");
}

/* An untouched item with no file, its set refused and registered again
 * at once: the new item takes the waiting image, the load's, and writes
 * no file; with a worker (pass 1), neither does its first check. One
 * changed byte writes it, and so does a change before the refusal. */
static void test_waiting_untouched(void)
{
   struct retro_save_item items[1];
   unsigned pass;
#ifdef HAVE_THREADS
   autosave_t *h;
   const unsigned passes = 2;
#else
   const unsigned passes = 1;
#endif

   for (pass = 0; pass < passes; pass++)
   {
      start();
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      register_items(NULL, 0);
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!save_item_files.num_orphans,
            "waiting_untouched: the waiting image not taken");
#ifdef HAVE_THREADS
      if (pass)
      {
         if (!(h = start_autosave(false)))
            return;
         capture(h);
         CHECK(!exists(srm_path),
               "waiting_untouched: written at the worker's first check");
      }
#endif
      CHECK(save_files() && !exists(srm_path),
            "waiting_untouched: a file for an untouched buffer");
      wram[1] = 0x44;
      CHECK(save_files() && holds(srm_path, image(), 12),
            "waiting_untouched: the change not written");
#ifdef HAVE_THREADS
      if (pass)
         autosave_deinit();
#endif
   }

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_files() && holds(srm_path, image(), 12),
         "waiting_untouched: a changed waiting image not written");
}

/* Another format at a file whose last image still waits: the copy
 * holds that image, the newest of the old type, not the older file.
 * A save of the files that makes no copies leaves the file alone. */
static void test_type_change_waiting(void)
{
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   memcpy(file, image(), sizeof(file));
   put(sav_path, file, sizeof(file));
   items[0]        = buffer_item("a", sav_path);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   CHECK(save_item_files.num_orphans == 1,
         "type_change_waiting: no last image");
   event_save_items_fill(false);
   CHECK(!memcmp(image(), want, sizeof(want)),
         "type_change_waiting: not filled from the last image");
   wram[2] = 9;
   CHECK(     !event_save_files(true, false, false, false, NULL, NULL)
         && holds(sav_path, file, sizeof(file))
         && save_item_files.num_orphans == 1,
         "type_change_waiting: written before its copy");
   CHECK(     save_files() && holds(sav_path, image(), 12)
         && !save_item_files.num_orphans,
         "type_change_waiting: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, want, sizeof(want)) == 1,
         "type_change_waiting: the copy is not the last image");
   CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && !errors(), "type_change_waiting: not shown once");
}

/* A type change the set's next registration no longer shows: the fill
 * still keeps the old type's last image for the copy (pass 1: the blob
 * registers again inside the fill), and the copy is shown. With no
 * image waiting the file is copied, for the item's own write (2) or
 * its last image's (3). */
static void test_type_change_registered_again(void)
{
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item one[1];
   struct retro_save_item two[2];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      memcpy(file, image(), sizeof(file));
      put(sav_path, file, sizeof(file));
      put(b_path, "yy", 2);
      one[0]        = buffer_item("a", sav_path);
      one[0].format = "core:a";
      register_items(one, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      two[0]        = blob_item("y", b_path);
      two[1]        = buffer_item("b", sav_path);
      two[1].format = "core:b";
      register_items(two, 2);
      if (pass)
      {
         blob_reregister = true;
         rereg_items     = two;
         rereg_n         = 2;
      }
      else
         register_items(two, 2);
      event_save_items_fill(false);
      blob_reregister = false;
      wram[2]         = 9;
      CHECK(     save_files() && holds(sav_path, image(), 12)
            && !save_item_files.num_orphans,
            "type_registered_again: not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, want, sizeof(want)) == 1,
            "type_registered_again: the copy is not the last image");
      CHECK(notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
            "type_registered_again: not shown once");
   }
   for (pass = 2; pass < 4; pass++)
   {
      start();
      memcpy(file, image(), sizeof(file));
      put(sav_path, file, sizeof(file));
      one[0]        = buffer_item("a", sav_path);
      one[0].format = "core:a";
      register_items(one, 1);
      event_load_save_files(false);
      one[0].format = "core:b";
      register_items(one, 1);
      register_items(one, 1);
      wram[1] = 0x44;
      if (pass == 3)
         register_items(NULL, 0);
      CHECK(     save_files() && holds(sav_path, image(), 12),
            "type_registered_again: the file's item not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1,
            "type_registered_again: the file not copied");
      CHECK(notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
            "type_registered_again: the file's copy not shown once");
   }
}

/* Back to the waiting image's type before its fill is no type change
 * (pass 0; 1: the set empty between; 5: a save before the fill). Another
 * type after it (2), or no formats and another storage (3, and a blob's
 * image in a buffer) or size (4), is one. */
static void test_type_back(void)
{
   static struct retro_save_segment larger[3];
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 6; pass++)
   {
      bool back = pass < 2 || pass == 5;
      start();
      memcpy(file, image(), sizeof(file));
      put(sav_path, file, sizeof(file));
      items[0]        = buffer_item("a", sav_path);
      items[0].format = (pass < 3 || pass == 5) ? "core:a" : NULL;
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      if (pass < 3 || pass == 5)
      {
         items[0].id     = "b";
         items[0].format = "core:b";
         register_items(items, 1);
      }
      if (pass == 1)
         register_items(NULL, 0);
      if (back)
      {
         items[0].id     = "a";
         items[0].format = "core:a";
      }
      else if (pass == 2)
      {
         items[0].id     = "c";
         items[0].format = "core:c";
      }
      else if (pass == 3)
         items[0]        = blob_item("b", sav_path);
      else
      {
         larger[0]             = segs[0];
         larger[1]             = segs[1];
         larger[2]             = card_seg;
         items[0].id           = "b";
         items[0].segments     = larger;
         items[0].num_segments = 3;
      }
      register_items(items, 1);
      if (pass == 5)
         CHECK(save_files(), "type_back: the save before the fill");
      event_save_items_fill(false);
      wram[2] = 9;
      CHECK(     save_files() && !save_item_files.num_orphans,
            "type_back: not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
                  == (back ? 0u : 1u)
            && holding(BACKUPS, want, sizeof(want)) == (back ? 0u : 1u),
            "type_back: the wrong copies");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == (back ? 0u : 1u),
            "type_back: the wrong notices");
   }
   start();
   put(sav_path, "xy", 2);
   items[0] = blob_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   memcpy(blob_state, "blob", 4);
   blob_len = 4;
   items[0] = buffer_item("b", sav_path);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   CHECK(     save_files()
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, "blob", 4) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
         "type_back: a blob's image in a buffer not copied");
}

/* An untouched item with no file changing type at once: no save ever
 * existed, so nothing is copied or shown. */
static void test_type_change_untouched(void)
{
   struct retro_save_item items[1];

   start();
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_files() && !path_is_valid(srm_path),
         "type_untouched: a file for an untouched item");
   wram[2] = 9;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "type_untouched: the change not written");
   CHECK(     !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !notices(MSG_SAVE_ITEM_TYPE_CHANGED),
         "type_untouched: a copy of a save that never existed");
}

/* An untouched buffer registered again larger still writes no file,
 * until a byte of it changes. */
static void test_waiting_untouched_larger(void)
{
   static struct retro_save_segment larger[3];
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   register_items(NULL, 0);
   larger[0]             = segs[0];
   larger[1]             = segs[1];
   larger[2]             = card_seg;
   items[0].segments     = larger;
   items[0].num_segments = 3;
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_files() && !path_is_valid(srm_path),
         "untouched_larger: a file for an untouched buffer");
   card[0]++;
   CHECK(save_files() && path_is_valid(srm_path),
         "untouched_larger: the change not written");
}

/* Two items change type at once, copies blocked, both unchanged since
 * their fill: each image's recovery file is reused by its item's write
 * in the same save, which tells the folder once. */
static void test_two_types_one_notice(void)
{
   unsigned char old[12];
   unsigned char oldc[6];
   struct retro_save_item items[2];

   memset(old, 0x21, sizeof(old));
   memset(oldc, 0x31, sizeof(oldc));
   start();
   path_mkdir(BLK);
   put(blk_srm, old, sizeof(old));
   put(blk_flash, oldc, sizeof(oldc));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   items[1]        = card_item("c", blk_flash);
   items[1].format = "core:c";
   register_items(items, 2);
   event_load_save_files(false);
   block_copies(true);
   wram[1]         = 0x44;
   card[1]         = 0x66;
   items[0].id     = "b";
   items[0].format = "core:b";
   items[1].id     = "d";
   items[1].format = "core:d";
   register_items(items, 2);
   event_save_items_fill(false);
   notice_num = 0;
   save_files();
   block_copies(false);
   CHECK(     recovered() == 2 && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED),
         "two_types_one_notice: not one notice for the folder");
}

#ifdef HAVE_THREADS
static void jobs_done(void);
#endif

/* A type change's old image that can be neither copied nor recovered
 * stays in memory, the file held, until a save can copy it. */
static void test_type_change_nowhere(void)
{
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_mkdir(BLK);
      memcpy(file, image(), sizeof(file));
      put(blk_srm, file, sizeof(file));
      items[0]        = buffer_item("a", blk_srm);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      wram[2] = 9;
      block_copies(true);
      save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
#ifdef HAVE_THREADS
      /* Unsynced, copied by a job: the first failure replies saved, and
       * the job writes nothing over the file. The job waits to start, so
       * its copy fails after the save hands it the image. */
      if (!pass)
      {
         held_start_fn = NULL;
         retro_atomic_store_release_int(&thread_start_hold, 1);
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && !event_save_files_in_memory()
               && !event_save_files_held(),
               "type_nowhere: replied in memory before its job ran");
         retro_atomic_store_release_int(&thread_start_hold, 0);
         jobs_done();
      }
      else
#endif
      CHECK(!event_save_files(true, false, pass == 1, true, NULL, NULL),
            "type_nowhere: written before its copy");
      CHECK(holds(blk_srm, file, sizeof(file)),
            "type_nowhere: written before its copy");
      CHECK(     save_item_files.num_orphans == 1 && !recovered()
            && notices(MSG_SAVE_WRITE_FAILED),
            "type_nowhere: the old image dropped");
      save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
      block_copies(false);
      CHECK(     save_files() && holds(blk_srm, image(), 12)
            && !save_item_files.num_orphans,
            "type_nowhere: not written once it can be");
      CHECK(     copies(BLK "/backups", SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BLK "/backups", want, sizeof(want)) == 1,
            "type_nowhere: the copy is not the last image");
      CHECK(notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
            "type_nowhere: not shown once");
   }
}

/* The new type's item gone with nothing of its own to write: the old
 * image's copy alone fails the save, and the reply says it is only in
 * memory. */
static void test_type_change_nowhere_gone(void)
{
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   memcpy(file, image(), sizeof(file));
   put(blk_srm, file, sizeof(file));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0] = blob_item("b", blk_srm);
   register_items(items, 1);
   event_save_items_fill(false);
   blob_len = 0;
   register_items(NULL, 0);
   block_copies(true);
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
#ifdef HAVE_THREADS
   /* Copied by a job: the first failure replies saved */
   CHECK(     event_save_files(true, false, false, true, NULL, NULL)
         && !event_save_files_in_memory() && !event_save_files_held()
         && save_item_files.num_orphans == 1
         && holds(blk_srm, file, sizeof(file)),
         "type_nowhere_gone: replied in memory before its job ran");
   jobs_done();
#else
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held()
         && save_item_files.num_orphans == 1
         && holds(blk_srm, file, sizeof(file)),
         "type_nowhere_gone: replied saved, or not in memory");
#endif
   save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
   block_copies(false);
   CHECK(     save_files() && !save_item_files.num_orphans
         && copies(BLK "/backups", SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BLK "/backups", want, sizeof(want)) == 1,
         "type_nowhere_gone: the copy is not the last image");
}

/* Another type at a file whose last image still waits, the set empty
 * between (pass 0): that image is copied before the new item's write.
 * The same tag (1) or none (2) owes no copy. */
static void test_type_change_empty_between(void)
{
   unsigned char file[12];
   unsigned char want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      memcpy(file, image(), sizeof(file));
      put(sav_path, file, sizeof(file));
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      items[0].id     = "b";
      items[0].format = pass == 0 ? "core:b" : pass == 1 ? "core:a" : NULL;
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!memcmp(image(), want, sizeof(want)),
            "empty_between: not filled from the last image");
      wram[2] = 9;
      CHECK(     save_files() && holds(sav_path, image(), 12)
            && !save_item_files.num_orphans,
            "empty_between: not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
                  == (pass ? 0u : 1u)
            && holding(BACKUPS, want, sizeof(want)) == (pass ? 0u : 1u),
            "empty_between: the last image's copy");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == (pass ? 0u : 1u)
            && !errors(), "empty_between: the notice");
   }
}

/* What a file holds outlives the item that wrote it: one core-changed
 * copy and one notice for each real change of type, none otherwise. */
static unsigned char trec_rtc[6];

/* @extra: 1 appends the card's memory, 2 another of its size */
static struct retro_save_item trec_item(const char *id, const char *format,
      unsigned extra)
{
   static struct retro_save_segment lists[8][3];
   static unsigned turn;
   struct retro_save_segment *s = lists[turn++ & 7];
   struct retro_save_item it    = buffer_item(id, sav_path);
   it.format = format;
   if (extra)
   {
      s[0] = segs[0];
      s[1] = segs[1];
      s[2] = card_seg;
      if (extra == 2)
         s[2].data = trec_rtc;
      it.segments     = s;
      it.num_segments = 3;
   }
   return it;
}

static void trec_load(struct retro_save_item *item, const char *format,
      unsigned extra)
{
   unsigned char file[18];
   start();
   memset(trec_rtc, 0, sizeof(trec_rtc));
   memset(file, 0x21, 12);
   memset(file + 12, 0x5a, 6);
   put(sav_path, file, extra ? 18 : 12);
   *item = trec_item("a", format, extra);
   register_items(item, 1);
   event_load_save_files(false);
}

static void trec_check(const char *name, unsigned want, const void *copy,
      size_t len)
{
   char msg[128];
   unsigned made = copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0);
   unsigned told = notices(MSG_SAVE_ITEM_TYPE_CHANGED);
   snprintf(msg, sizeof(msg), "type_record: %s: %u copies, %u notices",
         name, made, told);
   CHECK(     made == want && told == want && !errors() && !recovered()
         && !save_item_files.num_orphans, msg);
   if (copy)
   {
      snprintf(msg, sizeof(msg), "type_record: %s: the copy", name);
      CHECK(holding(BACKUPS, copy, len) == 1, msg);
   }
}

/* Item "a" leaves, its last image waiting or written, and an item
 * takes the file. */
static void test_type_record_gap(void)
{
   static const struct
   {
      const char *name;
      const char *was;
      unsigned was_extra;
      const char *id;
      const char *now;
      unsigned now_extra;
      bool written;
      unsigned want;
   } cases[] = {
      { "image waits",      "core:a",      0, "b", "core:b",      0, false, 1 },
      { "image written",    "core:a",      0, "b", "core:b",      0, true,  1 },
      { "append",           "core:a",      0, "a", "core:a+card", 1, false, 0 },
      { "cut",              "core:a+card", 1, "a", "core:a",      0, false, 0 },
      { "untagged size",    NULL,          0, "a", NULL,          1, false, 0 },
      { "same type",        "core:a",      0, "a", "core:a",      0, false, 0 },
      { "tagged after none", NULL,         0, "a", "core:a",      0, false, 0 },
      { "moved id",         "core:a",      0, "b", "core:a",      0, false, 0 },
      { "new id, new size", NULL,          0, "b", NULL,          1, false, 1 }
   };
   unsigned c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      unsigned char want[12];
      struct retro_save_item items[1];
      trec_load(items, cases[c].was, cases[c].was_extra);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      if (cases[c].written)
         save_files();
      items[0] = trec_item(cases[c].id, cases[c].now, cases[c].now_extra);
      register_items(items, 1);
      event_save_items_fill(false);
      wram[2] = 9;
      save_files();
      trec_check(cases[c].name, cases[c].want,
            cases[c].want ? want : NULL, sizeof(want));
   }
}

/* Item "a" stays, registered with each type in turn. */
static void test_type_record_kept(void)
{
   static const struct
   {
      const char *name;
      const char *first;
      unsigned first_extra;
      const char *second;
      unsigned second_extra;
      bool third;
      const char *last;
      unsigned last_extra;
      bool writes;
      unsigned want;
      bool copied;
   } cases[] = {
      { "tag, none, other tag", "core:a", 0, NULL, 0,
         true, "core:c", 0, true, 1, true },
      { "A, B, A unwritten", "core:a", 0, "core:b", 0,
         true, "core:a", 0, false, 0, false },
      { "A, B, A written", "core:a", 0, "core:b", 0,
         true, "core:a", 0, true, 2, true },
      { "append", "core:a", 0, "core:a+card", 1,
         false, NULL, 0, true, 0, false },
      { "cut", "core:a+card", 1, "core:a", 0,
         false, NULL, 0, true, 0, false },
      { "untagged size", NULL, 0, NULL, 1,
         false, NULL, 0, true, 0, false },
      { "same type", "core:a", 0, "core:a", 0,
         true, "core:a", 0, true, 0, false },
      { "card, cut, card", "core:a+card", 1, "core:a", 0,
         true, "core:a+card", 1, true, 0, false },
      { "one tag, two sizes", "core:a", 0, "core:a", 1,
         false, NULL, 0, true, 1, false },
      { "cut, the short tag again", "core:a+card", 1, "core:a", 0,
         true, "core:a", 0, true, 0, false }
   };
   unsigned c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      unsigned char want[12];
      struct retro_save_item items[1];
      trec_load(items, cases[c].first, cases[c].first_extra);
      wram[1] = 1;
      if (cases[c].writes)
         save_files();
      items[0] = trec_item("a", cases[c].second, cases[c].second_extra);
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] = 2;
      memcpy(want, image(), sizeof(want));
      if (cases[c].writes)
         save_files();
      if (cases[c].third)
      {
         items[0] = trec_item("a", cases[c].last, cases[c].last_extra);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      wram[1] = 3;
      save_files();
      trec_check(cases[c].name, cases[c].want,
            cases[c].copied ? want : NULL, sizeof(want));
   }
}

/* Types an item never filled claimed owe the file nothing. */
static void test_type_record_never_filled(void)
{
   struct retro_save_item items[1];
   start();
   put(sav_path, "abcdefghijkl", 12);
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   items[0] = trec_item("b", "core:b", 0);
   register_items(items, 1);
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 9;
   save_files();
   trec_check("never filled", 0, NULL, 0);
}

/* B's last image reached the file before A came back unfilled. */
static void test_type_record_written_between(void)
{
   struct retro_save_item items[1];
   trec_load(items, "core:a", 0);
   wram[1] = 0x44;
   items[0] = trec_item("b", "core:b", 0);
   register_items(items, 1);
   save_files();
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   save_files();
   trec_check("written between", 0, NULL, 0);
}

/* A memory appended after a cut is another layout: the cut memory's
 * bytes stay in the copy and never reach the new memory. */
static void test_type_record_cut_append(void)
{
   unsigned char tail[6];
   unsigned char whole[18];
   struct retro_save_item items[1];
   memset(tail, 0x5a, sizeof(tail));
   trec_load(items, "core:a+card", 1);
   wram[1] = 1;
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   save_files();
   items[0] = trec_item("a", "core:a+rtc", 2);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(memcmp(trec_rtc, tail, sizeof(tail)),
         "type_record: the new memory filled from the cut one");
   wram[1]     = 2;
   trec_rtc[0] = 9;
   save_files();
   memset(whole, 0x21, 12);
   whole[1] = 1;
   memcpy(whole + 12, tail, sizeof(tail));
   CHECK(holding(BACKUPS, whole, sizeof(whole)) == 1,
         "type_record: the cut memory's bytes not in the copy");
   trec_check("card, cut, rtc", 1, NULL, 0);
}

/* The tag a cut named keeps the size it was cut to. */
static void test_type_record_cut_resized(void)
{
   unsigned char whole[18];
   struct retro_save_item items[1];
   trec_load(items, "core:a+card", 1);
   wram[1] = 1;
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   save_files();
   memset(whole, 0x21, 12);
   whole[1] = 1;
   memset(whole + 12, 0x5a, 6);
   items[0] = trec_item("a", "core:a", 1);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] = 2;
   save_files();
   CHECK(holding(BACKUPS, whole, sizeof(whole)) == 1,
         "type_record: cut, resized: the file's bytes not in the copy");
   trec_check("card, cut, the short tag resized", 1, NULL, 0);
}

static struct retro_save_item trec_long_item(const char *format,
      size_t card_len, bool rtc)
{
   static struct retro_save_segment lists[8][4];
   static unsigned turn;
   struct retro_save_segment *s = lists[turn++ & 7];
   struct retro_save_item it    = buffer_item("a", sav_path);
   unsigned n                   = 2;
   it.format = format;
   s[0]      = segs[0];
   s[1]      = segs[1];
   if (card_len)
   {
      s[n]        = card_seg;
      s[n++].size = card_len;
   }
   if (rtc)
   {
      s[n].data   = trec_rtc;
      s[n++].size = sizeof(trec_rtc);
   }
   it.segments     = s;
   it.num_segments = n;
   return it;
}

/* An EXACT_SIZE cut ends what a longer cut's tag named, not a shorter's. */
static void test_type_record_exact_cut_record(void)
{
   static const struct
   {
      const char *name;
      const char *cut;
      size_t cut_card;
      const char *exact;
      size_t exact_card;
      const char *last;
      bool write;
      unsigned want;
   } cases[] = {
      { "exact cut below the cut, its tag resized",
         "core:a+card", 6, "core:a", 0, "core:a+card", true, 0 },
      { "exact cut above the cut, its tag resized",
         "core:a", 0, "core:a+card", 6, "core:a", true, 1 },
      { "exact tag below the cut, nothing given up, its tag resized",
         "core:a+card", 6, "core:a", 6, "core:a+card", false, 1 }
   };
   unsigned c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      unsigned char file[24];
      struct retro_save_item items[1];
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(file, 0x21, 12);
      memset(file + 12, 0x5a, 12);
      put(sav_path, file, sizeof(file));
      items[0] = trec_long_item("core:a+card+rtc", 6, true);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = trec_long_item(cases[c].cut, cases[c].cut_card, false);
      register_items(items, 1);
      event_save_items_fill(false);
      items[0] = trec_long_item(cases[c].exact, cases[c].exact_card, false);
      items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_save_items_fill(false);
      if (cases[c].write)
      {
         wram[1] = 1;
         save_files();
      }
      items[0] = trec_long_item(cases[c].last, 4, false);
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] = 2;
      save_files();
      trec_check(cases[c].name, cases[c].want, NULL, 0);
   }
}

/* The cut's own tag again with EXACT_SIZE: another id appending to it
 * is still another memory, and does not load the cut bytes. */
static void test_type_record_exact_at_cut_other_id(void)
{
   unsigned char file[24];
   unsigned char empty[sizeof(trec_rtc)];
   struct retro_save_item items[1];
   start();
   memset(trec_rtc, 0, sizeof(trec_rtc));
   memset(empty, 0, sizeof(empty));
   memset(file, 0x21, 12);
   memset(file + 12, 0x5a, 6);
   memset(file + 18, 0x77, 6);
   put(sav_path, file, sizeof(file));
   items[0] = trec_long_item("core:a+card+rtc", 6, true);
   register_items(items, 1);
   event_load_save_files(false);
   items[0] = trec_long_item("core:a+card", 6, false);
   register_items(items, 1);
   event_save_items_fill(false);
   items[0] = trec_long_item("core:a+card", 6, false);
   items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   memset(trec_rtc, 0, sizeof(trec_rtc));
   items[0]    = trec_long_item("core:a+card+xtra", 6, true);
   items[0].id = "b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(trec_rtc, empty, sizeof(empty)),
         "type_record: exact at the cut: the new memory loaded the cut bytes");
   wram[1]     = 1;
   trec_rtc[0] = 9;
   save_files();
   trec_check("exact at the cut, another id appends", 1, file, sizeof(file));
}

/* A kept cut's bytes, given up by the same item turning EXACT_SIZE: the
 * file is copied first, and a memory appended later starts empty. */
static void test_exact_gives_up_kept_cut(void)
{
   static const struct
   {
      const char *name;
      const char *cut;
      size_t cut_card;
      const char *exact;
      size_t exact_card;
      bool exact_rtc;
      const char *last;
      size_t last_card;
      bool last_rtc;
      unsigned want;
      unsigned want_type;
   } cases[] = {
      { "same tag, written",
         "core:a+card", 6, "core:a+card", 6, false, NULL, 0, false, 1, 0 },
      { "same tag, another memory appended",
         "core:a+card", 6, "core:a+card", 6, false,
         "core:a+card+xtra", 6, true, 1, 0 },
      { "same tag at another size",
         "core:a+card", 6, "core:a+card", 6, false,
         "core:a+card", 6, true, 0, 1 },
      { "grown back part of the way, written",
         "core:a", 0, "core:a+card", 6, false, NULL, 0, false, 1, 0 },
      { "grown back whole, written",
         "core:a+card", 6, "core:a+card+rtc", 6, true, NULL, 0, false, 0, 0 }
   };
   unsigned c;
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      char msg[128];
      unsigned char file[24];
      unsigned char empty[sizeof(trec_rtc)];
      struct retro_save_item items[1];
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(empty, 0, sizeof(empty));
      memset(file, 0x21, 12);
      memset(file + 12, 0x5a, 6);
      memset(file + 18, 0x77, 6);
      put(sav_path, file, sizeof(file));
      items[0] = trec_long_item("core:a+card+rtc", 6, true);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = trec_long_item(cases[c].cut, cases[c].cut_card, false);
      register_items(items, 1);
      event_save_items_fill(false);
      items[0] = trec_long_item(cases[c].exact, cases[c].exact_card,
            cases[c].exact_rtc);
      items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_save_items_fill(false);
      if (cases[c].exact_rtc)
      {
         snprintf(msg, sizeof(msg), "exact_gives_up: %s: its own bytes",
               cases[c].name);
         CHECK(!memcmp(trec_rtc, file + 18, sizeof(trec_rtc)), msg);
      }
      if (cases[c].last)
      {
         memset(trec_rtc, 0, sizeof(trec_rtc));
         items[0] = trec_long_item(cases[c].last, cases[c].last_card,
               cases[c].last_rtc);
         register_items(items, 1);
         event_save_items_fill(false);
         snprintf(msg, sizeof(msg), "exact_gives_up: %s: loaded the cut bytes",
               cases[c].name);
         CHECK(!memcmp(trec_rtc, empty, sizeof(empty)), msg);
         trec_rtc[0] = 9;
      }
      wram[1] = 1;
      save_files();
      snprintf(msg, sizeof(msg), "exact_gives_up: %s: %u cut copies",
            cases[c].name, copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0));
      CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == cases[c].want, msg);
      snprintf(msg, sizeof(msg), "exact_gives_up: %s: the file not in a copy",
            cases[c].name);
      CHECK(holding(BACKUPS, file, sizeof(file))
            == cases[c].want + cases[c].want_type, msg);
      snprintf(msg, sizeof(msg), "exact_gives_up: %s: %u type copies",
            cases[c].name, copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0));
      CHECK(copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
            == cases[c].want_type, msg);
   }
}

/* @lng grown back over new bytes and written, then cut to @shrt and
 * made EXACT_SIZE: with @h its worker writes, else a save of the files.
 * The file's end is in a copy before it goes, and only once. */
static void exact_drop_round(const char *name, const char *lng,
      const char *shrt, unsigned round, autosave_t *h)
{
   char msg[96];
   unsigned char before[24];
   struct retro_save_item items[1];
   size_t n   = 0;
   FILE *in;
   unsigned had;
   items[0] = trec_long_item(lng, 6, true);
   register_items(items, 1);
   event_save_items_fill(false);
   memset(trec_rtc, 0xb1 + round, sizeof(trec_rtc));
   card[0]  = (unsigned char)(0xc2 + round);
   wram[1]  = (unsigned char)(2 + round);
   save_files();
   if ((in = fopen(sav_path, "rb")))
   {
      n = fread(before, 1, sizeof(before), in);
      fclose(in);
   }
   snprintf(msg, sizeof(msg), "exact_drop: %s: not grown", name);
   CHECK(n == sizeof(before), msg);
   had      = copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0);
   items[0] = trec_long_item(shrt, 6, false);
   register_items(items, 1);
   event_save_items_fill(false);
   items[0] = trec_long_item(shrt, 6, false);
   items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1]  = (unsigned char)(0x40 + round);
#ifdef HAVE_THREADS
   if (h)
   {
      capture(h);
      autosave_check();
   }
   else
#endif
      save_files();
   snprintf(msg, sizeof(msg), "exact_drop: %s: the end not dropped", name);
   CHECK(path_get_size(sav_path) == 18, msg);
   snprintf(msg, sizeof(msg), "exact_drop: %s: the end in no copy", name);
   CHECK(holding(BACKUPS, before, sizeof(before)) == 1, msg);
   snprintf(msg, sizeof(msg), "exact_drop: %s: %u cut copies", name,
         copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) - had);
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == had + 1, msg);
   wram[1]  = (unsigned char)(0x60 + round);
#ifdef HAVE_THREADS
   if (h)
      capture(h);
   else
#endif
      save_files();
   snprintf(msg, sizeof(msg), "exact_drop: %s: a cut file copied again", name);
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == had + 1, msg);
   if (h)
   {
      wram[1] = (unsigned char)(0x70 + round);
      save_files();
      snprintf(msg, sizeof(msg), "exact_drop: %s: copied again by a save",
            name);
      CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == had + 1, msg);
   }
}

/* An EXACT_SIZE item's write that drops the file's end copies the file
 * first, whatever the session did to it before. */
static void test_exact_drop_copied(void)
{
   static const struct
   {
      const char *name;
      const char *lng;
      const char *shrt;
      unsigned rounds;
   } cuts[] = {
      { "an earlier cut", "core:a+card+rtc", "core:a+card", 1 },
      { "three earlier cuts", "core:a+card+rtc", "core:a+card", 3 },
      { "an earlier cut, untagged", NULL, NULL, 1 }
   };
   static const char *const lng  = "core:a+card+rtc";
   static const char *const shrt = "core:a+card";
   unsigned char file[24];
   struct retro_save_item items[1];
   unsigned c, round;
#ifdef HAVE_THREADS
   autosave_t *h;
#endif

   memset(file, 0x21, 12);
   memset(file + 12, 0x5a, 6);
   memset(file + 18, 0x77, 6);
   for (c = 0; c < sizeof(cuts) / sizeof(cuts[0]); c++)
   {
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(card, 0, sizeof(card));
      put(sav_path, file, sizeof(file));
      items[0] = trec_long_item(cuts[c].lng, 6, true);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = trec_long_item(cuts[c].shrt, 6, false);
      register_items(items, 1);
      event_save_items_fill(false);
      items[0] = trec_long_item(cuts[c].shrt, 6, false);
      items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] = 1;
      save_files();
      for (round = 0; round < cuts[c].rounds; round++)
         exact_drop_round(cuts[c].name, cuts[c].lng, cuts[c].shrt, round,
               NULL);
   }
   /* No earlier cut: grown past its size at load, or new this session */
   for (c = 0; c < 2; c++)
   {
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(card, 0, sizeof(card));
      if (!c)
         put(sav_path, file, 18);
      items[0] = trec_long_item(shrt, 6, false);
      register_items(items, 1);
      event_load_save_files(false);
      exact_drop_round(c ? "new this session" : "grown since the load",
            lng, shrt, 0, NULL);
   }
#ifdef HAVE_THREADS
   start();
   memset(trec_rtc, 0, sizeof(trec_rtc));
   memset(card, 0, sizeof(card));
   put(sav_path, file, 18);
   items[0] = trec_long_item(shrt, 6, false);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   exact_drop_round("its worker", lng, shrt, 0, h);
   autosave_deinit();
#endif
}

/* The same for a compressed file, shorter on disk than what stays */
static void test_exact_drop_copied_compressed(void)
{
   static unsigned char big[65536];
   static struct retro_save_segment seg[2];
   struct retro_save_item items[1];
   start();
   memset(big, 0x33, sizeof(big));
   seg[0].data = big;
   seg[0].size = sizeof(big) / 2;
   seg[1].data = big;
   seg[1].size = sizeof(big);
   items[0]              = buffer_item("a", sav_path);
   items[0].format       = "core:z";
   items[0].segments     = seg;
   items[0].num_segments = 1;
   register_items(items, 1);
   event_load_save_files(false);
   items[0].format   = "core:z+end";
   items[0].segments = seg + 1;
   register_items(items, 1);
   event_save_items_fill(false);
   big[sizeof(big) - 1] = 1;
   event_save_files(true, true, true, true, NULL, NULL);
   CHECK(path_get_size(sav_path) < (int64_t)(sizeof(big) / 2),
         "exact_drop_rzip: the file not compressed");
   items[0].format   = "core:z";
   items[0].segments = seg;
   register_items(items, 1);
   event_save_items_fill(false);
   items[0].flags    = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   big[0] = 1;
   event_save_files(true, true, true, true, NULL, NULL);
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1,
         "exact_drop_rzip: the end in no copy");
   big[0] = 2;
   event_save_files(true, true, true, true, NULL, NULL);
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1,
         "exact_drop_rzip: a cut file copied again");
}

/* What an EXACT_SIZE item gave up stays given up through the plain
 * registrations after it; a later cut's own bytes still load. */
static void test_exact_tail_stays_given_up(void)
{
   enum { PLAIN, PLAIN_SAVED, BACK, SHORT, SHORT_APPEND, SHORT_JUMP,
      SHORT_PENDING, ROWS };
   unsigned c;
   for (c = 0; c < ROWS; c++)
   {
      char msg[96];
      unsigned char file[24];
      unsigned char now[24];
      unsigned char empty[sizeof(trec_rtc)];
      struct retro_save_item items[1];
      size_t n     = 0;
      bool shorter = c >= SHORT;
      bool appends = c != SHORT;
      FILE *in;
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(card, 0, sizeof(card));
      memset(empty, 0, sizeof(empty));
      memset(file, 0x21, 12);
      memset(file + 12, 0x5a, 6);
      memset(file + 18, 0x77, 6);
      put(sav_path, file, sizeof(file));
      items[0] = trec_long_item("core:a+card+rtc", 6, true);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = trec_long_item("core:a+card", 6, false);
      register_items(items, 1);
      event_save_items_fill(false);
      items[0] = trec_long_item("core:a+card", 6, false);
      items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_save_items_fill(false);
      memset(trec_rtc, 0, sizeof(trec_rtc));
      items[0] = shorter ? trec_long_item("core:a", 0, false)
                         : trec_long_item("core:a+card", 6, false);
      register_items(items, 1);
      event_save_items_fill(false);
      if (c == PLAIN_SAVED)
         save_files();
      if (shorter)
         memset(card, 0, sizeof(card));
      if (c == SHORT || c == SHORT_APPEND || c == SHORT_PENDING)
      {
         items[0] = trec_long_item("core:a+card", 6, false);
         register_items(items, 1);
         if (c != SHORT_PENDING)
            event_save_items_fill(false);
      }
      if (c == BACK)
         items[0] = trec_long_item("core:a+card+rtc", 6, true);
      else if (appends)
         items[0] = trec_long_item("core:a+card+xtra", 6, true);
      if (appends)
      {
         register_items(items, 1);
         event_save_items_fill(false);
      }
      snprintf(msg, sizeof(msg), "exact_tail %u: loaded the given-up bytes", c);
      CHECK(!memcmp(trec_rtc, empty, sizeof(empty)), msg);
      if (shorter)
      {
         snprintf(msg, sizeof(msg), "exact_tail %u: the card not loaded", c);
         CHECK(card[0] == 0x5a && card[5] == 0x5a, msg);
      }
      wram[1] = 1;
      if (appends)
         trec_rtc[0] = 9;
      save_files();
      snprintf(msg, sizeof(msg), "exact_tail %u: %u cut copies", c,
            copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0));
      CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == (appends ? 1 : 0),
            msg);
      snprintf(msg, sizeof(msg), "exact_tail %u: the file not in a copy", c);
      CHECK(holding(BACKUPS, file, sizeof(file)) == (appends ? 1u : 0u), msg);
      snprintf(msg, sizeof(msg), "exact_tail %u: a type copy", c);
      CHECK(!copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0), msg);
      if (c == SHORT && (in = fopen(sav_path, "rb")))
      {
         n = fread(now, 1, sizeof(now), in);
         fclose(in);
         CHECK(n == sizeof(now) && !memcmp(now + 12, file + 12, 12),
               "exact_tail: a plain item's file lost its end");
      }
   }
}

/* An EXACT_SIZE item that left and came back still gave its tail up:
 * an appended memory loads none of it, and a copy keeps it. */
static void test_exact_tail_left_and_back(void)
{
   enum { LEAVES, PLAIN, CHANGED, PLAIN_CHANGED, CHANGED_SAVED,
      PLAIN_CHANGED_SAVED, OTHER, BACK_PLAIN, BACK_SHORT, WORKER, ROWS };
   unsigned c;
   for (c = 0; c < ROWS; c++)
   {
      char msg[96];
      unsigned char file[24];
      unsigned char want[24];
      unsigned char empty[sizeof(trec_rtc)];
      struct retro_save_item items[1];
      bool plain   = c == PLAIN || c == PLAIN_CHANGED
         || c == PLAIN_CHANGED_SAVED;
      bool changed = c == CHANGED || c == PLAIN_CHANGED
         || c == CHANGED_SAVED || c == PLAIN_CHANGED_SAVED;
      bool saved   = c == CHANGED_SAVED || c == PLAIN_CHANGED_SAVED;
#ifndef HAVE_THREADS
      if (c == WORKER)
         continue;
#endif
      start();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      memset(card, 0, sizeof(card));
      memset(empty, 0, sizeof(empty));
      memset(file, 0x21, 12);
      memset(file + 12, 0x5a, 6);
      memset(file + 18, 0x77, 6);
      memcpy(want, file, sizeof(want));
      put(sav_path, file, sizeof(file));
      items[0] = trec_long_item("core:a+card+rtc", 6, true);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = trec_long_item("core:a+card", 6, false);
      register_items(items, 1);
      event_save_items_fill(false);
      items[0] = trec_long_item("core:a+card", 6, false);
      items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_save_items_fill(false);
#ifdef HAVE_THREADS
      if (c == WORKER && !start_autosave(false))
         return;
#endif
      if (plain)
      {
         items[0] = trec_long_item("core:a+card", 6, false);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      if (changed)
         wram[1] = 1;
      if (c == OTHER)
      {
         items[0] = card_item("other", srm_path);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      else
         register_items(NULL, 0);
      if (saved)
         save_files();
      if (c == PLAIN_CHANGED_SAVED)
         want[1] = 1;
      memset(trec_rtc, 0, sizeof(trec_rtc));
      if (c == BACK_PLAIN || c == BACK_SHORT)
      {
         items[0] = c == BACK_SHORT ? trec_long_item("core:a", 0, false)
                                    : trec_long_item("core:a+card", 6, false);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      if (c == BACK_SHORT)
      {
         items[0] = trec_long_item("core:a+card", 6, false);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      items[0] = trec_long_item("core:a+card+xtra", 6, true);
      register_items(items, 1);
      event_save_items_fill(false);
      snprintf(msg, sizeof(msg), "left_and_back %u: loaded the given-up bytes",
            c);
      CHECK(!memcmp(trec_rtc, empty, sizeof(empty)), msg);
      snprintf(msg, sizeof(msg), "left_and_back %u: the card not loaded", c);
      CHECK(card[0] == 0x5a && card[5] == 0x5a, msg);
      trec_rtc[0] = 9;
      save_files();
#ifdef HAVE_THREADS
      if (c == WORKER)
         autosave_deinit();
#endif
      snprintf(msg, sizeof(msg), "left_and_back %u: %u cut copies", c,
            copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0));
      CHECK(c == WORKER ? copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) >= 1
            : copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1, msg);
      snprintf(msg, sizeof(msg), "left_and_back %u: the bytes in no copy", c);
      CHECK(holding(BACKUPS, want, sizeof(want)) >= 1, msg);
      snprintf(msg, sizeof(msg), "left_and_back %u: a type copy", c);
      CHECK(!copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0), msg);
      /* The new memory's own bytes load from here on */
      register_items(NULL, 0);
      save_files();
      memset(trec_rtc, 0, sizeof(trec_rtc));
      items[0] = trec_long_item("core:a+card+xtra", 6, true);
      register_items(items, 1);
      event_save_items_fill(false);
      snprintf(msg, sizeof(msg), "left_and_back %u: its own bytes not loaded",
            c);
      CHECK(trec_rtc[0] == 9, msg);
   }
}

/* An EXACT_SIZE cut gives its bytes up in its own copy. */
static void test_type_record_exact_cut(void)
{
   struct retro_save_item items[1];
   trec_load(items, "core:a+card", 1);
   items[0] = trec_item("a", "core:a", 0);
   items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] = 1;
   save_files();
   items[0] = trec_item("a", "core:a+rtc", 2);
   items[0].flags |= RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] = 2;
   save_files();
   CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1,
         "type_record: the cut's own copy");
   trec_check("exact cut, rtc", 0, NULL, 0);
}

/* B's changed image waits when the file's first type comes back. */
static void test_type_record_image_back(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];
   trec_load(items, "core:a", 0);
   items[0] = trec_item("b", "core:b", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] = 0x55;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   save_files();
   trec_check("image back", 2, want, sizeof(want));
}

static void test_type_record_storage(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];
   trec_load(items, NULL, 0);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   items[0] = blob_item("a", sav_path);
   memcpy(blob_state, "blob", 4);
   blob_len = 4;
   register_items(items, 1);
   event_save_items_fill(false);
   memcpy(blob_state, "bloc", 4);
   save_files();
   trec_check("buffer to blob", 1, want, sizeof(want));
}

/* The record lasts one content session. */
static void test_type_record_relaunch(void)
{
   struct retro_save_item items[1];
   trec_load(items, "core:a", 0);
   wram[1] = 0x44;
   save_files();
   relaunch();
   items[0] = trec_item("b", "core:b", 0);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 9;
   save_files();
   trec_check("relaunch", 0, NULL, 0);
}

/* B, taken up unread beside A's waiting image, owes the file a copy
 * behind that image; the file's own type coming back cancels it. */
static void test_type_record_debt_behind_image(void)
{
   struct retro_save_item items[1];
   trec_load(items, "core:a", 0);
   wram[1] = 0x44;
   register_items(NULL, 0);
   items[0] = trec_item("b", "core:b", 0);
   register_items(items, 1);
   event_save_items_fill(true);
   CHECK(save_item_files.num_orphans == 1,
         "type_record: the image no longer waits");
   items[0] = trec_item("b", "core:a", 0);
   register_items(items, 1);
   wram[2] = 9;
   save_files();
   trec_check("debt behind an image", 0, NULL, 0);
}

enum trec_reg_kind
{
   TREC_BUFFER = 0,
   TREC_LONGER,
   TREC_RTC,
   TREC_CORE_FILE,
   TREC_NO_ITEM
};

/* Where the file's last 6 bytes end up */
enum trec_reg_tail
{
   TREC_NO_TAIL = 0,
   TREC_TAIL_UNLOADED,
   TREC_TAIL_IN_RTC,
   TREC_TAIL_IN_CARD
};

enum trec_reg_when
{
   TREC_BEFORE_LOAD = 0,
   TREC_AFTER_LOAD,
   TREC_LOADING_OFF,
   TREC_FIRST_FILLED,
   TREC_NAMED_AT_INIT
};

static void trec_register(const char *id, const char *format, unsigned kind)
{
   struct retro_save_item items[1];
   if (kind == TREC_NO_ITEM)
   {
      register_items(NULL, 0);
      return;
   }
   items[0] = trec_item(id, format,
         kind == TREC_LONGER ? 1 : kind == TREC_RTC ? 2 : 0);
   if (kind == TREC_CORE_FILE)
   {
      memset(&items[0], 0, sizeof(items[0]));
      items[0].id            = id;
      items[0].path          = sav_path;
      items[0].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
      items[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
      items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   }
   register_items(items, 1);
}

/* Types named at a file no item has read yet: the first is what the
 * file holds, and a core-owned item writes the file itself. */
static void test_type_record_unread(void)
{
   static const struct
   {
      const char *name;
      struct
      {
         const char *id;
         const char *format;
         unsigned kind;
      } reg[3];
      unsigned num;
      unsigned when;
      unsigned want;
      unsigned tail;
   } cases[] = {
      { "unread: before the load",
         { { "a", "core:a", TREC_BUFFER }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_BEFORE_LOAD, 1, TREC_NO_TAIL },
      { "unread: after the load",
         { { "a", "core:a", TREC_BUFFER }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_AFTER_LOAD, 1, TREC_NO_TAIL },
      { "unread: loading off",
         { { "a", "core:a", TREC_BUFFER }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_LOADING_OFF, 1, TREC_NO_TAIL },
      { "unread: named at retro_init()",
         { { "a", "core:a", TREC_BUFFER }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_NAMED_AT_INIT, 1, TREC_NO_TAIL },
      { "unread: same type named at retro_init()",
         { { "a", "core:a", TREC_BUFFER }, { "a", "core:a", TREC_BUFFER } },
         2, TREC_NAMED_AT_INIT, 0, TREC_NO_TAIL },
      { "unread: left between",
         { { "a", "core:a", TREC_BUFFER }, { NULL, NULL, TREC_NO_ITEM },
           { "b", "core:b", TREC_BUFFER } },
         3, TREC_BEFORE_LOAD, 1, TREC_NO_TAIL },
      { "unread: same id and tag, other size",
         { { "a", "core:a", TREC_BUFFER }, { "a", "core:a", TREC_LONGER } },
         2, TREC_BEFORE_LOAD, 1, TREC_NO_TAIL },
      { "unread: appended",
         { { "a", "core:a", TREC_BUFFER },
           { "a", "core:a+card", TREC_LONGER } },
         2, TREC_BEFORE_LOAD, 0, TREC_NO_TAIL },
      { "unread: same type",
         { { "a", "core:a", TREC_BUFFER }, { "a", "core:a", TREC_BUFFER } },
         2, TREC_BEFORE_LOAD, 0, TREC_NO_TAIL },
      { "unread: the core's file",
         { { "c", NULL, TREC_CORE_FILE }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_BEFORE_LOAD, 1, TREC_NO_TAIL },
      { "unread: the core's file, after the load",
         { { "c", NULL, TREC_CORE_FILE }, { "b", "core:b", TREC_BUFFER } },
         2, TREC_AFTER_LOAD, 1, TREC_NO_TAIL },
      { "unread: the core's file between",
         { { "a", "core:a", TREC_BUFFER }, { "c", NULL, TREC_CORE_FILE },
           { "a", "core:a", TREC_BUFFER } },
         3, TREC_FIRST_FILLED, 1, TREC_NO_TAIL },
      { "unread: card, cut, rtc",
         { { "a", "core:a+card", TREC_LONGER }, { "a", "core:a", TREC_BUFFER },
           { "a", "core:a+rtc", TREC_RTC } },
         3, TREC_BEFORE_LOAD, 1, TREC_TAIL_UNLOADED },
      { "unread: card, cut, another tag",
         { { "a", "core:a+card", TREC_LONGER }, { "a", "core:a", TREC_BUFFER },
           { "a", "core:b", TREC_RTC } },
         3, TREC_BEFORE_LOAD, 1, TREC_TAIL_IN_RTC },
      { "unread: card, cut, card",
         { { "a", "core:a+card", TREC_LONGER }, { "a", "core:a", TREC_BUFFER },
           { "a", "core:a+card", TREC_LONGER } },
         3, TREC_BEFORE_LOAD, 0, TREC_TAIL_IN_CARD },
      { "unread: card, cut, the short tag resized",
         { { "a", "core:a+card", TREC_LONGER }, { "a", "core:a", TREC_BUFFER },
           { "a", "core:a", TREC_LONGER } },
         3, TREC_BEFORE_LOAD, 1, TREC_TAIL_IN_CARD },
      { "unread: card filled, cut, rtc under another id",
         { { "a", "core:a+card", TREC_LONGER }, { "a", "core:a", TREC_BUFFER },
           { "b", "core:a+rtc", TREC_RTC } },
         3, TREC_FIRST_FILLED, 1, TREC_TAIL_UNLOADED }
   };
   unsigned c, r;
   unsigned char file[18];
   unsigned char set_by_core[6];
   unsigned char tail[6];
   memset(file, 0x21, 12);
   memset(file + 12, 0x5a, 6);
   memset(tail, 0x5a, sizeof(tail));
   memset(set_by_core, 0x33, sizeof(set_by_core));
   for (c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
   {
      unsigned when = cases[c].when;
      size_t len    = cases[c].tail ? sizeof(file) : 12;
      start();
      memcpy(trec_rtc, set_by_core, sizeof(trec_rtc));
      memcpy(card, set_by_core, sizeof(card));
      put(sav_path, file, len);
      if (when == TREC_AFTER_LOAD)
         event_load_save_files(false);
      for (r = 0; r < cases[c].num; r++)
      {
         trec_register(cases[c].reg[r].id, cases[c].reg[r].format,
               cases[c].reg[r].kind);
         if (when == TREC_FIRST_FILLED && !r)
            event_load_save_files(false);
         /* The content's opening frees the files' states */
         if (when == TREC_NAMED_AT_INIT && !r)
         {
            path_deinit_savefile();
            path_init_savefile_new();
         }
      }
      if (when == TREC_BEFORE_LOAD || when == TREC_NAMED_AT_INIT)
         event_load_save_files(false);
      else if (when == TREC_LOADING_OFF)
         event_load_save_files(true);
      else
         event_save_items_fill(false);
      if (cases[c].tail)
         CHECK(!memcmp(image(), file, 12),
               "type_record: unread: the kept memory not filled");
      if (cases[c].tail == TREC_TAIL_UNLOADED)
         CHECK(!memcmp(trec_rtc, set_by_core, sizeof(trec_rtc)),
               "type_record: unread: the new memory filled from the cut one");
      else if (cases[c].tail == TREC_TAIL_IN_RTC)
         CHECK(!memcmp(trec_rtc, tail, sizeof(tail)),
               "type_record: unread: another type not filled");
      else if (cases[c].tail == TREC_TAIL_IN_CARD)
         CHECK(!memcmp(card, tail, sizeof(tail)),
               "type_record: unread: the card not filled");
      wram[1] = 9;
      save_files();
      /* The unread file's own copy holds the bytes */
      if (when == TREC_LOADING_OFF)
         CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
               && holding(BACKUPS, file, len) == 1
               && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
               "type_record: unread: loading off: the copy");
      else
         trec_check(cases[c].name, cases[c].want,
               cases[c].want ? file : NULL, len);
   }
}

/* Another type at another file is no change at this one. Two spellings
 * of a name are one file only where the file system folds case. */
static void test_type_record_other_file(void)
{
   static char lower[PATH_MAX_LENGTH];
   static char upper[PATH_MAX_LENGTH];
   unsigned pass;
   unsigned char file[12];
   struct retro_save_item items[1];
   memset(file, 0x21, sizeof(file));
   fill_pathname_join(lower, dir_s, "trec.sav", sizeof(lower));
   fill_pathname_join(upper, dir_s, "TREC.SAV", sizeof(upper));
   for (pass = 0; pass < 2; pass++)
   {
      unsigned want;
      const char *other = pass ? upper : srm_path;
      start();
      put(lower, file, sizeof(file));
      want            = pass && path_is_valid(upper);
      put(other, file, sizeof(file));
      items[0]        = buffer_item("a", lower);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      items[0]        = buffer_item("b", other);
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] = 9;
      save_files();
      trec_check(pass ? "a name differing by case" : "another file", want,
            NULL, 0);
   }
}

/* Two refused images at one file: one copy each, none of the file. */
static void test_refused_twice(void)
{
   unsigned char old[12];
   unsigned char a[12];
   struct retro_save_item items[2];

   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(a, image(), sizeof(a));
   register_items(NULL, 0);
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   register_items(NULL, 0);
   register_items(items + 1, 1);
   memcpy(blob_state, "more", 4);
   event_save_items_fill(false);
   blob_refuse = false;
   register_items(NULL, 0);
   register_items(items + 1, 1);
   event_save_items_fill(false);
   CHECK(     save_files() && holds(sav_path, "more", 4)
         && !save_item_files.num_orphans,
         "refused_twice: the blob not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 2
         && holding(BACKUPS, a, sizeof(a)) == 1
         && holding(BACKUPS, "keep", 4) == 1,
         "refused_twice: not one copy of each");
}

/* Two type changes at a file before a write: the second's fill takes
 * the first's image, and both old images are copied at the next save
 * of the files; with no copy possible (pass 1), each is recovered and
 * the file kept. */
static void test_type_change_twice(void)
{
   unsigned char old[12];
   unsigned char a[12];
   unsigned char b[12];
   struct retro_save_item items[1];
   unsigned pass;

   memset(old, 0x21, sizeof(old));
   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? blk_srm : srm_path;
      start();
      put(path, old, sizeof(old));
      block_copies(pass == 1);
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1]         = 0x44;
      memcpy(a, image(), sizeof(a));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      wram[2]         = 0x55;
      memcpy(b, image(), sizeof(b));
      items[0].id     = "c";
      items[0].format = "core:c";
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!memcmp(image(), b, sizeof(b)),
            "type_change_twice: not filled from the last image");
      wram[3]         = 0x66;
      if (!pass)
      {
         CHECK(save_files() && holds(path, image(), 12),
               "type_change_twice: not written");
         CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
               && holding(BACKUPS, a, sizeof(a)) == 1
               && holding(BACKUPS, b, sizeof(b)) == 1,
               "type_change_twice: an old image not copied");
         CHECK(!recovered() && !errors(), "type_change_twice: an error");
         continue;
      }
      CHECK(!save_files() && holds(path, old, sizeof(old)),
            "type_change_twice: written without its copy");
      CHECK(     recovered() == 3
            && holding("cfg/recovery", a, sizeof(a)) == 1
            && holding("cfg/recovery", b, sizeof(b)) == 1
            && holding("cfg/recovery", image(), 12) == 1,
            "type_change_twice: an image lost");
      block_copies(false);
   }
}

/* A blob that took the image waiting at a file kept another way leaves
 * before its first write: that image is still copied at the next save
 * of the files and the blob's last image written, or both recovered
 * (pass 1). */
static void test_type_change_blob_gone(void)
{
   unsigned char old[12];
   unsigned char a[12];
   unsigned char b[12];
   struct retro_save_item items[2];
   unsigned pass;

   memset(old, 0x21, sizeof(old));
   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? blk_srm : srm_path;
      start();
      put(path, old, sizeof(old));
      block_copies(pass == 1);
      items[0] = buffer_item("a", path);
      register_items(items, 1);
      event_load_save_files(false);
      wram[1]  = 0x44;
      memcpy(a, image(), sizeof(a));
      items[1] = blob_item("b", path);
      register_items(items + 1, 1);
      event_save_items_fill(false);
      CHECK(blob_len == sizeof(a) && !memcmp(blob_state, a, sizeof(a)),
            "blob_gone: not filled from the last image");
      blob_state[0] ^= 0xff;
      memcpy(b, blob_state, sizeof(b));
      register_items(NULL, 0);
      save_files();
      CHECK(!save_item_files.num_orphans, "blob_gone: an image waits");
      if (!pass)
         CHECK(     holds(path, b, sizeof(b))
               && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holding(BACKUPS, a, sizeof(a)) == 1
               && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
               && !recovered(), "blob_gone: the old image not copied");
      else
         CHECK(     holds(path, old, sizeof(old)) && recovered() == 2
               && holding("cfg/recovery", a, sizeof(a)) == 1
               && holding("cfg/recovery", b, sizeof(b)) == 1,
               "blob_gone: an image lost");
      CHECK(!errors(), "blob_gone: an error");
      block_copies(false);
   }
}

/* A type change with no memory at its fill: the copy still holds the
 * waiting image, never the older file. */
static void test_type_change_no_memory(void)
{
   unsigned char old[12];
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   memset(old, 0x21, sizeof(old));
   put(srm_path, old, sizeof(old));
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   fail_malloc_size = 12;
   event_save_items_fill(false);
   fail_malloc_size = 0;
   wram[2] = 9;
   CHECK(save_files(), "type_no_memory: not written");
   /* Killed here. */
   CHECK(     holding(BACKUPS, want, sizeof(want)) == 1
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && holds(srm_path, image(), 12),
         "type_no_memory: the copy is not the waiting image");
   CHECK(     !save_item_files.num_orphans && !errors()
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
         "type_no_memory: not shown once");
}

/* A type change's copy that cannot be made, the item unchanged since
 * its fill: the kept image's copy and the item's write each fail into
 * one recovery file, shown once by that save; the next save shows it
 * again. */
static void test_type_change_uncopied_once(void)
{
   unsigned char old[12];
   unsigned char want[12];
   struct retro_save_item items[1];

   memset(old, 0x21, sizeof(old));
   start();
   path_mkdir(BLK);
   put(blk_srm, old, sizeof(old));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   block_copies(true);
   wram[1]         = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!save_files() && holds(blk_srm, old, sizeof(old)),
         "uncopied_once: written without its copy");
   CHECK(     recovered() == 1
         && holding("cfg/recovery", want, sizeof(want)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "uncopied_once: not one recovery file shown once");
   CHECK(     !save_files() && recovered() == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "uncopied_once: the next save not shown");
}

/* No memory to keep a type change's item that leaves: its image goes
 * to a recovery file at once, and the old type's image it took is
 * still copied, or recovered with no copy possible (pass 1). */
static void test_orphan_no_memory_type_change(void)
{
   static const unsigned char zero[12];
   unsigned char want[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? blk_srm : srm_path;
      const char *rec  = pass ? "cfg/recovery" : BACKUPS;
      start();
      put(path, zero, sizeof(zero));
      block_copies(pass == 1);
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      wram[2] = 9;
      memcpy(last, image(), sizeof(last));
      fail_save_reallocs = true;
      register_items(NULL, 0);
      fail_save_reallocs = false;
      CHECK(holding(rec, last, sizeof(last)) == 1,
            "orphan_no_memory_type: the leaving image lost");
      save_files();
      CHECK(!save_item_files.num_orphans && holds(path, zero, sizeof(zero)),
            "orphan_no_memory_type: the file written");
      if (!pass)
         CHECK(     holding(BACKUPS, want, sizeof(want)) == 1
               && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && !recovered(),
               "orphan_no_memory_type: the old image not copied");
      else
         CHECK(     holding("cfg/recovery", want, sizeof(want)) == 1
               && recovered() == 2,
               "orphan_no_memory_type: the old image lost");
      CHECK(!errors(), "orphan_no_memory_type: an error");
      block_copies(false);
   }
}

/* A kept id moved onto the file of an item of another format: filled
 * from the image waiting there, which its copy holds. Two kept ids that
 * swap files: each copy holds the other's last image. Kept at their
 * own files, a format grown by "+<memory>" is carried; another format
 * there copies the file before its first write. */
static void test_kept_move_type_change(void)
{
   unsigned char want[12];
   unsigned char want_card[6];
   unsigned char at_a[12];
   unsigned char at_card[12];
   struct retro_save_item items[2];

   start();
   put(a_sav, image(), 12);
   put(card_path, card, sizeof(card));
   items[0]        = buffer_item("a", a_sav);
   items[0].format = "core:a";
   items[1]        = card_item("c", card_path);
   items[1].format = "core:c";
   register_items(items, 2);
   event_load_save_files(false);
   card[1] = 0x44;
   memcpy(want_card, card, sizeof(want_card));
   items[0].path = card_path;
   register_items(items, 1);
   CHECK(save_item_files.num_orphans == 2,
         "kept_move: no last images");
   event_save_items_fill(false);
   CHECK(!memcmp(wram, want_card, sizeof(want_card)),
         "kept_move: not filled from the last image");
   wram[7] = 9;
   CHECK(save_files() && holds(card_path, image(), 12),
         "kept_move: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, want_card, sizeof(want_card)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
         "kept_move: the card's last image not copied");

   start();
   put(a_sav, image(), 12);
   put(card_path, card, sizeof(card));
   items[0]        = buffer_item("a", a_sav);
   items[0].format = "core:a";
   items[1]        = card_item("c", card_path);
   items[1].format = "core:c";
   register_items(items, 2);
   event_load_save_files(false);
   wram[1] = 0x55;
   card[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   memcpy(want_card, card, sizeof(want_card));
   items[0].path = card_path;
   items[1].path = a_sav;
   register_items(items, 2);
   event_save_items_fill(false);
   CHECK(     !memcmp(wram, want_card, sizeof(want_card))
         && !memcmp(card, want, sizeof(card)),
         "kept_move: the swap not filled from the last images");
   wram[7] = 9;
   card[5] = 7;
   memcpy(at_a, card, sizeof(card));
   memcpy(at_a + sizeof(card), want + sizeof(card), sizeof(at_a) - 6);
   CHECK(     save_files() && holds(card_path, image(), 12)
         && holds(a_sav, at_a, sizeof(at_a)),
         "kept_move: the swap not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
         && holding(BACKUPS, want_card, sizeof(want_card)) == 1
         && holding(BACKUPS, want, sizeof(want)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 2 && !errors(),
         "kept_move: a last image not copied");

   items[0].format = "core:a+rtc";
   items[1].format = "core:c+rtc";
   register_items(items, 2);
   CHECK(     save_item_files.files[0].taken_up
         && save_item_files.files[1].taken_up,
         "kept_move: a grown format not carried");
   items[0].format = "core:b";
   register_items(items, 2);
   memcpy(at_card, image(), sizeof(at_card));
   wram[6] = 3;
   CHECK(     save_files() && holds(card_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 3
         && holding(BACKUPS, at_card, sizeof(at_card)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 3 && !errors(),
         "kept_move: the file not copied for another format");
}

/* A refusal inside a callback before an added item's first fill keeps
 * the room that fill's leave-out takes: the list does not move. */
static void test_refused_before_fill(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   const struct retro_save_issue *list;
   struct retro_save_segment seg;
   struct retro_save_item items[2];
   struct retro_save_item other[1];

   start();
   path_init_savefile_rtc(srm_path);
   set_savefile   = srm_path;
   seg.data       = iram;
   seg.size       = sizeof(iram);
   items[0]       = blob_item("flash", flash_path);
   items[0].label = "Flash";
   put(flash_path, "abcdef", 6);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "refused_before_fill: not loaded");
   items[1]              = buffer_item("srm", srm_path);
   items[1].label        = "Battery";
   items[1].segments     = &seg;
   items[1].num_segments = 1;
   no_ram                = true;
   register_items(items, 2);
   no_ram                = false;
   CHECK(st->num_issues == 0 && st->issues_room == 1,
         "refused_before_fill: no room kept");
   other[0]     = buffer_item("b", b_path);
   memcpy(blob_state, "zbcdef", 6);
   rereg_items  = other;
   rereg_n      = 1;
   rereg_inside = REREG_SAVE;
   save_files();
   CHECK(     rereg_inside == 0 && rereg_refusals == 1
         && st->num_issues == 1 && st->issues_room == 1
         && st->issues[0].verdict == RETRO_SAVE_VERDICT_REFUSED,
         "refused_before_fill: not refused");
   list = st->issues;
   event_save_items_fill(false);
   CHECK(     st->issues == list && st->num_issues == 2
         && st->issues_room == 0, "refused_before_fill: the list moved");
   CHECK(     st->issues[1].item == 1
         && st->issues[1].verdict == RETRO_SAVE_VERDICT_LEFT_OUT
         && !st->current->items[1].path && st->current->items[0].path,
         "refused_before_fill: not left out");
   CHECK(     holds(flash_path, "zbcdef", 6) && !exists(b_path)
         && notices(MSG_SAVE_ITEM_LEFT_OUT) == 1,
         "refused_before_fill: written or shown wrong");
}

/* A write of @path fails while on: its temporary's name is a folder. */
static void block_write(const char *path, bool on)
{
   char tmp[PATH_MAX_LENGTH];
   filestream_atomic_temp_name(tmp, sizeof(tmp), path);
   if (on)
      path_mkdir(tmp);
   else
      path_rmdir(tmp);
}

static char refused_temp[PATH_MAX_LENGTH];
/* The worker's temporary, renamed (0), refused (1), held (2), let go
 * with the next held (3), held once renamed (4) or held, then refused
 * (5) */
static char worker_temp[PATH_MAX_LENGTH];
/* The worker's renames of worker_temp while counted, refused ones too */
static retro_atomic_int_t worker_renames  = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t renames_counted = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Those that landed, from the lane's start */
static retro_atomic_int_t worker_puts     = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t worker_rename_mode =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t worker_rename_held =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static char backups_dir[PATH_MAX_LENGTH];
/* One rename into the copies' folder held while set */
static bool copy_hooked;
static retro_atomic_int_t copy_rename_mode =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t copy_rename_held =
   RETRO_ATOMIC_INT_INITIALIZER(0);
/* Writes to srm_path itself (in place) cut at half and failed while
 * set */
static bool write_hooked;
/* Writes of data that begins with these bytes fail while set */
static const char *failing_bytes;
/* While set, writes of 12 bytes (an image) fail once disk_room of them
 * have landed; a rename over srm_path frees the room of one */
static bool room_hooked;
static retro_atomic_int_t disk_room = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t short_writes = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Every rename into the copies' folder fails while set */
static retro_atomic_int_t copy_renames_fail =
   RETRO_ATOMIC_INT_INITIALIZER(0);
/* An open of srm_path itself for writing (in place) held while set */
static bool open_hooked;
static retro_atomic_int_t open_hold_mode =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t open_held =
   RETRO_ATOMIC_INT_INITIALIZER(0);
/* Opens of recovery files to sync them in place, while open_hooked */
static retro_atomic_int_t recovery_syncs =
   RETRO_ATOMIC_INT_INITIALIZER(0);
/* While set, recovery files removed, and those removed before srm_path
 * held these 12 bytes from a synced write since remove_syncs */
static const unsigned char *remove_watch;
static int remove_syncs;
static unsigned removed;
static unsigned removed_early;
static struct retro_vfs_interface rename_iface;
/* Run once, on the main thread, before its next rename over srm_path */
static void (*main_rename_during)(void);

static struct retro_vfs_file_handle *RETRO_CALLCONV holding_open(
      const char *path, unsigned mode, unsigned hints)
{
   int hold = retro_atomic_load_acquire_int(&open_hold_mode);
   if (     mode == (RETRO_VFS_FILE_ACCESS_WRITE
               | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
         && strstr(path, "recovery"))
      retro_atomic_fetch_add_int(&recovery_syncs, 1);
   /* Mode 3: only the first of the opens of recovery files is held */
   if (     hold == 3
         && !(   (mode & RETRO_VFS_FILE_ACCESS_WRITE)
              && strstr(path, "recovery")
              && retro_atomic_cas_int(&open_hold_mode, 3, 4)))
      hold = 0;
   if (     hold
         && hold != 4
         && (mode & RETRO_VFS_FILE_ACCESS_WRITE)
         && (hold == 1 ? string_is_equal(path, srm_path)
                       : strstr(path, "recovery") != NULL))
   {
      retro_atomic_store_release_int(&open_held, 1);
      while (retro_atomic_load_acquire_int(&open_hold_mode))
         retro_sleep(1);
      retro_atomic_store_release_int(&open_held, 0);
   }
   return retro_vfs_file_open_impl(path, mode, hints);
}

/* A look at the copies' folder held while stat_hold_mode is 2; armed
 * at 3, stat_hold_thread's look at srm_path held while it is 4 */
static retro_atomic_int_t stat_hold_mode =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static bool stat_hooked;
#ifdef HAVE_THREADS
static sthread_t *stat_hold_thread;
#endif

static void stat_hold_here(const char *path)
{
   if (     strstr(path, "backups")
         && retro_atomic_cas_int(&stat_hold_mode, 1, 2))
      while (retro_atomic_load_acquire_int(&stat_hold_mode) == 2)
         retro_sleep(1);
#ifdef HAVE_THREADS
   if (     retro_atomic_load_acquire_int(&stat_hold_mode) == 3
         && string_is_equal(path, srm_path)
         && sthread_isself(stat_hold_thread)
         && retro_atomic_cas_int(&stat_hold_mode, 3, 4))
      while (retro_atomic_load_acquire_int(&stat_hold_mode) == 4)
         retro_sleep(1);
#endif
}

static int RETRO_CALLCONV holding_stat(const char *path, int32_t *size)
{
   stat_hold_here(path);
   return retro_vfs_stat_impl(path, size);
}

static int RETRO_CALLCONV holding_stat_64(const char *path, int64_t *size)
{
   stat_hold_here(path);
   return retro_vfs_stat_64_impl(path, size);
}

static int64_t RETRO_CALLCONV cutting_write(
      struct retro_vfs_file_handle *h, const void *s, uint64_t len)
{
   if (     failing_bytes && len >= strlen(failing_bytes)
         && !memcmp(s, failing_bytes, strlen(failing_bytes)))
      return -1;
   if (     room_hooked && len == 12
         && retro_atomic_fetch_sub_int(&disk_room, 1) <= 0)
   {
      retro_atomic_fetch_add_int(&disk_room, 1);
      return -1;
   }
   if (     retro_atomic_load_acquire_int(&short_writes)
         && string_is_equal(retro_vfs_file_get_path_impl(h), srm_path))
   {
      retro_vfs_file_write_impl(h, s, len / 2);
      return -1;
   }
   return retro_vfs_file_write_impl(h, s, len);
}

static int RETRO_CALLCONV refusing_rename(const char *old_path,
      const char *new_path)
{
   int ret;
   if (     retro_atomic_load_acquire_int(&renames_counted)
         && string_is_equal(old_path, worker_temp))
      retro_atomic_fetch_add_int(&worker_renames, 1);
   if (*refused_temp && string_is_equal(old_path, refused_temp))
      return -1;
   if (     retro_atomic_load_acquire_int(&worker_rename_mode) == 5
         && string_is_equal(old_path, worker_temp))
   {
      retro_atomic_store_release_int(&worker_rename_held, 1);
      while (retro_atomic_load_acquire_int(&worker_rename_mode) == 5)
         retro_sleep(1);
      retro_atomic_store_release_int(&worker_rename_held, 0);
      return -1;
   }
#ifdef HAVE_THREADS
   if (     !string_is_equal(old_path, worker_temp)
         && string_is_equal(new_path, srm_path) && main_rename_during)
   {
      void (*during)(void) = main_rename_during;
      main_rename_during   = NULL;
      during();
   }
#endif
   if (     retro_atomic_load_acquire_int(&worker_rename_mode) == 4
         && string_is_equal(old_path, worker_temp))
   {
      if (!(ret = retro_vfs_file_rename_impl(old_path, new_path)))
         retro_atomic_fetch_add_int(&worker_puts, 1);
      retro_atomic_store_release_int(&worker_rename_held, 1);
      while (retro_atomic_load_acquire_int(&worker_rename_mode) == 4)
         retro_sleep(1);
      retro_atomic_store_release_int(&worker_rename_held, 0);
      return ret;
   }
   if (     retro_atomic_load_acquire_int(&worker_rename_mode)
         && string_is_equal(old_path, worker_temp))
   {
      if (retro_atomic_load_acquire_int(&worker_rename_mode) == 1)
         return -1;
      retro_atomic_store_release_int(&worker_rename_held, 1);
      while (retro_atomic_load_acquire_int(&worker_rename_mode) == 2)
         retro_sleep(1);
      retro_atomic_store_release_int(&worker_rename_held, 0);
      retro_atomic_cas_int(&worker_rename_mode, 3, 2);
   }
   if (     retro_atomic_load_acquire_int(&copy_rename_mode)
         && strstr(new_path, backups_dir)
         && retro_atomic_cas_int(&copy_rename_held, 0, 1))
   {
      while (retro_atomic_load_acquire_int(&copy_rename_mode))
         retro_sleep(1);
      retro_atomic_store_release_int(&copy_rename_held, 0);
   }
   if (     retro_atomic_load_acquire_int(&copy_renames_fail)
         && strstr(new_path, backups_dir))
      return -1;
   ret = retro_vfs_file_rename_impl(old_path, new_path);
   if (!ret && string_is_equal(old_path, worker_temp))
      retro_atomic_fetch_add_int(&worker_puts, 1);
      if (room_hooked && string_is_equal(new_path, srm_path))
         retro_atomic_fetch_add_int(&disk_room, 1);
   return ret;
}

static int RETRO_CALLCONV watching_remove(const char *path)
{
   if (remove_watch && strstr(path, "recovery"))
   {
      removed++;
      if (!holds(srm_path, remove_watch, 12) || syncs() <= remove_syncs)
         removed_early++;
   }
   return retro_vfs_file_remove_impl(path);
}

static void rename_vfs(void)
{
   struct retro_vfs_interface_info info;
   memset(&rename_iface, 0, sizeof(rename_iface));
   rename_iface.get_path     = retro_vfs_file_get_path_impl;
   rename_iface.open         = holding_open;
   rename_iface.close        = retro_vfs_file_close_impl;
   rename_iface.size         = retro_vfs_file_size_impl;
   rename_iface.tell         = retro_vfs_file_tell_impl;
   rename_iface.seek         = retro_vfs_file_seek_impl;
   rename_iface.read         = retro_vfs_file_read_impl;
   rename_iface.write        = cutting_write;
   rename_iface.flush        = retro_vfs_file_flush_impl;
   rename_iface.remove       = watching_remove;
   rename_iface.rename       = refusing_rename;
   rename_iface.truncate     = retro_vfs_file_truncate_impl;
   rename_iface.stat         = holding_stat;
   rename_iface.mkdir        = retro_vfs_mkdir_impl;
   rename_iface.stat_64      = holding_stat_64;
   rename_iface.set_readonly = retro_vfs_set_readonly_impl;
   rename_iface.get_mtime    = retro_vfs_get_mtime_impl;
   rename_iface.set_mtime    = retro_vfs_set_mtime_impl;
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface = *refused_temp || *worker_temp || copy_hooked || open_hooked
      || write_hooked || stat_hooked || failing_bytes || remove_watch
      ? &rename_iface : NULL;
   filestream_vfs_init(&info);
   path_vfs_init(&info);
}

/* "smb://host/saves/x", "nfs://..." and "saf://..." are the run folder
 * "s"'s x: a share, or Android's storage */
#define SHARE_DIR "://host/saves/"

static const char *share_local(const char *path, char *s)
{
   const char *rest = strstr(path, SHARE_DIR);
   if (!rest)
      return path;
   fill_pathname_join(s, dir_s, rest + STRLEN_CONST(SHARE_DIR),
         PATH_MAX_LENGTH);
   return s;
}

static struct retro_vfs_file_handle *RETRO_CALLCONV share_open(
      const char *path, unsigned mode, unsigned hints)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_file_open_impl(share_local(path, s), mode, hints);
}

static int RETRO_CALLCONV share_remove(const char *path)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_file_remove_impl(share_local(path, s));
}

static int RETRO_CALLCONV share_rename(const char *from, const char *to)
{
   char a[PATH_MAX_LENGTH], b[PATH_MAX_LENGTH];
   return retro_vfs_file_rename_impl(share_local(from, a),
         share_local(to, b));
}

static int RETRO_CALLCONV share_stat(const char *path, int32_t *size)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_stat_impl(share_local(path, s), size);
}

static int RETRO_CALLCONV share_stat_64(const char *path, int64_t *size)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_stat_64_impl(share_local(path, s), size);
}

static int RETRO_CALLCONV share_mkdir(const char *path)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_mkdir_impl(share_local(path, s));
}

static int RETRO_CALLCONV share_get_mtime(const char *path, int64_t *mtime)
{
   char s[PATH_MAX_LENGTH];
   return retro_vfs_get_mtime_impl(share_local(path, s), mtime);
}

/* Until the next lane's start() */
static void share_vfs(void)
{
   struct retro_vfs_interface_info info;
   rename_vfs();
   rename_iface.open      = share_open;
   rename_iface.remove    = share_remove;
   rename_iface.rename    = share_rename;
   rename_iface.write     = retro_vfs_file_write_impl;
   rename_iface.stat      = share_stat;
   rename_iface.stat_64   = share_stat_64;
   rename_iface.mkdir     = share_mkdir;
   rename_iface.get_mtime = share_get_mtime;
   info.required_interface_version = METADATA_REQUIRED_VFS_VERSION;
   info.iface             = &rename_iface;
   filestream_vfs_init(&info);
   path_vfs_init(&info);
}

/* An item in a save folder on a share or in Android's storage is read
 * from its file and written there, by the main thread and its worker */
static void test_item_scheme_folder(void)
{
   static const char *const dirs[] = { "smb://host/saves",
      "nfs://host/saves", "saf://host/saves" };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(dirs); i++)
   {
      static const unsigned char disk[] = "on the share";
      struct retro_save_item items[1];
#ifdef HAVE_THREADS
      autosave_t *h;
#endif
      start();
      share_vfs();
      put(srm_path, disk, sizeof(disk) - 1);
      set_savefile_dir = dirs[i];
      items[0]         = buffer_item("srm", path_basename(srm_path));
      items[0].root    = RETRO_SAVE_ROOT_SAVE_DIR;
      register_items(items, 1);
      CHECK(     event_load_save_files(false)
            && !memcmp(image(), disk, sizeof(disk) - 1),
            "scheme_folder: the item's file not read");
      wram[0] = 1;
      CHECK(save_files() && holds(srm_path, image(), 12),
            "scheme_folder: the item's file not written");
#ifdef HAVE_THREADS
      if ((h = start_autosave(false)))
      {
         wram[0] = 2;
         capture(h);
         CHECK(holds(srm_path, image(), 12),
               "scheme_folder: not written by its worker");
      }
      autosave_deinit();
#endif
      CHECK(!recovered() && !notice_num,
            "scheme_folder: a recovery file or a notice");
   }
   start();
}

/* A lane starts on the built-in VFS: earlier lanes' hooks let go */
static void unhook_vfs(void)
{
   copy_hooked     = false;
   open_hooked     = false;
   write_hooked    = false;
   stat_hooked     = false;
   failing_bytes   = NULL;
   room_hooked     = false;
   main_rename_during   = NULL;
   remove_watch    = NULL;
   removed         = 0;
   removed_early   = 0;
   refused_temp[0] = '\0';
   if (!retro_atomic_load_acquire_int(&worker_rename_mode))
      worker_temp[0] = '\0';
   retro_atomic_store_release_int(&worker_puts, 0);
   rename_vfs();
}

static void fail_writes_of(const char *bytes)
{
   failing_bytes = bytes;
   rename_vfs();
}

/* An image already in the newest recovery file: a synced save syncs
 * that file again, and makes or tells nothing new. */
static void test_aside_found_synced(void)
{
   struct retro_save_item items[1];

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   CHECK(save_files(), "aside_found_synced: the settled save");
   snapshot_ready = false;
   wram[1]        = 2;
   CHECK(save_files() && recovered() == 1 && !notice_num,
         "aside_found_synced: not set aside, or told before a frame");
   retro_atomic_store_release_int(&recovery_syncs, 0);
   open_hooked = true;
   rename_vfs();
   CHECK(     save_files() && recovered() == 1 && !notice_num
         && holding("cfg/recovery", image(), 12) == 1,
         "aside_found_synced: set aside again");
   CHECK(retro_atomic_load_acquire_int(&recovery_syncs) == 1,
         "aside_found_synced: the recovery file not synced");
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1 && notice_num == 1,
         "aside_found_synced: not told once at the next frame");
   event_save_items_deinit();
}

/* srm_path's writes in place cut while @on */
static void short_write(bool on)
{
   retro_atomic_store_release_int(&short_writes, on ? 1 : 0);
   if (on && !write_hooked)
   {
      write_hooked = true;
      rename_vfs();
   }
}

/* @path's temporary is not renamed over it while set; NULL clears. */
static void refuse_rename(const char *path)
{
   refused_temp[0] = '\0';
   if (path)
      filestream_atomic_temp_name(refused_temp, sizeof(refused_temp),
            path);
   rename_vfs();
}

#ifdef HAVE_THREADS
/* @path's worker temporary: its rename refused (@mode 1), or held
 * until the mode changes, before it (2, or 5 and then refused) or after
 * it (4). Set while the workers wait. NULL lets
 * go at any time: the name, unread at mode 0, and the VFS stay. */
static void worker_rename(const char *path, int mode)
{
   if (!path)
   {
      retro_atomic_store_release_int(&worker_rename_mode, 0);
      return;
   }
   strlcpy(worker_temp, path, sizeof(worker_temp));
   strlcat(worker_temp, autosave_tmp_suffix(path), sizeof(worker_temp));
   retro_atomic_store_release_int(&worker_rename_mode, mode);
   rename_vfs();
}
#endif

#ifdef HAVE_THREADS
/* One copy's rename into the copies' folder held while @on; the others
 * pass. Set while the workers wait; letting go leaves the VFS as it
 * is. */
static void copy_rename(bool on)
{
   retro_atomic_store_release_int(&copy_rename_mode, on ? 1 : 0);
   if (on && !copy_hooked)
   {
      copy_hooked = true;
      rename_vfs();
   }
}

/* Every copy into the copies' folder fails while @on (each tries its
 * numbers, then fails). Letting go leaves the VFS as it is. */
static void copies_fail(bool on)
{
   retro_atomic_store_release_int(&copy_renames_fail, on ? 1 : 0);
   if (!copy_hooked)
   {
      copy_hooked = true;
      rename_vfs();
   }
}

static void wait_copy_held(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&copy_rename_held))
         return;
      retro_sleep(1);
   }
   CHECK(0, "the copy's rename not reached");
}

/* The worker's open of srm_path in place held while @on. Set while
 * the workers wait; letting go leaves the VFS as it is. */
static void open_hold(bool on)
{
   retro_atomic_store_release_int(&open_hold_mode, on ? 1 : 0);
   if (on && !open_hooked)
   {
      open_hooked = true;
      rename_vfs();
   }
}

/* As open_hold(), for the opens of recovery files (mode 2) */
static void recovery_open_hold(bool on)
{
   open_hold(on);
   if (on)
      retro_atomic_store_release_int(&open_hold_mode, 2);
}

/* As recovery_open_hold(), for the first such open only */
static void first_recovery_open_hold(void)
{
   open_hold(true);
   retro_atomic_store_release_int(&open_hold_mode, 3);
}

static void wait_open_held(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&open_held))
         return;
      retro_sleep(1);
   }
   CHECK(0, "the worker's open in place not reached");
}
#endif

#ifdef HAVE_THREADS
/* The next look at the copies' folder held, once reached */
static void stat_hold(void)
{
   stat_hooked = true;
   rename_vfs();
   retro_atomic_store_release_int(&stat_hold_mode, 1);
}

/* The next look of @h's worker at srm_path held, once reached. The
 * lane hooked the VFS before the worker began. */
static void stat_hold_worker(autosave_t *h)
{
   stat_hold_thread = h->thread;
   retro_atomic_store_release_int(&stat_hold_mode, 3);
}

static void wait_stat_held(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      int mode = retro_atomic_load_acquire_int(&stat_hold_mode);
      if (mode == 2 || mode == 4)
         return;
      retro_sleep(1);
   }
   CHECK(0, "the held look not reached");
}
#endif

/* What the core saves in a file it took */
static const unsigned char core_save[6] = {5, 5, 5, 5, 5, 5};
/* The name it takes card2_path's file by: test_core_takes_by_link() runs
 * the lanes that read this again */
static const char *taken_as = card2_path;

/* Copies and recovery files */
static unsigned kept_files(void)
{
   return copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) + recovered();
}

/* An item at card2_path, autosave off, leaves after a change: its image
 * waits */
static void leave_waiting(unsigned char *last)
{
   struct retro_save_item items[1];
   items[0] = card_item("b", card2_path);
   register_items(items, 1);
   event_load_save_files(false);
   event_save_items_fill(false);
   event_save_items_ran();
   card[0]  = 0xa1;
   memcpy(last, card, sizeof(card));
   register_items(NULL, 0);
}

/* The core takes a file an item's last image waits for: the image is in
 * it before the registration returns, and never lands on what the core
 * saves there, also once the core's item has left. The item left at an
 * earlier registration (pass 0) or leaves at this one (1). The image
 * lands raw on a compressed file (2), and at a name spelled with
 * another separator (3). */
static void test_core_takes_waiting(void)
{
   char again[PATH_MAX_LENGTH];
   unsigned char last[6];
   struct retro_save_item items[1];
   unsigned pass;

   snprintf(again, sizeof(again), "%s//card2.bin", dir_s);
   for (pass = 0; pass < 4; pass++)
   {
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
#ifdef HAVE_COMPRESSION
      if (pass == 2)
         rzipstream_write_file(card2_path, "ABCDEF", 6);
#endif
      if (pass == 1)
      {
         items[0] = card_item("b", card2_path);
         register_items(items, 1);
         event_load_save_files(false);
         card[0]  = 0xa1;
         memcpy(last, card, sizeof(last));
      }
      else
         leave_waiting(last);
      items[0] = core_item("b", pass == 3 ? again : taken_as);
      register_items(items, 1);
      CHECK(holds(card2_path, last, sizeof(last)),
            "core_takes: not the newest in the file for the core to read");
      CHECK(!save_item_files.num_orphans && !logged('W', "core-owned"),
            "core_takes: the image still waits, or was dropped");
      put(card2_path, core_save, sizeof(core_save));
      register_items(NULL, 0);
      save_files();
      CHECK(holds(card2_path, core_save, sizeof(core_save)),
            "core_takes: an older image over the core's save");
      CHECK(!kept_files() && !notice_num,
            "core_takes: a needless copy or notice");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* As above with the image kept from the file: the saves held (pass 0),
 * off (1), or the write failing (2). It goes to one recovery file, and
 * an item that takes the file back is filled from the core's save. */
static void test_core_takes_unwritten(void)
{
   unsigned char last[6];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      leave_waiting(last);
      if (pass != 1)
         runloop_st.flags         |= RUNLOOP_FLAG_USE_SRAM;
      if (pass == 0)
         runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
      if (pass == 2)
         refuse_rename(card2_path);
      items[0] = core_item("b", taken_as);
      register_items(items, 1);
      runloop_st.save_load_hold    = 0;
      if (pass == 2)
         refuse_rename(NULL);
      CHECK(!exists(card2_path), "core_takes_unwritten: written");
      put(card2_path, core_save, sizeof(core_save));
      items[0] = card_item("c", card2_path);
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!memcmp(card, core_save, sizeof(card)),
            "core_takes_unwritten: filled from an image older than the file");
      save_files();
      save_files();
      CHECK(     holds(card2_path, core_save, sizeof(core_save))
            && !save_item_files.num_orphans,
            "core_takes_unwritten: over the core's save, or still waiting");
      CHECK(     kept_files() == 1
            && holding(BACKUPS, last, sizeof(last))
               + holding("cfg/recovery", last, sizeof(last)) == 1,
            "core_takes_unwritten: not in one recovery file");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* An image the game never changed makes no file, copy or notice, with
 * the saves held (passes 1 and 2), and with a file of its bytes (2). */
static void test_core_takes_untouched(void)
{
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      if (pass == 2)
         put(card2_path, "ABCDEF", 6);
      items[0] = card_item("b", card2_path);
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_ran();
      register_items(NULL, 0);
      if (pass)
         runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
      items[0] = core_item("b", taken_as);
      register_items(items, 1);
      runloop_st.save_load_hold    = 0;
      CHECK(pass == 2 ? holds(card2_path, "ABCDEF", 6)
            : !exists(card2_path), "core_takes_untouched: a file made");
      put(card2_path, core_save, sizeof(core_save));
      save_files();
      CHECK(     holds(card2_path, core_save, sizeof(core_save))
            && !save_item_files.num_orphans && !kept_files() && !notice_num,
            "core_takes_untouched: a needless file or notice");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* Another program wrote the file since: its save is copied, as before
 * any write, and the image lands. */
static void test_core_takes_changed_elsewhere(void)
{
   unsigned char last[6];
   struct retro_save_item items[1];

   start();
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   put(card2_path, "ABCDEF", 6);
   leave_waiting(last);
   put(card2_path, "elsewhere", 9);
   items[0] = core_item("b", taken_as);
   register_items(items, 1);
   CHECK(     holds(card2_path, last, sizeof(last))
         && copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0) == 1
         && holding(BACKUPS, "elsewhere", 9) == 1 && kept_files() == 1,
         "core_takes_changed: not in the file, or the other save not kept");
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   relaunch();
}

/* A blob refused the image waiting for its file (pass 0) or the file
 * itself (1), which owes a copy before its next write: it is made
 * before the core, which writes the file next, takes it. What the file
 * owes for another reason (2) is not. */
static void test_core_takes_refused(void)
{
   unsigned char last[6];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      if (pass)
      {
         memcpy(last, "ABCDEF", sizeof(last));
         put(card2_path, last, sizeof(last));
      }
      else
         leave_waiting(last);
      blob_refuse = true;
      items[0]    = blob_item("c", card2_path);
      register_items(items, 1);
      if (pass)
         event_load_save_files(false);
      else
         event_save_items_fill(false);
      blob_refuse = false;
      CHECK(notices(MSG_SAVE_FILE_UNREADABLE) == 1,
            "core_takes_refused: not refused");
      if (pass == 2)
         save_file_owe(save_file_at(card2_path), SAVE_BACKUP_NOT_LOADED);
      items[0]    = core_item("c", taken_as);
      register_items(items, 1);
      CHECK(     holds(card2_path, last, sizeof(last))
            && !save_item_files.num_orphans,
            "core_takes_refused: not in the file for the core to read");
      CHECK(pass != 2 || (retro_atomic_load_acquire_int(
                  &save_file_at(card2_path)->owed)
               & (1 << SAVE_BACKUP_NOT_LOADED)),
            "core_takes_refused: another copy made too");
      put(card2_path, core_save, sizeof(core_save));
      register_items(items, 1);
      save_files();
      CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
            && holding(BACKUPS, last, sizeof(last)) == 1
            && kept_files() == 1, "core_takes_refused: not copied once");
      CHECK(holds(card2_path, core_save, sizeof(core_save)),
            "core_takes_refused: over the core's save");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* Save RAM's item left, and its file already holds its last image, which
 * owes that file a copy before the memory given back writes there. The
 * core takes the file while the saves are held and writes it first: the
 * image goes to one recovery file. */
static void test_core_takes_owed(void)
{
   unsigned char last[12];
   struct retro_save_item items[1];

   start();
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   legacy_size       = 12;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_save_items_ran();
   wram[0] = 1;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   put(srm_path, last, 12);
   runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
   items[0]               = core_item("c", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   runloop_st.save_load_hold = 0;
   put(srm_path, core_save, sizeof(core_save));
   save_files();
   CHECK(holds(srm_path, core_save, sizeof(core_save)),
         "core_takes_owed: over the core's save");
   CHECK(     kept_files() == 1
         && holding(BACKUPS, last, 12)
            + holding("cfg/recovery", last, 12) == 1,
         "core_takes_owed: the image not in one recovery file");
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   relaunch();
}

/* An item takes save RAM whose bytes are no newer than the .srm: from
 * loaded() while the content loads (pass 0), from inside a state load
 * whose save RAM is put back after it (1), or save RAM that had no size
 * at the load (2). The core takes the .srm (kind 0), or the frontend
 * fills an item from it (1), or from it as an earlier name (2). The
 * .srm keeps the save, and nothing else is made. */
static void test_core_takes_older_memory(void)
{
   const char *legacy[2];
   struct retro_save_item items[2];
   unsigned pass, kind;

   legacy[0] = srm_path;
   legacy[1] = NULL;
   for (pass = 0; pass < 3; pass++)
      for (kind = 0; kind < 3; kind++)
      {
         const char *save  = pass == 1 ? "NEWEST-SAVE!" : "ABCDEFGHIJKL";
         start();
         runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
         legacy_size       = pass == 2 ? 0 : 12;
         path_init_savefile_rtc(srm_path);
         put(srm_path, "ABCDEFGHIJKL", 12);
         items[0]               = card_item("b", card2_path);
         items[1]               = kind == 0 ? core_item("c", srm_path)
                                : buffer_item("srm",
                                     kind == 1 ? srm_path : a_sav);
         items[1].legacy_memory = RETRO_MEMORY_SAVE_RAM;
         if (kind == 2)
            items[1].legacy_paths = legacy;
         if (pass == 0)
         {
            register_items(items, 1);
            rereg_items       = items;
            rereg_n           = 2;
            loaded_reregister = true;
         }
         event_load_save_files(false);
         if (pass)
            runloop_st.core_frames++;
         if (pass == 1)
         {
            memcpy(legacy_ram, save, 12);
            save_files();
            event_save_items_back_begin(true);
            event_flush_save_items(true, false,
                  1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
            event_save_items_back_take();
            memcpy(legacy_ram, "STATE-OLDER!", 12);
            register_items(items, 2);
            memcpy(legacy_ram, save, 12);
            event_save_items_back_put(true);
         }
         else if (pass == 2)
         {
            memset(legacy_ram, 0xff, sizeof(legacy_ram));
            legacy_size = 12;
            register_items(items, 2);
         }
         event_save_items_fill(false);
         CHECK(holds(srm_path, save, 12),
               "core_takes_older: the save written over");
         CHECK(!kind || !memcmp(image(), save, 12),
               "core_takes_older: the item not filled from the save");
         CHECK(!kept_files() && !notice_num,
               "core_takes_older: a needless copy or notice");
         runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      }
   relaunch();
}

/* Loading off: save RAM that has a size at the load and none at the
 * close was not erased by the game. */
static void test_not_loaded_unsized_close(void)
{
   start();
   legacy_size = 12;
   path_init_savefile_rtc(srm_path);
   put(srm_path, "ABCDEFGHIJKL", 12);
   event_load_save_files(true);
   legacy_size = 0;
   save_files();
   CHECK(holds(srm_path, "ABCDEFGHIJKL", 12) && !kept_files(),
         "not_loaded_unsized: the save emptied");
   relaunch();
}

/* The core registers from inside blob_load(), which reads the image
 * waiting for the file it takes. */
static void test_core_takes_in_blob_load(void)
{
   unsigned char last[6];
   struct retro_save_item items[1], again[1];

   start();
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   leave_waiting(last);
   items[0]        = blob_item("b", card2_path);
   again[0]        = core_item("b", taken_as);
   register_items(items, 1);
   rereg_items     = again;
   rereg_n         = 1;
   blob_reregister = true;
   event_save_items_fill(false);
   CHECK(     blob_len == sizeof(last)
         && !memcmp(blob_state, last, sizeof(last))
         && holds(card2_path, last, sizeof(last))
         && !save_item_files.num_orphans,
         "core_takes_blob: not read whole, or not in its file");
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   relaunch();
}

static void upper(char *s)
{
   for (; *s; s++)
      *s = (char)toupper((unsigned char)*s);
}

/* A core folder's files its patterns select are the core's; case is
 * ignored, and a failed allocation answers yes. */
static void test_ownership_patterns(void)
{
   static const char *const mcd[]  = { "*.mcd", NULL };
   static const char *const skip[] = { "b*", NULL };
   char mc[PATH_MAX_LENGTH], f[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_pathname_join(mc, dir_s, "mc", sizeof(mc));
   memset(&items[0], 0, sizeof(items[0]));
   items[0].id            = "cards";
   items[0].path          = mc;
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[0].include       = mcd;
   items[0].exclude       = skip;
   register_items(items, 1);
   CHECK(content_savefile_is_live(mc), "ownership_patterns: the folder");
   fill_pathname_join(f, mc, "a.mcd", sizeof(f));
   CHECK(content_savefile_is_live(f), "ownership_patterns: a selected file");
   upper(f);
   CHECK(content_savefile_is_live(f), "ownership_patterns: case not ignored");
   fill_pathname_join(f, mc, "sub\\c.mcd", sizeof(f));
   CHECK(content_savefile_is_live(f), "ownership_patterns: a subfolder's");
   fill_pathname_join(f, mc, "a.sav", sizeof(f));
   CHECK(!content_savefile_is_live(f), "ownership_patterns: not selected");
   fill_pathname_join(f, mc, "b.mcd", sizeof(f));
   CHECK(!content_savefile_is_live(f), "ownership_patterns: excluded");
   fill_pathname_join(f, dir_s, "mcx", sizeof(f));
   fill_pathname_join(f, f, "a.mcd", sizeof(f));
   CHECK(!content_savefile_is_live(f), "ownership_patterns: a sibling");
   fill_pathname_join(f, mc, "a.sav", sizeof(f));
   fail_malloc_size = 2 * PATH_MAX_LENGTH;
   CHECK(content_savefile_is_live(f),
         "ownership_patterns: no memory to match, not owned");
   fail_malloc_size = 0;
   CHECK(!errors(), "ownership_patterns: an error");
}

/* Each kind of item owns its file; while the load is held only the
 * files the core writes itself; an item that left owns its file until
 * its last image is written or recovered. */
static void test_ownership(void)
{
   char core_dat[PATH_MAX_LENGTH], card_dir[PATH_MAX_LENGTH];
   char card_file[PATH_MAX_LENGTH], cardx[PATH_MAX_LENGTH];
   char tmp_bin[PATH_MAX_LENGTH], srm_upper[PATH_MAX_LENGTH];
   char core_upper[PATH_MAX_LENGTH];
   struct retro_save_item items[4];

   start();
   fill_pathname_join(core_dat, dir_s, "core.dat", sizeof(core_dat));
   fill_pathname_join(card_dir, dir_s, "card", sizeof(card_dir));
   fill_pathname_join(card_file, card_dir, "slot1.mcr", sizeof(card_file));
   fill_pathname_join(cardx, dir_s, "cardx", sizeof(cardx));
   fill_pathname_join(tmp_bin, dir_s, "tmp.bin", sizeof(tmp_bin));
   strlcpy(srm_upper, srm_path, sizeof(srm_upper));
   upper(srm_upper);
   strlcpy(core_upper, core_dat, sizeof(core_upper));
   upper(core_upper);
   items[0] = buffer_item("srm", srm_path);
   memset(&items[1], 0, sizeof(items[1]));
   items[1].id            = "core";
   items[1].path          = core_dat;
   items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[1].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[2]         = items[1];
   items[2].id      = "card";
   items[2].path    = card_dir;
   items[2].storage = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[3]         = items[1];
   items[3].id      = "tmp";
   items[3].path    = tmp_bin;
   items[3].storage = RETRO_SAVE_STORAGE_NOT_PERSISTED;
   register_items(items, 4);
   CHECK(     content_savefile_is_live(srm_upper)
         && content_savefile_is_live(core_dat)
         && content_savefile_is_live(card_dir)
         && content_savefile_is_live(card_file),
         "ownership: an item's file not owned");
   CHECK(     !content_savefile_is_live(cardx)
         && !content_savefile_is_live(tmp_bin),
         "ownership: a file no item keeps owned");
   runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC
      | SAVE_LOAD_HOLD_PENDING;
   CHECK(     !content_savefile_is_live(srm_path)
         && content_savefile_is_live(core_dat)
         && content_savefile_is_live(core_upper)
         && content_savefile_is_live(card_file),
         "ownership: held, not only what the core writes itself");
   runloop_st.save_load_hold = 0;
   save_items_clear();
   CHECK(!content_savefile_is_live(srm_path), "ownership: owned when gone");

   start();
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   register_items(NULL, 0);
   CHECK(     save_item_files.num_orphans == 1
         && content_savefile_is_live(srm_upper),
         "ownership: a departed item's file not owned");
   CHECK(save_files() && holds(srm_path, image(), 12)
         && !content_savefile_is_live(srm_path),
         "ownership: owned after its last image was written");

   start();
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 7;
   register_items(NULL, 0);
   block_write(srm_path, true);
   CHECK(!save_files(), "ownership: a blocked write succeeded");
   block_write(srm_path, false);
   CHECK(     !content_savefile_is_live(srm_path)
         && holding(BACKUPS, image(), 12) == 1,
         "ownership: owned after its last image was recovered");
}

/* A blob the core refuses at load is kept until copied (unreadable);
 * with no copy possible it is never written over, and each new image
 * goes to a recovery file once. */
static void test_refused(void)
{
   static const unsigned char old[4] = {7, 7, 7, 7};
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   put(flash_path, old, sizeof(old));
   items[0]    = blob_item("flash", flash_path);
   blob_refuse = true;
   register_items(items, 1);
   CHECK(     !event_load_save_files(false)
         && notices(MSG_SAVE_FILE_UNREADABLE) == 1,
         "refused: not shown");
   blob_refuse = false;
   memset(blob_state, 3, 4);
   blob_len    = 4;
   CHECK(save_files() && holds(flash_path, blob_state, 4),
         "refused: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, newest, sizeof(newest))
               == 1
         && holds(newest, old, 4), "refused: written over without a copy");

   start();
   path_mkdir(BLK);
   block_copies(true);
   put(blk_flash, old, sizeof(old));
   items[0]    = blob_item("flash", blk_flash);
   blob_refuse = true;
   register_items(items, 1);
   event_load_save_files(false);
   blob_refuse = false;
   memset(blob_state, 3, 4);
   blob_len    = 4;
   CHECK(     !save_files() && holds(blk_flash, old, 4)
         && holding("cfg/recovery", blob_state, 4) == 1,
         "refused: not recovered");
   CHECK(     !save_files() && holding("cfg/recovery", blob_state, 4) == 1,
         "refused: the same image recovered again");
   blob_state[0] = 4;
   CHECK(     !save_files() && holding("cfg/recovery", blob_state, 4) == 1
         && holds(blk_flash, old, 4), "refused: a newer image not recovered");
   block_copies(false);
}

/* Loading off: an item's file is copied (not-loaded) before the first
 * write goes over it; with no file, nothing is copied. */
static void test_noload_item_copied_first(void)
{
   unsigned char file[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x30);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(!event_load_save_files(true), "noload_item: loaded");
   wram[0] = 1;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "noload_item: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, newest, sizeof(newest))
               == 1
         && holds(newest, file, 16)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "noload_item: written over without its copy");

   start();
   register_items(items, 1);
   event_load_save_files(true);
   wram[0] = 1;
   CHECK(     save_files() && holds(srm_path, image(), 12)
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "noload_item: a copy of no file");
}

/* An rzip file that cannot be read: copied (unreadable) before the
 * first write; with no copy possible the file stays and the image is
 * recovered. */
static void test_unreadable_file(void)
{
   unsigned char bad[32];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   memset(bad, 0, sizeof(bad));
   memcpy(bad, "#RZIPv\001#", 8);
   bad[10] = 1;    /* chunk size 65536 */
   bad[12] = 16;   /* 16 bytes in all */
   bad[20] = 8;    /* one chunk of 8 bytes, not deflate */
   memset(bad + 24, 0xee, 8);

   start();
   put(srm_path, bad, sizeof(bad));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(     !event_load_save_files(false) && errors() == 1
         && notices(MSG_SAVE_FILE_UNREADABLE) == 1,
         "unreadable: read, or not shown");
   wram[0] = 1;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "unreadable: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, newest, sizeof(newest))
               == 1
         && holds(newest, bad, sizeof(bad)),
         "unreadable: written over without its copy");
   wram[0] = 2;
   CHECK(     save_files()
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "unreadable: copied again");

   start();
   path_mkdir(BLK);
   block_copies(true);
   put(blk_srm, bad, sizeof(bad));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   CHECK(     !save_files() && holds(blk_srm, bad, sizeof(bad))
         && holding("cfg/recovery", image(), 12) == 1,
         "unreadable: the file or the image lost");
   block_copies(false);
   wram[0] = 2;
   CHECK(save_files() && holds(blk_srm, image(), 12),
         "unreadable: not written once it can be copied");
   CHECK(     copies(BLK "/backups", SAVE_BACKUP_UNREADABLE, newest,
               sizeof(newest)) == 1
         && holds(newest, bad, sizeof(bad)),
         "unreadable: no copy after the retry");
}

/* A write that fails leaves the file and keeps each image in a
 * recovery file; each failure is logged. */
static void test_save_write_fails(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x40);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "write_fails: not loaded");
   block_write(srm_path, true);
   wram[0] = 1;
   CHECK(!save_files(), "write_fails: written");
   wram[0] = 2;
   CHECK(!save_files(), "write_fails: written the second time");
   block_write(srm_path, false);
   CHECK(     holds(srm_path, file, sizeof(file))
         && holding(BACKUPS, image(), 12) == 1 && errors() == 2
         && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "write_fails: the file changed, or an image lost or unlogged");
}

/* Registered at the content's load while it is held for a sync: frame
 * starts fill nothing and nothing is written, so the file the sync
 * fetches is the one read. */
static void test_fill_waits_for_hold(void)
{
   static const unsigned char fetched[12] = {
      5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5 };
   unsigned char file[12];
   struct retro_save_item items[1];
   unsigned k;

   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC
      | SAVE_LOAD_HOLD_PENDING;
   register_items(items, 1);
   for (k = 0; k < 5; k++)
      event_save_items_fill(false);
   CHECK(     !wram[0] && !save_item_files.files[0].taken_up
         && !loaded_calls, "fill_waits_for_hold: filled while held");
   CHECK(!save_files() && holds(srm_path, file, sizeof(file)),
         "fill_waits_for_hold: written while held");
   put(srm_path, fetched, sizeof(fetched));
   runloop_st.save_load_hold = 0;
   CHECK(event_load_save_files(false) && !memcmp(image(), fetched, 12),
         "fill_waits_for_hold: the fetched file not read");
   CHECK(     save_files() && holds(srm_path, fetched, sizeof(fetched))
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "fill_waits_for_hold: the fetched file written over");
}

/* Saves off (no folder): from the first frame on, each new image of an
 * item goes to a recovery file once; the file is never written. */
static void test_saves_off_item_recovered_once(void)
{
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off: recovered before the first frame");
   event_seed_recovered_save_files();
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off: an unchanged item recovered");
   wram[0] = 2;
   event_recover_save_files(true);
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && event_save_files_recovered(), "saves_off: not recovered");
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", image(), 12) == 1,
         "saves_off: the same image recovered twice");
   wram[0] = 3;
   event_recover_save_files(true);
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && !exists(srm_path), "saves_off: a newer image lost, or written");

   /* An item that retires save RAM: only its image is kept. */
   start();
   path_init_savefile_rtc(srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   memset(legacy_ram, 9, sizeof(legacy_ram));
   wram[0] = 4;
   event_recover_save_files(true);
   CHECK(     recovered() == 1 && holding("cfg/recovery", image(), 12) == 1,
         "saves_off: retired save RAM recovered as the item's file");
}

/* Saves off: an item a SET adds after the first frame starts from its
 * fill, the one that retires save RAM then too. */
static void test_saves_off_late_item(void)
{
   struct retro_save_item items[2];
   unsigned char want[sizeof(card)];

   start();
   items[0] = buffer_item("srm", srm_path);
   items[1] = card_item("card", card_path);
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   register_items(items, 2);
   event_save_items_fill(false);
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off_late: an untouched fill recovered");
   card[0] = 9;
   memcpy(want, card, sizeof(want));
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", want, sizeof(want)) == 1,
         "saves_off_late: the late item's progress not recovered");

   start();
   path_init_savefile_rtc(srm_path);
   items[1].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   event_load_save_files(false);
   event_seed_recovered_save_files();
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_recover_save_files(true);
   CHECK(recovered() == 1, "saves_off_late: save RAM not recovered");
   register_items(&items[1], 1);
   event_save_items_fill(false);
   card[0] = 7;
   memcpy(want, card, sizeof(want));
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", want, sizeof(want)) == 1,
         "saves_off_late: nothing recovered after the late SET");
}

/* Saves off: save RAM an item gives back after the first frame */
static void test_saves_off_given_back(void)
{
   struct retro_save_item items[1];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = card_item("card", card_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   register_items(NULL, 0);
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off_back: untouched save RAM recovered");
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_recover_save_files(true);
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "saves_off_back: save RAM given back, not recovered");

   /* Left out with no image to write */
   start();
   path_init_savefile_rtc(srm_path);
   blob_len = 4;
   memcpy(blob_state, "abcd", 4);
   items[0]               = blob_item("flash", flash_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   blob_fail_save = true;
   items[0].path  = NULL;
   register_items(items, 1);
   blob_fail_save = false;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "saves_off_back: left out, save RAM not recovered");
}

/* Saves off: save RAM and an item that does not retire it share the
 * .srm's path. A recover point adds files only for what changed, and
 * the newest is the item's. Pass 0: nothing changed, 1: save RAM,
 * 2: the item, 3: both. */
static void test_saves_off_shared_path(void)
{
   unsigned pass, r;
   char rec[PATH_MAX_LENGTH];
   unsigned char file[sizeof(card)];
   unsigned char ram[sizeof(legacy_ram)];
   struct retro_save_item items[1];
   static const unsigned made[] = { 0, 2, 1, 2 };

   fill_bytes(file, sizeof(file), 0x41);
   for (pass = 0; pass < 4; pass++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, file, sizeof(file));
      items[0] = card_item("card", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      event_seed_recovered_save_files();
      event_recover_save_files(true);
      event_recover_save_files(true);
      CHECK(!recovered(), "saves_off_shared: nothing changed, yet recovered");
      if (pass & 1)
         memset(legacy_ram, 0x60 + pass, sizeof(legacy_ram));
      if (pass & 2)
         card[0] = (unsigned char)(0x70 + pass);
      memcpy(ram, legacy_ram, sizeof(ram));
      for (r = 0; r < 8; r++)
         event_recover_save_files(true);
      CHECK(recovered() == made[pass],
            "saves_off_shared: recovery files without a change");
      CHECK(!(pass & 1) || holding("cfg/recovery", ram, sizeof(ram)) == 1,
            "saves_off_shared: save RAM not recovered once");
      if (pass)
         CHECK(     save_backups_find_recovery(rec, sizeof(rec), srm_path,
                     INT64_MIN)
                  && holds(rec, card, sizeof(card)),
               "saves_off_shared: the newest is not the item's image");

      /* Unsynced rounds, then synced ones: a stable count */
      memset(legacy_ram, 0x30 + pass, sizeof(legacy_ram));
      card[1] = (unsigned char)(0x90 + pass);
      for (r = 0; r < 6; r++)
         event_recover_save_files(false);
      event_recover_save_files(true);
      /* Each image synced: only the newest file can be synced in place */
      memcpy(ram, legacy_ram, sizeof(ram));
      CHECK(     holding("cfg/recovery", ram, sizeof(ram)) == 2
               && holding("cfg/recovery", card, sizeof(card)) == 2,
            "saves_off_shared: an image not written synced");
      r = recovered();
      event_recover_save_files(false);
      event_recover_save_files(true);
      event_recover_save_files(true);
      CHECK(recovered() == r, "saves_off_shared: files added once synced");
      CHECK(     save_backups_find_recovery(rec, sizeof(rec), srm_path,
                  INT64_MIN)
               && holds(rec, card, sizeof(card)),
            "saves_off_shared: the newest is not the item's image, synced");
      CHECK(holds(srm_path, file, sizeof(file)),
            "saves_off_shared: the .srm written with saves off");
   }

   /* Save RAM no recovery file took is tried again */
   start();
   path_init_savefile_rtc(srm_path);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   memset(legacy_ram, 0x5c, sizeof(legacy_ram));
   path_rmdir("cfg/recovery");
   put("cfg/recovery", "x", 1);
   event_recover_save_files(true);
   filestream_delete("cfg/recovery");
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "saves_off_shared: a failed recovery not tried again");
}

/* Saves off: what never changed adds no recovery file beside what did.
 * An untouched image left behind by a type change, and untouched save
 * RAM an item at its path gave back. */
static void test_saves_off_untouched_beside(void)
{
   unsigned r;
   unsigned char file[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(sav_path, file, sizeof(file));
   items[0]        = buffer_item("a", sav_path);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_item_files.num_orphans == 1,
         "saves_off_untouched: no orphan");
   wram[1] ^= 0x5a;
   for (r = 0; r < 5; r++)
      event_recover_save_files(true);
   CHECK(     recovered() == 1
         && holding("cfg/recovery", image(), 12) == 1,
         "saves_off_untouched: not the live image alone");

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = card_item("card", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   register_items(NULL, 0);
   for (r = 0; r < 5; r++)
      event_recover_save_files(true);
   CHECK(!recovered(), "saves_off_untouched: untouched save RAM recovered");
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "saves_off_untouched: save RAM not given back");
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "saves_off_untouched: save RAM's change not recovered");
}

/* Saves off: an item left out with an image gives save RAM back once
 * that image is safe, and saves back on copy the .srm once. Pass 0:
 * the image changed, 1: at the .srm, 2: untouched, 3: left before the
 * first frame. */
static void test_saves_off_left_out_image(void)
{
   unsigned pass;
   unsigned char old[sizeof(card)];
   unsigned char last[sizeof(card)];
   struct retro_save_item items[1];

   fill_bytes(old, sizeof(old), 0x31);
   for (pass = 0; pass < 4; pass++)
   {
      unsigned kept = pass < 2 ? 1 : 0;
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, old, sizeof(old));
      items[0]               = card_item("card",
            pass == 1 ? srm_path : card_path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      if (pass != 3)
         event_seed_recovered_save_files();
      if (pass < 2)
         card[0] = 3;
      memcpy(last, card, sizeof(last));
      items[0].path = NULL;
      register_items(items, 1);
      if (pass == 3)
         event_seed_recovered_save_files();
      CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "saves_off_left: given back before its image is safe");
      event_recover_save_files(true);
      CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "saves_off_left: save RAM still retired");
      memset(legacy_ram, 9, sizeof(legacy_ram));
      event_recover_save_files(true);
      CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
            "saves_off_left: save RAM not recovered");
      CHECK(holding("cfg/recovery", last, sizeof(last)) == kept,
            "saves_off_left: the image not recovered once");
      CHECK(holds(srm_path, old, sizeof(old)),
            "saves_off_left: the .srm written with saves off");
      save_files();
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "saves_off_left: save RAM not written once saves are on");
      CHECK(pass != 0 || holds(card_path, last, sizeof(last)),
            "saves_off_left: the image not written once saves are on");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && (pass == 1
               ? holding(BACKUPS, last, sizeof(last))
               : holding(BACKUPS, old, sizeof(old))) == 1,
            "saves_off_left: the .srm not copied once");
      legacy_ram[0] ^= 1;
      save_files();
      CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
            "saves_off_left: copied again");
   }
}

/* Saves off: save RAM stays retired while no recovery file takes the
 * left-out item's image, and while its file is a core-owned item's. */
static void test_saves_off_left_out_kept(void)
{
   struct retro_save_item items[2];

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = card_item("card", card_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   card[0]       = 3;
   items[0].path = NULL;
   register_items(items, 1);
   path_rmdir("cfg/recovery");
   put("cfg/recovery", "x", 1);
   event_recover_save_files(true);
   CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "saves_off_kept: given back with the image in no file");
   filestream_delete("cfg/recovery");
   event_recover_save_files(true);
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "saves_off_kept: not given back once the image is recovered");

   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = card_item("card", card_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   items[1]               = buffer_item("core", srm_path);
   items[1].storage       = RETRO_SAVE_STORAGE_CORE_FILE;
   items[1].segments      = NULL;
   items[1].num_segments  = 0;
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   card[0]       = 3;
   items[0].path = NULL;
   register_items(items, 2);
   event_recover_save_files(true);
   CHECK(holding("cfg/recovery", card, sizeof(card)) == 1,
         "saves_off_kept: the image not recovered");
   CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "saves_off_kept: a core-owned item's file given to save RAM");
}

/* Saves off: the core-owned item that kept save RAM retired leaves
 * after the left-out item's image was recovered and synced: save RAM
 * comes back, and the .srm is copied once before its first write. */
static void test_saves_off_core_owned_leaves(void)
{
   static const char *const inc[] = { "*.srm", NULL };
   unsigned how;
   unsigned char old[12];
   struct retro_save_item items[2];

   fill_bytes(old, sizeof(old), 0x31);
   for (how = 0; how < 2; how++)
   {
      start();
      path_init_savefile_rtc(srm_path);
      put(srm_path, old, sizeof(old));
      items[0]               = card_item("card", card_path);
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      items[1]               = buffer_item("core", how ? dir_s : srm_path);
      items[1].storage       = how ? RETRO_SAVE_STORAGE_CORE_FOLDER
                                   : RETRO_SAVE_STORAGE_CORE_FILE;
      items[1].segments      = NULL;
      items[1].num_segments  = 0;
      if (how)
         items[1].include    = inc;
      register_items(items, 1);
      event_load_save_files(false);
      event_seed_recovered_save_files();
      card[0]       = 3;
      items[0].path = NULL;
      register_items(items, 2);
      event_recover_save_files(true);
      CHECK(save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "saves_off_core_left: given back beside the core-owned item");
      register_items(items, 1);
      event_recover_save_files(true);
      CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "saves_off_core_left: save RAM still retired");
      memset(legacy_ram, 9, sizeof(legacy_ram));
      event_recover_save_files(true);
      CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
            "saves_off_core_left: save RAM not recovered");
      CHECK(holds(srm_path, old, sizeof(old)),
            "saves_off_core_left: the .srm written with saves off");
      save_files();
      save_files();
      CHECK(holds(srm_path, legacy_ram, sizeof(legacy_ram)),
            "saves_off_core_left: save RAM not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && holding(BACKUPS, old, sizeof(old)) == 1,
            "saves_off_core_left: the .srm not copied once");
      legacy_ram[0] ^= 1;
      save_files();
      CHECK(copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1,
            "saves_off_core_left: copied again");
   }
}

static struct retro_save_item taken_back[1];

#ifdef HAVE_THREADS
static retro_atomic_int_t live_reader_stop =
   RETRO_ATOMIC_INT_INITIALIZER(0);

/* Cloud sync's thread: content_savefile_is_live() over and over */
static void live_reader(void *data)
{
   while (!retro_atomic_load_acquire_int(&live_reader_stop))
      content_savefile_is_live((const char*)data);
}

/* Cloud sync asks content_savefile_is_live() on its own thread while
 * the main thread registers again, which frees the set it replaced and
 * the directories kept with it, and an item that left waits to be
 * written and then is, which frees the orphan list. */
static void test_live_off_thread(void)
{
   unsigned n;
   sthread_t *t;
   save_item_t gone;
   struct save_item_file r;
   struct retro_save_item items[2];
   char mc[PATH_MAX_LENGTH], f[PATH_MAX_LENGTH];

   start();
   fill_pathname_join(mc, dir_s, "mc", sizeof(mc));
   fill_pathname_join(f, mc, "a.mcd", sizeof(f));
   memset(&items[0], 0, sizeof(items[0]));
   items[0].id            = "cards";
   items[0].path          = mc;
   items[0].storage       = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].root          = RETRO_SAVE_ROOT_ABSOLUTE;
   items[0].legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   items[1]               = buffer_item("b", b_sav);
   memset(&gone, 0, sizeof(gone));
   memset(&r, 0, sizeof(r));
   gone.path              = card2_path;
   gone.item.storage      = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   register_items(items, 1);
   retro_atomic_store_release_int(&live_reader_stop, 0);
   t = sthread_create(live_reader, f);
   CHECK(t != NULL, "live_off_thread: no thread");
   for (n = 0; t && n < 2000; n++)
   {
      register_items(items + (n & 1), 1);
      save_item_orphan_add(&gone, 0, &r, malloc(1), 1, 0,
            RETRO_SAVE_NO_LEGACY_MEMORY, false);
      save_item_orphans_free();
   }
   retro_atomic_store_release_int(&live_reader_stop, 1);
   if (t)
      sthread_join(t);
   register_items(items, 1);
   CHECK(content_savefile_is_live(f), "live_off_thread: the folder's file");
   save_item_orphan_add(&gone, 0, &r, malloc(1), 1, 0,
         RETRO_SAVE_NO_LEGACY_MEMORY, false);
   CHECK(content_savefile_is_live(card2_path),
         "live_off_thread: an orphan's file");
   save_item_orphans_free();
   CHECK(!content_savefile_is_live(card2_path),
         "live_off_thread: the orphan written");
   relaunch();
}

static unsigned take_back_at;

/* At a reader's take_back_at-th count, the item comes back and is
 * filled, which takes its orphan back */
static void take_back(void)
{
   if (--take_back_at)
   {
      retro_atomic_store_release_int(&add_armed, 1);
      return;
   }
   register_items(taken_back, 1);
   event_save_items_fill(false);
}
#endif

/* A leaving item's file is live from its registration's publish until
 * its orphan is written, also while its item takes the orphan back
 * between a reader's look at the items and at the pending files. */
static void test_live_while_leaving(void)
{
   start();
   taken_back[0] = buffer_item("a", a_sav);
   register_items(taken_back, 1);
   event_load_save_files(false);
   wram[0]                = 3;
   live_at_register       = false;
   live_at_register_path  = a_sav;
   register_items(NULL, 0);
   live_at_register_path  = NULL;
   CHECK(live_at_register, "live_while_leaving: not live at the publish");
   CHECK(     save_item_files.num_orphans == 1
         && content_savefile_is_live(a_sav),
         "live_while_leaving: the orphan's file");
#ifdef HAVE_THREADS
   take_back_at = 2;
   add_watch    = &save_items_readers;
   add_after    = take_back;
   retro_atomic_store_release_int(&add_armed, 1);
   CHECK(content_savefile_is_live(a_sav),
         "live_while_leaving: taken back between two reads");
   retro_atomic_store_release_int(&add_armed, 0);
   add_watch    = NULL;
   if (take_back_at)
   {
      register_items(taken_back, 1);
      event_save_items_fill(false);
   }
   CHECK(     !save_item_files.num_orphans
         && content_savefile_is_live(a_sav),
         "live_while_leaving: taken back");
#else
   CHECK(save_files() && !content_savefile_is_live(a_sav),
         "live_while_leaving: the orphan written");
#endif
   relaunch();
}

/* Saves off: a live item's unsynced recovery file is synced by the next
 * synced recovery, its image unchanged. */
static void test_saves_off_live_synced(void)
{
   struct save_file *f;
   struct retro_save_item items[1];

   start();
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   card[0] = 5;
   event_recover_save_files(false);
   f = save_item_files.files[0].file;
   CHECK(f && (f->rec_flags & SAVE_FILE_REC_UNSYNCED),
         "saves_off_live_synced: no unsynced recovery file");
   event_recover_save_files(true);
   CHECK(f && !(f->rec_flags & SAVE_FILE_REC_UNSYNCED),
         "saves_off_live_synced: the recovery file not synced");
   CHECK(     recovered() == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1,
         "saves_off_live_synced: the image not recovered once");
}

/* Saves off: a departed item's last image, once each, older than the
 * live image at its path. */
static void test_saves_off_departed(void)
{
   char rec[PATH_MAX_LENGTH];
   unsigned char file[16];
   unsigned char want[12];
   unsigned char live[12];
   struct retro_save_item items[1];
   unsigned pass;

   start();
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_load_save_files(false);
   card[0] = 5;
   register_items(NULL, 0);
   event_seed_recovered_save_files();
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off_dep: left before the first frame");

   start();
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   card[0] = 5;
   register_items(NULL, 0);
   CHECK(save_item_files.num_orphans == 1, "saves_off_dep: no orphan");
   event_recover_save_files(false);
   event_recover_save_files(true);
   CHECK(!(save_item_files.orphans[0].file->rec_flags
            & SAVE_FILE_REC_UNSYNCED),
         "saves_off_dep: the recovery file not synced");
   event_recover_save_files(true);
   CHECK(     recovered() == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1,
         "saves_off_dep: the last image not recovered once");

   start();
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   register_items(NULL, 0);
   event_recover_save_files(true);
   CHECK(!recovered(), "saves_off_dep: an untouched image recovered");

   /* An EXACT_SIZE item's end counts, as in its live image */
   fill_bytes(file, sizeof(file), 0x20);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      put(sav_path, file, sizeof(file));
      items[0]       = buffer_item("a", sav_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      event_seed_recovered_save_files();
      if (pass)
         wram[0] ^= 0xff;
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      event_recover_save_files(true);
      CHECK(recovered() == pass, "saves_off_dep: exact-size recovery");
      if (pass)
         CHECK(holding("cfg/recovery", want, sizeof(want)) == 0,
               "saves_off_dep: exact-size image cut short");
   }

   /* Copied, never written: a new type took the file */
   start();
   items[0]        = buffer_item("a", sav_path);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   event_seed_recovered_save_files();
   wram[0] = 1;
   memcpy(want, image(), sizeof(want));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(     save_item_files.num_orphans == 1
         && save_item_files.orphans[0].copy_only,
         "saves_off_dep: no copy-only orphan");
   wram[1] = 2;
   memcpy(live, image(), sizeof(live));
   event_recover_save_files(true);
   event_recover_save_files(true);
   event_recover_save_files(true);
   CHECK(     recovered() == 2
         && holding("cfg/recovery", want, sizeof(want)) == 1
         && holding("cfg/recovery", live, sizeof(live)) == 1,
         "saves_off_dep: the two images not recovered once each");
   CHECK(     save_backups_find_recovery(rec, sizeof(rec), sav_path,
                  INT64_MIN)
         && holds(rec, live, sizeof(live)),
         "saves_off_dep: the newest recovery file is not the live image");
}

/* Unsaved progress newer than an item's file is announced once a load,
 * with loading off too, and not once the item was written after it. */
static void test_item_recovery_announced(void)
{
   unsigned char file[12];
   char rec[PATH_MAX_LENGTH];
   int64_t mtime = 0;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x50);
   put(srm_path, file, sizeof(file));
   CHECK(     save_backups_recover(rec, sizeof(rec), srm_path, file,
               sizeof(file), false)
         && path_get_mtime(srm_path, &mtime)
         && path_set_mtime(srm_path, mtime - 60),
         "recovery_announced: no recovery file");
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_announced: not announced");
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_announced: twice in one load");
   relaunch();
   register_items(items, 1);
   event_load_save_files(true);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "recovery_announced: not announced with loading off");
   wram[0] = 9;
   CHECK(save_files(), "recovery_announced: not written");
   relaunch();
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 0,
         "recovery_announced: announced after the item was written");
}

/* An item's empty file counts as missing: told at a load, never
 * unreadable. Pass 0 is 0 bytes, as a write killed part-way leaves
 * it, and older than any recovery file; pass 1 is rzip's empty file,
 * as dated as a written one. */
static void test_item_empty_at_load(void)
{
   unsigned char file[12];
   char rec[PATH_MAX_LENGTH];
   unsigned pass;
   struct retro_save_item items[1];

   for (pass = 0; pass < 2; pass++)
   {
      int64_t mtime = 0;
      start();
      if (pass)
         CHECK(     rzipstream_write_file(srm_path, file, 0)
               && path_get_size(srm_path) > 0,
               "empty_at_load: no empty rzip file");
      else
         put(srm_path, "", 0);
      fill_bytes(file, sizeof(file), 0x60);
      CHECK(     save_backups_recover(rec, sizeof(rec), srm_path, file,
                  sizeof(file), false)
            && path_get_mtime(srm_path, &mtime)
            && path_set_mtime(rec, mtime - 60),
            "empty_at_load: no older recovery file");
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      CHECK(!event_load_save_files(false), "empty_at_load: loaded");
      CHECK(     notices(MSG_SAVE_FILE_EMPTY) == 1
            && !notices(MSG_SAVE_FILE_UNREADABLE),
            "empty_at_load: not told once that it was empty");
      CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == (unsigned)!pass
            && notice_num == 2u - pass,
            "empty_at_load: an older recovery file not announced");
      wram[0] = 7;
      CHECK(save_files() && holds(srm_path, image(), 12),
            "empty_at_load: not written");
      CHECK(     !copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0)
            && !copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0),
            "empty_at_load: copied before the write");
   }
}

/* An item blanked after a nonblank load: the file is copied (blanked)
 * before the blank image goes over it. */
static void test_blanked_item_copied(void)
{
   unsigned char file[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "blanked: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   CHECK(save_files() && holds(srm_path, image(), 12),
         "blanked: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, newest, sizeof(newest))
               == 1
         && holds(newest, file, sizeof(file)),
         "blanked: written over without its copy");
}

/* A refused rename keeps the old file whole; the image is recovered,
 * and written at the next save. */
static void test_item_write_keeps_old_on_failed_rename(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   refuse_rename(srm_path);
   CHECK(!save_files(), "failed_rename: written");
   refuse_rename(NULL);
   CHECK(     holds(srm_path, file, sizeof(file))
         && holding(BACKUPS, image(), 12) == 1 && errors() == 1,
         "failed_rename: the old file not kept, or the image lost");
   CHECK(save_files() && holds(srm_path, image(), 12),
         "failed_rename: not written after");
}

/* A file changed outside RetroArch since the load is copied
 * (changed-elsewhere) and shown once before the item goes over it. */
static void test_item_changed_elsewhere(void)
{
   unsigned char file[12], other[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x80);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0x90);
   put(srm_path, other, sizeof(other));
   wram[0] = 1;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "changed_elsewhere: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
               sizeof(newest)) == 1
         && holds(newest, other, sizeof(other))
         && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
         "changed_elsewhere: written over without its copy or notice");
}

/* The kept flushes (menu, pause, focus, suspend) write items; a failed
 * one is shown once and recovers nothing: the image stays in memory. */
static void test_item_flush_points(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0xa0);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   event_flush_kept_save_files(true, false);
   CHECK(holds(srm_path, image(), 12), "flush: the item not written");
   block_write(srm_path, true);
   wram[0] = 2;
   event_flush_kept_save_files(true, false);
   event_flush_kept_save_files(true, false);
   block_write(srm_path, false);
   CHECK(     notices(MSG_SAVE_WRITE_FAILED) == 1
         && !holding(BACKUPS, image(), 12),
         "flush: a failure shown twice, or a kept image recovered");
   event_flush_kept_save_files(true, false);
   CHECK(holds(srm_path, image(), 12), "flush: not written once it can be");
}

/* A save of the files whose write fails says the image is only in
 * memory; the next one writes it. */
static void test_explicit_write_fails_reply(void)
{
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   block_write(srm_path, true);
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held(),
         "explicit_write_fails: not said only in memory");
   block_write(srm_path, false);
   CHECK(save_files() && holds(srm_path, image(), 12),
         "explicit_write_fails: not written once it can be");
}

/* The flush before a state load writes an item after the copies its
 * file owes; the next write after the load backs up what it wrote, the
 * session's first such copy kept past retention. When it cannot be
 * written, the image the load replaces goes to a recovery file. */
static void test_state_load_backs_up_item(void)
{
   unsigned char file[12], other[16], pre[12];
   char first[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned k, writes;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   fill_bytes(file, sizeof(file), 0xb0);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   memcpy(pre, image(), sizeof(pre));
   event_flush_save_files(true, false, bsl);
   CHECK(holds(srm_path, pre, 12), "state_load_item: the flush did not write");
   CHECK(logged('I', "is backed up before its next write") == 1,
         "state_load_item: the copy owed not logged");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "state_load_item: a copy before the load");
   wram[0] = 2;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "state_load_item: the load not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, first,
               sizeof(first)) == 1
         && holds(first, pre, 12),
         "state_load_item: no copy of the pre-load save");
   memcpy(pre, image(), sizeof(pre));
   writes = saved(srm_path);
   event_flush_save_files(true, false, bsl);
   CHECK(saved(srm_path) == writes, "state_load_item: unchanged, written");
   wram[0] = 3;
   CHECK(     save_files()
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2
         && holding(BACKUPS, pre, 12) == 1,
         "state_load_item: an unchanged flush's copy not made");
   for (k = 0; k < 12; k++)
   {
      wram[1] = (unsigned char)(10 + k);
      event_flush_save_files(true, false, bsl);
      wram[1] = (unsigned char)(50 + k);
      save_files();
   }
   CHECK(     exists(first)
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 11,
         "state_load_item: the session's first copy pruned");

   start();
   path_mkdir(BLK);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   wram[0] = 4;
   memcpy(pre, image(), sizeof(pre));
   event_flush_save_files(true, false, bsl);
   block_copies(false);
   CHECK(     holds(blk_srm, other, sizeof(other))
         && holding("cfg/recovery", pre, 12) == 1,
         "state_load_item: the image a load replaces not recovered");
   /* An unsynced save that fails again lands in the held file. */
   wram[0] = 5;
   block_copies(true);
   event_save_files(true, false, false, true, NULL, NULL);
   block_copies(false);
   CHECK(holding("cfg/recovery", pre, 12) == 1,
         "state_load_item: the image a load replaces lost to a later save");
}

/* An EXACT_SIZE item shorter than its file: the file is copied (cut)
 * and that is shown once, naming the folder. */
static void test_item_cut_noticed(void)
{
   unsigned char longer[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(longer, sizeof(longer), 1);
   put(srm_path, longer, sizeof(longer));
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 0x77;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "cut_noticed: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, longer, sizeof(longer))
         && notices(MSG_SAVE_RAM_CUT_COPIED) == 1,
         "cut_noticed: cut without its copy, or not shown");
   wram[0] = 0x78;
   CHECK(save_files() && notices(MSG_SAVE_RAM_CUT_COPIED) == 1,
         "cut_noticed: shown twice");
}

/* An unsynced save of the files; with threads, then the copy jobs it
 * started are freed, holding any image whose copy failed. */
static bool save_unsynced(void)
{
   bool ok = event_save_files(true, false, false, true, NULL, NULL);
#ifdef HAVE_THREADS
   jobs_done();
#endif
   return ok;
}

/* An item whose copy fails at an unsynced save goes to its own held
 * recovery file, replaced as its image changes, as save RAM's does. */
static void test_item_held_unsynced(void)
{
   unsigned char file[12], other[16], first[12];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   wram[0] = 1;
   memcpy(first, image(), sizeof(first));
   CHECK(     !save_unsynced()
         && holds(blk_srm, other, sizeof(other)) && recovered() == 1
         && holding("cfg/recovery", first, sizeof(first)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "item_held_unsynced: not held, or not shown");
   wram[0] = 2;
   CHECK(     !save_unsynced()
         && holds(blk_srm, other, sizeof(other)) && recovered() == 1
         && holding("cfg/recovery", image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "item_held_unsynced: not replaced, or shown again");
   block_copies(false);
   CHECK(     save_files() && holds(blk_srm, image(), 12)
         && holding(BLK "/backups", other, sizeof(other)) == 1,
         "item_held_unsynced: not written once copied");
}

/* The close's write goes to that held file too: no second file or
 * notice. */
static void test_item_held_close(void)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   wram[0] = 1;
   CHECK(     !save_unsynced()
         && recovered() == 1,
         "item_held_close: not held");
   wram[0] = 2;
   CHECK(     !save_files() && holds(blk_srm, other, sizeof(other))
         && recovered() == 1
         && holding("cfg/recovery", image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "item_held_close: a second file or notice");
}

/* Two items whose copies fail in one save: a held file each, one
 * notice for both, and still two files as they change. */
static void test_items_held_one_notice(void)
{
   unsigned char file[12], other[16], cfile[6], cother[8];
   struct retro_save_item items[2];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(blk_srm, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   items[0] = buffer_item("srm", blk_srm);
   items[1] = card_item("card", blk_flash);
   register_items(items, 2);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   fill_bytes(cother, sizeof(cother), 0x70);
   put(blk_srm, other, sizeof(other));
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   wram[0] = 1;
   card[0] = 1;
   CHECK(     !save_unsynced()
         && recovered() == 2
         && holding("cfg/recovery", image(), 12) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "items_held_one_notice: not held, or not one notice");
   wram[0] = 2;
   card[0] = 2;
   CHECK(     !save_unsynced()
         && recovered() == 2
         && holding("cfg/recovery", image(), 12) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "items_held_one_notice: piled up, or shown again");
   CHECK(     holds(blk_srm, other, sizeof(other))
         && holds(blk_flash, cother, sizeof(cother)),
         "items_held_one_notice: written without its copy");
}

/* The same at the close's final write */
static void test_items_held_final_one_notice(void)
{
   unsigned char file[12], other[16], cfile[6], cother[8];
   struct retro_save_item items[2];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(blk_srm, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   items[0]       = buffer_item("srm", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
   items[1]       = card_item("card", blk_flash);
   items[1].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
   register_items(items, 2);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   fill_bytes(cother, sizeof(cother), 0x70);
   put(blk_srm, other, sizeof(other));
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   event_save_items_unloading(true, false);
   wram[0] = 1;
   card[0] = 1;
   event_save_items_final(true, false, false);
   CHECK(     recovered() == 2
         && holding("cfg/recovery", image(), 12) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && holds(blk_srm, other, sizeof(other))
         && holds(blk_flash, cother, sizeof(cother)),
         "items_held_final_one_notice: not held");
   CHECK(     notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "items_held_final_one_notice: not one notice");
   event_save_items_deinit();
}

/* A held file that cannot take a newer image: that image is only in
 * memory, so its notice shows, though another item's held file was
 * named in that save. */
static void test_item_held_unwritable(void)
{
   unsigned char file[12], other[16], cfile[6], cother[8];
   char held[PATH_MAX_LENGTH];
   struct retro_save_item items[2];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(blk_srm, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   items[0] = buffer_item("srm", blk_srm);
   items[1] = card_item("card", blk_flash);
   register_items(items, 2);
   event_load_save_files(false);
   fill_bytes(cother, sizeof(cother), 0x70);
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   card[0] = 1;
   CHECK(     !save_unsynced()
         && copies("cfg/recovery", SAVE_BACKUP_REASON_LAST, held,
               sizeof(held)) == 1
         && holds(held, card, sizeof(card))
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "item_held_unwritable: not held");
   /* A folder in its place: it cannot be written over */
   filestream_delete(held);
   path_mkdir(held);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   wram[0] = 1;
   card[0] = 2;
   CHECK(     !save_unsynced()
         && holding("cfg/recovery", image(), 12) == 1
         && holds(blk_srm, other, sizeof(other))
         && holds(blk_flash, cother, sizeof(cother))
         && notices(MSG_SAVE_WRITE_RECOVERED) == 2
         && notices(MSG_SAVE_BACKUP_FAILED) == 1,
         "item_held_unwritable: its image's notice not shown");
   path_rmdir(held);
}

#define BLK_RAM BLK "/ram.srm"

/* The file in @dir holding @data, in @s */
static bool holder(const char *dir, const void *data, size_t len, char *s)
{
   size_t i;
   bool found = false;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size && !found; i++)
      if ((found = holds(list->entries[i].name, data, len)))
         strlcpy(s, list->entries[i].name, PATH_MAX_LENGTH);
   if (list)
      dir_listing_free(list);
   return found;
}

/* A held file named once: a state load's flush of that image lands in
 * it with no second notice, for an item's file (pass 0) and for save
 * RAM's (pass 1). */
static void test_held_named_flush(void)
{
   unsigned char file[16], other[20], want[16];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(other, sizeof(other), 0xd0);
   for (pass = 0; pass < 2; pass++)
   {
      const char *path = pass ? BLK_RAM : blk_srm;
      size_t size      = pass ? 16 : 12;
      start();
      path_mkdir(BLK);
      put(path, file, size);
      if (pass)
         path_init_savefile_rtc(BLK_RAM);
      else
      {
         items[0] = buffer_item("srm", blk_srm);
         register_items(items, 1);
      }
      event_load_save_files(false);
      put(path, other, sizeof(other));
      block_copies(true);
      wram[0]       = 1;
      legacy_ram[0] = 1;
      memcpy(want, pass ? legacy_ram : image(), size);
      CHECK(     !save_unsynced()
            && holds(path, other, sizeof(other)) && recovered() == 1
            && holding("cfg/recovery", want, size) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "held_named_flush: not held, or not shown");
      event_flush_save_files(true, false, 0);
#ifdef HAVE_THREADS
      jobs_done();
#endif
      CHECK(     holds(path, other, sizeof(other)) && recovered() == 1
            && holding("cfg/recovery", want, size) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "held_named_flush: named again");
      block_copies(false);
   }
}

/* Save RAM's and an item's copies failing in one save: a held file
 * each, one notice for both. Then save RAM's held file cannot take its
 * newer image, only in memory: that shows, the other is not named
 * again. */
static void test_ram_item_held_one_notice(void)
{
   unsigned char file[16], other[20], cfile[6], cother[8];
   char held[PATH_MAX_LENGTH], inner[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(BLK_RAM, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   path_init_savefile_rtc(BLK_RAM);
   items[0] = card_item("card", blk_flash);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   fill_bytes(cother, sizeof(cother), 0x70);
   put(BLK_RAM, other, sizeof(other));
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   legacy_ram[0] = 1;
   card[0]       = 1;
   CHECK(     !save_unsynced()
         && recovered() == 2
         && holding("cfg/recovery", legacy_ram, 16) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "ram_item_held_one_notice: not held, or not one notice");
   if (!holder("cfg/recovery", legacy_ram, 16, held))
      return;
   /* A folder in its place, not empty: no rename can take it */
   filestream_delete(held);
   path_mkdir(held);
   fill_pathname_join(inner, held, "x", sizeof(inner));
   put(inner, "x", 1);
   legacy_ram[0] = 2;
   card[0]       = 2;
   CHECK(     !save_unsynced()
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && holds(BLK_RAM, other, sizeof(other))
         && holds(blk_flash, cother, sizeof(cother))
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && notices(MSG_SAVE_BACKUP_FAILED) == 1,
         "ram_item_held_one_notice: its image's notice not shown, or named again");
   filestream_delete(inner);
   path_rmdir(held);

   /* The same in a flush */
   start();
   path_mkdir(BLK);
   put(BLK_RAM, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   path_init_savefile_rtc(BLK_RAM);
   register_items(items, 1);
   event_load_save_files(false);
   put(BLK_RAM, other, sizeof(other));
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   legacy_ram[0] = 3;
   card[0]       = 3;
   event_flush_save_files(true, false, 0);
   CHECK(     recovered() == 2
         && holding("cfg/recovery", legacy_ram, 16) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "ram_item_held_one_notice: a flush's not held, or not one notice");
}

/* An item whose copy fails at an explicit save tells its caller the
 * image is held; the next save, which writes, does not. */
static void test_item_held_said(void)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   wram[0] = 1;
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held() && !event_save_files_in_memory()
         && holding("cfg/recovery", image(), 12) == 1,
         "item_held_said: not said held");
   block_copies(false);
   wram[0] = 2;
   CHECK(     save_files() && holds(blk_srm, image(), 12)
         && !event_save_files_held() && !event_save_files_in_memory(),
         "item_held_said: written and said held");
}

/* With nowhere to hold it, an item whose copy fails at an explicit
 * save tells its caller the image is only in memory. */
static void test_item_memory_said(void)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL, "as_core");
   wram[0] = 1;
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held()
         && holds(blk_srm, other, sizeof(other)) && !recovered(),
         "item_memory_said: not said only in memory");
   save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
   block_copies(false);
   wram[0] = 2;
   CHECK(     save_files() && holds(blk_srm, image(), 12)
         && !event_save_files_held() && !event_save_files_in_memory(),
         "item_memory_said: written and said only in memory");
}

/* One explicit save that keeps save RAM's image only in memory (a
 * shorter image would cut its held one) and holds an item's tells its
 * caller both. */
static void test_ram_memory_item_held_said(void)
{
   unsigned char file[16], other[20], cfile[6], cother[8];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(BLK_RAM, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   path_init_savefile_rtc(BLK_RAM);
   items[0] = card_item("card", blk_flash);
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(BLK_RAM, other, sizeof(other));
   block_copies(true);
   legacy_ram[0] = 1;
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held() && !event_save_files_in_memory()
         && holding("cfg/recovery", legacy_ram, 16) == 1,
         "ram_memory_item_held_said: save RAM not held");
   fill_bytes(cother, sizeof(cother), 0x70);
   put(blk_flash, cother, sizeof(cother));
   legacy_size   = 8;
   legacy_ram[0] = 2;
   card[0]       = 1;
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_held() && event_save_files_in_memory()
         && holds(BLK_RAM, other, sizeof(other))
         && holds(blk_flash, cother, sizeof(cother))
         && holding("cfg/recovery", card, sizeof(card)) == 1,
         "ram_memory_item_held_said: not said held and only in memory");
   block_copies(false);
}

/* Two saves of one file name and equal bytes whose writes or copies
 * keep failing: each keeps one recovery file of its own. Routes: copies
 * fail at synced saves (0) or state-load flushes (1), writes fail (2),
 * two .srm slots of one name (3). */
static void test_same_name_bounded(void)
{
   enum { IMAGE = 16, ROUNDS = 6 };
   static char one[PATH_MAX_LENGTH];
   static char two[PATH_MAX_LENGTH];
   static unsigned char a[IMAGE], b[IMAGE];
   static struct retro_save_segment sa, sb;
   unsigned route;
   for (route = 0; route < 4; route++)
   {
      char msg[96];
      char counts[48];
      unsigned r;
      unsigned most = 0;
      unsigned char old[IMAGE], x[IMAGE], other[IMAGE + 4];
      struct retro_save_item items[2];
      start();
      path_mkdir(BLK);
      path_mkdir(BLK "/one");
      path_mkdir(BLK "/two");
      fill_pathname_join(one, dir_s,
            route == 3 ? "blk/one/card.srm" : "blk/one/card.sav", sizeof(one));
      fill_pathname_join(two, dir_s,
            route == 3 ? "blk/two/card.srm" : "blk/two/card.sav", sizeof(two));
      memset(old, 0x0f, sizeof(old));
      memset(x, 0x58, sizeof(x));
      memset(other, 0xee, sizeof(other));
      put(BLK "/one/backups", "x", 1);
      put(BLK "/two/backups", "x", 1);
      if (route == 3)
      {
         union string_list_elem_attr attr;
         attr.i = RETRO_MEMORY_SAVE_RAM;
         string_list_append(task_save_files, one, attr);
         attr.i = SUB_MEMORY;
         string_list_append(task_save_files, two, attr);
         legacy_size = IMAGE;
         event_load_save_files(false);
         memcpy(legacy_ram, x, IMAGE);
      }
      else
      {
         put(one, old, sizeof(old));
         put(two, old, sizeof(old));
         sa.data  = a;
         sa.size  = IMAGE;
         sb.data  = b;
         sb.size  = IMAGE;
         items[0]              = buffer_item("a", one);
         items[0].segments     = &sa;
         items[0].num_segments = 1;
         items[1]              = buffer_item("b", two);
         items[1].segments     = &sb;
         items[1].num_segments = 1;
         register_items(items, 2);
         event_load_save_files(false);
         memcpy(a, x, IMAGE);
         memcpy(b, x, IMAGE);
      }
      if (route >= 2)
      {
         block_write(one, true);
         block_write(two, true);
      }
      else
      {
         put(one, other, sizeof(other));
         put(two, other, sizeof(other));
      }
      counts[0] = '\0';
      for (r = 0; r < ROUNDS; r++)
      {
         char n[8];
         if (route == 1)
            event_flush_save_files(true, false,
                  1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         else
            event_save_files(true, false, route != 2, true, NULL, NULL);
         if (recovered() > most)
            most = recovered();
         snprintf(n, sizeof(n), " %u", recovered());
         strlcat(counts, n, sizeof(counts));
      }
      snprintf(msg, sizeof(msg), "same_name_bounded %u: files%s", route,
            counts);
      CHECK(most <= 2, msg);
      snprintf(msg, sizeof(msg), "same_name_bounded %u: the image lost",
            route);
      CHECK(holding("cfg/recovery", x, IMAGE) >= 1, msg);
      if (route != 3)
      {
         event_save_items_unloading(true, false);
         event_save_items_final(true, false, false);
         event_save_items_deinit();
      }
      if (route >= 2)
      {
         block_write(one, false);
         block_write(two, false);
      }
   }
}

#if defined(SAVE_BACKUPS_PATH_MAX)
#define TEST_PATH_MAX SAVE_BACKUPS_PATH_MAX
#elif defined(_WIN32) && !defined(_XBOX)
#define TEST_PATH_MAX 259
#endif

/* A config folder in which a recovery file of a ".sav" with core
 * "as_core" keeps @keep bytes of its game under the path limit; false
 * where there is none. */
static bool deep_cfg(char *s, size_t len, size_t keep)
{
#ifdef TEST_PATH_MAX
   size_t have;
   /* What save_backups_game_room() holds besides the folder, then
    * "/recovery" and the slash after it */
   size_t want = TEST_PATH_MAX - 77 - keep - 10;
   path_mkdir("cfg");
   strlcpy(s, "cfg", len);
   if (!path_resolve_realpath(s, len, false))
      return false;
   have = strlen(s);
   if (have + 2 > want || want >= len)
      return false;
   s[have++] = '/';
   while (have < want)
      s[have++] = 'd';
   s[have] = '\0';
   return path_mkdir(s);
#else
   (void)s;
   (void)len;
   (void)keep;
   return false;
#endif
}

/* Two saves whose names differ only past what their recovery files keep
 * of them: each image stays in a file the other never replaces. A deep
 * recovery folder under the path limit cuts them, elsewhere a long core
 * name. Rows: the folder and core known at the registration (0), only
 * after it (1). */
static void test_same_name_cut(void)
{
   enum { IMAGE = 16 };
   static char one[PATH_MAX_LENGTH];
   static char two[PATH_MAX_LENGTH];
   static char cfg[PATH_MAX_LENGTH];
   static char rec[PATH_MAX_LENGTH];
   static char core[101];
   static unsigned char a[IMAGE], b[IMAGE];
   static struct retro_save_segment sa, sb;
   unsigned row;
   for (row = 0; row < 2; row++)
   {
      char name[64];
      char msg[96];
      unsigned char old[IMAGE], x[IMAGE], y[IMAGE], other[IMAGE + 4];
      struct retro_save_item items[2];
      start();
      strlcpy(core, "as_core", sizeof(core));
      if (!deep_cfg(cfg, sizeof(cfg), 30))
      {
         strlcpy(cfg, "cfg", sizeof(cfg));
         memset(core, 'c', 100);
         core[100] = '\0';
      }
      fill_pathname_join(rec, cfg, "recovery", sizeof(rec));
      clear_dir(rec);
      path_mkdir(BLK);
      path_mkdir(BLK "/one");
      path_mkdir(BLK "/two");
      memset(name, 'n', 50);
      strlcpy(name + 50, "1.sav", sizeof(name) - 50);
      fill_pathname_join(one, dir_s, "blk/one", sizeof(one));
      fill_pathname_join(one, one, name, sizeof(one));
      name[50] = '2';
      fill_pathname_join(two, dir_s, "blk/two", sizeof(two));
      fill_pathname_join(two, two, name, sizeof(two));
      memset(old, 0x0f, sizeof(old));
      memset(x, 0x58, sizeof(x));
      memset(y, 0x59, sizeof(y));
      memset(other, 0xee, sizeof(other));
      put(one, old, sizeof(old));
      put(two, old, sizeof(old));
      put(BLK "/one/backups", "x", 1);
      put(BLK "/two/backups", "x", 1);
      if (!row)
         save_backups_set_roots(NULL, NULL, NULL, NULL, cfg, NULL, core);
      sa.data  = a;
      sa.size  = IMAGE;
      sb.data  = b;
      sb.size  = IMAGE;
      items[1]              = buffer_item("a", one);
      items[1].segments     = &sa;
      items[1].num_segments = 1;
      items[0]              = buffer_item("b", two);
      items[0].segments     = &sb;
      items[0].num_segments = 1;
      register_items(items, 2);
      if (row)
         save_backups_set_roots(NULL, NULL, NULL, NULL, cfg, NULL, core);
      event_load_save_files(false);
      put(one, other, sizeof(other));
      memcpy(a, x, IMAGE);
      event_save_files(true, false, false, true, NULL, NULL);
      put(two, other, sizeof(other));
      memcpy(b, x, IMAGE);
      event_save_files(true, false, false, true, NULL, NULL);
      memcpy(a, y, IMAGE);
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      event_save_items_deinit();
      snprintf(msg, sizeof(msg), "same_name_cut %u: the second save's image "
            "lost", row);
      CHECK(holding(rec, x, IMAGE) >= 1, msg);
      snprintf(msg, sizeof(msg), "same_name_cut %u: the last image lost",
            row);
      CHECK(holding(rec, y, IMAGE) >= 1, msg);
   }
   save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL, "as_core");
}

#ifdef HAVE_THREADS
/* Entries to and returns from a worker's wait; wait_ec is notified at
 * each entry. */
static retro_atomic_int_t wait_entries = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t wait_leaves  = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_eventcount_t wait_ec;

void test_commit_wait(retro_eventcount_t *ec, int key)
{
   retro_atomic_fetch_add_int(&wait_entries, 1);
   retro_eventcount_notify(&wait_ec);
   retro_eventcount_commit_wait(ec, key);
   retro_atomic_fetch_add_int(&wait_leaves, 1);
}

/* The settle lanes' clock, moved by the lane only while its workers
 * wait for a check; each rest ends at once. Set while no worker runs. */
static bool fake_clock;
static int64_t fake_now;
/* The last rest a worker asked for there, in usec */
static retro_atomic_int_t fake_rest = RETRO_ATOMIC_INT_INITIALIZER(0);

bool test_commit_wait_timeout(retro_eventcount_t *ec, int key,
      int64_t timeout_us)
{
   if (!fake_clock)
      return retro_eventcount_commit_wait_timeout(ec, key, timeout_us);
   retro_atomic_store_release_int(&fake_rest, (int)timeout_us);
   retro_eventcount_cancel_wait(ec);
   return false;
}

int64_t test_time_usec(void)
{
   return fake_clock ? fake_now : cpu_features_get_time_usec();
}

/* Where a stalled run's worker is */
static void tell_worker(autosave_t *h)
{
   fprintf(stderr, "   worker %s; asked %d, flush %#x %#x, "
         "committing %d, main_gen %d, quit %d, exited %d\n",
         retro_atomic_load_acquire_int(&wait_entries)
         != retro_atomic_load_acquire_int(&wait_leaves)
         ? "in a wait" : "in no wait",
         retro_atomic_load_acquire_int(&h->snapshot_requested),
         (unsigned)retro_atomic_load_acquire_int(&h->flush[0]),
         (unsigned)retro_atomic_load_acquire_int(&h->flush[1]),
         retro_atomic_load_acquire_int(&h->committing),
         retro_atomic_load_acquire_int(&h->main_gen),
         retro_atomic_load_acquire_int(&h->quit),
         retro_atomic_load_acquire_int(&h->exited));
}

/* The worker asks before it waits, so its wait's entry wakes this
 * however busy the machine is. The bound only ends a stalled run: a
 * minute with no worker wait at all. */
static void wait_requested(autosave_t *h)
{
   unsigned idle = 0;
   while (!retro_atomic_load_acquire_int(&h->snapshot_requested))
   {
      int key = retro_eventcount_prepare_wait(&wait_ec);
      if (retro_atomic_load_acquire_int(&h->snapshot_requested))
      {
         retro_eventcount_cancel_wait(&wait_ec);
         return;
      }
      if (retro_eventcount_commit_wait_timeout(&wait_ec, key, 1000000))
         idle = 0;
      else if (++idle >= 60)
      {
         CHECK(0, "snapshot request timed out");
         tell_worker(h);
         return;
      }
   }
}

/* One check: the worker copies, writes if it differs, and asks again. */
static void capture(autosave_t *h)
{
   autosave_lock();
   autosave_unlock();
   wait_requested(h);
}

/* Autosave on, item 0's worker waiting for its first copy; no rest
 * between rounds. NULL, failed, when it has none. */
static autosave_t *start_autosave(bool compress)
{
   autosave_t *h;
   CHECK(autosave_init(compress, 1), "autosave_init");
   if (!(h = save_item_files.files ? save_item_files.files[0].autosave
                                   : NULL))
   {
      CHECK(0, "no item worker");
      return NULL;
   }
   /* Read at the rest, after the first copy's publish */
   wait_requested(h);
   h->interval = 0;
   return h;
}

/* @n frames in which the core ran, at @fps */
static void core_frames(unsigned n, double fps)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      event_save_items_fill(false);
      ran(fps);
      autosave_check();
   }
}

static bool wait_holds(const char *path, const void *data, size_t len)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (holds(path, data, len))
         return true;
      retro_sleep(1);
   }
   return false;
}

/* @n of the worker's renames onto its file have landed. Polls no fopen
 * of it, which can refuse such a rename on Windows. */
static bool wait_puts(int n)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&worker_puts) >= n)
         return true;
      retro_sleep(1);
   }
   return false;
}

/* worker_rename() named @h's temporary: worker_puts counts no other */
static bool worker_named(const autosave_t *h)
{
   return string_is_equal(worker_temp, h->tmp_path);
}

static void wait_rename_held(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&worker_rename_held))
         return;
      retro_sleep(1);
   }
   CHECK(0, "the worker's rename not reached");
}

/* Past its held rename, with no flush left to write, and asking */
static void wait_worker_done(autosave_t *h)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (     !retro_atomic_load_acquire_int(&worker_rename_held)
            && !autosave_flush_waiting(h))
         break;
      retro_sleep(1);
   }
   CHECK(i < 5000, "the worker did not finish");
   wait_requested(h);
}

/* The checks of the frame loop until every retired writer has ended */
static void retired_gone(void)
{
   unsigned i;
   for (i = 0; autosave_state.num_retired && i < 5000; i++)
   {
      autosave_check();
      retro_sleep(1);
   }
   CHECK(!autosave_state.num_retired, "a retired writer did not end");
}

/* The worker writes a changed item whole through its own temporary:
 * compressed unless the item keeps the file raw; an
 * untouched or unchanged one is not written. */
static void test_autosave_item(void)
{
   char tmp[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   strlcpy(tmp, srm_path, sizeof(tmp));
   strlcat(tmp, AUTOSAVE_TMP_SUFFIX, sizeof(tmp));
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      start();
      items[0] = buffer_item("srm", srm_path);
      if (pass)
         items[0].flags = RETRO_SAVE_FLAG_RAW_ONLY;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(true)))
         return;
      capture(h);
      CHECK(!exists(srm_path), "autosave_item: an untouched item written");
      wram[1] = 5;
      iram[0] = 6;
      capture(h);
      CHECK(     reads_as(srm_path, image(), 12)
            && is_rzip(srm_path) == (pass == 0),
            "autosave_item: not written, or encoded against its flags");
      CHECK(!exists(tmp) && !saved(srm_path),
            "autosave_item: a temporary left, or the main thread wrote");
      filestream_delete(srm_path);
      capture(h);
      CHECK(!exists(srm_path), "autosave_item: an unchanged image written");
      autosave_deinit();
   }
}

/* An item whose copy fails at its worker's check goes to its own held
 * recovery file, replaced as the image changes and named once;
 * an EXACT_SIZE item's (pass 1) with the end it writes while its cut
 * is not copied. */
static void test_item_held_worker(void)
{
   unsigned char file[16], other[20], want[16];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(other, sizeof(other), 0xd0);
   for (pass = 0; pass < 2; pass++)
   {
      size_t size = pass ? 16 : 12;

      start();
      path_mkdir(BLK);
      put(blk_srm, file, size);
      items[0] = buffer_item("srm", blk_srm);
      if (pass)
         items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      put(blk_srm, other, sizeof(other));
      block_copies(true);
      wram[0] = 1;
      memcpy(want, image(), 12);
      memcpy(want + 12, file + 12, 4);
      capture(h);
      capture(h);
      CHECK(     holds(blk_srm, other, sizeof(other)) && recovered() == 1
            && holding("cfg/recovery", want, size) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "item_held_worker: not held, or not shown");
      wram[0] = 2;
      memcpy(want, image(), 12);
      capture(h);
      capture(h);
      CHECK(     holds(blk_srm, other, sizeof(other)) && recovered() == 1
            && holding("cfg/recovery", want, size) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "item_held_worker: not replaced, or shown again");
      block_copies(false);
      capture(h);
      capture(h);
      CHECK(holds(blk_srm, image(), 12),
            "item_held_worker: not written once copied");
      autosave_deinit();
   }
}

/* A held file named by a check: a later check's newer image and the
 * close's land in it with no second notice, for an item's file (pass
 * 0) and save RAM's (pass 1). */
static void test_held_named_close(void)
{
   unsigned char file[16], other[20];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(other, sizeof(other), 0xd0);
   for (pass = 0; pass < 2; pass++)
   {
      const char *path    = pass ? BLK_RAM : blk_srm;
      size_t size         = pass ? 16 : 12;
      unsigned char *mem  = pass ? legacy_ram : wram;
      start();
      path_mkdir(BLK);
      put(path, file, size);
      if (pass)
         path_init_savefile_rtc(BLK_RAM);
      else
      {
         items[0] = buffer_item("srm", blk_srm);
         register_items(items, 1);
      }
      event_load_save_files(false);
      if (pass)
      {
         CHECK(autosave_init(false, 1), "held_named_close: autosave_init");
         if (!(h = autosave_state.list[0]))
         {
            CHECK(0, "held_named_close: no save RAM worker");
            autosave_deinit();
            return;
         }
         wait_requested(h);
         h->interval = 0;
      }
      else if (!(h = start_autosave(false)))
         return;
      put(path, other, sizeof(other));
      block_copies(true);
      mem[0] = 1;
      capture(h);
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      capture(h);
      CHECK(     recovered() == 1
            && holding("cfg/recovery", pass ? legacy_ram : image(), size)
               == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "held_named_close: not held, or not shown");
      mem[0] = 2;
      capture(h);
      capture(h);
      CHECK(     recovered() == 1
            && holding("cfg/recovery", pass ? legacy_ram : image(), size)
               == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "held_named_close: named again at a check");
      mem[0] = 3;
      autosave_deinit();
      CHECK(     !save_files() && holds(path, other, sizeof(other))
            && recovered() == 1
            && holding("cfg/recovery", pass ? legacy_ram : image(), size)
               == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVES_WRITE_RECOVERED)
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "held_named_close: named again at the close");
      block_copies(false);
   }
}

/* Two items' workers whose copies fail at different checks: a notice
 * each, each naming a new file. */
static void test_items_held_two_checks(void)
{
   unsigned char file[12], other[16], cfile[6], cother[8];
   struct retro_save_item items[2];
   autosave_t *h0, *h1;

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(blk_srm, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   items[0] = buffer_item("srm", blk_srm);
   items[1] = card_item("card", blk_flash);
   register_items(items, 2);
   event_load_save_files(false);
   if (!(h0 = start_autosave(false)))
      return;
   if (!(h1 = save_item_files.files[1].autosave))
   {
      CHECK(0, "items_held_two_checks: no second worker");
      autosave_deinit();
      return;
   }
   wait_requested(h1);
   h1->interval = 0;
   fill_bytes(other, sizeof(other), 0xd0);
   fill_bytes(cother, sizeof(cother), 0x70);
   put(blk_srm, other, sizeof(other));
   put(blk_flash, cother, sizeof(cother));
   block_copies(true);
   wram[0] = 1;
   capture(h0);
   capture(h0);
   CHECK(     recovered() == 1
         && holding("cfg/recovery", image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "items_held_two_checks: the first not shown");
   /* At rest, so its next check takes the change */
   wait_requested(h1);
   card[0] = 1;
   capture(h1);
   capture(h1);
   CHECK(     recovered() == 2
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 2
         && !notices(MSG_SAVES_WRITE_RECOVERED),
         "items_held_two_checks: the second not shown");
   autosave_deinit();
   block_copies(false);
}

/* With get_generation, an unchanged generation is an unchanged item:
 * no copy, unless the last one failed or waits to settle. */
static void test_generation(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_generation = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   CHECK(!exists(srm_path), "generation: copied with it unchanged");

   worker_rename(srm_path, 1);
   generation++;
   capture(h);
   CHECK(!exists(srm_path), "generation: a refused rename");
   worker_rename(NULL, 0);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "generation: a failed write lost");

   wram[0] = 2;
   generation++;
   capture(h);
   CHECK(holds(srm_path, image(), 12), "generation: not written");
   /* A change right after a change waits to settle. */
   wram[0] = 3;
   generation++;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "generation: a settling copy lost");
   filestream_delete(srm_path);
   capture(h);
   CHECK(!exists(srm_path), "generation: written again unchanged");
   autosave_deinit();
}

/* A generation that stood still while the bytes changed is caught at
 * a save of the files, logged once and not trusted again. */
static void test_generation_stuck(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_generation = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   CHECK(!exists(srm_path), "stuck: copied with it unchanged");
   CHECK(save_files() && holds(srm_path, image(), 12), "stuck: not saved");
   CHECK(logged('W', "save item 0 \"srm\": get_generation = 0: it did not "
            "change while the bytes did. See libretro.h, "
            "retro_save_get_generation_t. Autosave now copies the item "
            "every interval.") == 1, "stuck: not logged once");
   wram[0] = 2;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "stuck: the generation still trusted");
   CHECK(save_files() && logged('W', "did not change while") == 1,
         "stuck: logged again");
   autosave_deinit();

   start();
   use_generation = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   capture(h);
   CHECK(save_files() && !logged('W', "did not change while"),
         "stuck: an unchanged item caught");
   autosave_deinit();
}

/* An item registered at another size, nothing written by the game: its
 * generation stands still and is not blamed for it. */
static void test_generation_resized(void)
{
   static unsigned char grown[32];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_generation = true;
   items[0] = card_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   capture(h);
   card_seg.data = grown;
   card_seg.size = sizeof(grown);
   register_items(items, 1);
   event_save_items_fill(false);
   capture(h);
   CHECK(save_files() && !logged('W', "did not change while"),
         "generation_resized: the core blamed for a new size");
   grown[0] = 1;
   generation++;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, grown, sizeof(grown)),
         "generation_resized: the generation no longer followed");
   autosave_deinit();
}

/* A generation that stood still while the bytes went back to what the
 * item held at load is caught at a save that finds it untouched. */
static void test_generation_stuck_untouched(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_generation = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   generation++;
   capture(h);
   CHECK(!exists(srm_path), "stuck_untouched: written");
   wram[0] = 0;
   CHECK(save_files() && !exists(srm_path), "stuck_untouched: saved");
   worker_rename(NULL, 0);
   CHECK(logged('W', "did not change while") == 1,
         "stuck_untouched: not caught");
   autosave_deinit();
}

/* A blob over its max_size, or whose blob_save() fails, is logged once
 * and not saved, with no notice; a short blob_save() leaves zeros. */
static void test_blob_autosave_unsaved(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0]          = blob_item("flash", flash_path);
   items[0].max_size = 8;
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   memcpy(blob_state, "toolong!!", 9);
   blob_len = 9;
   capture(h);
   capture(h);
   CHECK(logged('W', "\"flash\": blob_size = 9: over its max_size 8. See "
            "libretro.h, retro_save_item::max_size.") == 1,
         "blob_unsaved: over max_size not logged once");
   CHECK(!exists(flash_path) && !notice_num, "blob_unsaved: saved or shown");
   autosave_deinit();

   start();
   items[0].max_size = 0;
   memcpy(blob_state, "abcdef", 6);
   blob_len = 6;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   blob_fail_save = true;
   blob_state[0]  = 'z';
   capture(h);
   capture(h);
   CHECK(logged('W', "\"flash\": blob_save = false for 6 bytes.") == 1,
         "blob_unsaved: a failed blob_save not logged once");
   CHECK(!exists(flash_path) && !notice_num, "blob_unsaved: saved or shown");
   blob_fail_save = false;
   capture(h);
   CHECK(holds(flash_path, "zbcdef", 6), "blob_unsaved: not saved after");
   blob_short    = 2;
   blob_state[0] = 'y';
   capture(h);
   capture(h);
   CHECK(holds(flash_path, "yb\0\0\0\0", 6),
         "blob_unsaved: a short blob_save kept an older image");
   autosave_deinit();
}

/* can_snapshot() false: the copy waits, asked again each check, and is
 * made at the first true; the file never holds what it refused. Asked
 * only once the generation moved. Pass 1: a blob, never saved while
 * refused. */
static void test_snapshot_wait(void)
{
   struct retro_save_item items[1];
   unsigned char done[12];
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      const char *path = pass ? flash_path : srm_path;
      size_t len       = pass ? 6 : 12;
      unsigned saves;
      start();
      use_generation   = true;
      use_can_snapshot = true;
      if (pass)
      {
         items[0] = blob_item("flash", path);
         put(path, "abcdef", 6);
      }
      else
         items[0] = buffer_item("srm", path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      capture(h);
      CHECK(!snapshot_calls, "wait: asked with the generation unchanged");
      wram[0]       = 1;
      blob_state[0] = 'b';
      generation++;
      capture(h);
      memcpy(done, pass ? blob_state : image(), len);
      CHECK(snapshot_calls == 1 && holds(path, done, len),
            "wait: a finished save not written");

      snapshot_ready = false;
      saves          = blob_saves;
      wram[0]        = 2;
      blob_state[0]  = 'c';
      generation++;
      autosave_check();
      CHECK(     snapshot_calls == 2
            && retro_atomic_load_acquire_int(&h->snapshot_requested),
            "wait: copied mid-save");
      wram[1]       = 3;
      blob_state[1] = 'd';
      generation++;
      event_save_items_fill(false);
      autosave_check();
      CHECK(snapshot_calls == 3 && blob_saves == saves,
            "wait: not asked again, or saved while refused");
      CHECK(holds(path, done, len), "wait: the file is not the finished save");

      /* Copied at the first true, written once it settles */
      snapshot_ready = true;
      event_save_items_fill(false);
      capture(h);
      capture(h);
      CHECK(     snapshot_calls == 5
            && holds(path, pass ? blob_state : image(), len),
            "wait: not copied at the first true");
      CHECK(!errors() && !logged('W', "still saving"), "wait: logged");
      autosave_deinit();
   }
}

/* can_snapshot() false for good: copied anyway once 10 s of frames
 * the core ran have passed at its rate, logged once. Frames it did not
 * run do not count; a later interval waits afresh. */
static void test_snapshot_cap(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned i;
   const char *told = "while the game was still saving it";
   start();
   use_can_snapshot = true;
   snapshot_ready   = false;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   autosave_check();
   for (i = 0; i < 2 * 300; i++)
      autosave_check();
   /* Held by netplay: the frame starts, retro_run() does not. */
   for (i = 0; i < 2 * 300; i++)
   {
      event_save_items_fill(false);
      autosave_check();
   }
   core_frames(299, 30.0);
   CHECK(     !exists(srm_path)
         && retro_atomic_load_acquire_int(&h->snapshot_requested),
         "cap: copied before 10 s of frames");
   event_save_items_fill(false);
   ran(30.0);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "cap: not copied at the cap");
   CHECK(logged('W', told) == 1 && !errors(), "cap: not logged once");

   snapshot_ready = true;
   wram[0]        = 2;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "cap: a true answer waited");

   snapshot_ready = false;
   wram[0]        = 3;
   autosave_check();
   core_frames(1199, 120.0);
   CHECK(!holds(srm_path, image(), 12), "cap: copied early at 120 fps");
   event_save_items_fill(false);
   ran(120.0);
   capture(h);
   CHECK(holds(srm_path, image(), 12) && logged('W', told) == 1,
         "cap: not copied at 120 fps, or logged again");
   autosave_deinit();

   /* A true answer whose fill fails ends the refusal. */
   start();
   use_can_snapshot = true;
   snapshot_ready   = false;
   items[0] = blob_item("flash", flash_path);
   put(flash_path, "abcdef", 6);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   blob_state[0] = 'b';
   autosave_check();
   core_frames(299, 30.0);
   snapshot_ready = true;
   blob_len       = 0;
   core_frames(1, 30.0);
   snapshot_ready = false;
   blob_len       = 6;
   core_frames(1, 30.0);
   CHECK(     retro_atomic_load_acquire_int(&h->snapshot_requested)
         && holds(flash_path, "abcdef", 6) && !logged('W', told),
         "cap: a failed fill did not end the refusal");
   autosave_deinit();
}

/* Settle lanes: item 0, on disk, autosaved every @interval s on the
 * lane's clock at 60 fps; SETTLE_BIG is one segment over 1 MiB. */
#define SETTLE_GEN 1
#define SETTLE_CAN 2
#define SETTLE_BIG 4
static unsigned char settle_big[(1 << 20) + 8];

static autosave_t *settle_start(unsigned flags, unsigned interval)
{
   struct retro_save_item items[1];
   start();
   fake_clock       = true;
   fake_now         = 1000000000;
   use_generation   = (flags & SETTLE_GEN) != 0;
   use_can_snapshot = (flags & SETTLE_CAN) != 0;
   snapshot_ready   = true;
   video_st.av_info.timing.fps = 60.0;
   items[0] = buffer_item("srm", srm_path);
   if (flags & SETTLE_BIG)
   {
      memset(settle_big, 0, sizeof(settle_big));
      segs[0].data           = settle_big;
      segs[0].size           = sizeof(settle_big);
      items[0].num_segments = 1;
      put(srm_path, settle_big, sizeof(settle_big));
   }
   else
      put(srm_path, image(), 12);
   register_items(items, 1);
   event_load_save_files(false);
   worker_rename(srm_path, 0);
   retro_atomic_store_release_int(&renames_counted, 1);
   CHECK(autosave_init(false, interval), "settle: autosave_init");
   if (!save_item_files.files || !save_item_files.files[0].autosave)
   {
      CHECK(0, "settle: no item worker");
      fake_clock = false;
      return NULL;
   }
   wait_requested(save_item_files.files[0].autosave);
   return save_item_files.files[0].autosave;
}

/* The worker's writes */
static int writes(void)
{
   return retro_atomic_load_acquire_int(&worker_renames);
}

static void settle_end(void)
{
   autosave_deinit();
   worker_rename(NULL, 0);
   retro_atomic_store_release_int(&renames_counted, 0);
   fake_clock = false;
}

/* The file holds item 0's memory */
static bool settle_holds(bool big)
{
   static unsigned char buf[sizeof(settle_big) + 1];
   size_t got;
   FILE *f;
   if (!big)
      return holds(srm_path, image(), 12);
   if (!(f = fopen(srm_path, "rb")))
      return false;
   got = fread(buf, 1, sizeof(buf), f);
   fclose(f);
   return     got == sizeof(settle_big)
          && !memcmp(buf, settle_big, sizeof(settle_big));
}

/* A change, as the core writes it */
static void settle_change(unsigned char v)
{
   wram[0]       = v;
   settle_big[0] = v;
   generation++;
}

/* A burst of changes, then quiet: one write, of the last image, at
 * the first quiet check once 2 s of frames ran. With a generation the
 * item is not copied to see it change, so one over 1 MiB settles too;
 * without, it is copied each check and compared. */
static void test_settle_burst(void)
{
   static const unsigned flags[3] = { SETTLE_GEN, 0,
      SETTLE_GEN | SETTLE_BIG };
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      bool big = (flags[pass] & SETTLE_BIG) != 0;
      autosave_t *h;
      unsigned i;
      int w;
      if (!(h = settle_start(flags[pass], 1)))
         return;
      w = writes();
      for (i = 1; i <= 3; i++)
      {
         settle_change((unsigned char)i);
         runloop_st.core_frames += 30;
         capture(h);
      }
      CHECK(writes() == w, "settle_burst: written mid-burst");
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      capture(h);
      CHECK(writes() == w + 1 && settle_holds(big),
            "settle_burst: not one write of the last image");
      capture(h);
      capture(h);
      CHECK(writes() == w + 1, "settle_burst: written again");
      settle_end();
   }
}

/* A change between a quiet check and the copy it asked for: no write
 * until the next quiet check. */
static void test_settle_changed_asked(void)
{
   autosave_t *h;
   int w;
   if (!(h = settle_start(SETTLE_GEN, 1)))
      return;
   w = writes();
   settle_change(1);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   settle_change(2);
   capture(h);
   CHECK(writes() == w, "settle_changed_asked: copied after the change");
   capture(h);
   capture(h);
   CHECK(writes() == w + 1 && holds(srm_path, image(), 12),
         "settle_changed_asked: not written at the next quiet check");
   settle_end();
}

/* The rest after a check's asked copy: 2 s, over 1 MiB too */
static void test_settle_asked_rest(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      bool big = pass != 0;
      autosave_t *h;
      int w;
      if (!(h = settle_start(SETTLE_GEN | (big ? SETTLE_BIG : 0), 10)))
         return;
      w = writes();
      settle_change(1);
      capture(h);
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      retro_atomic_store_release_int(&fake_rest, 0);
      capture(h);
      CHECK(writes() == w + 1 && settle_holds(big),
            "settle_asked_rest: not written");
      CHECK(     retro_atomic_load_acquire_int(&fake_rest)
              == AUTOSAVE_SETTLE_USEC,
            big ? "settle_asked_rest: over 1 MiB, not 2 s"
                : "settle_asked_rest: not 2 s");
      settle_end();
   }
}

/* Not quiet while can_snapshot() says the game is saving, up to 10 s
 * of its frames */
static void test_settle_mid_save(void)
{
   const char *told = "while the game was still saving it";
   autosave_t *h;
   unsigned i;
   int w;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   w              = writes();
   snapshot_ready = false;
   settle_change(1);
   capture(h);
   for (i = 0; i < 4; i++)
   {
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
   }
   CHECK(writes() == w, "settle_mid_save: written mid-save");
   snapshot_ready = true;
   capture(h);
   capture(h);
   CHECK(writes() == w + 1 && holds(srm_path, image(), 12),
         "settle_mid_save: not written once the save finished");

   snapshot_ready = false;
   settle_change(2);
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES - 1;
   capture(h);
   capture(h);
   CHECK(writes() == w + 1, "settle_mid_save: copied before the cap");
   runloop_st.core_frames++;
   capture(h);
   capture(h);
   CHECK(     writes() == w + 2 && holds(srm_path, image(), 12)
         && logged('W', told) == 1,
         "settle_mid_save: not copied at the cap, or not logged");
   settle_end();
}

/* @n checks, each one the cap's past the check before; the worker done
 * with each */
static void settle_cap_rounds(autosave_t *h, unsigned n)
{
   while (n--)
   {
      runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      wait_worker_done(h);
   }
}

/* Before the cap writes an image the game had not finished over the
 * file, the last finished image is backed up: pass 0 the file, pass 1
 * a settled copy the worker had not written, pass 2 a stopped worker's
 * (a disk append's restart). Either copy is written first. */
static void test_settle_cap_backup(void)
{
   unsigned char done[12];
   char copy[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      if (pass < 2)
      {
         if (!(h = settle_start(pass ? SETTLE_CAN : SETTLE_GEN | SETTLE_CAN,
                     1)))
            return;
         /* Copied while true, changed since the check before */
         if (pass)
         {
            settle_change(1);
            capture(h);
         }
      }
      else
      {
         start();
         use_can_snapshot = true;
         items[0]         = buffer_item("srm", srm_path);
         register_items(items, 1);
         event_load_save_files(false);
         if (!(h = start_autosave(false)))
            return;
         wram[0] = 0x31;
         capture(h);
         wram[0] = 0x32;
         CHECK(autosave_fill_item(h), "settle_cap_backup: no snapshot");
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
         autosave_deinit();
         if (     !save_item_files.files[0].stopped
               || !(h = start_autosave(false)))
         {
            CHECK(0, "settle_cap_backup: no stopped image, or no restart");
            autosave_deinit();
            return;
         }
      }
      memcpy(done, image(), sizeof(done));
      snapshot_ready = false;
      settle_change(2);
      settle_cap_rounds(h, 6);
      CHECK(     holds(srm_path, image(), 12)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, copy, sizeof(copy))
               == 1
            && holds(copy, done, sizeof(done)),
            "settle_cap_backup: the finished image not backed up first");
      if (pass < 2)
         settle_end();
      else
         autosave_deinit();
   }
}

/* One backup a wait: the wait's second cap makes none, the next wait
 * its own */
static void test_settle_cap_backup_once(void)
{
   unsigned char done[12];
   autosave_t *h;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   snapshot_ready = false;
   settle_change(0x21);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
         "settle_cap_backup_once: the first cap not backed up");
   settle_change(0x22);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "settle_cap_backup_once: backed up again in one wait");
   snapshot_ready = true;
   settle_change(0x23);
   memcpy(done, image(), sizeof(done));
   fake_now += 10000000;
   settle_cap_rounds(h, 4);
   CHECK(holds(srm_path, done, sizeof(done)),
         "settle_cap_backup_once: not written once finished");
   snapshot_ready = false;
   settle_change(0x24);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 2
         && holding(BACKUPS, done, sizeof(done)) == 1,
         "settle_cap_backup_once: the next wait not backed up");
   settle_end();
}

/* A wait whose end a check saw with a change, no copy taken: the next
 * wait's cap backs up nothing, as the file holds an image taken while
 * the game was saving */
static void test_settle_cap_backup_torn(void)
{
   unsigned char done[12];
   unsigned char torn[12];
   struct retro_save_item items[1];
   autosave_t *h;
   int w;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   memcpy(done, image(), sizeof(done));
   snapshot_ready = false;
   settle_change(0x41);
   settle_cap_rounds(h, 6);
   memcpy(torn, image(), sizeof(torn));
   snapshot_ready = true;
   settle_change(0x42);
   w = writes();
   runloop_st.core_frames += 10;
   capture(h);
   wait_worker_done(h);
   CHECK(     writes() == w && holds(srm_path, torn, 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
         "settle_cap_backup_torn: the first wait not as expected");
   snapshot_ready = false;
   settle_change(0x43);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
         && holding(BACKUPS, done, 12) == 1
         && !holding(BACKUPS, torn, 12),
         "settle_cap_backup_torn: an image taken mid-save backed up");
   settle_end();

   /* A stopped worker's finished image, over a file that holds one
    * taken mid-save: written and backed up first */
   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   snapshot_ready = false;
   wram[0]        = 0x44;
   settle_cap_rounds(h, 6);
   snapshot_ready = true;
   wram[0]        = 0x45;
   memcpy(done, image(), sizeof(done));
   CHECK(autosave_fill_item(h), "settle_cap_backup_torn: no snapshot");
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   autosave_deinit();
   if (     !save_item_files.files[0].stopped
         || save_item_files.files[0].settled
         || !(h = start_autosave(false)))
   {
      CHECK(0, "settle_cap_backup_torn: no stopped image over a torn "
            "file, or no restart");
      autosave_deinit();
      return;
   }
   snapshot_ready = false;
   wram[0]        = 0x46;
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, done, sizeof(done)) == 1,
         "settle_cap_backup_torn: a stopped worker's finished image not "
         "backed up");
   autosave_deinit();
}

/* A stopped worker's finished image of an EXACT_SIZE item, registered
 * larger, then smaller, before the cap writes it: written whole, the
 * item's tail now is not its own. */
static void test_settle_stopped_resized(void)
{
   static unsigned char big[8192];
   unsigned char done[12];
   struct retro_save_item items[1];
   autosave_t *h;
   if (!(h = settle_start(SETTLE_CAN, 1)))
      return;
   settle_change(0x61);
   memcpy(done, image(), sizeof(done));
   capture(h);
   snapshot_ready = false;
   autosave_deinit();
   items[0]              = buffer_item("srm", srm_path);
   items[0].flags        = RETRO_SAVE_FLAG_EXACT_SIZE;
   items[0].num_segments = 1;
   segs[0].data          = big;
   segs[0].size          = sizeof(big);
   register_items(items, 1);
   event_save_items_fill(false);
   segs[0].data          = wram;
   segs[0].size          = sizeof(wram);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].stopped != NULL
         && save_items_state_get_ptr()->current->items[0].tail_size
            > sizeof(done), "settle_stopped_resized: no image, or no tail");
   CHECK(autosave_init(false, 1), "settle_stopped_resized: autosave_init");
   if (!(h = save_item_files.files[0].autosave))
   {
      CHECK(0, "settle_stopped_resized: not started");
      settle_end();
      return;
   }
   wait_requested(h);
   settle_change(0x62);
   settle_cap_rounds(h, 8);
   CHECK(holding(BACKUPS, done, sizeof(done)) == 1,
         "settle_stopped_resized: the finished image not backed up");
   CHECK(holds(srm_path, wram, sizeof(wram)),
         "settle_stopped_resized: the image now not written");
   settle_end();
}

/* A wait that ends with no change since the cap's copy: that copy is
 * finished, and the next wait waits its own cap and backs it up */
static void test_settle_cap_backup_quiet_end(void)
{
   unsigned char done[12];
   autosave_t *h;
   unsigned i;
   int w;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   snapshot_ready = false;
   settle_change(0x51);
   settle_cap_rounds(h, 6);
   memcpy(done, image(), sizeof(done));
   snapshot_ready = true;
   settle_cap_rounds(h, 3);
   CHECK(     holds(srm_path, done, 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
         "settle_cap_backup_quiet_end: the first wait not as expected");
   snapshot_ready = false;
   settle_change(0x52);
   w = writes();
   for (i = 0; i < 4; i++)
   {
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      wait_worker_done(h);
   }
   CHECK(writes() == w, "settle_cap_backup_quiet_end: copied before the cap");
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 2
         && holding(BACKUPS, done, 12) == 1,
         "settle_cap_backup_quiet_end: the next wait not backed up");
   settle_end();
}

/* As test_settle_cap_backup_quiet_end, after the cap's copy failed to
 * write and a check while it was not written said false: the next
 * wait still waits its own cap. */
static void test_settle_cap_quiet_end_failed(void)
{
   autosave_t *h;
   unsigned i;
   int w;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   h->interval    = 0;
   snapshot_ready = false;
   settle_change(0x51);
   capture(h);
   wait_worker_done(h);
   worker_rename(srm_path, 1);
   settle_cap_rounds(h, 1);
   capture(h);
   wait_worker_done(h);
   worker_rename(NULL, 0);
   event_flush_kept_save_files(true, false);
   wait_worker_done(h);
   CHECK(     holds(srm_path, image(), 12) && h->refusing
         && save_file_holds_torn(h->file),
         "settle_cap_quiet_end_failed: the first wait not as expected");
   snapshot_ready = true;
   settle_cap_rounds(h, 1);
   snapshot_ready = false;
   settle_change(0x52);
   w = writes();
   for (i = 0; i < 4; i++)
   {
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      wait_worker_done(h);
   }
   CHECK(     writes() == w && !save_file_holds_torn(h->file),
         "settle_cap_quiet_end_failed: copied before the cap");
   settle_end();
}

/* What the next wait backs up after a capped wait that backed up F0
 * and wrote the mid-save T1. Pass 0: that wait ended with no change,
 * so T1 is finished, then a restart (a disk append's); pass 1: a
 * restart inside it, so nothing new; pass 2: autosave off, a save
 * while true F1, autosave on; pass 3: that save before the restart;
 * pass 4: a kept flush of F1 before it; passes 5 and 6: as 3 and 4,
 * with no restart; pass 7: an unsynced SAVE_FILES, pass 8 a state
 * load's flush, with no restart (F1 then in its copy before the
 * load). */
static void test_settle_cap_backup_next_wait(void)
{
   unsigned pass;
   for (pass = 0; pass < 9; pass++)
   {
      unsigned char f0[12], f1[12];
      autosave_t *h;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      memcpy(f0, image(), sizeof(f0));
      snapshot_ready = false;
      settle_change(0x61);
      settle_cap_rounds(h, 6);
      memcpy(f1, image(), sizeof(f1));
      if (!pass)
      {
         snapshot_ready = true;
         settle_cap_rounds(h, 3);
      }
      if (pass < 3)
         autosave_deinit();
      if (pass >= 2)
      {
         snapshot_ready = true;
         settle_change(0x63);
         memcpy(f1, image(), sizeof(f1));
         if (pass == 4 || pass == 6)
         {
            event_flush_kept_save_files(true, false);
            wait_worker_done(h);
         }
         else if (pass == 7)
            CHECK(event_save_files(true, false, false, true, NULL, NULL),
                  "settle_cap_backup_next_wait: the save");
         else if (pass == 8)
         {
            event_flush_save_files(true, false,
                  1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
            wait_worker_done(h);
         }
         else
            CHECK(save_files(), "settle_cap_backup_next_wait: the save");
      }
      if (pass == 3 || pass == 4)
         autosave_deinit();
      snapshot_ready = false;
      if (pass < 5)
      {
         CHECK(autosave_init(false, 1),
               "settle_cap_backup_next_wait: restart");
         if (!(h = save_item_files.files[0].autosave))
         {
            settle_end();
            return;
         }
         wait_requested(h);
      }
      settle_change(0x62);
      settle_cap_rounds(h, 6);
      CHECK(     holds(srm_path, image(), 12)
            && holding(BACKUPS, f0, 12) == 1
            && holding(BACKUPS, f1, 12) == (pass == 1 ? 0u : 1u)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0)
               == (pass == 1 || pass == 8 ? 1u : 2u),
            pass == 1
            ? "settle_cap_backup_next_wait: a cap's image backed up"
            : "settle_cap_backup_next_wait: the finished image not backed "
              "up");
      settle_end();
   }
}

/* A save while true inside a wait, before its cap, ends that wait:
 * the next wait waits its own cap. Pass 0 SAVE_FILES, pass 1 a kept
 * flush, pass 2 an unsynced SAVE_FILES, pass 3 a state load's flush. */
static void test_settle_cap_saved_in_wait(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      autosave_t *h;
      unsigned i;
      int w;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      snapshot_ready = false;
      settle_change(0x71);
      capture(h);
      runloop_st.core_frames += 3 * AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      snapshot_ready = true;
      settle_change(0x72);
      if (pass == 1)
         event_flush_kept_save_files(true, false);
      else if (pass == 2)
         CHECK(event_save_files(true, false, false, true, NULL, NULL),
               "settle_cap_saved_in_wait: the save");
      else if (pass == 3)
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      else
         CHECK(save_files(), "settle_cap_saved_in_wait: the save");
      wait_worker_done(h);
      CHECK(holds(srm_path, image(), 12),
            "settle_cap_saved_in_wait: not saved");
      w              = writes();
      snapshot_ready = false;
      settle_change(0x73);
      for (i = 0; i < 4; i++)
      {
         runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
         capture(h);
         wait_worker_done(h);
      }
      CHECK(writes() == w && !save_file_holds_torn(h->file),
            "settle_cap_saved_in_wait: copied before the cap");
      settle_end();
   }
}

/* A save while the game still saves, after its wait's cap (pass 0 a
 * kept flush, pass 1 SAVE_FILES, pass 2 SAVE_FILES with autosave off),
 * then a restart in that wait (a disk append's): the image it wrote is
 * torn, and the wait backs up only F0. */
static void test_settle_cap_torn_save_restart(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char f0[12], t1b[12];
      autosave_t *h;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      memcpy(f0, image(), sizeof(f0));
      snapshot_ready = false;
      settle_change(0x61);
      settle_cap_rounds(h, 6);
      settle_change(0x64);
      memcpy(t1b, image(), sizeof(t1b));
      if (pass == 2)
         autosave_deinit();
      if (pass)
         save_files();
      else
         event_flush_kept_save_files(true, false);
      if (pass < 2)
      {
         wait_worker_done(h);
         autosave_deinit();
      }
      CHECK(holds(srm_path, t1b, 12), "settle_cap_torn_save_restart: saved");
      CHECK(autosave_init(false, 1), "settle_cap_torn_save_restart: restart");
      if (!(h = save_item_files.files[0].autosave))
      {
         settle_end();
         return;
      }
      wait_requested(h);
      settle_change(0x65);
      settle_cap_rounds(h, 6);
      CHECK(     holds(srm_path, image(), 12)
            && holding(BACKUPS, f0, 12) == 1
            && !holding(BACKUPS, t1b, 12)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
            "settle_cap_torn_save_restart: a torn image backed up");
      settle_end();
   }
}

/* A finished change no check saw, then a restart from off as the
 * frontend makes it (pass 0 a disk append, others a netplay session
 * that ran frames): quiet checks write it. */
static void test_settle_restart_from_off(void)
{
   static const unsigned flags[4] = { SETTLE_GEN | SETTLE_CAN,
      SETTLE_GEN | SETTLE_CAN, SETTLE_CAN, SETTLE_GEN };
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char f1[12];
      autosave_t *h;
      if (!(h = settle_start(flags[pass], 1)))
         return;
      autosave_deinit_carry();
      CHECK(autosave_init(false, 1), "settle_restart_from_off: load");
      if (!(h = save_item_files.files[0].autosave))
      {
         settle_end();
         return;
      }
      wait_requested(h);
      settle_change(0x63);
      memcpy(f1, image(), sizeof(f1));
      autosave_deinit();
      if (pass)
         runloop_st.core_frames += 20 * AUTOSAVE_SETTLE_FRAMES;
      autosave_deinit_carry();
      CHECK(autosave_init(false, 1), "settle_restart_from_off: restart");
      if (!(h = save_item_files.files[0].autosave))
      {
         settle_end();
         return;
      }
      wait_requested(h);
      settle_cap_rounds(h, 6);
      CHECK(holds(srm_path, f1, 12),
            "settle_restart_from_off: the change not written");
      settle_end();
   }
}

/* A capped wait, then a SET that moves (pass 0) or drops (pass 1) the
 * item while the game still saves, and a save: its writer writes over
 * the cap's image with no backup of it. */
static void test_settle_cap_then_close(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char f0[12], t1[12], t1b[12];
      struct retro_save_item items[1];
      autosave_t *h;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      memcpy(f0, image(), sizeof(f0));
      snapshot_ready = false;
      settle_change(0x61);
      settle_cap_rounds(h, 6);
      memcpy(t1, image(), sizeof(t1));
      settle_change(0x64);
      memcpy(t1b, image(), sizeof(t1b));
      items[0] = buffer_item("srm", b_path);
      if (pass)
         register_items(NULL, 0);
      else
         register_items(items, 1);
      save_files();
      autosave_deinit();
      CHECK(     holds(srm_path, t1b, 12)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
            && holding(BACKUPS, f0, 12) == 1
            && !holding(BACKUPS, t1, 12),
            "settle_cap_then_close: not one backup, of the finished save");
      settle_end();
      event_save_items_deinit();
   }
}

/* As test_settle_cap_then_close with autosave off, the image written
 * as an orphan: pass 0 after a capped wait, pass 1 over the finished
 * save, then the item back at its file and a capped wait. */
static void test_settle_cap_orphan(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char f0[12], t1[12], t1b[12];
      struct retro_save_item items[1];
      autosave_t *h;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      memcpy(f0, image(), sizeof(f0));
      snapshot_ready = false;
      if (!pass)
      {
         settle_change(0x61);
         settle_cap_rounds(h, 6);
      }
      memcpy(t1, image(), sizeof(t1));
      autosave_deinit();
      settle_change(0x64);
      memcpy(t1b, image(), sizeof(t1b));
      register_items(NULL, 0);
      save_files();
      CHECK(     holds(srm_path, t1b, 12)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
            && holding(BACKUPS, f0, 12) == 1
            && (pass || !holding(BACKUPS, t1, 12)),
            "settle_cap_orphan: not one backup, of the finished save");
      if (pass)
      {
         items[0] = buffer_item("srm", srm_path);
         register_items(items, 1);
         event_save_items_fill(false);
         CHECK(autosave_init(false, 1), "settle_cap_orphan: restart");
         if ((h = save_item_files.files[0].autosave))
         {
            wait_requested(h);
            settle_change(0x65);
            settle_cap_rounds(h, 6);
            CHECK(     holds(srm_path, image(), 12)
                  && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
                  "settle_cap_orphan: the orphan's image backed up");
         }
      }
      settle_end();
      event_save_items_deinit();
   }
}

/* After a capped wait, the game says true with no change since the
 * cap's image: pass 0 at SAVE_FILES (the file holds it), pass 1 at a
 * kept flush (its worker finds it holds it), pass 2 at checks with no
 * generation. The next wait backs that image up. */
static void test_settle_cap_saved_unchanged(void)
{
   static const unsigned flags[3] = { SETTLE_GEN | SETTLE_CAN,
      SETTLE_GEN | SETTLE_CAN, SETTLE_CAN };
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char t1[12];
      autosave_t *h;
      if (!(h = settle_start(flags[pass], 1)))
         return;
      snapshot_ready = false;
      settle_change(0x71);
      settle_cap_rounds(h, 6);
      memcpy(t1, image(), sizeof(t1));
      snapshot_ready = true;
      if (pass == 2)
         settle_cap_rounds(h, 3);
      else if (pass)
         event_flush_kept_save_files(true, false);
      else
         save_files();
      wait_worker_done(h);
      snapshot_ready = false;
      settle_change(0x72);
      settle_cap_rounds(h, 6);
      CHECK(     holds(srm_path, image(), 12)
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 2
            && holding(BACKUPS, t1, 12) == 1,
            "settle_cap_saved_unchanged: the finished image not backed up");
      settle_end();
   }
}

/* A capped wait, then a finished change no check saw and a restart
 * with autosave on (a settings change): the file holds the cap's
 * image, so the restarted writer writes the change. */
static void test_settle_restart_torn_file(void)
{
   unsigned char f1[12], t1[12];
   autosave_t *h;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   snapshot_ready = false;
   settle_change(0x61);
   settle_cap_rounds(h, 6);
   memcpy(t1, image(), sizeof(t1));
   snapshot_ready = true;
   settle_change(0x63);
   memcpy(f1, image(), sizeof(f1));
   autosave_deinit_carry();
   CHECK(autosave_init(false, 1), "settle_restart_torn_file: restart");
   if (!(h = save_item_files.files[0].autosave))
   {
      settle_end();
      return;
   }
   wait_requested(h);
   settle_cap_rounds(h, 4);
   CHECK(holds(srm_path, f1, 12),
         "settle_restart_torn_file: the change not written");
   snapshot_ready = false;
   settle_change(0x62);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 2
         && holding(BACKUPS, f1, 12) == 1
         && !holding(BACKUPS, t1, 12),
         "settle_restart_torn_file: not backed up as finished");
   settle_end();
}

/* A finished change no check saw, then a restart with autosave on (a
 * settings change): straight (passes 0-3), after the menu's flush and
 * a change while it is open (pass 4), or after a restart from off
 * whose writer wrote nothing yet (pass 6). Quiet checks write it; with
 * no change (pass 5) they write nothing. */
static void test_settle_restart_on_missed(void)
{
   static const unsigned flags[7] = { SETTLE_GEN | SETTLE_CAN,
      SETTLE_CAN, SETTLE_GEN, 0, SETTLE_GEN | SETTLE_CAN,
      SETTLE_GEN | SETTLE_CAN, SETTLE_GEN | SETTLE_CAN };
   unsigned pass;
   for (pass = 0; pass < 7; pass++)
   {
      unsigned char f1[12];
      autosave_t *h;
      int w;
      if (!(h = settle_start(flags[pass], 1)))
         return;
      if (pass == 6)
      {
         autosave_deinit_carry();
         CHECK(autosave_init(false, 1), "settle_restart_on_missed: load");
         if (!(h = save_item_files.files[0].autosave))
         {
            settle_end();
            return;
         }
         wait_requested(h);
      }
      if (pass != 5)
         settle_change(0x63);
      if (pass == 4)
      {
         event_flush_kept_save_files(true, false);
         wait_worker_done(h);
         settle_change(0x64);
      }
      if (pass == 6)
      {
         autosave_deinit();
         autosave_deinit_carry();
         CHECK(autosave_init(false, 1),
               "settle_restart_on_missed: start from off");
         if (!(h = save_item_files.files[0].autosave))
         {
            settle_end();
            return;
         }
         wait_requested(h);
      }
      memcpy(f1, image(), sizeof(f1));
      w = writes();
      autosave_deinit_carry();
      CHECK(autosave_init(false, 1), "settle_restart_on_missed: restart");
      if (!(h = save_item_files.files[0].autosave))
      {
         settle_end();
         return;
      }
      wait_requested(h);
      settle_cap_rounds(h, 6);
      CHECK(holds(srm_path, f1, 12),
            "settle_restart_on_missed: the change not written");
      if (pass == 5)
         CHECK(writes() == w, "settle_restart_on_missed: written unchanged");
      settle_end();
   }
}

/* A capped wait, then a SET that drops the item while the game still
 * saves, so its file holds a torn image; another program (a cloud
 * sync) replaces the file, and the item comes back. While the game
 * says false (from the fill, pass 0; from its first check, pass 1),
 * the next cap backs up that program's save. Not replaced (pass 2),
 * the torn image is not backed up. */
static void test_settle_cap_replaced_outside(void)
{
   static const unsigned char x[12] = { 0x5a, 0x5a, 0x5a, 0x5a, 0x5a,
      0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a };
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char t2[12];
      struct retro_save_item items[1];
      int64_t mtime = 0;
      autosave_t *h;
      if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
         return;
      snapshot_ready = false;
      settle_change(0x61);
      settle_cap_rounds(h, 6);
      settle_change(0x62);
      memcpy(t2, image(), sizeof(t2));
      register_items(NULL, 0);
      retired_gone();
      CHECK(!content_savefile_is_live(srm_path),
            "settle_cap_replaced_outside: the file still live");
      if (pass < 2)
      {
         put(srm_path, x, sizeof(x));
         CHECK(     path_get_mtime(srm_path, &mtime)
               && path_set_mtime(srm_path, mtime + 60),
               "settle_cap_replaced_outside: cannot date the file");
      }
      snapshot_ready = pass == 1;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_save_items_fill(false);
      autosave_check();
      if (!(h = save_item_files.files[0].autosave))
      {
         CHECK(0, "settle_cap_replaced_outside: no writer");
         settle_end();
         return;
      }
      wait_requested(h);
      snapshot_ready = false;
      settle_cap_rounds(h, 3);
      CHECK(     !memcmp(image(), pass < 2 ? x : t2, 12)
            && holds(srm_path, image(), 12),
            "settle_cap_replaced_outside: not filled from the file");
      settle_change(0x65);
      settle_cap_rounds(h, 6);
      if (pass < 2)
         CHECK(holds(srm_path, image(), 12) && holding(BACKUPS, x, 12) == 1,
               "settle_cap_replaced_outside: the other save not backed up");
      else
         CHECK(holds(srm_path, image(), 12) && !holding(BACKUPS, t2, 12),
               "settle_cap_replaced_outside: the torn image backed up");
      settle_end();
   }
}

/* A finished save whose write fails after the cap: the file still
 * holds the cap's image, so the next wait backs nothing up. */
static void test_settle_cap_failed_save(void)
{
   unsigned char f0[12], t1[12];
   autosave_t *h;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   memcpy(f0, image(), sizeof(f0));
   snapshot_ready = false;
   settle_change(0x61);
   settle_cap_rounds(h, 6);
   memcpy(t1, image(), sizeof(t1));
   snapshot_ready = true;
   settle_change(0x66);
   block_write(srm_path, true);
   save_files();
   block_write(srm_path, false);
   CHECK(holds(srm_path, t1, 12), "settle_cap_failed_save: written");
   snapshot_ready = false;
   settle_change(0x67);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
         && holding(BACKUPS, f0, 12) == 1
         && !holding(BACKUPS, t1, 12),
         "settle_cap_failed_save: the cap's image backed up");
   settle_end();
}

/* A finished save while the cap's write is held after its rename: the
 * worker writes it again after its own, and the next cap backs it up. */
static void test_settle_cap_save_in_commit(void)
{
   unsigned char f2[12];
   autosave_t *h;
   unsigned i;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   snapshot_ready = false;
   settle_change(0x61);
   worker_rename(srm_path, 4);
   for (i = 0; i < 12
         && !retro_atomic_load_acquire_int(&worker_rename_held); i++)
   {
      unsigned n;
      runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES;
      autosave_lock();
      autosave_unlock();
      for (n = 0; n < 5000
            && !retro_atomic_load_acquire_int(&worker_rename_held)
            && !retro_atomic_load_acquire_int(&h->snapshot_requested); n++)
         retro_sleep(1);
   }
   CHECK(retro_atomic_load_acquire_int(&worker_rename_held),
         "settle_cap_save_in_commit: the cap's write not held");
   snapshot_ready = true;
   settle_change(0x66);
   memcpy(f2, image(), sizeof(f2));
   CHECK(save_files() && holds(srm_path, f2, 12),
         "settle_cap_save_in_commit: the save not written");
   worker_rename(NULL, 0);
   wait_worker_done(h);
   CHECK(holds(srm_path, f2, 12) && !save_file_holds_torn(h->file),
         "settle_cap_save_in_commit: the save not held as finished");
   snapshot_ready = false;
   settle_change(0x67);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 2
         && holding(BACKUPS, f2, 12) == 1,
         "settle_cap_save_in_commit: the save not backed up");
   settle_end();
}

/* Quiet counts the core's frames: round(2 x its rate), 120 at 60 Hz
 * and 100 at 50 Hz; a check with no frames run writes nothing. */
static void test_settle_frames(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned gate = pass ? 100 : 120;
      autosave_t *h;
      unsigned i;
      int w;
      if (!(h = settle_start(SETTLE_GEN, 1)))
         return;
      video_st.av_info.timing.fps = pass ? 50.0 : 60.0;
      w = writes();
      settle_change(1);
      capture(h);
      for (i = 0; i < 5; i++)
         capture(h);
      CHECK(writes() == w, "settle_frames: written with no frames run");
      runloop_st.core_frames += gate - 1;
      capture(h);
      capture(h);
      CHECK(writes() == w, "settle_frames: written a frame early");
      runloop_st.core_frames++;
      capture(h);
      capture(h);
      CHECK(writes() == w + 1 && holds(srm_path, image(), 12),
            pass ? "settle_frames: not written after 100 frames at 50 Hz"
                 : "settle_frames: not written after 120 frames at 60 Hz");
      settle_end();
   }
}

/* A change at every check: one write per busy period, 60 s from the
 * first change not yet written. */
static void test_settle_busy(void)
{
   autosave_t *h;
   unsigned i;
   int w;
   if (!(h = settle_start(SETTLE_GEN, 1)))
      return;
   w = writes();
   for (i = 0; i <= 61; i++)
   {
      settle_change((unsigned char)(i + 1));
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      if (i == 30 || i == 61)
         capture(h);
      if (i == 29 || i == 60)
         CHECK(writes() == w + (i == 60),
               "settle_busy: written before the busy period ended");
      if (i == 30 || i == 61)
         CHECK(writes() == w + 1 + (i == 61) && holds(srm_path, image(), 12),
               "settle_busy: not written once a busy period");
      fake_now += AUTOSAVE_SETTLE_USEC;
   }
   settle_end();
}

/* Saves that keep ending: three at once, then one per three
 * intervals. */
static void test_settle_cap(void)
{
   autosave_t *h;
   unsigned i;
   int w;
   if (!(h = settle_start(SETTLE_GEN, 1)))
      return;
   w = writes();
   for (i = 1; i <= 4; i++)
   {
      settle_change((unsigned char)i);
      capture(h);
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      capture(h);
      CHECK(writes() == w + (i < 4 ? (int)i : 3),
            "settle_cap: a burst of three not written, or a fourth not "
            "held");
   }
   fake_now += 2000000;
   capture(h);
   capture(h);
   CHECK(writes() == w + 3, "settle_cap: written before three intervals");
   fake_now += 1000000;
   capture(h);
   capture(h);
   CHECK(writes() == w + 4 && holds(srm_path, image(), 12),
         "settle_cap: not written after three intervals");
   settle_end();
}

/* Today's rule, written at the first change, above 10 s, and for an
 * item over 1 MiB with no generation; settling at 10 s. */
static void test_settle_off(void)
{
   static const unsigned flags[3]    = { SETTLE_GEN, SETTLE_BIG,
      SETTLE_GEN };
   static const unsigned interval[3] = { 11, 1, 10 };
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      bool big = (flags[pass] & SETTLE_BIG) != 0;
      autosave_t *h;
      int w;
      if (!(h = settle_start(flags[pass], interval[pass])))
         return;
      w = writes();
      settle_change(1);
      capture(h);
      if (pass < 2)
         CHECK(writes() == w + 1 && settle_holds(big),
               pass ? "settle_off: over 1 MiB, not written at once"
                    : "settle_off: above 10 s, not written at once");
      else
         CHECK(writes() == w, "settle_off: at 10 s, written at once");
      settle_end();
   }
}

/* A failed write is tried again an interval later, not at the next
 * check. */
static void test_settle_retry(void)
{
   autosave_t *h;
   if (!(h = settle_start(SETTLE_GEN, 1)))
      return;
   worker_rename(srm_path, 1);
   settle_change(1);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(!holds(srm_path, image(), 12), "settle_retry: the write not refused");
   worker_rename(NULL, 0);
   capture(h);
   capture(h);
   capture(h);
   CHECK(!holds(srm_path, image(), 12),
         "settle_retry: tried again before the interval");
   fake_now += 1000000;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12),
         "settle_retry: not tried again after the interval");
   settle_end();
}

/* A flush of the image a settle wrote writes nothing more. */
static void test_settle_flush(void)
{
   autosave_t *h;
   int w;
   if (!(h = settle_start(SETTLE_GEN, 1)))
      return;
   w = writes();
   settle_change(1);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(writes() == w + 1 && holds(srm_path, image(), 12),
         "settle_flush: not written");
   event_flush_save_files(true, false, 0);
   CHECK(serve_until_requested(h), "settle_flush: the flush not taken");
   CHECK(writes() == w + 1, "settle_flush: the flush wrote it again");
   settle_end();
}

/* A registration from inside can_snapshot() is refused with one
 * error; the copy that asked goes on. */
static void test_snapshot_reregister(void)
{
   struct retro_save_item items[1];
   struct retro_save_item other[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   other[0] = buffer_item("b", b_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0]      = 1;
   rereg_items  = other;
   rereg_n      = 1;
   rereg_inside = REREG_SNAPSHOT;
   capture(h);
   CHECK(!rereg_inside && rereg_refusals == 1, "snap_rereg: not refused");
   CHECK(errors() == 1 && logged('E', "can_snapshot"),
         "snap_rereg: not one error");
   CHECK(save_items_state_get_ptr()->current->num_items == 1,
         "snap_rereg: the set changed");
   CHECK(holds(srm_path, image(), 12) && !exists(b_path),
         "snap_rereg: the copy did not go on");
   autosave_deinit();
}

static struct retro_save_item flash_blob(void)
{
   return blob_item("flash", flash_path);
}

/* An item empty at autosave_init() gets its worker at the frame start
 * after a registration gives it bytes, never inside the call. */
static void test_start_after_empty(void)
{
   struct retro_save_item items[1];
   start();
   items[0]       = flash_blob();
   use_generation = true;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "start_empty: autosave_init");
   CHECK(!save_item_files.files[0].autosave, "start_empty: an empty worker");
   memcpy(blob_state, "data", 4);
   blob_len = 4;
   register_items(items, 1);
   CHECK(!core_calls_in_set && !save_item_files.files[0].autosave,
         "start_empty: started inside the call");
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].autosave != NULL,
         "start_empty: not started at the frame start");
   autosave_deinit();
}

/* A worker that could not start is tried again when the generation
 * moves, or at the next registration; never every frame for an
 * unchanged item. Pass 1: no get_generation. */
static void test_start_retry(void)
{
   struct retro_save_item items[1];
   unsigned pass, i, saves;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      items[0]       = flash_blob();
      use_generation = !pass;
      memcpy(blob_state, "data", 4);
      blob_len       = 4;
      register_items(items, 1);
      event_load_save_files(false);
      blob_fail_save = true;
      saves          = blob_saves;
      CHECK(autosave_init(false, 1), "start_retry: autosave_init");
      CHECK(     !save_item_files.files[0].autosave
            && blob_saves == saves + 1, "start_retry: not tried once");
      CHECK(logged('W', msg_hash_to_str(MSG_AUTOSAVE_FAILED)) == 1,
            "start_retry: not logged once");
      for (i = 0; i < 3; i++)
         event_save_items_fill(false);
      CHECK(blob_saves == saves + 1, "start_retry: tried every frame");
      generation++;
      event_save_items_fill(false);
      event_save_items_fill(false);
      CHECK(blob_saves == saves + (pass ? 1 : 2),
            "start_retry: not tried once the generation moved");
      blob_fail_save = false;
      register_items(items, 1);
      CHECK(!core_calls_in_set && !save_item_files.files[0].autosave,
            "start_retry: started inside the call");
      event_save_items_fill(false);
      CHECK(save_item_files.files[0].autosave != NULL,
            "start_retry: not tried after the registration");
      autosave_deinit();
   }
}

/* An item empty when filled is tried again once its generation moves;
 * without get_generation, an autosave interval of the core's frames
 * later, never at every frame start. Pass 2: a blob over its max_size,
 * which saves nothing either. */
static void test_empty_retry(void)
{
   struct retro_save_item items[1];
   unsigned pass, i, sizes;
   for (pass = 0; pass < 3; pass++)
   {
      start();
      items[0]       = flash_blob();
      use_generation = !pass;
      if (pass == 2)
      {
         items[0].max_size = 4;
         memcpy(blob_state, "too long", 8);
         blob_len          = 8;
      }
      register_items(items, 1);
      event_load_save_files(false);
      /* 2 s of frames at 60 fps are 120: a 1 s interval is 60. */
      video_st.av_info.timing.fps = 60.0;
      CHECK(autosave_init(false, 1), "empty_retry: autosave_init");
      CHECK(!save_item_files.files[0].autosave, "empty_retry: a worker");
      sizes = blob_sizes;
      for (i = 0; i < 3; i++)
         event_save_items_fill(false);
      CHECK(blob_sizes == sizes, "empty_retry: tried every frame");
      generation++;
      event_save_items_fill(false);
      event_save_items_fill(false);
      CHECK(blob_sizes == sizes + !pass,
            "empty_retry: not once the generation moved");
      runloop_st.core_frames += 59;
      event_save_items_fill(false);
      CHECK(blob_sizes == sizes + !pass,
            "empty_retry: tried within an interval");
      runloop_st.core_frames++;
      event_save_items_fill(false);
      event_save_items_fill(false);
      CHECK(blob_sizes == sizes + 1,
            "empty_retry: not once an interval later");
      memcpy(blob_state, "data", 4);
      blob_len = 4;
      generation++;
      runloop_st.core_frames += 60;
      event_save_items_fill(false);
      CHECK(save_item_files.files[0].autosave != NULL,
            "empty_retry: not started once it has bytes");
      autosave_deinit();
   }
}

/* A settings change gives a worker that could not start a try. */
static void test_start_retry_settings(void)
{
   struct retro_save_item items[1];
   unsigned pass, saves;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      items[0]       = flash_blob();
      use_generation = !pass;
      memcpy(blob_state, "data", 4);
      blob_len       = 4;
      register_items(items, 1);
      event_load_save_files(false);
      blob_fail_save = true;
      CHECK(autosave_init(false, 1), "retry_settings: autosave_init");
      saves = blob_saves;
      autosave_deinit();
      CHECK(autosave_init(false, 2), "retry_settings: autosave_init");
      CHECK(blob_saves == saves + 1, "retry_settings: not tried again");
      event_save_items_fill(false);
      CHECK(     blob_saves == saves + 1
            && !save_item_files.files[0].autosave,
            "retry_settings: tried at the frame start");
      blob_fail_save = false;
      autosave_deinit();
      CHECK(autosave_init(false, 1), "retry_settings: autosave_init");
      CHECK(save_item_files.files[0].autosave != NULL,
            "retry_settings: not started");
      autosave_deinit();
   }
}

/* What an item holds when its writer starts late is not what its file
 * holds: it is autosaved, and backed up before a state load. Its start
 * found it empty, its file refused (pass 0) or loaded (1), or found it
 * empty and it registers again (2), or failed until a settings change
 * (3). One untouched with no file makes none (4). */
static void test_start_late_unwritten(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass, i;
   for (pass = 0; pass < 5; pass++)
   {
      start();
      items[0]       = flash_blob();
      use_generation = pass == 2;
      if (pass < 4)
         put(flash_path, "OLD!", 4);
      else
      {
         memcpy(blob_state, "init", 4);
         blob_len    = 4;
      }
      blob_refuse    = pass == 0 || pass == 2;
      register_items(items, 1);
      event_load_save_files(false);
      if (pass == 1)
         blob_len    = 0;
      blob_fail_save = pass >= 3;
      video_st.av_info.timing.fps = 60.0;
      CHECK(autosave_init(false, 1), "start_late: autosave_init");
      CHECK(!save_item_files.files[0].autosave, "start_late: a worker");
      blob_refuse    = false;
      blob_fail_save = false;
      if (pass < 4)
      {
         memcpy(blob_state, "data", 4);
         blob_len    = 4;
         generation++;
      }
      runloop_st.core_frames += 60;
      if (pass == 2)
         register_items(items, 1);
      else if (pass >= 3)
      {
         autosave_deinit();
         CHECK(autosave_init(false, 2), "start_late: autosave_init");
      }
      event_save_items_fill(false);
      if (!(h = save_item_files.files[0].autosave))
      {
         CHECK(0, "start_late: not started");
         return;
      }
      wait_requested(h);
      h->interval = 0;
      for (i = 0; i < 3; i++)
      {
         runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
         capture(h);
      }
      if (pass == 4)
         CHECK(!exists(flash_path), "start_late: a file for an untouched item");
      else
      {
         CHECK(holds(flash_path, "data", 4), "start_late: not autosaved");
         event_flush_save_files(true, 0, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         memcpy(blob_state, "roll", 4);
         generation++;
         wait_worker_done(h);
         for (i = 0; i < 3; i++)
         {
            runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
            capture(h);
         }
         CHECK(     holds(flash_path, "roll", 4)
               && holding(BACKUPS, "data", 4) == 1,
               "start_late: not backed up before a state load");
      }
      autosave_deinit();
   }
}

/* A network LOAD_FILES after the content load's: the items are filled
 * only at that load, and autosave's next start from off is not taken
 * for the load's own. */
static void test_load_files_mid_session(void)
{
   struct retro_save_item items[1];
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   autosave_deinit_carry();
   CHECK(autosave_init(false, 1), "load_files: autosave_init");
   CHECK(     !event_load_save_files(false)
         && event_save_items_loaded(), "load_files: loaded again");
   CHECK(autosave_state.load_started,
         "load_files: the next start taken for the load's own");
   register_items(NULL, 0);
   CHECK(!event_save_items_loaded(), "load_files: no items to load");
   autosave_deinit();
}

/* A save of the files while the worker renames an older image: that
 * image lands, then the newer one again, before the worker asks. */
static void test_item_save_files_mid_worker_write(void)
{
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files() && holds(srm_path, newer, 12),
         "mid_worker: not saved");
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   wait_worker_done(h);
   worker_rename(NULL, 0);
   CHECK(holds(srm_path, newer, 12), "mid_worker: the older image last");
   autosave_deinit();
}

/* An item leaving while its worker renames an older image: its last
 * image waits in that writer's final slot and lands after the older
 * one with no save of the files; nothing else writes the file. */
static void test_item_writer_retired_at_set(void)
{
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   CHECK(worker_named(h),
         "retired_at_set: worker_temp not the worker's temporary");
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   register_items(NULL, 0);
   CHECK(     autosave_state.num_retired == 1
         && !save_item_files.num_orphans,
         "retired_at_set: the last image not given to its writer");
   CHECK(save_files() && !exists(srm_path),
         "retired_at_set: written beside its writer");
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   CHECK(wait_puts(2) && holds(srm_path, newer, 12),
         "retired_at_set: the last image lost, or under an older one");
   retired_gone();
   worker_rename(NULL, 0);
   CHECK(!saved(srm_path), "retired_at_set: written by the main thread");
   autosave_deinit();
}

/* A menu or pause flush hands an item to its worker. */
static void test_item_worker_flush(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   worker_rename(srm_path, 0);
   if (!(h = start_autosave(false)))
      return;
   CHECK(worker_named(h),
         "worker_flush: worker_temp not the worker's temporary");
   wram[0] = 1;
   event_flush_kept_save_files(true, false);
   CHECK(wait_puts(1) && holds(srm_path, image(), 12) && !saved(srm_path),
         "worker_flush: not written by the worker");
   autosave_deinit();
}

/* Save RAM reporting a size only after the fill, at an item's file:
 * autosave starts no writer of its own for it. */
static void test_late_memory_no_worker(void)
{
   struct retro_save_item items[1];
   start();
   path_init_savefile_rtc(srm_path);
   set_savefile = srm_path;
   items[0]     = buffer_item("srm", srm_path);
   no_ram       = true;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(!save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
         "late_memory: retired before it reported");
   no_ram = false;
   CHECK(autosave_init(false, 1), "late_memory: autosave_init");
   CHECK(!autosave_state.list[0], "late_memory: a save RAM worker");
   CHECK(logged('W', "reported only now") == 1, "late_memory: not logged");
   autosave_deinit();
}

/* The same with save RAM reporting no size until after autosave
 * starts, and no other slot without a size: held by the item, it is
 * looked at once when due and not again at the next check. */
static void test_late_memory_unsized_start(void)
{
   struct retro_save_item items[1];
   start();
   path_init_savefile_rtc(srm_path);
   set_savefile = srm_path;
   late_rtc     = true;
   items[0]     = buffer_item("srm", srm_path);
   no_ram       = true;
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "late_unsized: autosave_init");
   no_ram                = false;
   runloop_st.iter_time += AUTOSAVE_SETTLE_USEC;
   autosave_check();
   CHECK(     !autosave_state.list[0]
         && logged('W', "reported only now") == 1,
         "late_unsized: a save RAM worker, or not logged once");
   CHECK(autosave_state.unsized_retry > runloop_st.iter_time,
         "late_unsized: held, looked at again at every check");
   autosave_deinit();
}

/* Item 0 at the .srm leaves while its worker is held renaming its
 * last image (@last), and is registered and filled again. */
static autosave_t *retire_held(struct retro_save_item *items,
      unsigned char *last)
{
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return NULL;
   worker_rename(srm_path, 2);
   CHECK(worker_named(h),
         "retire_held: worker_temp not the worker's temporary");
   wram[0] = 1;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   register_items(items, 1);
   event_save_items_fill(false);
   return h;
}

/* The held rename let go; every retired writer ended */
static void retired_release(void)
{
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   retired_gone();
   worker_rename(NULL, 0);
}

static void rename_let_go(void)
{
   retro_atomic_store_release_int(&worker_rename_mode, 0);
}

/* The core takes a file an item's writer, held at its rename until the
 * registration waits for it, still writes: the newest image is in it
 * before the registration returns, and none lands on what the core saves
 * there. The item left at an earlier registration (pass 0), also with
 * the saves held at this one (1), or leaves at this one, changed since
 * the writer's image (2); or it came back meanwhile, changed, and left
 * again, its image waiting behind the writer (3). */
static void test_core_takes_from_writer(void)
{
   unsigned char newest[6];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 4; pass++)
   {
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      items[0]          = card_item("b", card2_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      worker_rename(card2_path, 2);
      card[0]           = 7;
      if (pass == 2)
      {
         autosave_lock();
         autosave_unlock();
      }
      else
         register_items(NULL, 0);
      wait_rename_held();
      if (pass == 1)
         runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
      if (pass == 3)
      {
         register_items(items, 1);
         event_save_items_fill(false);
      }
      if (pass > 1)
         card[0]        = 8;
      memcpy(newest, card, sizeof(newest));
      if (pass == 3)
         register_items(NULL, 0);
      items[0]          = core_item("b", taken_as);
      join_before       = rename_let_go;
      register_items(items, 1);
      join_before       = NULL;
      runloop_st.save_load_hold = 0;
      CHECK(holds(card2_path, newest, sizeof(newest)),
            "core_takes_writer: not the newest in the file for the core");
      put(card2_path, core_save, sizeof(core_save));
      retired_release();
      save_files();
      CHECK(holds(card2_path, core_save, sizeof(core_save)),
            "core_takes_writer: an older image over the core's save");
      CHECK(!kept_files() && !notice_num,
            "core_takes_writer: a needless copy or notice");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* A set dropped and registered again frames later, while the item's
 * writer still writes its last image, which save RAM holds too: no copy
 * is kept of it. */
static void test_item_back_beside_writer(void)
{
   struct retro_save_item items[1];

   start();
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   legacy_size       = 12;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   memcpy(legacy_ram, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   runloop_st.core_frames += 3;
   register_items(items, 1);
   CHECK(!kept_files() && !notice_num,
         "item_back_beside_writer: a needless copy or notice");
   retired_release();
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   relaunch();
}

/* As test_core_takes_in_blob_load(), reading a writer's last image */
static void test_core_takes_in_final_load(void)
{
   unsigned char last[6];
   struct retro_save_item items[1], again[1];

   start();
   items[0]        = card_item("b", card2_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(card2_path, 2);
   card[0]         = 7;
   memcpy(last, card, sizeof(last));
   register_items(NULL, 0);
   wait_rename_held();
   items[0]        = blob_item("b", card2_path);
   again[0]        = core_item("b", taken_as);
   register_items(items, 1);
   rereg_items     = again;
   rereg_n         = 1;
   blob_reregister = true;
   join_before     = rename_let_go;
   event_save_items_fill(false);
   join_before     = NULL;
   CHECK(     blob_len == sizeof(last)
         && !memcmp(blob_state, last, sizeof(last))
         && holds(card2_path, last, sizeof(last)),
         "core_takes_final: not read whole, or not in its file");
   retired_release();
   relaunch();
}

/* An item filled from its file's retired writer's last image: the
 * first cap of its next worker backs that image up. */
static void test_settle_cap_backup_took_image(void)
{
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_generation   = true;
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   register_items(items, 1);
   event_save_items_fill(false);
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "settle_cap_backup_took_image: the last image not written");
   autosave_deinit();
   fake_clock     = true;
   fake_now       = 1000000000;
   snapshot_ready = false;
   video_st.av_info.timing.fps = 60.0;
   worker_rename(srm_path, 0);
   retro_atomic_store_release_int(&renames_counted, 1);
   CHECK(autosave_init(false, 1), "settle_cap_backup_took_image: restart");
   if (!(h = save_item_files.files[0].autosave))
   {
      settle_end();
      return;
   }
   wait_requested(h);
   settle_change(0xa1);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, last, 12) == 1,
         "settle_cap_backup_took_image: the file's image not backed up");
   settle_end();
}

/* A finished image handed to its file's retired writer, over one taken
 * while the game saved: the next cap backs it up, and only it. */
static void test_settle_handed_finished(void)
{
   unsigned char f3[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   snapshot_ready = false;
   wram[0]        = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   snapshot_ready = true;
   wram[0]        = 3;
   memcpy(f3, image(), sizeof(f3));
   save_files();
   retired_release();
   CHECK(holds(srm_path, f3, 12), "settle_handed_finished: not handed");
   autosave_deinit();
   fake_clock = true;
   fake_now   = 1000000000;
   video_st.av_info.timing.fps = 60.0;
   worker_rename(srm_path, 0);
   retro_atomic_store_release_int(&renames_counted, 1);
   CHECK(autosave_init(false, 1), "settle_handed_finished: restart");
   if (!(h = save_item_files.files[0].autosave))
   {
      settle_end();
      return;
   }
   wait_requested(h);
   snapshot_ready = false;
   settle_change(0xa2);
   settle_cap_rounds(h, 6);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
         && holding(BACKUPS, f3, 12) == 1,
         "settle_handed_finished: not one backup, of the handed image");
   settle_end();
}

/* A settled copy the worker wrote, then a newer image the main thread
 * wrote itself: a check answered by the generation leaves that copy
 * older than the file, so a state load mid-save puts back the newer
 * image and the next save keeps it. */
static void test_settle_main_write_newer(void)
{
   unsigned char s2[12];
   autosave_t *h;
   if (!(h = settle_start(SETTLE_GEN | SETTLE_CAN, 1)))
      return;
   settle_change(1);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   wait_worker_done(h);
   CHECK(holds(srm_path, image(), 12),
         "settle_main_write_newer: the settled copy not written");
   settle_change(2);
   memcpy(s2, image(), sizeof(s2));
   CHECK(save_files() && holds(srm_path, s2, 12),
         "settle_main_write_newer: the save of the files not written");
   capture(h);
   snapshot_ready = false;
   settle_change(3);
   event_save_items_back_begin(true);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   event_save_items_back_take();
   /* retro_unserialize() */
   settle_change(0x40);
   event_save_items_back_put(true);
   CHECK(!memcmp(image(), s2, sizeof(s2)),
         "settle_main_write_newer: the older copy put back");
   wait_worker_done(h);
   snapshot_ready = true;
   save_files();
   wait_worker_done(h);
   CHECK(holds(srm_path, s2, 12),
         "settle_main_write_newer: the older copy written over the newer");
   settle_end();
}

/* The checks while a kept flush is written: a generation item's fill
 * reads nothing the worker's put writes. */
static void test_fill_beside_flush(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned k, j;

   start();
   use_generation = true;
   items[0]       = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   generation++;
   capture(h);
   CHECK(holds(srm_path, image(), 12), "fill_beside_flush: not written");
   for (k = 0; k < 50; k++)
   {
      save_files();
      event_flush_kept_save_files(true, false);
      for (j = 0; j < 200; j++)
         autosave_check();
      wait_worker_done(h);
   }
   autosave_deinit();
}

/* A blob refuses its file's last image, still in the retired writer's
 * hands, and changes before its own worker starts: that worker pays the
 * refused image's copy and writes the change. */
static void test_refused_final_progress(void)
{
   unsigned char old[12];
   struct retro_save_item items[2];
   autosave_t *h;
   unsigned k;

   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(sav_path, 2);
   wram[1] = 0x45;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[1] = 0x46;
   register_items(NULL, 0);
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   memcpy(blob_state, "prog", 4);
   retired_release();
   event_save_items_fill(false);
   h = save_item_files.files ? save_item_files.files[0].autosave : NULL;
   CHECK(h != NULL, "refused_final_progress: no worker");
   if (h)
   {
      wait_requested(h);
      h->interval = 0;
      for (k = 0; k < 4; k++)
         capture(h);
   }
   CHECK(holds(sav_path, "prog", 4),
         "refused_final_progress: the change not written");
   CHECK(copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1,
         "refused_final_progress: the refused image not copied");
   autosave_deinit();
}

/* The same with the last image landed and its writer not reaped: the
 * change reaches the file by the time the blob leaves. */
static void test_refused_landed_progress(void)
{
   unsigned char old[12];
   struct retro_save_item items[2];
   autosave_t *h;
   autosave_t *w;
   unsigned k;

   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(w = start_autosave(false)))
      return;
   wram[1] = 0x46;
   register_items(NULL, 0);
   for (k = 0; k < 5000 && !retro_atomic_load_acquire_int(&w->exited); k++)
      retro_sleep(1);
   CHECK(     retro_atomic_load_acquire_int(&w->exited)
         && autosave_state.num_retired == 1,
         "refused_landed_progress: the writer not ended, or reaped");
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   memcpy(blob_state, "prog", 4);
   retired_gone();
   event_save_items_fill(false);
   h = save_item_files.files ? save_item_files.files[0].autosave : NULL;
   CHECK(h != NULL, "refused_landed_progress: no worker");
   if (h)
   {
      wait_requested(h);
      h->interval = 0;
      for (k = 0; k < 4; k++)
         capture(h);
   }
   register_items(NULL, 0);
   retired_gone();
   CHECK(holds(sav_path, "prog", 4),
         "refused_landed_progress: the change lost at the leave");
   CHECK(copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1,
         "refused_landed_progress: the refused file not copied");
   autosave_deinit();
}

/* @path holds @tail as bytes 12..15 */
static bool end_in_file(const char *path, const unsigned char *tail)
{
   void *buf   = NULL;
   int64_t len = 0;
   bool found  =    filestream_read_file(path, &buf, &len)
                 && len >= 16 && !memcmp((unsigned char*)buf + 12, tail, 4);
   free(buf);
   return found;
}

static unsigned end_in_dir(const char *dir, const unsigned char *tail)
{
   size_t i;
   unsigned n = 0;
   struct dir_listing *list = dir_paths_new(dir, NULL, false, true,
         false, false);
   for (i = 0; list && i < list->size; i++)
      if (end_in_file(list->entries[i].name, tail))
         n++;
   if (list)
      dir_listing_free(list);
   return n;
}

/* An EXACT_SIZE item's cut copy fails, so its worker writes the whole
 * image. The cut stays owed all through that write: a save of the files
 * inside it keeps the end past the item. Held after the rename (4) and
 * before it (2). */
static void test_worker_cut_stays_owed(void)
{
   static const int modes[] = {4, 2};
   unsigned pass;

   for (pass = 0; pass < sizeof(modes) / sizeof(modes[0]); pass++)
   {
      unsigned char file[16];
      struct retro_save_item items[1];
      autosave_t *h;
      int owed;

      fill_bytes(file, sizeof(file), 0xc0);
      start();
      path_mkdir(BLK);
      put(blk_srm, file, sizeof(file));
      items[0]       = buffer_item("srm", blk_srm);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      block_copies(true);
      worker_rename(blk_srm, modes[pass]);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      owed = retro_atomic_load_acquire_int(
            &save_item_files.files[0].file->owed);
      CHECK(owed & (1 << SAVE_BACKUP_CUT),
            "worker_cut_stays_owed: not owed during the write");
      wram[1] = 2;
      save_files();
      retro_atomic_store_release_int(&worker_rename_mode, 0);
      wait_worker_done(h);
      worker_rename(NULL, 0);
      capture(h);
      capture(h);
      block_copies(false);
      wram[2] = 3;
      capture(h);
      capture(h);
      save_files();
      CHECK(     end_in_file(blk_srm, file + 12)
              || end_in_dir(BLK "/backups", file + 12)
              || end_in_dir("cfg/recovery", file + 12),
            "worker_cut_stays_owed: the end lost with no copy");
      autosave_deinit();
   }
}

/* Another payer is inside its copy of the file while the worker's cut
 * copy fails: the worker leaves the file alone. */
static void test_worker_beside_other_copy(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   struct save_file *f;
   autosave_t *h;
   int mark = 1 << (SAVE_BACKUP_CHANGED_ELSEWHERE + SAVE_FILE_PAYING);

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x30);
   put(blk_srm, file, sizeof(file));
   items[0]       = buffer_item("a", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   f = save_file_at(blk_srm);
   retro_atomic_fetch_or_int(&f->owed, mark);
   block_copies(true);
   iram[0] = 0x79;
   autosave_lock();
   autosave_unlock();
   wait_worker_done(h);
   CHECK(holds(blk_srm, file, sizeof(file)),
         "worker_beside_other_copy: written beside the copy");
   retro_atomic_fetch_and_int(&f->owed, ~mark);
   block_copies(false);
   autosave_deinit();
}

/* A worker warns of a copy that keeps failing once, not at each check;
 * a copy made ends the run. */
static void test_worker_warns_once(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   struct save_file *f;
   autosave_t *h;
   unsigned k;
   unsigned before;

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   put(blk_srm, file, sizeof(file));
   items[0]       = buffer_item("srm", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   f      = save_file_at(blk_srm);
   before = logged('W', "Couldn't back up");
   block_copies(true);
   for (k = 0; k < 4; k++)
   {
      wram[0] = (unsigned char)(k + 1);
      capture(h);
      capture(h);
   }
   CHECK(logged('W', "Couldn't back up") - before == 1,
         "worker_warns_once: not one warning for the run");
   block_copies(false);
   wram[0] = 0x55;
   capture(h);
   capture(h);
   CHECK(!(retro_atomic_load_acquire_int(&f->flags) & SAVE_FILE_COPY_WARNED),
         "worker_warns_once: a copy made did not end the run");
   autosave_deinit();
}

/* A save of the files whose cut copy fails writes the whole image with
 * the cut still owed, so no other write can cut the file meanwhile. */
static void test_main_cut_stays_owed(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x30);
   put(blk_srm, file, sizeof(file));
   items[0]       = buffer_item("a", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   iram[0] = 0x79;
   memcpy(want, image(), 12);
   memcpy(want + 12, file + 12, 4);
   block_copies(true);
   write_watched      = save_file_at(blk_srm);
   write_watched_owed = 0;
   CHECK(     event_save_files(true, false, true, true, NULL, NULL)
         && holds(blk_srm, want, sizeof(want)),
         "main_cut_stays_owed: the whole image not written");
   write_watched = NULL;
   CHECK(write_watched_owed & (1 << SAVE_BACKUP_CUT),
         "main_cut_stays_owed: not owed during the write");
   CHECK(     retro_atomic_load_acquire_int(&save_file_at(blk_srm)->owed)
            & (1 << SAVE_BACKUP_CUT),
         "main_cut_stays_owed: not owed after the write");
   block_copies(false);
}

static retro_atomic_int_t retire_returned =
   RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t retire_timed_out =
   RETRO_ATOMIC_INT_INITIALIZER(0);

/* Lets a held rename go when the SET has not returned in 5 s */
static void retire_watchdog(void *data)
{
   unsigned i;
   (void)data;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&retire_returned))
         return;
      retro_sleep(1);
   }
   retro_atomic_store_release_int(&retire_timed_out, 1);
   retro_atomic_store_release_int(&worker_rename_mode, 0);
}

/* An item leaving while its worker is stuck in a write: the SET does
 * not wait for it, and the worker writes the last image after. */
static void test_retire_without_join(void)
{
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *h;
   sthread_t *dog;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   CHECK(worker_named(h),
         "retire_without_join: worker_temp not the worker's temporary");
   wram[2] = 7;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[2] = 8;
   memcpy(last, image(), sizeof(last));
   retro_atomic_store_release_int(&retire_returned, 0);
   retro_atomic_store_release_int(&retire_timed_out, 0);
   dog = sthread_create(retire_watchdog, NULL);
   register_items(NULL, 0);
   retro_atomic_store_release_int(&retire_returned, 1);
   sthread_join(dog);
   CHECK(!retro_atomic_load_acquire_int(&retire_timed_out),
         "retire_without_join: the SET waited for the worker");
   CHECK(     autosave_state.num_retired == 1
         && !save_item_files.num_orphans
         && !retro_atomic_load_acquire_int(&h->exited),
         "retire_without_join: not retired with its last image");
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   CHECK(wait_puts(2) && holds(srm_path, last, 12),
         "retire_without_join: the last image not written");
   retired_gone();
   worker_rename(NULL, 0);
   CHECK(!saved(srm_path), "retire_without_join: written by the main thread");
   autosave_deinit();
}

/* Stopping a worker never allocates: its last image goes to the room
 * kept from its start. A start with no room waits for the next frame
 * start. */
static void test_retire_no_memory(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   worker_rename(srm_path, 0);
   if (!(h = start_autosave(false)))
      return;
   CHECK(worker_named(h),
         "retire_no_memory: worker_temp not the worker's temporary");
   wram[0] = 1;
   fail_malloc_size   = 12;
   fail_save_reallocs = true;
   register_items(NULL, 0);
   fail_malloc_size   = 0;
   fail_save_reallocs = false;
   CHECK(     autosave_state.num_retired == 1
         && !save_item_files.num_orphans,
         "retire_no_memory: not retired with its last image");
   CHECK(wait_puts(1) && holds(srm_path, image(), 12),
         "retire_no_memory: the last image lost");
   retired_gone();
   autosave_deinit();

   start();
   register_items(items, 1);
   event_load_save_files(false);
   fail_save_reallocs = true;
   CHECK(autosave_init(false, 1), "retire_no_memory: autosave_init");
   fail_save_reallocs = false;
   CHECK(!save_item_files.files[0].autosave,
         "retire_no_memory: started with no room to retire it");
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].autosave != NULL,
         "retire_no_memory: not started at the next frame start");
   autosave_deinit();
}

/* One writer per file: the new item's worker starts once the retired
 * one has ended. Its fill took the image that writer still writes. */
static void test_retired_then_new_item(void)
{
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned i;
   if (!retire_held(items, last))
      return;
   CHECK(!memcmp(image(), last, 12),
         "retired_then_new: not filled from the last image");
   CHECK(!exists(srm_path), "retired_then_new: the file changed at the fill");
   for (i = 0; i < 3; i++)
   {
      autosave_check();
      event_save_items_fill(false);
   }
   CHECK(!save_item_files.files[0].autosave, "retired_then_new: two writers");
   retired_release();
   CHECK(holds(srm_path, last, 12) && !saved(srm_path),
         "retired_then_new: the last image not written by its writer");
   event_save_items_fill(false);
   if (!(h = save_item_files.files[0].autosave))
   {
      CHECK(0, "retired_then_new: no new worker");
      autosave_deinit();
      return;
   }
   wait_requested(h);
   h->interval = 0;
   wram[1] = 5;
   capture(h);
   CHECK(wait_puts(2) && holds(srm_path, image(), 12),
         "retired_then_new: the new worker does not write");
   autosave_deinit();
}

/* SAVE_FILES at a file whose retired writer has not taken its last
 * image hands the newer one over in its place (pass 0); while that
 * image is being written, the newer one waits for the next save of the
 * files, which says it is only in memory (pass 1). */
static void test_save_files_hands_to_retired(void)
{
   unsigned char last[12];
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files() && !exists(srm_path),
         "hands_to_retired: written beside its writer");
   retired_release();
   CHECK(holds(srm_path, newer, 12) && !saved(srm_path),
         "hands_to_retired: not handed over");
   autosave_deinit();

   if (!retire_held(items, last))
      return;
   wram[0] = 2;
   CHECK(     !save_files() && event_save_files_in_memory()
         && !event_save_files_held() && !exists(srm_path),
         "hands_to_retired: written while its writer writes, or said saved");
   retired_release();
   CHECK(holds(srm_path, last, 12) && !saved(srm_path),
         "hands_to_retired: the last image not written");
   CHECK(save_files() && holds(srm_path, image(), 12)
         && saved(srm_path) == 1,
         "hands_to_retired: the newer image not written after");
   autosave_deinit();
}

/* An unsynced SAVE_FILES while the retired writer writes its last
 * image: not saved, only in memory; the next save writes it (synced,
 * so no later lane rewrites). */
static void test_explicit_save_refused_retired(void)
{
   unsigned char last[12];
   unsigned char newer[12];
   struct retro_save_item items[1];

   if (!retire_held(items, last))
      return;
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held()
         && !exists(srm_path),
         "explicit_refused_retired: said saved, or not in memory");
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "explicit_refused_retired: the last image not written");
   CHECK(save_files() && holds(srm_path, newer, 12),
         "explicit_refused_retired: the newer image not written after");
   autosave_deinit();
}

/* As explicit_refused_retired, nothing changed: the writer writes this
 * very image, so the save is not refused. Pass 1: a state load's flush,
 * not recovered, its copy owed once the image is written. */
static void test_explicit_save_same_retired(void)
{
   unsigned char last[12];
   char copy[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      if (!retire_held(items, last))
         return;
      notice_num = 0;
      if (pass)
      {
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         CHECK(     !recovered() && !notice_num
               && !event_save_files_in_memory(),
               "explicit_same_retired: the image being written recovered");
      }
      else
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && !event_save_files_in_memory() && !event_save_files_held()
               && !notice_num,
               "explicit_same_retired: the image being written said in "
               "memory");
      retired_release();
      if (pass)
         wram[0] = 2;
      CHECK(save_files() && holds(srm_path, image(), 12),
            "explicit_same_retired: not written after");
      if (pass)
         CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, copy,
                     sizeof(copy)) == 1
               && holds(copy, last, 12),
               "explicit_same_retired: the state load's copy not made");
      autosave_deinit();
   }
}

/* An unsynced SAVE_FILES while the item, gone again, has an image
 * waiting behind its file's retired writer: not saved, only in memory;
 * written once the writer has ended. */
static void test_explicit_save_orphan_retired(void)
{
   unsigned char last[12];
   unsigned char newer[12];
   struct retro_save_item items[1];

   if (!retire_held(items, last))
      return;
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   register_items(NULL, 0);
   CHECK(save_item_files.num_orphans == 1,
         "explicit_orphan_retired: no image waiting");
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held()
         && !image_files(newer, sizeof(newer)),
         "explicit_orphan_retired: said saved, or not in memory");
   retired_release();
   CHECK(save_files() && holds(srm_path, newer, sizeof(newer)),
         "explicit_orphan_retired: not written after");
   autosave_deinit();
}

/* The newest image held by a left-out item's retired writer rather
 * than an orphan: the item back at its file is filled from it, and the
 * writer writes it once. */
static void test_left_out_back_retired(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[1];
   unsigned char older[12];
   unsigned char newest[12];
   autosave_t *h;
   start();
   items[0]       = buffer_item("srm", srm_path);
   items[0].label = "Battery";
   register_items(items, 1);
   event_load_save_files(false);
   worker_rename(srm_path, 0);
   if (!(h = start_autosave(false)))
      return;
   CHECK(worker_named(h),
         "left_out_back_retired: worker_temp not the worker's temporary");
   wram[0] = 1;
   memcpy(older, image(), sizeof(older));
   capture(h);
   CHECK(wait_puts(1) && holds(srm_path, older, 12),
         "left_out_back_retired: not written");
   worker_rename(srm_path, 2);
   wram[0] = 2;
   memcpy(newest, image(), sizeof(newest));
   items[0].path = NULL;
   register_items(items, 1);
   CHECK(     st->num_issues == 1
         && st->issues[0].verdict == RETRO_SAVE_VERDICT_LEFT_OUT
         && !save_item_files.num_orphans
         && autosave_state.num_retired == 1,
         "left_out_back_retired: not left out to its writer");
   wait_rename_held();
   wram[0]       = 3;
   items[0].path = srm_path;
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), newest, sizeof(newest)),
         "left_out_back_retired: not filled from the last image");
   /* Killed here: the file as last written, the newest in the temp. */
   CHECK(holds(srm_path, older, sizeof(older)),
         "left_out_back_retired: the file changed at the fill");
   retired_release();
   CHECK(     holds(srm_path, newest, sizeof(newest)) && save_files()
         && holds(srm_path, newest, sizeof(newest)) && !saved(srm_path),
         "left_out_back_retired: the last image not written once");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !recovered(), "left_out_back_retired: a copy");
   autosave_deinit();
}

/* @path with its name upper-cased in @s */
static void other_spelling(char *s, size_t len, const char *path)
{
   strlcpy(s, path, len);
   upper((char*)path_basename(s));
}

/* Two spellings of one name: one file where case is ignored, and the
 * retired writer of one takes the other's image; two files elsewhere,
 * each written at once by its own writer. */
static void test_retired_other_spelling(void)
{
   char upper_path[PATH_MAX_LENGTH];
   unsigned char last[12];
   struct retro_save_item items[1];
   start();
   other_spelling(upper_path, sizeof(upper_path), srm_path);
   items[0] = buffer_item("srm", upper_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(upper_path, 2);
   wram[0] = 1;
   memcpy(last, image(), sizeof(last));
   items[0].path = srm_path;
   register_items(items, 1);
   wait_rename_held();
   event_save_items_fill(false);
   wram[0] = 2;
#if defined(_WIN32) || defined(__APPLE__)
   CHECK(     !save_files() && event_save_files_in_memory()
         && !saved(srm_path),
         "other_spelling: written beside the other spelling's writer, or "
         "said saved");
#else
   CHECK(save_files(), "other_spelling: save failed");
   CHECK(holds(srm_path, image(), 12) && saved(srm_path) == 1,
         "other_spelling: another file not written at once");
#endif
   retired_release();
   CHECK(save_files() && holds(srm_path, image(), 12),
         "other_spelling: the newer image not last");
#if !defined(_WIN32) && !defined(__APPLE__)
   CHECK(holds(upper_path, last, 12) && saved(srm_path) == 1,
         "other_spelling: one file written over the other");
#endif
   autosave_deinit();
}

/* A fill from an image not on disk yet. Pass 0, an orphan's: the
 * item's worker writes it at its first check. Pass 1, a retired
 * writer's last image: that writer still writes it, once. Pass 2, that
 * image refused by a blob: copied (unreadable) before the blob's
 * write, and shown once; while it waits behind an older image (pass
 * 3), a save of the files does not put the blob in its place. */
static void test_waiting_image(void)
{
   unsigned char want[12];
   unsigned char old[12];
   struct retro_save_item items[2];
   autosave_t *h;
   unsigned early;

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(     !memcmp(image(), want, sizeof(want))
         && !save_item_files.num_orphans,
         "waiting_image: not filled from the orphan");
   worker_rename(srm_path, 0);
   if (!(h = start_autosave(false)))
      return;
   CHECK(worker_named(h),
         "waiting_image: worker_temp not the worker's temporary");
   capture(h);
   CHECK(wait_puts(1) && holds(srm_path, want, 12) && !saved(srm_path),
         "waiting_image: the orphan's image not written by the worker");
   autosave_deinit();

   if (!retire_held(items, want))
      return;
   CHECK(!memcmp(image(), want, sizeof(want)) && !exists(srm_path),
         "waiting_image: not filled from the writer's last image");
   retired_release();
   CHECK(     holds(srm_path, want, 12) && save_files()
         && !saved(srm_path),
         "waiting_image: the writer's last image not written once");
   autosave_deinit();

   memset(old, 0x21, sizeof(old));
   for (early = 0; early < 2; early++)
   {
      start();
      put(sav_path, old, sizeof(old));
      items[0] = buffer_item("a", sav_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      worker_rename(sav_path, 2);
      if (early)
      {
         wram[1] = 0x45;
         autosave_lock();
         autosave_unlock();
         wait_rename_held();
      }
      wram[1] = 0x46;
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      wait_rename_held();
      items[1] = blob_item("b", sav_path);
      register_items(items + 1, 1);
      memcpy(blob_state, "keep", 4);
      blob_len    = 4;
      blob_refuse = true;
      event_save_items_fill(false);
      blob_refuse = false;
      CHECK(blob_len == 4 && !memcmp(blob_state, "keep", 4),
            "waiting_image: the refused image taken");
      if (early)
         CHECK(     !save_files() && event_save_files_in_memory()
               && holds(sav_path, old, sizeof(old)),
               "waiting_image: written beside its writer, or said saved");
      retired_release();
      CHECK(holds(sav_path, want, 12),
            "waiting_image: the writer's refused image not written");
      CHECK(save_files() && holds(sav_path, "keep", 4),
            "waiting_image: the blob not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
            && holding(BACKUPS, want, sizeof(want)) == 1,
            "waiting_image: the refused image not copied");
      CHECK(     notices(MSG_SAVE_FILE_UNREADABLE) == 1 && !recovered()
            && !errors(), "waiting_image: not shown once");
      autosave_deinit();
   }
}

/* An item at one spelling of a file, the image waiting at another: an
 * orphan's (pass 0) or a retired writer's last image (pass 1). Where
 * case is ignored the item is filled from it; elsewhere they are two
 * files. */
static void test_waiting_other_spelling(void)
{
   char upper_path[PATH_MAX_LENGTH];
   unsigned char want[12];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      other_spelling(upper_path, sizeof(upper_path), srm_path);
      put(upper_path, image(), 12);
      items[0] = buffer_item("srm", upper_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (pass)
      {
         if (!start_autosave(false))
            return;
         worker_rename(upper_path, 2);
      }
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].path = srm_path;
      register_items(items, 1);
      if (pass)
         wait_rename_held();
      wram[1] = 0x55;
      event_save_items_fill(false);
#if defined(_WIN32) || defined(__APPLE__)
      CHECK(!memcmp(image(), want, sizeof(want)),
            "waiting_other_spelling: not filled from the waiting image");
#else
      CHECK(memcmp(image(), want, sizeof(want)) != 0,
            "waiting_other_spelling: filled from another file's image");
#endif
      wram[2] = 0x66;
      if (pass)
         retired_release();
      CHECK(save_files() && holds(srm_path, image(), 12),
            "waiting_other_spelling: the item not written");
#if !defined(_WIN32) && !defined(__APPLE__)
      CHECK(holds(upper_path, want, 12),
            "waiting_other_spelling: the waiting image not written");
#endif
      autosave_deinit();
   }
}

/* Another format at a file whose retired writer has not taken the old
 * type's last image: that image is written, then copied before the new
 * type's first write. A save of the files before it is written (pass
 * 1) waits behind it. */
static void test_retired_type_change(void)
{
   unsigned char old[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   unsigned pass;

   memset(old, 0x21, sizeof(old));
   for (pass = 0; pass < 3; pass++)
   {
      start();
      put(sav_path, old, sizeof(old));
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      /* An older image held in its rename: the last waits untaken */
      worker_rename(sav_path, 2);
      wram[1] = 0x45;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      wram[1] = 0x46;
      memcpy(last, image(), sizeof(last));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      /* Registered again: the file's record still owes the copy */
      if (pass == 2)
         register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!memcmp(image(), last, sizeof(last)),
            "retired_type_change: not filled from the last image");
      wram[2] = 9;
      if (pass == 1)
         CHECK(     !save_files() && event_save_files_in_memory()
               && holds(sav_path, old, sizeof(old)),
               "retired_type_change: written beside its writer, or said saved");
      retired_release();
      CHECK(holds(sav_path, last, sizeof(last)),
            "retired_type_change: the last image not written");
      CHECK(save_files() && holds(sav_path, image(), 12),
            "retired_type_change: not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, last, sizeof(last)) == 1,
            "retired_type_change: the copy is not the last image");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !recovered()
            && !errors(), "retired_type_change: not shown once");
      autosave_deinit();
   }
}

/* @h's held rename let go and its thread ended; it stays retired
 * until the next check frees it. */
static void writer_ended(autosave_t *h)
{
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   sthread_join(h->thread);
   h->thread = NULL;
   worker_rename(NULL, 0);
}

/* Two type changes while the oldest type's retired writer still
 * writes its last image (pass 0), has written it and not yet been
 * freed (pass 1), or has been freed (pass 2): the middle type's image
 * waits to be copied, and the file owes a copy of the oldest. Once the
 * writer is freed, a save copies the middle image, then the file,
 * each named, before it writes the newest. */
static void test_two_type_changes_retired(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char a1[12];
      unsigned char b1[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(sav_path, 2);
      wram[1] = 0x44;
      memcpy(a1, image(), sizeof(a1));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      wait_rename_held();
      event_save_items_fill(false);
      wram[2] = 9;
      memcpy(b1, image(), sizeof(b1));
      if (pass)
         writer_ended(h);
      if (pass == 2)
         retired_gone();
      items[0].id     = "c";
      items[0].format = "core:c";
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(     save_item_files.num_orphans == 1
            && save_item_files.orphans[0].copy_only,
            "two_changes_retired: the middle image not kept to copy");
      wram[3] = 5;
      if (!pass)
      {
         CHECK(     !save_files() && event_save_files_in_memory()
               && save_item_files.num_orphans == 1
               && autosave_state.num_retired == 1,
               "two_changes_retired: copied or written beside the writer");
         writer_ended(h);
      }
      autosave_deinit();
      CHECK(holds(sav_path, a1, sizeof(a1)),
            "two_changes_retired: the oldest type's last image not written");
      CHECK(     save_files() && !save_item_files.num_orphans
            && holds(sav_path, image(), 12),
            "two_changes_retired: newest not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
            && holding(BACKUPS, a1, sizeof(a1)) == 1
            && holding(BACKUPS, b1, sizeof(b1)) == 1,
            "two_changes_retired: an old type's image not copied");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 2 && !recovered()
            && !errors(), "two_changes_retired: a copy not named once");
   }
}

/* test_flag_change_tail with a worker: its writes and its last image
 * keep the end, renamed before the successor's fill reads the file
 * (pass 0), or taken by that fill while the worker still writes it
 * (pass 1). */
static void test_flag_change_tail_worker(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xa0);
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      start();
      put(srm_path, file, sizeof(file));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "flag_tail_worker: not loaded");
      if (!(h = start_autosave(false)))
         return;
      memcpy(want, file, sizeof(want));
      wram[0] = want[0] = 1;
      capture(h);
      CHECK(holds(srm_path, want, 16),
            "flag_tail_worker: the worker dropped the end");
      wram[2] = want[2] = 3;
      if (pass)
         worker_rename(srm_path, 2);
      items[0].flags = RETRO_SAVE_FLAG_RAW_ONLY;
      register_items(items, 1);
      CHECK(     autosave_state.num_retired == 1
            && !save_item_files.num_orphans,
            "flag_tail_worker: no last image for its writer");
      if (pass)
      {
         wait_rename_held();
         event_save_items_fill(false);
         CHECK(!memcmp(image(), want, 12),
               "flag_tail_worker: not filled from the last image");
      }
      retired_release();
      CHECK(holds(srm_path, want, 16),
            "flag_tail_worker: the last image lost the end");
      event_save_items_fill(false);
      memcpy(want, image(), 12);
      wram[1] = want[1] = 2;
      CHECK(save_files() && holds(srm_path, want, 16),
            "flag_tail_worker: the successor lost the end");
      CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) && !errors(),
            "flag_tail_worker: a copy or an error");
      autosave_deinit();
   }
}

/* An EXACT_SIZE item's worker drops the end once the file is copied
 * for the cut. A cut owed while it writes gets its own copy once that
 * write lands, at its next check (pass 0) or by the last image of the
 * item leaving (pass 1): the first copy predates it. */
static void test_copy_owed_again(void)
{
   unsigned char file[16];
   unsigned char want[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x20);
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      start();
      put(sav_path, file, sizeof(file));
      items[0]       = buffer_item("a", sav_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      /* Held renaming its first write, made after the cut's copy */
      worker_rename(sav_path, 2);
      iram[0] = 0x77;
      memcpy(want, image(), sizeof(want));
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
            && holds(newest, file, 16),
            "copy_owed_again: the end dropped without its copy");
      items[0].num_segments = 1;
      register_items(items, 1);
      if (pass)
      {
         register_items(NULL, 0);
         retired_release();
      }
      else
      {
         retro_atomic_store_release_int(&worker_rename_mode, 0);
         wait_worker_done(h);
         worker_rename(NULL, 0);
         CHECK(holds(sav_path, want, 12),
               "copy_owed_again: the first write lost");
         capture(h);
         capture(h);
      }
      CHECK(holds(sav_path, want, 8),
            "copy_owed_again: the second cut not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 2
            && holding(BACKUPS, want, 12) == 1,
            "copy_owed_again: the second cut without its own copy");
      CHECK(!recovered() && !errors(), "copy_owed_again: an error");
      autosave_deinit();
   }
}

/* After the copy a type change owed, a cut whose copy fails keeps the
 * end in the worker too, as SAVE_FILES does: the progress lands and
 * the copy stays owed until it can be made. */
static void test_copy_then_cut(void)
{
   unsigned char file[12];
   unsigned char want[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x30);
   put(blk_flash, file, sizeof(file));
   items[0]        = buffer_item("a", blk_flash);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   items[0].id     = "b";
   items[0].format = "core:b";
   items[0].flags  = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_save_items_fill(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] ^= 0xff;
   capture(h);
   capture(h);
   CHECK(     copies(BLK "/backups", SAVE_BACKUP_CORE_CHANGED, newest,
                 sizeof(newest)) == 1
         && holds(newest, file, 12) && holds(blk_flash, image(), 12),
         "copy_then_cut: not written after the type change's copy");
   items[0].num_segments = 1;
   register_items(items, 1);
   clear_dir(BLK "/backups");
   path_rmdir(BLK "/backups");
   block_copies(true);
   wram[1] ^= 0xff;
   memcpy(want, image(), sizeof(want));
   capture(h);
   capture(h);
   CHECK(holds(blk_flash, want, 12),
         "copy_then_cut: the progress lost while the cut's copy fails");
   CHECK(!recovered() && !errors(), "copy_then_cut: recovered or an error");
   block_copies(false);
   wram[2] ^= 0xff;
   capture(h);
   capture(h);
   CHECK(     holds(blk_flash, image(), 8)
         && copies(BLK "/backups", SAVE_BACKUP_CUT, newest, sizeof(newest))
            == 1
         && holds(newest, want, 12),
         "copy_then_cut: not cut once copied");
   autosave_deinit();
}

static void wait_exited(autosave_t *h)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&h->exited))
         return;
      retro_sleep(1);
   }
   CHECK(0, "the retired writer did not end");
}

/* A retired writer whose last image's copy cannot be made leaves that
 * debt on its file: the image goes to a recovery file once, and the
 * next writer of the file, an item registered there after the writer
 * ended, makes the copy before it writes; until then the file is
 * kept. That item's worker starts once the writer is reaped. */
static void test_retired_copy_passes(void)
{
   unsigned char old[12];
   unsigned char ext[16];
   unsigned char last[12];
   unsigned char want[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   memset(old, 0x21, sizeof(old));
   memset(ext, 0x5a, sizeof(ext));
   put(blk_srm, old, sizeof(old));
   items[0] = buffer_item("a", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   block_copies(true);
   /* Another program writes the file; then the item leaves. */
   put(blk_srm, ext, sizeof(ext));
   wram[0] = 1;
   memcpy(last, image(), sizeof(last));
   register_items(NULL, 0);
   wait_exited(h);
   CHECK(     holds(blk_srm, ext, sizeof(ext))
         && holding("cfg/recovery", last, sizeof(last)) == 1,
         "retired_copy_passes: the last image not recovered");
   /* Registered again before the reap */
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), ext, 12),
         "retired_copy_passes: not filled from the file");
   CHECK(!save_item_files.files[0].autosave,
         "retired_copy_passes: a worker beside the retired writer");
   wram[1] = 2;
   memcpy(want, image(), 12);
   memcpy(want + 12, ext + 12, 4);
   CHECK(!save_files() && holds(blk_srm, ext, sizeof(ext)),
         "retired_copy_passes: written over without its copy");
   CHECK(     holding("cfg/recovery", want, sizeof(want)) == 1
         && recovered() == 2,
         "retired_copy_passes: not recovered once each");
   autosave_check();
   CHECK(!autosave_state.num_retired, "retired_copy_passes: not reaped");
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].autosave != NULL,
         "retired_copy_passes: no worker once reaped");
   block_copies(false);
   wram[2] = want[2] = 3;
   CHECK(save_files() && holds(blk_srm, want, sizeof(want)),
         "retired_copy_passes: not written once copied");
   CHECK(     copies(BLK "/backups", SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
                 sizeof(newest)) == 1
         && holds(newest, ext, sizeof(ext)) && recovered() == 2,
         "retired_copy_passes: the copy is not the file it kept");
   autosave_deinit();
}

/* A save of the files while a retired writer writes its last image,
 * after the copy that image owed, writes nothing beside it: the copy
 * holds the file before that image, and the newer image is written at
 * the next save of the files, with no second copy. */
static void test_save_files_retired_copy(void)
{
   unsigned char old[12];
   unsigned char zero[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   memset(old, 0x21, sizeof(old));
   memset(zero, 0, sizeof(zero));
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   /* The core blanks its save, and the item leaves: its last image
    * owes a blanked copy and is held in its rename. */
   worker_rename(sav_path, 2);
   wram[0] = 1;
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   register_items(NULL, 0);
   wait_rename_held();
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), zero, sizeof(zero)),
         "save_files_retired_copy: not filled from the last image");
   wram[1] = 7;
   CHECK(     !save_files() && event_save_files_in_memory()
         && holds(sav_path, old, sizeof(old)),
         "save_files_retired_copy: written beside its writer, or said saved");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, newest, sizeof(newest))
            == 1
         && holds(newest, old, sizeof(old)),
         "save_files_retired_copy: the copy is not the file before");
   retired_release();
   CHECK(holds(sav_path, zero, sizeof(zero)),
         "save_files_retired_copy: the last image not written");
   CHECK(save_files() && holds(sav_path, image(), 12),
         "save_files_retired_copy: the newer image not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && !recovered() && !errors(),
         "save_files_retired_copy: copied again, recovered or an error");
   autosave_deinit();
}

/* A registration from retro_run() is reaped before the next fill: the
 * retired writer's last image, whose copy failed, is in a recovery
 * file of its own, and the new item, filled from the file, recovers
 * its own failed write to another. */
static void test_reap_before_fill(void)
{
   unsigned char old[12];
   unsigned char ext[16];
   unsigned char last[12];
   unsigned char want[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   memset(old, 0x21, sizeof(old));
   memset(ext, 0x5a, sizeof(ext));
   put(blk_srm, old, sizeof(old));
   items[0] = buffer_item("a", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   block_copies(true);
   put(blk_srm, ext, sizeof(ext));
   wram[0] = 1;
   memcpy(last, image(), sizeof(last));
   /* Another item at the file in its place */
   items[0].flags = RETRO_SAVE_FLAG_RAW_ONLY;
   register_items(items, 1);
   wait_exited(h);
   autosave_check();
   CHECK(!autosave_state.num_retired, "reap_before_fill: not reaped");
   event_save_items_fill(false);
   CHECK(!memcmp(image(), ext, 12),
         "reap_before_fill: not filled from the file");
   wram[3] = 7;
   memcpy(want, image(), 12);
   memcpy(want + 12, ext + 12, 4);
   autosave_deinit();
   CHECK(!save_files() && holds(blk_srm, ext, sizeof(ext)),
         "reap_before_fill: written over without its copy");
   CHECK(     holding("cfg/recovery", last, sizeof(last)) == 1
         && holding("cfg/recovery", want, sizeof(want)) == 1
         && recovered() == 2,
         "reap_before_fill: an image not in a recovery file of its own");
}

/* A blob at the file refuses a retired writer's last image, which then
 * owes its copy; with copies failing, that image and the blob's own
 * failed write each reach a recovery file of their own, and the file
 * keeps the write before. Pass 1 registers again from inside
 * blob_load(). */
static void test_retired_take_refused(void)
{
   unsigned char old[12];
   unsigned char held[12];
   unsigned char zero[12];
   struct retro_save_item items[1];
   struct retro_save_item blob;
   unsigned pass;

   memset(old, 0x21, sizeof(old));
   memset(zero, 0, sizeof(zero));
   for (pass = 0; pass < 2; pass++)
   {
      start();
      path_mkdir(BLK);
      put(blk_srm, old, sizeof(old));
      items[0] = buffer_item("a", blk_srm);
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      /* An earlier write held in its rename; the core then blanks its
       * save and the blob takes the file. */
      worker_rename(blk_srm, 2);
      wram[0] = 1;
      memcpy(held, image(), sizeof(held));
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      memset(wram, 0, sizeof(wram));
      memset(iram, 0, sizeof(iram));
      block_copies(true);
      blob = blob_item("c", blk_srm);
      register_items(&blob, 1);
      memcpy(blob_state, "keep", 4);
      blob_len    = 4;
      blob_refuse = true;
      if (pass)
      {
         blob_reregister = true;
         rereg_items     = &blob;
         rereg_n         = 1;
      }
      event_save_items_fill(false);
      CHECK(blob_len == 4 && !memcmp(blob_state, "keep", 4),
            "retired_take_refused: the blob took the last image");
      blob_refuse = false;
      retired_release();
      CHECK(     holds(blk_srm, held, sizeof(held))
            && holding("cfg/recovery", zero, sizeof(zero)) == 1,
            "retired_take_refused: the last image not recovered");
      CHECK(!save_files() && holds(blk_srm, held, sizeof(held)),
            "retired_take_refused: written over without its copy");
      CHECK(     holding("cfg/recovery", "keep", 4) == 1
            && recovered() == 2,
            "retired_take_refused: an image not in a recovery file of its own");
      autosave_deinit();
   }
}

/* As test_given_back_unsized(), the item's last image written by its
 * writer: save RAM's own autosave, started once it reports a size
 * again, copies that image before its first write cuts the file. */
static void test_given_back_unsized_worker(void)
{
   char newest[PATH_MAX_LENGTH];
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *r;

   start();
   legacy_size = 4;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   wram[0] = 1;
   save_files();
   wram[0] = 2;
   memcpy(last, image(), sizeof(last));
   no_ram = true;
   register_items(NULL, 0);
   retired_gone();
   autosave_check();
   CHECK(     holds(srm_path, last, sizeof(last))
         && !autosave_state.list[0]
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_unsized_worker: the last image not written alone");
   no_ram = false;
   memset(legacy_ram, 9, sizeof(legacy_ram));
   autosave_check();
   if (!(r = autosave_state.list[0]))
   {
      CHECK(0, "given_back_unsized_worker: save RAM's autosave not started");
      autosave_deinit();
      return;
   }
   wait_requested(r);
   r->interval = 0;
   capture(r);
   CHECK(holds(srm_path, legacy_ram, 4),
         "given_back_unsized_worker: save RAM not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, last, sizeof(last)),
         "given_back_unsized_worker: the last image cut without a copy");
   legacy_ram[0] = 10;
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   CHECK(     holds(srm_path, legacy_ram, 4)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "given_back_unsized_worker: copied again");
   autosave_deinit();
}

/* A departed item's file is owned while its writer, retired with the
 * item's last image, is open, and not once that writer is freed. */
static void test_ownership_retired(void)
{
   struct retro_save_item items[1];

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   register_items(NULL, 0);
   wait_rename_held();
   CHECK(     !save_item_files.num_orphans
         && autosave_state.num_retired == 1
         && content_savefile_is_live(srm_path),
         "ownership_retired: a retired writer's file not owned");
   retired_release();
   CHECK(!content_savefile_is_live(srm_path),
         "ownership_retired: owned once its writer is freed");
   autosave_deinit();
}

/* A twelve-byte item at the .srm in save RAM's place, written once by
 * its worker (@older), then gone from the set while that worker is
 * held renaming its last image (@last). Save RAM is as long. */
static autosave_t *given_back_held(struct retro_save_item *items,
      unsigned char *older, unsigned char *last)
{
   autosave_t *h;
   start();
   legacy_size = 12;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return NULL;
   wram[0] = 1;
   memcpy(older, image(), 12);
   capture(h);
   worker_rename(srm_path, 2);
   wram[0] = 2;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   memset(legacy_ram, 9, sizeof(legacy_ram));
   if (!holds(srm_path, older, 12))
   {
      CHECK(0, "given_back_held: the older image not written");
      retired_release();
      autosave_deinit();
      return NULL;
   }
   return h;
}

/* Save RAM given back while the item's writer still writes its last
 * image: no save of the files writes it beside that writer, and the
 * first one after the image has landed does. */
static void test_given_back_held(void)
{
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   unsigned i;

   if (!given_back_held(items, older, last))
      return;
   for (i = 0; i < 3; i++)
   {
      save_files();
      autosave_check();
   }
   CHECK(holds(srm_path, older, 12) && !autosave_state.list[0],
         "given_back_held: save RAM written beside the item's writer");
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "given_back_held: the last image not written");
   save_files();
   CHECK(holds(srm_path, legacy_ram, 12),
         "given_back_held: save RAM not written after");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, 12) == 1 && !errors(),
         "given_back_held: the last image not copied once, or an error");
   autosave_deinit();
}

/* An unsynced SAVE_FILES while save RAM, given back, waits for the
 * departed item's writer: not saved, only in memory; the first save
 * after the writer has ended writes it. */
static void test_explicit_save_given_back(void)
{
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   /* Save RAM the item replaces is no image of the game's */
   start();
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(!event_save_files_in_memory() && holds(srm_path, image(), 12),
         "explicit_given_back: replaced save RAM said in memory");

   if (!given_back_held(items, older, last))
      return;
   CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
         && event_save_files_in_memory() && !event_save_files_held()
         && holds(srm_path, older, 12),
         "explicit_given_back: said saved, or not in memory");
   retired_release();
   save_files();
   CHECK(holds(srm_path, legacy_ram, 12) && !event_save_files_in_memory(),
         "explicit_given_back: save RAM not written after");
   autosave_deinit();
}

/* An unsynced SAVE_FILES while save RAM, reported only after the fill,
 * is at an item's file that names no memory: no file holds it, so each
 * save says it is only in memory. */
static void test_explicit_save_late_memory(void)
{
   struct retro_save_item items[1];
   unsigned i;
   start();
   path_init_savefile_rtc(srm_path);
   set_savefile = srm_path;
   late_rtc     = true;
   no_ram       = true;
   items[0]     = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   no_ram       = false;
   for (i = 0; i < 2; i++)
   {
      wram[0] = 0x11 + i;
      memset(legacy_ram, 0x5a + i, sizeof(legacy_ram));
      CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
            && event_save_files_in_memory() && !event_save_files_held()
            && holds(srm_path, image(), 12),
            "explicit_late_memory: said saved, or not in memory");
   }
   CHECK(logged('W', "reported only now") == 1,
         "explicit_late_memory: not logged once");
}

/* A state load while save RAM, given back, waits for the departed
 * item's writer: save RAM goes to a recovery file, and the item's last
 * image is copied before the loaded state's save RAM replaces it. */
static void test_given_back_state_load(void)
{
   unsigned char older[12];
   unsigned char last[12];
   unsigned char pre[12];
   struct retro_save_item items[2];
   autosave_t *r;

   if (!given_back_held(items, older, last))
      return;
   memset(legacy_ram, 9, 12);
   memcpy(pre, legacy_ram, 12);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   memset(legacy_ram, 3, 12);
   CHECK(holding(BACKUPS, pre, 12) == 1,
         "given_back_state_load: save RAM not recovered");
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "given_back_state_load: the last image not written");
   autosave_check();
   if (!(r = autosave_state.list[0]))
   {
      CHECK(0, "given_back_state_load: save RAM's autosave not started");
      autosave_deinit();
      return;
   }
   wait_requested(r);
   r->interval = 0;
   capture(r);
   capture(r);
   CHECK(holds(srm_path, legacy_ram, 12),
         "given_back_state_load: the loaded save RAM not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1
         && holding(BACKUPS, last, 12) == 1,
         "given_back_state_load: the last image not copied");
   autosave_deinit();

   /* Retired by the next item, save RAM is no image of the game's */
   start();
   legacy_size = 12;
   path_init_savefile_rtc(srm_path);
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(r = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(r);
   worker_rename(srm_path, 2);
   wram[0]                = 2;
   items[1]               = buffer_item("next", a_sav);
   items[1].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items + 1, 1);
   wait_rename_held();
   memset(legacy_ram, 9, 12);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(!holding(BACKUPS, pre, 12),
         "given_back_state_load: retired save RAM recovered");
   retired_release();
   autosave_deinit();
}

/* Save RAM's own autosave, off while an item held its place, starts
 * once that item's last image has landed and writes its first copy,
 * changed or not; it writes nothing while an item has the file again,
 * or while that item's writer writes its last image. */
static void test_given_back_autosave(void)
{
   unsigned char older[12];
   unsigned char last[12];
   unsigned char was[12];
   struct retro_save_item items[1];
   autosave_t *r;

   if (!given_back_held(items, older, last))
      return;
   autosave_check();
   CHECK(!autosave_state.list[0],
         "given_back_autosave: started beside the item's writer");
   retired_release();
   autosave_check();
   if (!(r = autosave_state.list[0]))
   {
      CHECK(0, "given_back_autosave: not started once given back");
      autosave_deinit();
      return;
   }
   wait_requested(r);
   r->interval = 0;
   capture(r);
   CHECK(holds(srm_path, legacy_ram, 12),
         "given_back_autosave: its first copy not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, 12) == 1,
         "given_back_autosave: the last image not copied once");
   legacy_ram[0] = 8;
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   CHECK(holds(srm_path, legacy_ram, 12),
         "given_back_autosave: a change not written");
   memcpy(was, legacy_ram, sizeof(was));

   /* The item back in its place */
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].autosave && !memcmp(image(), was, 12),
         "given_back_autosave: the item not back");
   legacy_ram[0] = 7;
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   CHECK(holds(srm_path, was, 12),
         "given_back_autosave: save RAM autosaved over the item's file");

   /* Gone again, its writer held renaming its last image */
   worker_rename(srm_path, 2);
   wram[0] = 5;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   CHECK(holds(srm_path, was, 12),
         "given_back_autosave: save RAM autosaved beside the item's writer");
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "given_back_autosave: the last image not written");
   autosave_check();
   r = autosave_state.list[0];
   wait_requested(r);
   r->interval = 0;
   capture(r);
   CHECK(holds(srm_path, legacy_ram, 12) && !errors(),
         "given_back_autosave: save RAM not written after");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 2
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 2
         && holding(BACKUPS, last, 12) == 1,
         "given_back_autosave: the second last image not copied once");
   autosave_deinit();
}

/* A subsystem memory, its type past any bit mask, given back: autosave
 * started again from the settings writes its first copy, changed or
 * not, as it does for save RAM. */
static void test_given_back_reinit_subsystem(void)
{
   char slot[PATH_MAX_LENGTH];
   unsigned char last[12];
   struct retro_save_item items[1];
   union string_list_elem_attr attr;
   autosave_t *h;
   autosave_t *r;

   fill_pathname_join(slot, dir_s, "game.sub", sizeof(slot));
   start();
   attr.i = SUB_MEMORY;
   string_list_append(task_save_files, slot, attr);
   legacy_size            = 12;
   items[0]               = buffer_item("sub", slot);
   items[0].legacy_memory = SUB_MEMORY;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   worker_rename(slot, 2);
   wram[0] = 2;
   memcpy(last, image(), 12);
   register_items(NULL, 0);
   wait_rename_held();
   memset(legacy_ram, 9, sizeof(legacy_ram));
   retired_release();
   CHECK(holds(slot, last, 12),
         "given_back_subsystem: the last image not written");
   autosave_deinit();
   CHECK(autosave_init(false, 1), "given_back_subsystem: autosave_init");
   if (!(r = autosave_state.list[0]))
   {
      CHECK(0, "given_back_subsystem: the memory's autosave not started");
      autosave_deinit();
      return;
   }
   wait_requested(r);
   r->interval = 0;
   capture(r);
   CHECK(holds(slot, legacy_ram, 12),
         "given_back_subsystem: its first copy not written");
   autosave_deinit();
}

/* Nothing given back: a save the load left alone stays as it is at
 * autosave's first check, whatever the heap held. */
static void test_given_back_starts_clear(void)
{
   void *dirty[8];
   unsigned i;
   autosave_t *r;
   start();
   legacy_size = 12;
   path_init_savefile_rtc(srm_path);
   put(srm_path, "ABCDEFGHIJKL", 12);
   for (i = 0; i < 8; i++)
      if ((dirty[i] = malloc(sizeof(struct save_file))))
         memset(dirty[i], 1, sizeof(struct save_file));
   for (i = 0; i < 8; i++)
      free(dirty[i]);
   event_load_save_files(true);
   if (!autosave_init(false, 1) || !(r = autosave_state.list[0]))
   {
      CHECK(0, "given_back_clear: autosave not started");
      return;
   }
   wait_requested(r);
   r->interval = 0;
   for (i = 0; i < 4; i++)
      capture(r);
   CHECK(holds(srm_path, "ABCDEFGHIJKL", 12),
         "given_back_clear: an unchanged save written");
   autosave_deinit();
}

/* Autosave started again from the settings after save RAM was given
 * back writes its first copy, changed or not, and nothing while a
 * departed item's image still waits for the file: restarted once the
 * item's writer has ended (pass 0), after save RAM's own autosave
 * started (1), and while the item's last image waits with no writer
 * (2). */
static void test_given_back_reinit(void)
{
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *r;
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      if (pass < 2)
      {
         if (!given_back_held(items, older, last))
            return;
         retired_release();
      }
      else
      {
         start();
         legacy_size = 12;
         path_init_savefile_rtc(srm_path);
         items[0]               = buffer_item("srm", srm_path);
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
         register_items(items, 1);
         event_load_save_files(false);
         wram[0] = 1;
         memcpy(older, image(), 12);
         save_files();
         wram[0] = 2;
         memcpy(last, image(), 12);
         register_items(NULL, 0);
         memset(legacy_ram, 9, sizeof(legacy_ram));
         CHECK(save_item_files.num_orphans == 1,
               "given_back_reinit: the last image not waiting");
      }
      if (pass == 1)
      {
         autosave_check();
         if ((r = autosave_state.list[0]))
            wait_requested(r);
         else
            CHECK(0, "given_back_reinit: not started once given back");
      }
      autosave_deinit();
      CHECK(autosave_init(false, 1), "given_back_reinit: autosave_init");
      if (pass == 2)
      {
         if ((r = autosave_state.list[0]))
         {
            wait_requested(r);
            r->interval = 0;
            capture(r);
         }
         CHECK(holds(srm_path, older, 12),
               "given_back_reinit: save RAM written before the waiting image");
         save_files();
         CHECK(     !save_item_files.num_orphans
               && holds(srm_path, legacy_ram, 12),
               "given_back_reinit: not written at the save of the files");
         autosave_check();
      }
      else
         CHECK(holds(srm_path, last, 12),
               "given_back_reinit: the last image not written");
      if (!(r = autosave_state.list[0]))
      {
         CHECK(0, "given_back_reinit: save RAM's autosave not started");
         autosave_deinit();
         continue;
      }
      wait_requested(r);
      r->interval = 0;
      capture(r);
      CHECK(holds(srm_path, legacy_ram, 12),
            "given_back_reinit: its first copy not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
            && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && holding(BACKUPS, last, 12) == 1 && !errors(),
            "given_back_reinit: the last image not copied once, or an error");
      autosave_deinit();
   }
}

/* The item's writer ended by the deinit, not a frame's check: its last
 * image is still what save RAM's first write copies. */
static void test_given_back_deinit(void)
{
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   if (!given_back_held(items, older, last))
      return;
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   autosave_deinit();
   worker_rename(NULL, 0);
   CHECK(holds(srm_path, last, 12),
         "given_back_deinit: the last image not written");
   save_files();
   CHECK(holds(srm_path, legacy_ram, 12),
         "given_back_deinit: save RAM not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, 12) == 1,
         "given_back_deinit: the last image not copied once");
}

/* The item back while its retired writer still writes its last image:
 * save RAM stays retired, so that writer's end owes no copy. */
static void test_given_back_returns_worker(void)
{
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   if (!given_back_held(items, older, last))
      return;
   register_items(items, 1);
   event_save_items_fill(false);
   retired_release();
   wram[0] = 3;
   save_files();
   CHECK(     holds(srm_path, image(), 12)
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "given_back_returns_worker: copied with save RAM retired again");
   autosave_deinit();
}

/* The retired writer's last image landed and its debt was withdrawn
 * for an item the fill's check then leaves out: that image is copied
 * once before save RAM's first write. */
static void test_left_out_at_fill_worker(void)
{
   char rtc[PATH_MAX_LENGTH];
   unsigned char older[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   if (!given_back_held(items, older, last))
      return;
   set_savefile = srm_path;
   fill_pathname(rtc, srm_path, ".rtc", sizeof(rtc));
   items[0]               = buffer_item("late", rtc);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   retired_release();
   CHECK(holds(srm_path, last, sizeof(last)),
         "left_out_fill_worker: the last image not written");
   late_rtc = true;
   event_save_items_fill(false);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   save_files();
   CHECK(holds(srm_path, legacy_ram, 12),
         "left_out_fill_worker: save RAM not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1,
         "left_out_fill_worker: the last image not copied once");
   autosave_deinit();
}

/* An item leaving with no image while its worker writes the held
 * recovery file: the image that worker holds stays, and save RAM,
 * given back, is held in a file of its own. */
static void left_out_worker_keeps_held(unsigned how)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0]               = blob_item("flash", blk_srm);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "left_out_worker_held: the image not held");
   recovery_open_hold(true);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   autosave_check();
   wait_open_held();
   leave_no_image(items, how);
   recovery_open_hold(false);
   retired_gone();
   memset(legacy_ram, 9, sizeof(legacy_ram));
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "left_out_worker_held: save RAM's write replaced the held image");
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "left_out_worker_held: save RAM not held");
   autosave_deinit();
   block_copies(false);
}

static void test_left_out_worker_keeps_held(void)
{
   unsigned how;
   for (how = 0; how < 3; how++)
      left_out_worker_keeps_held(how);
}

/* An item naming no legacy memory leaves with no image, its last one
 * in the held recovery file: the next item at its file, of another
 * type at once (how 0) or after it left (1), is held in a file of its
 * own. */
static void left_out_no_memory_keeps_held(unsigned how)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0]        = blob_item("flash", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   block_copies(true);
   save_unsynced();
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "no_memory_held: the image not held");
   blob_fail_save = true;
   if (how == 1)
      register_items(NULL, 0);
   items[0].id     = "next";
   items[0].format = "core:b";
   register_items(items, 1);
   blob_fail_save = false;
   event_save_items_fill(false);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   blob_len = sizeof(v3);
   save_unsynced();
   save_unsynced();
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "no_memory_held: the next item replaced the held image");
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "no_memory_held: the next item's image not held");
   CHECK(holds(blk_srm, other, sizeof(other)),
         "no_memory_held: the file written with its copy owed");
   block_copies(false);
   event_save_files(true, false, true, true, NULL, NULL);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "no_memory_held: the held image gone once copies work");
}

static void test_left_out_no_memory_keeps_held(void)
{
   unsigned how;
   for (how = 0; how < 2; how++)
      left_out_no_memory_keeps_held(how);
}

/* The same while the item's worker writes the held recovery file */
static void test_left_out_no_memory_worker_keeps_held(void)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   unsigned char v4[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0]        = blob_item("flash", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "no_memory_worker_held: the image not held");
   recovery_open_hold(true);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   autosave_check();
   wait_open_held();
   blob_fail_save = true;
   items[0].id     = "next";
   items[0].format = "core:b";
   register_items(items, 1);
   blob_fail_save = false;
   recovery_open_hold(false);
   retired_gone();
   event_save_items_fill(false);
   fill_bytes(v4, sizeof(v4), 0x44);
   memcpy(blob_state, v4, sizeof(v4));
   blob_len = sizeof(v4);
   save_unsynced();
   if (save_item_files.files[0].autosave)
      wait_worker_done(save_item_files.files[0].autosave);
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "no_memory_worker_held: the next item replaced the held image");
   CHECK(holding("cfg/recovery", v4, sizeof(v4)) == 1,
         "no_memory_worker_held: the next item's image not held");
   autosave_deinit();
   block_copies(false);
}

/* An item moved to another id at its file, naming save RAM or not: the
 * image it held stays, and the new id is held in a file of its own. The
 * same id goes on replacing its own held image. */
static void moved_item_keeps_held(unsigned named, bool moved)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   if (named)
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   block_copies(true);
   save_unsynced();
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "moved_held: the image not held");
   if (moved)
      items[0].id = "next";
   register_items(items, 1);
   event_save_items_fill(false);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   blob_len = sizeof(v3);
   save_unsynced();
   save_unsynced();
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == (moved ? 1u : 0u),
         "moved_held: the held image not as its id says");
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "moved_held: the newest image not held once");
   CHECK(holds(blk_srm, other, sizeof(other)),
         "moved_held: the file written with its copy owed");
   fill_bytes(v3, sizeof(v3), 0x34);
   memcpy(blob_state, v3, sizeof(v3));
   save_unsynced();
   CHECK(     holding("cfg/recovery", v3, sizeof(v3)) == 1
         && recovered() == (moved ? 2u : 1u),
         "moved_held: not one file for each id");
   block_copies(false);
}

static void test_moved_item_keeps_held(void)
{
   unsigned named;
   for (named = 0; named < 2; named++)
   {
      moved_item_keeps_held(named, true);
      moved_item_keeps_held(named, false);
   }
}

/* The same while the item's worker writes the held recovery file */
static void moved_item_worker_keeps_held(unsigned named)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   unsigned char v4[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   if (named)
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "moved_worker_held: the image not held");
   recovery_open_hold(true);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   autosave_check();
   wait_open_held();
   items[0].id = "next";
   register_items(items, 1);
   recovery_open_hold(false);
   wait_worker_done(h);
   event_save_items_fill(false);
   fill_bytes(v4, sizeof(v4), 0x44);
   memcpy(blob_state, v4, sizeof(v4));
   blob_len = sizeof(v4);
   autosave_deinit();
   save_unsynced();
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "moved_worker_held: the worker's image replaced");
   CHECK(holding("cfg/recovery", v4, sizeof(v4)) == 1,
         "moved_worker_held: the new id's image not held");
   /* Once: the new id then replaces its own held image */
   fill_bytes(v4, sizeof(v4), 0x55);
   memcpy(blob_state, v4, sizeof(v4));
   save_unsynced();
   CHECK(     holding("cfg/recovery", v3, sizeof(v3)) == 1
         && holding("cfg/recovery", v4, sizeof(v4)) == 1
         && recovered() == 2,
         "moved_worker_held: not one file for each id");
   block_copies(false);
}

static void test_moved_item_worker_keeps_held(void)
{
   unsigned named;
   for (named = 0; named < 2; named++)
      moved_item_worker_keeps_held(named);
}

static struct save_file *moved_held_file;
static bool moved_hold_ended;

/* The worker's hold ends just after the move counts its new era */
static void moved_hold_ends(void)
{
   unsigned i;
   moved_hold_ended = true;
   recovery_open_hold(false);
   for (i = 0; i < 5000; i++)
   {
      if (     retro_atomic_load_acquire_int(&moved_held_file->held)
            != SAVE_FILE_HELD_BUSY)
         return;
      retro_sleep(1);
   }
   CHECK(0, "moved_mid_write: the worker's hold did not end");
}

/* The old id's or type's last image, on its way through a failing copy
 * as the item moves on, stays in a file. @moment 0: before the hold;
 * 1: the hold ends as the move counts its era; 2: as 1, the new image
 * held by the main thread before any later check; 3: as 1, the new
 * images held by the worker, in one file; 4: as 2, the hold ending
 * after the move. */
static void moved_item_mid_write(unsigned named, unsigned moment,
      bool typed)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   unsigned char v4[16];
   struct retro_save_item items[1];
   autosave_t *h;
   /* v2's held file, and an image that went aside: a later held file's
    * folder was told with v2's */
   static const unsigned told[] = { 2, 1, 1, 1, 2 };

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   if (typed)
      items[0].format = "core:a";
   if (named)
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(     holding("cfg/recovery", v2, sizeof(v2)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "moved_mid_write: the image not held and told");
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v3, sizeof(v3));
   if (moment)
   {
      recovery_open_hold(true);
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      autosave_check();
      wait_open_held();
      moved_held_file  = h->file;
      moved_hold_ended = false;
      add_watch        = &h->file->era;
      add_after        = moved_hold_ends;
      if (moment != 4)
         retro_atomic_store_release_int(&add_armed, 1);
   }
   else
   {
      stat_hold();
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      autosave_check();
      wait_stat_held();
   }
   if (typed)
      items[0].format = "core:b";
   else
      items[0].id = "next";
   register_items(items, 1);
   retro_atomic_store_release_int(&add_armed, 0);
   if (moment)
   {
      CHECK(moved_hold_ended == (moment != 4),
            "moved_mid_write: the hold did not end where it should");
      recovery_open_hold(false);
   }
   else
      retro_atomic_store_release_int(&stat_hold_mode, 0);
   wait_worker_done(h);
   event_save_items_fill(false);
   fill_bytes(v4, sizeof(v4), 0x44);
   memcpy(blob_state, v4, sizeof(v4));
   blob_len = sizeof(v4);
   if (moment == 2 || moment == 4)
   {
      save_unsynced();
      wait_worker_done(h);
      CHECK(holding("cfg/recovery", v4, sizeof(v4)) == 1,
            "moved_mid_write: the main thread's new image not held");
   }
   if (moment == 3)
   {
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      capture(h);
      CHECK(holding("cfg/recovery", v4, sizeof(v4)) == 1,
            "moved_mid_write: the worker's new image not held");
      fill_bytes(v4, sizeof(v4), 0x55);
      memcpy(blob_state, v4, sizeof(v4));
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(h);
      capture(h);
      CHECK(recovered() == 2,
            "moved_mid_write: not one file for each id");
   }
   autosave_deinit();
   save_unsynced();
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "moved_mid_write: the old id's last image lost");
   CHECK(holding("cfg/recovery", v4, sizeof(v4)) == 1,
         "moved_mid_write: the new image not held");
   if (!moment)
      CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
            "moved_mid_write: the image held at the move replaced");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == told[moment],
         "moved_mid_write: not told of v2's file and each aside once");
   block_copies(false);
}

static void test_moved_item_mid_write(void)
{
   unsigned named, moment;
   for (named = 0; named < 2; named++)
      for (moment = 0; moment < 5; moment++)
      {
         moved_item_mid_write(named, moment, false);
         moved_item_mid_write(named, moment, true);
      }
}

/* One image of a moved item: through the worker with @h, else saved */
static void moved_image(autosave_t *h, const unsigned char *image, size_t len)
{
   memcpy(blob_state, image, len);
   blob_len = len;
   if (!h)
   {
      save_unsynced();
      return;
   }
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
}

/* The new id's or type's first image has the old one's last bytes, or
 * with @differ does not: the old image keeps its file either way. */
static void moved_item_same_bytes(unsigned named, bool typed, bool worker,
      bool differ)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char first[16];
   unsigned char v3[16];
   struct retro_save_item items[1];
   autosave_t *h = NULL;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   if (typed)
      items[0].format = "core:a";
   if (named)
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   event_load_save_files(false);
   if (worker && !(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   fill_bytes(first, sizeof(first), differ ? 0x71 : 0x70);
   fill_bytes(v3, sizeof(v3), 0x33);
   moved_image(h, v2, sizeof(v2));
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "same_bytes: the image not held");
   if (typed)
      items[0].format = "core:b";
   else
      items[0].id = "next";
   register_items(items, 1);
   if (h)
      wait_worker_done(h);
   event_save_items_fill(false);
   moved_image(h, first, sizeof(first));
   moved_image(h, v3, sizeof(v3));
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "same_bytes: the old image replaced");
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "same_bytes: the new image not held");
   CHECK(recovered() == 2, "same_bytes: not one file for each");
   if (h)
      autosave_deinit();
   block_copies(false);
}

static void test_moved_item_same_bytes(void)
{
   unsigned named, typed, worker;
   for (named = 0; named < 2; named++)
      for (typed = 0; typed < 2; typed++)
         for (worker = 0; worker < 2; worker++)
         {
            moved_item_same_bytes(named, typed != 0, worker != 0, false);
            moved_item_same_bytes(named, typed != 0, worker != 0, true);
         }
}

/* A hold starts a file of its own: one already holding the bytes keeps
 * them. Row 0: an earlier session's; 1: a flush's; 2: kept with saves
 * off from the held file; 3: an earlier era's image, on its way, with
 * the bytes of the file the new era holds. */
static void test_hold_makes_own_file(void)
{
   static char rec[PATH_MAX_LENGTH];
   unsigned char v2[16];
   unsigned char v3[16];
   unsigned row;
   fill_bytes(v2, sizeof(v2), 0x70);
   fill_bytes(v3, sizeof(v3), 0x33);
   for (row = 0; row < 4; row++)
   {
      struct save_file *f;
      int old_era;
      start();
      path_mkdir(BLK);
      f       = save_file_at(blk_srm);
      old_era = save_file_era(f);
      block_copies(true);
      if (row == 3)
      {
         save_file_keep_held(f);
         CHECK(save_file_hold(f, blk_srm, v2, sizeof(v2), false, true,
                  save_file_era(f)), "own_file: the new era not held");
         CHECK(save_file_hold(f, blk_srm, v2, sizeof(v2), false, true,
                  old_era), "own_file: the old era not held aside");
      }
      else if (row == 0)
         CHECK(save_backups_recover_away(rec, sizeof(rec), blk_srm, v2,
                  sizeof(v2), false) != 0, "own_file: no earlier file");
      else if (row == 1)
         CHECK(save_file_recover(f, blk_srm, v2, sizeof(v2), false),
               "own_file: no flush's file");
      else
      {
         CHECK(save_file_hold(f, blk_srm, v2, sizeof(v2), false, true,
                  save_file_era(f)), "own_file: not held");
         CHECK(save_file_recover_away(f, blk_srm, v2, sizeof(v2), false),
               "own_file: not kept");
      }
      if (row != 3)
         CHECK(save_file_hold(f, blk_srm, v2, sizeof(v2), false, true,
                  save_file_era(f)), "own_file: the same bytes not held");
      if (row < 2)
      {
         save_file_backup_notice(f, blk_srm, true, false);
         CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == row + 1,
               "own_file: the held image not told once a session");
      }
      CHECK(save_file_hold(f, blk_srm, v3, sizeof(v3), false, true,
               save_file_era(f)), "own_file: the next image not held");
      CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
            "own_file: the file's image replaced");
      CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
            "own_file: the next image not in a file");
      block_copies(false);
   }
}

/* A found file's notice names its folder: a held file made in another
 * is told too, at the next check (0) or by the flush that keeps it, on
 * the main thread (1) or the worker (2). */
static void test_found_notice_held_elsewhere(void)
{
   static char rec[PATH_MAX_LENGTH];
   unsigned char v2[16];
   unsigned char v3[16];
   unsigned flush;
   fill_bytes(v2, sizeof(v2), 0x71);
   fill_bytes(v3, sizeof(v3), 0x34);
   for (flush = 0; flush < 3; flush++)
   {
      struct save_file *f;
      autosave_t worker;
      start();
      f = save_file_at(srm_path);
      CHECK(save_backups_recover(rec, sizeof(rec), srm_path, v2, sizeof(v2),
               false) != 0 && holding(BACKUPS, v2, sizeof(v2)) == 1,
            "found_notice: no file beside the save");
      path_set_mtime(rec, 1000);
      CHECK(save_file_hold(f, srm_path, v2, sizeof(v2), false, true,
               save_file_era(f)), "found_notice: the found file not held");
      save_file_backup_notice(f, srm_path, true, false);
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "found_notice: the found file not told");
      CHECK(save_file_hold(f, srm_path, v3, sizeof(v3), false, true,
               save_file_era(f))
            && holding("cfg/recovery", v3, sizeof(v3)) == 1,
            "found_notice: the next image not held away");
      if (flush == 2)
      {
         memset(&worker, 0, sizeof(worker));
         worker.path = srm_path;
         worker.file = f;
         autosave_recover(&worker, v3, sizeof(v3), false);
         save_file_check_notices(f, srm_path, false);
      }
      else if (flush)
         CHECK(save_file_recover(f, srm_path, v3, sizeof(v3), false),
               "found_notice: the flush not kept");
      else
         save_file_backup_notice(f, srm_path, true, false);
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2,
            "found_notice: the held file's folder not told");
      save_file_backup_notice(f, srm_path, true, false);
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 2,
            "found_notice: told again in the same folder");
   }
}

/* One image caught on its way at every move stays in one file, also
 * beside another image's held file. */
static void test_aside_same_bytes_one_file(void)
{
   static const char *const ids[2] = { "flash", "next" };
   char msg[64];
   unsigned char v1[16];
   unsigned char other[20];
   struct retro_save_item items[1];
   struct save_file *f;
   autosave_t *h;
   unsigned i;
   int old_era;
   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   memset(blob_state, 0x5a, 16);
   blob_len = 16;
   for (i = 0; i < 12; i++)
   {
      stat_hold();
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      autosave_check();
      wait_stat_held();
      items[0].id = ids[(i + 1) & 1];
      register_items(items, 1);
      retro_atomic_store_release_int(&stat_hold_mode, 0);
      wait_worker_done(h);
      event_save_items_fill(false);
   }
   snprintf(msg, sizeof(msg), "aside_same: %u files for one image",
         recovered());
   CHECK(recovered() == 1, msg);
   autosave_deinit();
   block_copies(false);

   start();
   path_mkdir(BLK);
   f       = save_file_at(blk_srm);
   old_era = save_file_era(f);
   save_file_keep_held(f);
   CHECK(save_file_hold(f, blk_srm, v1, sizeof(v1), false, true,
            save_file_era(f)), "aside_same: not held");
   path_set_mtime(f->held_path, 1000);
   CHECK(save_file_hold(f, blk_srm, other, sizeof(other), false, true,
            old_era), "aside_same: no earlier aside");
   CHECK(save_file_hold(f, blk_srm, other, sizeof(other), false, true,
            old_era), "aside_same: not held aside");
   CHECK(recovered() == 2, "aside_same: another file for the same bytes");
}

/* An aside reuses only a file an aside of this save made: another
 * same-named save's held file goes with that save's next image, and an
 * older file is not announced at the next load. */
static void test_aside_keeps_to_its_own(void)
{
   static char one[PATH_MAX_LENGTH];
   static char two[PATH_MAX_LENGTH];
   static char rec[PATH_MAX_LENGTH];
   static char found[PATH_MAX_LENGTH];
   unsigned char x[16];
   unsigned char y[16];
   unsigned char cur[16];
   struct save_file *f;
   struct save_file *g;
   int old_era;
   int64_t saved = 0;

   fill_bytes(x, sizeof(x), 0x10);
   fill_bytes(y, sizeof(y), 0x90);
   fill_bytes(cur, sizeof(cur), 0x50);

   start();
   path_mkdir(BLK);
   path_mkdir(BLK "/one");
   path_mkdir(BLK "/two");
   fill_pathname_join(one, dir_s, "blk/one/card.sav", sizeof(one));
   fill_pathname_join(two, dir_s, "blk/two/card.sav", sizeof(two));
   g = save_file_at(two);
   CHECK(save_file_hold(g, two, x, sizeof(x), false, true, save_file_era(g)),
         "aside_own: the other save's image not held");
   f       = save_file_at(one);
   old_era = save_file_era(f);
   save_file_keep_held(f);
   CHECK(save_file_hold(f, one, x, sizeof(x), false, true, old_era),
         "aside_own: not held aside");
   CHECK(save_file_hold(g, two, y, sizeof(y), false, true, save_file_era(g)),
         "aside_own: the other save's next image not held");
   CHECK(recovered() == 2 && holding("cfg/recovery", x, sizeof(x)) == 1
         && holding("cfg/recovery", y, sizeof(y)) == 1,
         "aside_own: the aside lost with the other save's file");

   start();
   path_mkdir(BLK);
   put(blk_srm, cur, sizeof(cur));
   path_set_mtime(blk_srm, (int64_t)time(NULL) - 100);
   CHECK(save_backups_recover_new(rec, sizeof(rec), blk_srm, x, sizeof(x),
            false) != 0, "aside_own: no earlier file");
   path_set_mtime(rec, (int64_t)time(NULL) - 1000);
   f       = save_file_at(blk_srm);
   old_era = save_file_era(f);
   save_file_keep_held(f);
   CHECK(save_file_hold(f, blk_srm, x, sizeof(x), false, true, old_era),
         "aside_own: not held aside beside the older file");
   CHECK(recovered() == 2, "aside_own: the older file reused");
   path_get_mtime(blk_srm, &saved);
   CHECK(save_backups_find_recovery(found, sizeof(found), blk_srm, saved) != 0,
         "aside_own: the aside not announced at the next load");
}

/* The worker names its held file while the main thread names a
 * flush's: each image in its own file */
static void test_two_writers_one_name(void)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char v3[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   fill_bytes(v3, sizeof(v3), 0x33);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   first_recovery_open_hold();
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   autosave_check();
   wait_open_held();
   CHECK(save_file_recover(h->file, blk_srm, v3, sizeof(v3), false),
         "two_writers: the flush's image not recovered");
   recovery_open_hold(false);
   wait_worker_done(h);
   autosave_deinit();
   CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
         "two_writers: the worker's image lost");
   CHECK(holding("cfg/recovery", v3, sizeof(v3)) == 1,
         "two_writers: the flush's image lost");
   block_copies(false);
}

/* Another thread's reads of the held file do not touch held_path, which
 * the next hold rewrites */
static void test_held_file_read_outside_hold(void)
{
   static char rec[PATH_MAX_LENGTH];
   unsigned char v2[16];
   struct save_file *f;
   size_t i;

   start();
   path_mkdir(BLK);
   f = save_file_at(blk_srm);
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   CHECK(save_file_hold(f, blk_srm, v2, sizeof(v2), false, true,
            save_file_era(f)), "held_read: not held");
   strlcpy(rec, f->held_path, sizeof(rec));
   f->held_path[0] = '\0';
   save_file_backup_notice(f, blk_srm, true, false);
   CHECK(     notices(MSG_SAVE_WRITE_RECOVERED) == 1
         && strstr(notice_last, "recovery"),
         "held_read: the notice's folder taken from held_path");
   /* As a Windows folder listing may spell it */
   for (i = 0; rec[i]; i++)
      rec[i] = rec[i] == '/' ? '\\' : TOUPPER(rec[i]);
   CHECK(save_file_unhold(f, rec),
         "held_read: the held file not known without held_path");
   block_copies(false);
}

/* A slot's worker inside its hold as the file moves on: later images
 * share one more file, told once */
static void test_slot_writer_files_bounded(void)
{
   unsigned char file[sizeof(legacy_ram)];
   unsigned char other[sizeof(legacy_ram)];
   autosave_t *r;
   unsigned i;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   memset(file, 0x21, sizeof(file));
   memset(other, 0x22, sizeof(other));
   put(blk_srm, file, sizeof(file));
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "slot_bounded: autosave_init");
   if (!(r = autosave_state.list[0]))
      return;
   wait_requested(r);
   r->interval = 0;
   put(blk_srm, other, sizeof(other) - 4);
   block_copies(true);
   memset(legacy_ram, 0x31, sizeof(legacy_ram));
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   capture(r);
   memset(legacy_ram, 0x32, sizeof(legacy_ram));
   recovery_open_hold(true);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   autosave_check();
   wait_open_held();
   save_file_keep_held(r->file);
   recovery_open_hold(false);
   wait_worker_done(r);
   for (i = 0; i < 12; i++)
   {
      memset(legacy_ram, 0x40 + i, sizeof(legacy_ram));
      capture(r);
      runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
      capture(r);
      capture(r);
   }
   CHECK(recovered() == 2, "slot_bounded: a file for each image");
   CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "slot_bounded: a notice for each image");
   autosave_deinit();
   block_copies(false);
}

/* After a move, a worker's kept images share one held file */
static void test_moved_item_kept_flush(void)
{
   unsigned char v1[16];
   unsigned char other[20];
   unsigned char v2[16];
   unsigned char a[16];
   unsigned char b[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   fill_bytes(v1, sizeof(v1), 0xb0);
   put(blk_srm, v1, sizeof(v1));
   items[0] = blob_item("flash", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0xd0);
   put(blk_srm, other, sizeof(other));
   block_copies(true);
   fill_bytes(v2, sizeof(v2), 0x70);
   memcpy(blob_state, v2, sizeof(v2));
   blob_len = sizeof(v2);
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   items[0].id = "next";
   register_items(items, 1);
   event_save_items_fill(false);
   fill_bytes(a, sizeof(a), 0x61);
   fill_bytes(b, sizeof(b), 0x62);
   autosave_flush(h, a, sizeof(a), 0, 0, true, false, false);
   wait_worker_done(h);
   CHECK(holding("cfg/recovery", a, sizeof(a)) == 1,
         "moved_kept_flush: the kept image not held");
   autosave_flush(h, b, sizeof(b), 0, 0, true, false, false);
   wait_worker_done(h);
   CHECK(     holding("cfg/recovery", v2, sizeof(v2)) == 1
         && !holding("cfg/recovery", a, sizeof(a))
         && holding("cfg/recovery", b, sizeof(b)) == 1
         && recovered() == 2,
         "moved_kept_flush: not one file for each id");
   autosave_deinit();
   block_copies(false);
}

/* A slot's worker takes its images at the file's era */
static void test_slot_worker_era(void)
{
   unsigned char file[sizeof(legacy_ram)];
   unsigned char other[sizeof(legacy_ram)];
   unsigned char last[sizeof(legacy_ram)];
   autosave_t *r;

   start();
   path_mkdir(BLK);
   path_init_savefile_rtc(blk_srm);
   memset(file, 0x21, sizeof(file));
   memset(other, 0x22, sizeof(other));
   put(blk_srm, file, sizeof(file));
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "slot_era: autosave_init");
   if (!(r = autosave_state.list[0]))
   {
      CHECK(0, "slot_era: no worker");
      autosave_deinit();
      return;
   }
   wait_requested(r);
   r->interval = 0;
   /* Another size: a change within the file time's resolution */
   put(blk_srm, other, sizeof(other) - 4);
   block_copies(true);
   save_file_keep_held(r->file);
   memset(legacy_ram, 0x31, sizeof(legacy_ram));
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   capture(r);
   CHECK(holding("cfg/recovery", legacy_ram, sizeof(legacy_ram)) == 1,
         "slot_era: the image not held");
   memset(legacy_ram, 0x32, sizeof(legacy_ram));
   memcpy(last, legacy_ram, sizeof(last));
   capture(r);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(r);
   capture(r);
   CHECK(     holding("cfg/recovery", last, sizeof(last)) == 1
         && recovered() == 1,
         "slot_era: the image not replaced in its held file");
   autosave_deinit();
   block_copies(false);
}

static struct save_file *hold_file;

static void hold_moves_on(void)
{
   save_file_keep_held(hold_file);
}

/* Saves of one file name find each other's recovery files: each image
 * stays in a file no other save replaces. */
static void test_same_name_recovery(void)
{
   enum { TWO_FIRST, ONE_FIRST, TWO_LEAVES, CLOSE_ONLY, LONG_NAMES, LEFT_WRITE,
      SAVES_OFF, MID_SESSION, OWN_HOLD, OWN_FLUSH, ROWS };
   enum { IMAGE = 16 };
   static char one[PATH_MAX_LENGTH];
   static char two[PATH_MAX_LENGTH];
   static unsigned char a[IMAGE], b[IMAGE];
   static struct retro_save_segment sa, sb;
   unsigned c;
   for (c = 0; c < ROWS; c++)
   {
      char msg[96];
      unsigned char old[IMAGE], x[IMAGE], y[IMAGE], other[IMAGE + 4];
      struct retro_save_item items[2];
      unsigned at_one = c == TWO_FIRST || c == CLOSE_ONLY
         || c == LONG_NAMES || c == LEFT_WRITE || c == SAVES_OFF
         || c == MID_SESSION ? 1 : 0;
      start();
      path_mkdir(BLK);
      path_mkdir(BLK "/one");
      path_mkdir(BLK "/two");
      fill_pathname_join(one, dir_s, "blk/one/card.sav", sizeof(one));
      fill_pathname_join(two, dir_s, "blk/two/card.sav", sizeof(two));
      if (c == LONG_NAMES)
      {
         /* Past what a recovery file's name keeps of them */
         static char name[220];
         memset(name, 'n', 200);
         strlcpy(name + 200, "1.sav", sizeof(name) - 200);
         fill_pathname_join(one, dir_s, "blk/one", sizeof(one));
         fill_pathname_join(one, one, name, sizeof(one));
         name[200] = '2';
         fill_pathname_join(two, dir_s, "blk/two", sizeof(two));
         fill_pathname_join(two, two, name, sizeof(two));
      }
      memset(old, 0x0f, sizeof(old));
      memset(x, 0x58, sizeof(x));
      memset(y, 0x59, sizeof(y));
      memset(other, 0xee, sizeof(other));
      memset(a, 0, sizeof(a));
      memset(b, 0, sizeof(b));
      put(one, old, sizeof(old));
      put(two, old, sizeof(old));
      /* No copy can be made there */
      put(BLK "/one/backups", "x", 1);
      put(BLK "/two/backups", "x", 1);
      sa.data  = a;
      sa.size  = IMAGE;
      sb.data  = b;
      sb.size  = IMAGE;
      items[at_one]                = buffer_item("a", one);
      items[at_one].segments       = &sa;
      items[at_one].num_segments   = 1;
      items[1 - at_one]            = buffer_item("b", two);
      items[1 - at_one].segments   = &sb;
      items[1 - at_one].num_segments = 1;
      register_items(items, 2);
      event_load_save_files(false);
      if (c == OWN_FLUSH)
      {
         put(two, other, sizeof(other));
         memcpy(b, x, IMAGE);
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         snprintf(msg, sizeof(msg), "same_name %u: %u files for one image",
               c, recovered());
         CHECK(recovered() == 1 && holding("cfg/recovery", x, IMAGE) == 1,
               msg);
         continue;
      }
      put(one, other, sizeof(other));
      memcpy(a, x, IMAGE);
      event_save_files(true, false, false, true, NULL, NULL);
      if (c == OWN_HOLD)
      {
         event_save_files(true, false, false, true, NULL, NULL);
         event_save_items_unloading(true, false);
         event_save_items_final(true, false, false);
         event_save_items_deinit();
         snprintf(msg, sizeof(msg), "same_name %u: %u files for one image",
               c, recovered());
         CHECK(recovered() == 1 && holding("cfg/recovery", x, IMAGE) == 1,
               msg);
         continue;
      }
      if (c == SAVES_OFF)
         event_seed_recovered_save_files();
      if (c == LEFT_WRITE)
         block_write(two, true);
      else if (c != SAVES_OFF)
         put(two, other, sizeof(other));
      memcpy(b, x, IMAGE);
      if (c == SAVES_OFF)
         event_recover_save_files(true);
      else if (c == LEFT_WRITE)
         register_items(items + 1, 1);
      else if (c != CLOSE_ONLY)
         event_save_files(true, false, false, true, NULL, NULL);
      if (c == TWO_LEAVES)
      {
         register_items(items, 1);
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      }
      memcpy(a, y, IMAGE);
      if (c == MID_SESSION)
      {
         event_save_files(true, false, false, true, NULL, NULL);
         CHECK(holding("cfg/recovery", x, IMAGE) >= 1,
               "same_name: a hold replaced the file another save counts on");
      }
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      event_save_items_deinit();
      if (c == LEFT_WRITE)
         block_write(two, false);
      snprintf(msg, sizeof(msg), "same_name %u: the second save's image lost",
            c);
      CHECK(holding("cfg/recovery", x, IMAGE) >= 1, msg);
      snprintf(msg, sizeof(msg), "same_name %u: the last image lost", c);
      CHECK(holding("cfg/recovery", y, IMAGE) >= 1, msg);
   }
}

/* A save counts on the recovery files it made itself */
static void test_same_name_own_files(void)
{
   enum { IMAGE = 16 };
   static char one[PATH_MAX_LENGTH];
   static char two[PATH_MAX_LENGTH];
   unsigned char x[IMAGE];
   unsigned pass;
   memset(x, 0x58, sizeof(x));
   for (pass = 0; pass < 2; pass++)
   {
      struct save_file *f;
      start();
      path_mkdir(BLK);
      path_mkdir(BLK "/one");
      path_mkdir(BLK "/two");
      fill_pathname_join(one, dir_s, "blk/one/card.sav", sizeof(one));
      fill_pathname_join(two, dir_s, "blk/two/card.sav", sizeof(two));
      if (!(f = save_file_at(one)) || !save_file_at(two))
      {
         CHECK(0, "same_name_own: no file state");
         return;
      }
      CHECK(pass ? save_file_hold_aside(f, one, x, IMAGE, true)
            : save_file_hold(f, one, x, IMAGE, true, true, save_file_era(f)),
            "same_name_own: not held");
      CHECK(     save_file_recover(f, one, x, IMAGE, true)
            && recovered() == 1,
            pass ? "same_name_own: its aside not counted on"
                 : "same_name_own: its held file not counted on");
   }
}

/* save_file_hold() never puts one era's image over another's */
static void test_hold_eras(void)
{
   enum { IMAGE = 16 };
   unsigned char a[IMAGE], b[IMAGE], c[IMAGE], d[IMAGE], e[IMAGE], g[IMAGE];
   struct save_file *f;
   int era;

   start();
   path_mkdir(BLK);
   fill_bytes(a, IMAGE, 0x11);
   fill_bytes(b, IMAGE, 0x12);
   fill_bytes(c, IMAGE, 0x13);
   fill_bytes(d, IMAGE, 0x14);
   fill_bytes(e, IMAGE, 0x15);
   fill_bytes(g, IMAGE, 0x16);
   if (!(f = save_file_at(blk_srm)))
   {
      CHECK(0, "hold_eras: no file state");
      return;
   }
   era = save_file_era(f);
   CHECK(save_file_hold(f, blk_srm, a, IMAGE, true, true, era),
         "hold_eras: not held");

   /* Moved on, the held image not settled yet */
   retro_atomic_fetch_add_int(&f->era, 1);
   CHECK(     save_file_hold(f, blk_srm, b, IMAGE, true, true, era)
         && holding("cfg/recovery", a, IMAGE) == 1
         && holding("cfg/recovery", b, IMAGE) == 1,
         "hold_eras: an older image replaced its era's held file");
   CHECK(     save_file_hold(f, blk_srm, c, IMAGE, true, true, era + 1)
         && holding("cfg/recovery", a, IMAGE) == 1
         && holding("cfg/recovery", c, IMAGE) == 1,
         "hold_eras: a newer image replaced an older era's held file");
   CHECK(     !save_file_hold(f, blk_srm, d, IMAGE, true, false, era + 1)
         && !holding("cfg/recovery", d, IMAGE),
         "hold_eras: made a file where none may be");

   /* Another thread is in the hold: an older image still lands */
   retro_atomic_store_release_int(&f->rec_place, SAVE_BACKUPS_PLACE_APP_DATA);
   retro_atomic_store_release_int(&f->held, SAVE_FILE_HELD_BUSY);
   CHECK(     save_file_hold(f, blk_srm, d, IMAGE, true, true, era)
         && holding("cfg/recovery", d, IMAGE) == 1,
         "hold_eras: an older image lost beside a hold");
   CHECK(retro_atomic_load_acquire_int(&f->rec_place)
         == SAVE_BACKUPS_PLACE_CONFIG,
         "hold_eras: its notice names another place");
   retro_atomic_store_release_int(&f->held, SAVE_FILE_HELD_MADE);

   /* The move lands between the look and the swap */
   save_file_settle_held(f);
   CHECK(save_file_hold(f, blk_srm, e, IMAGE, true, true, era + 1),
         "hold_eras: the new era not held");
   hold_file  = f;
   cas_watch  = &f->held;
   cas_before = hold_moves_on;
   retro_atomic_store_release_int(&cas_before_armed, 1);
   CHECK(     save_file_hold(f, blk_srm, g, IMAGE, true, true, era + 1)
         && holding("cfg/recovery", e, IMAGE) == 1
         && holding("cfg/recovery", g, IMAGE) == 1,
         "hold_eras: an image lost to a move during its hold");
   retro_atomic_store_release_int(&cas_before_armed, 0);
   CHECK(recovered() == 6, "hold_eras: not a file for each image");
}

/* A save of the files, synced and not, while the item's worker is
 * held in the cut copy its own write owes: the main thread hands its
 * write to that worker, which writes it after that copy, its end
 * dropped, with no notice. Synced, a recovery file holds the image
 * from the save's return until the close; not synced, none is made. */
static void test_item_write_hands_to_worker(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[16];
      unsigned char want[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      fill_bytes(file, sizeof(file), 0x20);
      put(sav_path, file, sizeof(file));
      items[0]       = buffer_item("a", sav_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      copy_rename(true);
      iram[0] = 0x77;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      iram[0] = 0x78;
      memcpy(want, image(), sizeof(want));
      CHECK(     event_save_files(true, false, !pass, true, NULL, NULL)
            && holds(sav_path, file, 16),
            "item_write_hands_to_worker: not handed to the worker");
      CHECK(pass ? !recovered()
                 :    recovered() == 1
                   && holding("cfg/recovery", want, 12) == 1,
            "item_write_hands_to_worker: the image in no synced file, or "
            "a recovery file for a save not synced");
      copy_rename(false);
      wait_worker_done(h);
      ran(60.0);
      CHECK(holds(sav_path, want, 12),
            "item_write_hands_to_worker: the handed image not last");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
            && holding(BACKUPS, file, 16) == 1,
            "item_write_hands_to_worker: not one copy, of the old save");
      CHECK(     !notices(MSG_SAVE_BACKUP_FAILED)
            && !notices(MSG_SAVE_RECOVERY_NEWER),
            "item_write_hands_to_worker: a notice");
      autosave_deinit();
      close_items();
      CHECK(!recovered(),
            "item_write_hands_to_worker: a recovery file after the close");
   }
}

/* As item_write_hands_to_worker, the worker not held: the synced save
 * is the main thread's, which drops the end, so nothing is set aside. */
static void test_item_write_synced_drops_end(void)
{
   unsigned char file[16];
   unsigned char want[12];
   struct retro_save_item items[1];
   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(sav_path, file, sizeof(file));
   items[0]       = buffer_item("a", sav_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!start_autosave(false))
      return;
   iram[0] = 0x78;
   memcpy(want, image(), sizeof(want));
   CHECK(save_files() && holds(sav_path, want, 12),
         "item_write_synced_drops_end: not written, its end dropped");
   CHECK(!recovered(),
         "item_write_synced_drops_end: set aside though the file holds it");
   autosave_deinit();
   close_items();
   CHECK(!recovered(),
         "item_write_synced_drops_end: a recovery file after the close");
}

/* As item_write_hands_to_worker for an item with no end to drop,
 * whose worker is held copying another program's write: the save of
 * the files is handed to it through content_save_image(). */
static void test_item_write_hands_to_worker_changed(void)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];
   autosave_t *h;
   int64_t mtime = 0;

   start();
   fill_bytes(file, sizeof(file), 0x80);
   put(sav_path, file, sizeof(file));
   CHECK(     path_get_mtime(sav_path, &mtime)
         && path_set_mtime(sav_path, mtime - 60),
         "hands_to_worker_changed: cannot age the file");
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   fill_bytes(other, sizeof(other), 0x90);
   put(sav_path, other, sizeof(other));
   copy_rename(true);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_copy_held();
   wram[0] = 2;
   CHECK(     event_save_files(true, false, false, true, NULL, NULL)
         && holds(sav_path, other, 16),
         "hands_to_worker_changed: not handed to the worker");
   copy_rename(false);
   wait_worker_done(h);
   CHECK(     holds(sav_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0) == 1
         && holding(BACKUPS, other, 16) == 1,
         "hands_to_worker_changed: the handed image or its copy lost");
   CHECK(!recovered() && !notices(MSG_SAVE_BACKUP_FAILED),
         "hands_to_worker_changed: a recovery file or a notice");
   autosave_deinit();
}

/* As the two lanes above, the worker's slots filled by two saves handed
 * to it: a third goes to a recovery file and says it is only in memory.
 * Pass 0 drops an end (save_item_write()), its file's end in that
 * recovery file; pass 1 none (content_save_image()). */
static void test_hand_off_both_slots_out(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[16], other[16], third[16];
      struct retro_save_item items[1];
      autosave_t *h;
      unsigned k;
      int64_t mtime = 0;

      start();
      fill_bytes(file, sizeof(file), 0x20);
      fill_bytes(other, sizeof(other), 0x90);
      put(sav_path, file, pass ? 12 : sizeof(file));
      CHECK(     !pass || (path_get_mtime(sav_path, &mtime)
               && path_set_mtime(sav_path, mtime - 60)),
            "hand_off_both_out: cannot age the file");
      items[0] = buffer_item("a", sav_path);
      if (!pass)
         items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      if (pass)
         put(sav_path, other, sizeof(other));
      copy_rename(true);
      iram[0] = 0x77;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      for (k = 0; k < 2; k++)
      {
         wram[1] = (unsigned char)(k + 2);
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && !event_save_files_in_memory(),
               "hand_off_both_out: not handed to the worker");
      }
      wram[1] = 9;
      memcpy(third, image(), 12);
      memcpy(third + 12, file + 12, 4);
      CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
            && event_save_files_in_memory() && !event_save_files_held(),
            "hand_off_both_out: said saved, or not in memory");
      CHECK(     recovered() + copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0)
               == 1
            && image_files(third, pass ? 12 : sizeof(third)) == 1,
            "hand_off_both_out: the third image not in a recovery file");
      copy_rename(false);
      wait_worker_done(h);
      autosave_deinit();
   }
}

/* A save of the files whose cut copy cannot be made, an EXACT_SIZE
 * item's worker idle: no claim, so the main thread writes it at once,
 * its end kept, and says so; nothing is handed to the worker. */
static void test_item_write_cut_unpaid_stays(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x30);
   put(blk_srm, file, sizeof(file));
   items[0]       = buffer_item("a", blk_srm);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   iram[0] = 0x79;
   memcpy(want, image(), 12);
   memcpy(want + 12, file + 12, 4);
   block_copies(true);
   CHECK(     event_save_files(true, false, true, true, NULL, NULL)
         && holds(blk_srm, want, sizeof(want))
         && logged('W', "No copy of") == 1,
         "cut_unpaid_stays: handed to the worker");
   wait_worker_done(h);
   block_copies(false);
   CHECK(     holds(blk_srm, want, sizeof(want)) && !recovered()
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "cut_unpaid_stays: the end lost, or a notice");
   autosave_deinit();
}

/* An EXACT_SIZE item's worker held in its cut copy while a reshape
 * owes cut again and an unsynced save of the files runs: the main
 * thread neither copies nor writes beside that copy, and the cut owed
 * meanwhile outlives it, paid by the next write's copy. */
static void test_cut_owed_during_claim(void)
{
   unsigned char file[16];
   unsigned char want[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(sav_path, file, sizeof(file));
   items[0]       = buffer_item("a", sav_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   copy_rename(true);
   iram[0] = 0x77;
   memcpy(want, image(), sizeof(want));
   autosave_lock();
   autosave_unlock();
   wait_copy_held();
   items[0].num_segments = 1;
   register_items(items, 1);
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(     holds(sav_path, file, 16)
         && !copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0),
         "cut_owed_during_claim: copied or written beside the copy");
   copy_rename(false);
   wait_worker_done(h);
   capture(h);
   capture(h);
   CHECK(holds(sav_path, want, 8),
         "cut_owed_during_claim: the second cut not written");
   CHECK(     logged('I', "(cut) before writing it") == 2
         && copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1
         && holding(BACKUPS, file, 16) == 1,
         "cut_owed_during_claim: the cut owed meanwhile not paid once");
   CHECK(!recovered(), "cut_owed_during_claim: a recovery file");
   autosave_deinit();
}

/* A cut owed again while the worker makes the file's cut copy, held
 * in that copy's rename, is not paid by it: the worker's next write
 * makes a copy of its own, of the image this one wrote. */
static void test_cut_owed_inside_copy(void)
{
   unsigned char file[16];
   unsigned char want[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(sav_path, file, sizeof(file));
   items[0]       = buffer_item("a", sav_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   copy_rename(true);
   iram[0] = 0x77;
   memcpy(want, image(), sizeof(want));
   autosave_lock();
   autosave_unlock();
   wait_copy_held();
   items[0].num_segments = 1;
   register_items(items, 1);
   copy_rename(false);
   wait_worker_done(h);
   CHECK(     holds(sav_path, want, 12)
         && copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest)) == 1
         && holds(newest, file, 16),
         "cut_owed_inside_copy: the first write or its copy lost");
   capture(h);
   capture(h);
   CHECK(holds(sav_path, want, 8),
         "cut_owed_inside_copy: the second cut not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 2
         && holding(BACKUPS, want, 12) == 1,
         "cut_owed_inside_copy: the second cut without its own copy");
   CHECK(!recovered() && !errors(), "cut_owed_inside_copy: an error");
   autosave_deinit();
}

/* Item 0's worker once every retired writer has ended */
static autosave_t *wait_item_worker(void)
{
   unsigned i;
   autosave_t *h = NULL;
   for (i = 0; !(h = save_item_files.files[0].autosave) && i < 5000; i++)
   {
      autosave_check();
      event_save_items_fill(false);
      retro_sleep(1);
   }
   if (!h)
      CHECK(0, "no item worker once the retired one ended");
   else
   {
      wait_requested(h);
      h->interval = 0;
   }
   return h;
}

/* A refused image, then accepted and copy-only, carries no type debt of
 * its own: the file's first type still gets its copy from the next. */
static void test_refused_image_keeps_type_debt(void)
{
   unsigned char old[12];
   struct retro_save_item items[3];
   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   event_load_save_files(false);
   memcpy(blob_state, "imgA", 4);
   blob_len = 4;
   register_items(NULL, 0);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   register_items(NULL, 0);
   register_items(items + 1, 1);
   event_save_items_fill(false);
   memcpy(blob_state, "last", 4);
   blob_len = 4;
   items[2] = buffer_item("c", sav_path);
   register_items(items + 2, 1);
   event_save_items_fill(false);
   wram[2] = 0x55;
   save_files();
   CHECK(holds(sav_path, image(), 12), "refused_type: the new type not written");
   CHECK(holding(BACKUPS, old, sizeof(old)) == 1,
         "refused_type: the first type's file not kept");
   CHECK(copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2,
         "refused_type: core-changed copies");
   CHECK(!errors(), "refused_type: an error");
}

/* A file owing its first type's copy, then two more type changes
 * before a write: every image still gets its copy. */
static void test_type_changes_after_owing(void)
{
   unsigned char old[12];
   unsigned char x[12];
   unsigned char y[12];
   struct retro_save_item items[1];
   memset(old, 0x21, sizeof(old));
   start();
   put(sav_path, old, sizeof(old));
   items[0]        = buffer_item("a", sav_path);
   items[0].format = "core:a";
   register_items(items, 1);
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_load_save_files(false);
   wram[1]         = 0x44;
   memcpy(x, image(), sizeof(x));
   items[0].id     = "c";
   items[0].format = "core:c";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2]         = 0x55;
   memcpy(y, image(), sizeof(y));
   items[0].id     = "d";
   items[0].format = "core:d";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[3]         = 0x66;
   CHECK(save_files() && holds(sav_path, image(), 12),
         "type_after_owing: not written");
   CHECK(holding(BACKUPS, old, sizeof(old)) == 1,
         "type_after_owing: the first type not kept");
   CHECK(holding(BACKUPS, x, sizeof(x)) == 1,
         "type_after_owing: the second image not kept");
   CHECK(holding(BACKUPS, y, sizeof(y)) == 1,
         "type_after_owing: the third image not kept");
   CHECK(!errors(), "type_after_owing: an error");
}

/* test_type_change_copy_named with a worker: the copy it makes is
 * named once, at the check after it (0), at its reap once the item
 * leaves (1), or at the close (2). */
static void test_type_change_copy_named_worker(void)
{
   static const unsigned char stale[4] = {9, 9, 9, 9};
   unsigned char file[12];
   char dir[PATH_MAX_LENGTH];
   char line[2 * PATH_MAX_LENGTH];
   struct retro_save_item items[2];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x70);
   for (pass = 0; pass < 3; pass++)
   {
      start();
      put(srm_path, file, sizeof(file));
      CHECK(save_backups_copy_image(srm_path, SAVE_BACKUP_CORE_CHANGED,
               stale, sizeof(stale), true, NULL) == SAVE_BACKUP_MADE,
            "copy_named_worker: no older copy");
      items[0] = card_item("a", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      items[0] = buffer_item("b", srm_path);
      register_items(items, 1);
      event_save_items_fill(false);
      if (!(h = start_autosave(false)))
         return;
      wram[0] ^= 0xff;
      capture(h);
      CHECK(     holds(srm_path, image(), 12)
            && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
            && holding(BACKUPS, file, sizeof(file)) == 1,
            "copy_named_worker: not written after its copy");
      CHECK(!notices(MSG_SAVE_ITEM_TYPE_CHANGED),
            "copy_named_worker: named before a check");
      if (pass == 0)
         autosave_check();
      else if (pass == 1)
      {
         items[1] = buffer_item("c", b_path);
         register_items(items + 1, 1);
         retired_gone();
      }
      else
         autosave_deinit();
      save_backups_place_dir(dir, sizeof(dir), srm_path,
            SAVE_BACKUPS_PLACE_COPIES, true);
      snprintf(line, sizeof(line), "%s|%s", srm_path, dir);
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
            && logged('W', line) == (pass == 2 ? 1u : 0u),
            "copy_named_worker: not named, or logged from the check");
      if (pass == 0)
      {
         wram[0] ^= 0xff;
         capture(h);
         capture(h);
         autosave_check();
         CHECK(     holds(srm_path, image(), 12)
               && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
               "copy_named_worker: named twice");
      }
      if (pass < 2)
         autosave_deinit();
   }
}

/* test_type_change_waiting with workers: the fill reads the old type's
 * last image from its retired writer. The new item's worker, started
 * once that writer has ended, copies the file holding it before its
 * first write and names the copy at the next check (0). Stopped before
 * that write (1), or retired with the item leaving, after its reap (2)
 * or at the close (3), it leaves the copy and its name to the save of
 * the files. */
static void test_type_change_waiting_worker(void)
{
   unsigned char want[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[2];
   autosave_t *h;
   unsigned pass;

   for (pass = 0; pass < 4; pass++)
   {
      start();
      put(sav_path, image(), 12);
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(!memcmp(image(), want, sizeof(want)),
            "type_change_waiting_worker: not filled from the last image");
      if (!(h = wait_item_worker()))
         return;
      CHECK(holds(sav_path, want, sizeof(want)),
            "type_change_waiting_worker: the last image not written");
      wram[2] = 9;
      if (pass == 0)
      {
         capture(h);
         CHECK(holds(sav_path, image(), 12),
               "type_change_waiting_worker: not written");
         autosave_check();
      }
      else if (pass == 1)
      {
         autosave_deinit();
         CHECK(save_files() && holds(sav_path, image(), 12),
               "type_change_waiting_worker: not written once stopped");
      }
      else
      {
         /* Its image waits for its writer to end. */
         items[1] = buffer_item("c", b_path);
         register_items(items + 1, 1);
         if (pass == 2)
            retired_gone();
         else
            autosave_deinit();
         CHECK(     holds(sav_path, want, sizeof(want))
               && !notices(MSG_SAVE_ITEM_TYPE_CHANGED),
               "type_change_waiting_worker: written beside its writer");
         CHECK(save_files() && holds(sav_path, image(), 12),
               "type_change_waiting_worker: the last image not written");
      }
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, newest,
                    sizeof(newest)) == 1
            && holds(newest, want, sizeof(want)),
            "type_change_waiting_worker: the copy is not the last image");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
            && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
            && !recovered() && !errors(),
            "type_change_waiting_worker: not named once");
      if (pass == 0 || pass == 2)
         autosave_deinit();
   }
}

/* An item whose type change the next registration no longer shows
 * leaves with a live writer: its last image waits on the main thread,
 * behind the copy. With no copies and no recovery folder (0) it stays
 * in memory, with no copies (1) it is recovered too, and each is written
 * once it can be. With everything working (2), the old type's waiting
 * image is copied once. */
static void test_type_change_left_again(void)
{
   unsigned char file[12];
   unsigned char want[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   unsigned pass;

   memset(file, 0x21, sizeof(file));
   for (pass = 0; pass < 3; pass++)
   {
      const char *path = pass < 2 ? blk_srm : sav_path;
      const char *dir  = pass < 2 ? BLK "/backups" : BACKUPS;
      start();
      path_mkdir(BLK);
      put(path, file, sizeof(file));
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      if (pass == 2)
         items[0].id = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      register_items(items, 1);
      event_save_items_fill(false);
      if (!start_autosave(false))
         return;
      wram[2] = 0x77;
      memcpy(last, image(), sizeof(last));
      if (pass < 2)
         block_copies(true);
      if (pass == 0)
         save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL,
               "as_core");
      register_items(NULL, 0);
      retired_gone();
      CHECK(     holds(path, file, sizeof(file))
            && save_item_files.num_orphans == (pass < 2 ? 1u : 2u)
            && !notices(MSG_SAVE_WRITE_FAILED),
            "type_left_again: the last image not kept");
      if (pass < 2)
      {
         CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
               && holds(path, file, sizeof(file))
               && save_item_files.num_orphans == 1,
               "type_left_again: replied saved");
         CHECK(     recovered() == pass
               && holding("cfg/recovery", last, sizeof(last)) == pass,
               "type_left_again: the recovery file");
         save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL,
               "as_core");
         block_copies(false);
      }
      CHECK(     save_files() && holds(path, last, sizeof(last))
            && !save_item_files.num_orphans,
            "type_left_again: not written once it can be");
      CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(dir, pass < 2 ? file : want, sizeof(file)) == 1,
            "type_left_again: the copy");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !errors(),
            "type_left_again: not shown once");
      autosave_deinit();
   }
}

/* The last image in a retired writer's slot: B takes the file after an
 * empty set (pass 0), or A comes back over B (pass 1). */
static void test_type_record_retired(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char want[12];
      struct retro_save_item items[1];
      trec_load(items, "core:a", 0);
      if (!start_autosave(false))
         return;
      worker_rename(sav_path, 2);
      wram[1] = 0x45;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      wram[1] = 0x46;
      memcpy(want, image(), sizeof(want));
      if (pass)
      {
         items[0] = trec_item("b", "core:b", 0);
         register_items(items, 1);
         items[0] = trec_item("a", "core:a", 0);
      }
      else
      {
         register_items(NULL, 0);
         items[0] = trec_item("b", "core:b", 0);
      }
      register_items(items, 1);
      event_save_items_fill(false);
      wram[2] = 9;
      retired_release();
      save_files();
      trec_check(pass ? "retired slot, A back" : "retired slot",
            pass ? 0 : 1, pass ? NULL : want, sizeof(want));
      autosave_deinit();
   }
}

/* A retired writer's last image gives a memory appended after a cut
 * none of the cut memory's bytes. */
static void test_type_record_cut_final(void)
{
   unsigned char set_by_core[6];
   unsigned char want[18];
   struct retro_save_item items[1];
   trec_load(items, "core:a+card", 1);
   wram[1] = 1;
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   event_save_items_fill(false);
   if (!start_autosave(false))
      return;
   worker_rename(sav_path, 2);
   wram[1] = 0x45;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[1] = 0x46;
   memcpy(want, image(), 12);
   memset(want + 12, 0x5a, 6);
   register_items(NULL, 0);
   memset(set_by_core, 0x33, sizeof(set_by_core));
   memcpy(trec_rtc, set_by_core, sizeof(trec_rtc));
   items[0] = trec_item("a", "core:a+rtc", 2);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), want, 12),
         "type_record: cut, final: the kept memory not filled");
   CHECK(!memcmp(trec_rtc, set_by_core, sizeof(trec_rtc)),
         "type_record: cut, final: the new memory filled from the cut one");
   wram[2]     = 9;
   trec_rtc[0] = 9;
   retired_release();
   save_files();
   CHECK(holding(BACKUPS, want, sizeof(want)) == 1,
         "type_record: cut, final: the whole image not in the copy");
   trec_check("cut, retired writer, rtc", 1, NULL, 0);
   autosave_deinit();
}

/* A kept item's type comes back while its worker runs. */
static void test_type_record_kept_worker(void)
{
   struct retro_save_item items[1];
   trec_load(items, "core:a", 0);
   if (!start_autosave(false))
      return;
   items[0] = trec_item("a", "core:b", 0);
   register_items(items, 1);
   autosave_lock();
   autosave_unlock();
   items[0] = trec_item("a", "core:a", 0);
   register_items(items, 1);
   wram[1] = 7;
   save_files();
   trec_check("kept, worker, A back", 0, NULL, 0);
   autosave_deinit();
}

/* test_waiting_refused with autosave on: the blob's worker starts only
 * once the refused image waiting at its file is written, so the blob's
 * first write copies that image, not the older file. */
static void test_waiting_refused_worker(void)
{
   unsigned char old[12];
   unsigned char a[12];
   struct retro_save_item items[2];
   unsigned i;

   start();
   memset(old, 0x21, sizeof(old));
   put(sav_path, old, sizeof(old));
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   wram[1] = 0x44;
   memcpy(a, image(), sizeof(a));
   register_items(NULL, 0);
   items[1] = blob_item("b", sav_path);
   register_items(items + 1, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   CHECK(autosave_init(false, 1), "waiting_refused_worker: autosave_init");
   for (i = 0; i < 3; i++)
   {
      autosave_check();
      event_save_items_fill(false);
   }
   CHECK(     !save_item_files.files[0].autosave
         && holds(sav_path, old, sizeof(old)),
         "waiting_refused_worker: a worker beside the waiting image");
   CHECK(save_files() && holds(sav_path, "keep", 4),
         "waiting_refused_worker: the blob not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
         && holding(BACKUPS, a, sizeof(a)) == 1,
         "waiting_refused_worker: the copy is not the waiting image");
   event_save_items_fill(false);
   CHECK(save_item_files.files[0].autosave != NULL,
         "waiting_refused_worker: no worker once it is written");
   CHECK(     notices(MSG_SAVE_FILE_UNREADABLE) == 1 && !recovered()
         && !errors(), "waiting_refused_worker: not shown once");
   autosave_deinit();
}

/* test_tail_written_back with a worker: each of its writes keeps the
 * bytes past the item, and so does its last image once the item
 * leaves. */
static void test_tail_written_back_worker(void)
{
   unsigned char file[16];
   unsigned char want[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x40);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "tail_back_worker: not loaded");
   if (!(h = start_autosave(false)))
      return;
   memcpy(want, file, sizeof(want));
   wram[1] = want[1] = 2;
   capture(h);
   CHECK(holds(srm_path, want, 16), "tail_back_worker: the end not written");
   wram[2] = want[2] = 3;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, want, 16), "tail_back_worker: the end dropped");
   wram[3] = want[3] = 4;
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   retired_gone();
   CHECK(     holds(srm_path, want, 16)
         && !save_item_files.num_orphans,
         "tail_back_worker: the last image dropped the end");
   CHECK(     save_files() && holds(srm_path, want, 16)
         && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !errors(), "tail_back_worker: a copy or an error");
   autosave_deinit();
}

/* test_cut_no_memory_kept with a worker, which keeps the item: its
 * write copies the file before the cut, and without the copy leaves it
 * as it is until the copy can be made, its image in its held recovery
 * file (odd passes); with an end past the item (0-1) or none (2-3). */
static void test_cut_no_memory_kept_worker(void)
{
   unsigned char file[20];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xd0);
   for (pass = 0; pass < 4; pass++)
   {
      size_t size      = pass < 2 ? 20 : 12;
      const char *path = (pass & 1) ? blk_srm : srm_path;

      start();
      path_mkdir(BLK);
      put(path, file, size);
      items[0] = buffer_item("srm", path);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "cut_kept_worker: not loaded");
      if (!(h = start_autosave(false)))
         return;
      wram[0]               = 1;
      items[0].num_segments = 1;
      block_copies((pass & 1) != 0);
      /* The 4 cut bytes and the end past the item */
      fail_malloc_size = size - 8;
      register_items(items, 1);
      fail_malloc_size = 0;
      CHECK(     save_item_files.files[0].autosave == h
            && !autosave_state.num_retired
            && !save_item_files.num_orphans,
            "cut_kept_worker: the worker retired");
      capture(h);
      capture(h);
      if (pass & 1)
      {
         CHECK(     holds(path, file, size) && recovered() == 1
               && holding("cfg/recovery", image(), 8) == 1,
               "cut_kept_worker: cut without its copy");
         block_copies(false);
         capture(h);
         capture(h);
      }
      CHECK(copies((pass & 1) ? BLK "/backups" : BACKUPS, SAVE_BACKUP_CUT,
               newest, sizeof(newest)) == 1 && holds(newest, file, size),
            "cut_kept_worker: no copy of the file before the cut");
      CHECK(holds(path, image(), 8), "cut_kept_worker: not cut");
      autosave_deinit();
   }
}

/* test_close_pending_grow with a worker: grown, then closed before the
 * fill, the last image is the file as it was with the current head,
 * written once the item's writer has ended; EXACT_SIZE (pass 1) cut
 * after its copy. */
static void test_close_pending_grow_worker(void)
{
   unsigned char file[16];
   unsigned char want[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x60);
   memcpy(want, file, sizeof(want));
   want[0] = 0x99;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = pass ? RETRO_SAVE_FLAG_EXACT_SIZE : 0;
      register_items(items, 1);
      CHECK(event_load_save_files(false), "close_grow_worker: not loaded");
      if (!start_autosave(false))
         return;
      items[0].num_segments = 1;
      register_items(items, 1);
      memset(iram, 0xee, sizeof(iram));
      items[0].num_segments = 2;
      register_items(items, 1);
      CHECK(save_item_files.files[0].grow_from == 8,
            "close_grow_worker: no grow");
      wram[0] = 0x99;
      register_items(NULL, 0);
      /* Its 12 bytes and the 8 it keeps past them do not fit the room
       * kept at its worker's start: an orphan, written once the writer
       * has ended. */
      CHECK(     save_item_files.num_orphans == 1
            && !save_files() && event_save_files_in_memory()
            && holds(srm_path, file, 16),
            "close_grow_worker: written beside its writer");
      retired_gone();
      CHECK(save_files() && !save_item_files.num_orphans,
            "close_grow_worker: not written");
      if (pass)
         CHECK(copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest))
               == 1 && holds(newest, file, 16)
               && holds(srm_path, want, 12),
               "close_grow_worker: exact not cut");
      else
         CHECK(holds(srm_path, want, 16), "close_grow_worker: the end moved");
      CHECK(!errors(), "close_grow_worker: an error");
      autosave_deinit();
   }
}

/* test_port_move with a worker: the cart keeps its record and its
 * writer, which writes the image the move carried. */
static void test_port_move_worker(void)
{
   unsigned char want[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   put(cart_path, image(), 12);
   items[0]        = buffer_item("tpak1", cart_path);
   items[0].format = "gb:sram";
   items[0].port   = 1;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id   = "tpak2";
   items[0].port = 2;
   register_items(items, 1);
   CHECK(     save_item_files.files[0].autosave == h
         && !autosave_state.num_retired
         && !save_item_files.num_orphans,
         "port_move_worker: its writer retired");
   event_save_items_fill(false);
   CHECK(loaded_calls == 1 && !memcmp(image(), want, sizeof(want)),
         "port_move_worker: filled again");
   capture(h);
   CHECK(holds(cart_path, want, sizeof(want)),
         "port_move_worker: not written");
   autosave_deinit();
}

/* test_exact_size_cut_after_copy with a worker: an EXACT_SIZE item's
 * worker copies the file, then cuts it to the item (0); so does its
 * last image when the item leaves before its first write (1). The cut
 * copy is shown once: at the next check (0), or at the reap when the
 * item leaves before one (1, 2). */
static void test_exact_size_cut_after_copy_worker(void)
{
   unsigned char file[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[2];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x50);
   for (pass = 0; pass < 3; pass++)
   {
      start();
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      CHECK(event_load_save_files(false), "exact_worker: not loaded");
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      if (pass != 1)
         capture(h);
      CHECK(!notices(MSG_SAVE_RAM_CUT_COPIED), "exact_worker: shown early");
      if (pass)
      {
         items[1] = card_item("card", card_path);
         register_items(items + 1, 1);
         retired_gone();
      }
      else
         autosave_check();
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, newest, sizeof(newest))
                 == 1
            && holds(newest, file, 16) && holds(srm_path, image(), 12),
            "exact_worker: not cut after its copy");
      CHECK(     notices(MSG_SAVE_RAM_CUT_COPIED) == 1 && !errors(),
            "exact_worker: the cut copy not shown once");
      autosave_deinit();
      CHECK(notices(MSG_SAVE_RAM_CUT_COPIED) == 1,
            "exact_worker: shown again at the close");
   }
}

/* test_unreadable_file with a worker: its first write copies the file
 * that could not be read, then writes; once. */
static void test_unreadable_file_worker(void)
{
   unsigned char bad[32];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;

   memset(bad, 0, sizeof(bad));
   memcpy(bad, "#RZIPv\001#", 8);
   bad[10] = 1;    /* chunk size 65536 */
   bad[12] = 16;   /* 16 bytes in all */
   bad[20] = 8;    /* one chunk of 8 bytes, not deflate */
   memset(bad + 24, 0xee, 8);

   start();
   put(srm_path, bad, sizeof(bad));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(     !event_load_save_files(false)
         && notices(MSG_SAVE_FILE_UNREADABLE) == 1,
         "unreadable_worker: read, or not shown");
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   CHECK(holds(srm_path, image(), 12), "unreadable_worker: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, newest, sizeof(newest))
               == 1
         && holds(newest, bad, sizeof(bad)),
         "unreadable_worker: written over without its copy");
   wram[0] = 2;
   capture(h);
   capture(h);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 1
         && notices(MSG_SAVE_FILE_UNREADABLE) == 1,
         "unreadable_worker: copied or shown again");
   autosave_deinit();
}

/* test_reregister_in_callback's get_generation() pass: a registration
 * from inside it, at the check that serves the item's worker, is
 * refused with one error, and the worker goes on. */
static void test_reregister_in_generation(void)
{
   const save_items_state_t *st = save_items_state_get_ptr();
   struct retro_save_item items[1];
   struct retro_save_item other[1];
   autosave_t *h;

   other[0] = buffer_item("b", b_path);
   start();
   use_generation = true;
   items[0]       = blob_item("flash", flash_path);
   put(flash_path, "abcdef", 6);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "in_generation: not loaded");
   if (!(h = start_autosave(false)))
      return;
   memcpy(blob_state, "zbcdef", 6);
   generation++;
   rereg_items  = other;
   rereg_n      = 1;
   rereg_inside = REREG_GENERATION;
   capture(h);
   capture(h);
   CHECK(rereg_inside == 0 && rereg_refusals == 1,
         "in_generation: not refused");
   CHECK(errors() == 1 && logged('E', "get_generation()") == 1,
         "in_generation: not one error naming the call");
   CHECK(     st->current->num_items == 1 && st->num_issues == 1
         && st->issues[0].verdict == RETRO_SAVE_VERDICT_REFUSED,
         "in_generation: the set changed");
   CHECK(holds(flash_path, "zbcdef", 6) && !exists(b_path),
         "in_generation: wrong files");
   blob_state[0] = 'y';
   generation++;
   capture(h);
   capture(h);
   CHECK(holds(flash_path, "ybcdef", 6) && errors() == 1,
         "in_generation: the worker stopped");
   autosave_deinit();
}

/* test_blob_leaves with a worker: the image saved during the SET is its
 * writer's last, written by it (0); a save of the files while the
 * writer is held in its rename writes nothing beside it (1). */
static void test_blob_leaves_worker(void)
{
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 2; pass++)
   {
      unsigned saves;
      start();
      items[0] = blob_item("flash", flash_path);
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      CHECK(event_load_save_files(false), "blob_leaves_worker: not loaded");
      if (!start_autosave(false))
         return;
      memcpy(blob_state, "zbcdef", 6);
      if (pass)
         worker_rename(flash_path, 2);
      saves = blob_saves;
      register_items(NULL, 0);
      CHECK(     blob_saves == saves + 1 && !save_item_files.num_orphans
            && autosave_state.num_retired == 1,
            "blob_leaves_worker: no last image for its writer");
      if (pass)
      {
         wait_rename_held();
         CHECK(save_files() && holds(flash_path, "abcdef", 6),
               "blob_leaves_worker: written beside its writer");
         retired_release();
      }
      else
         retired_gone();
      CHECK(holds(flash_path, "zbcdef", 6),
            "blob_leaves_worker: the last image not written");
      CHECK(     save_files() && holds(flash_path, "zbcdef", 6)
            && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
            && !errors(), "blob_leaves_worker: a copy or an error");
      autosave_deinit();
   }
}
#endif

/* One id changing type: each type's held image stays, also when the
 * first type comes back. */
static void test_type_record_keeps_held(void)
{
   unsigned named;
   for (named = 0; named < 2; named++)
   {
      unsigned char v1[16];
      unsigned char other[20];
      unsigned char v2[16];
      unsigned char v3[16];
      unsigned char v4[16];
      struct retro_save_item items[1];

      start();
      path_mkdir(BLK);
      path_init_savefile_rtc(blk_srm);
      fill_bytes(v1, sizeof(v1), 0xb0);
      put(blk_srm, v1, sizeof(v1));
      items[0]        = blob_item("flash", blk_srm);
      items[0].format = "core:a";
      if (named)
         items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      register_items(items, 1);
      event_load_save_files(false);
      fill_bytes(other, sizeof(other), 0xd0);
      put(blk_srm, other, sizeof(other));
      block_copies(true);
      fill_bytes(v2, sizeof(v2), 0x70);
      memcpy(blob_state, v2, sizeof(v2));
      blob_len = sizeof(v2);
      save_unsynced();
      CHECK(holding("cfg/recovery", v2, sizeof(v2)) == 1,
            "type_keeps_held: the first image not held");
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      fill_bytes(v3, sizeof(v3), 0x33);
      memcpy(blob_state, v3, sizeof(v3));
      blob_len = sizeof(v3);
      save_unsynced();
      save_unsynced();
      CHECK(     holding("cfg/recovery", v2, sizeof(v2)) == 1
            && holding("cfg/recovery", v3, sizeof(v3)) == 1,
            "type_keeps_held: the old type's image replaced");
      items[0].format = "core:a";
      register_items(items, 1);
      event_save_items_fill(false);
      fill_bytes(v4, sizeof(v4), 0x44);
      memcpy(blob_state, v4, sizeof(v4));
      blob_len = sizeof(v4);
      save_unsynced();
      CHECK(     holding("cfg/recovery", v2, sizeof(v2)) == 1
            && holding("cfg/recovery", v3, sizeof(v3)) == 1
            && holding("cfg/recovery", v4, sizeof(v4)) == 1,
            "type_keeps_held: an image replaced when the type came back");
      block_copies(false);
   }
}

/* A type change's copy that cannot be made: the file is never written
 * over, and each image that cannot be written goes to a recovery file.
 * Passes: the save of the files (0); the leaving item's last image
 * (1); with workers, the new item's worker, which cannot copy either,
 * and holds its image, then the save of the files after the close's
 * join writes it there (2); its last
 * image once the item leaves, recovered by its writer and shown at the
 * reap (3) or at the close (4); a worker started after the fill took
 * the waiting image, once that image's own copy has failed (5). */
static void test_type_change_uncopied(void)
{
   unsigned char old[12];
   unsigned char want[12];
   unsigned char last[12];
   struct retro_save_item items[2];
   unsigned pass;
#ifdef HAVE_THREADS
   autosave_t *h;
   const unsigned passes = 6;
#else
   const unsigned passes = 2;
#endif

   memset(old, 0x21, sizeof(old));
   for (pass = 0; pass < passes; pass++)
   {
      start();
      path_mkdir(BLK);
      put(blk_srm, old, sizeof(old));
      items[0]        = buffer_item("a", blk_srm);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      block_copies(true);
#ifdef HAVE_THREADS
      if (pass == 3)
         worker_rename(blk_srm, 0);
      if (pass >= 2 && pass != 5 && !(h = start_autosave(false)))
         return;
      if (pass == 3)
         CHECK(worker_named(h),
               "type_change_uncopied: worker_temp not the worker's temporary");
#endif
      wram[1]         = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
#ifdef HAVE_THREADS
      /* Pass 3 fills from the file its retired writer has written */
      if (pass == 3)
         CHECK(wait_puts(1) && holds(blk_srm, want, sizeof(want)),
               "type_change_uncopied: the last image not written");
#endif
      event_save_items_fill(false);
      CHECK(!memcmp(image(), want, sizeof(want)),
            "type_change_uncopied: not filled from the last image");
      if (pass != 5)
         wram[2] = 9;
      memcpy(last, image(), sizeof(last));
      if (pass < 2)
      {
         if (pass)
         {
            items[1] = buffer_item("c", b_path);
            register_items(items + 1, 1);
         }
         CHECK(!save_files() && holds(blk_srm, old, sizeof(old)),
               "type_change_uncopied: written without its copy");
         CHECK(     recovered() == 2
               && holding("cfg/recovery", want, sizeof(want)) == 1
               && holding("cfg/recovery", last, sizeof(last)) == 1
               && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
               "type_change_uncopied: an image not recovered");
         continue;
      }
#ifdef HAVE_THREADS
      /* Pass 5's worker starts beside the image kept to be copied. */
      if (!(h = pass == 5 ? start_autosave(false) : wait_item_worker()))
         return;
      capture(h);
      capture(h);
      CHECK(holds(blk_srm, pass == 5 ? old : want, 12),
            "type_change_uncopied: the worker wrote without its copy");
      if (pass == 3 || pass == 4)
      {
         /* Its image waits for its writer to end. */
         wram[3] = 7;
         memcpy(last, image(), sizeof(last));
         items[1] = buffer_item("c", b_path);
         register_items(items + 1, 1);
      }
      if (pass == 3)
      {
         save_files();
         /* Only the held file, which the retiring worker may have
          * given its last image already */
         CHECK(recovered() == 1,
               "type_change_uncopied: written beside its writer");
         retired_gone();
      }
      else
         autosave_deinit();
      CHECK(!save_files(), "type_change_uncopied: written");
      if (pass == 3)
         autosave_deinit();
      CHECK(holds(blk_srm, pass == 5 ? old : want, 12),
            "type_change_uncopied: written over without its copy");
      CHECK(     holding("cfg/recovery", last, sizeof(last)) == 1
            && holding("cfg/recovery", want, sizeof(want))
               == (pass == 5 ? 1 : 0),
            "type_change_uncopied: an image lost");
      /* Pass 5: the kept image's copy and the item's write each fail,
       * into the file the worker's check held its image in and named */
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "type_change_uncopied: the recovery not shown once");
#endif
   }
}

#ifdef HAVE_THREADS
/* An item written in place (smb://, nfs://; stood in for here) gets a
 * worker, which writes it in place. A save of the files while the
 * worker writes it hands its image to the worker, which writes it
 * after its own: the main thread never writes the file, and the newest
 * lands last. */
static void test_item_in_place_worker(void)
{
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   in_place_srm = true;
   if (!(h = start_autosave(false)))
   {
      autosave_deinit();
      in_place_srm = false;
      return;
   }
   open_hold(true);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_open_held();
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files(), "in_place: not saved");
   open_hold(false);
   CHECK(wait_holds(srm_path, newer, 12),
         "in_place: the newest image not last");
   wait_worker_done(h);
   CHECK(holds(srm_path, newer, 12) && !saved(srm_path),
         "in_place: written by the main thread, or an older image last");
   wram[0] = 3;
   CHECK(save_files() && wait_holds(srm_path, image(), 12)
         && !saved(srm_path),
         "in_place: a save of the files not handed to the worker");
   CHECK(!notice_num && !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "in_place: a notice or a copy");
   autosave_deinit();
   in_place_srm = false;
}


/* The frame loop's checks until @h asks again. It asks before it takes
 * a flush: until that is written too. */
static bool serve_until_requested(autosave_t *h)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (     retro_atomic_load_acquire_int(&h->snapshot_requested)
            && !autosave_flush_waiting(h))
         return true;
      autosave_check();
      retro_sleep(1);
   }
   return false;
}

/* An item whose name has no room for ".auto.tmp": its worker writes it
 * all the same, and a newer image a save of the files writes while the
 * worker renames an older one is written again after it. */
static void test_item_long_name(void)
{
   char path[PATH_MAX_LENGTH], tmp[PATH_MAX_LENGTH], name[251];
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;
#ifdef _WIN32
   /* Its path is past MAX_PATH first */
   return;
#endif
   memset(name, 'g', sizeof(name) - 5);
   strlcpy(name + sizeof(name) - 5, ".srm", 5);
   fill_pathname_join(path, dir_s, name, sizeof(path));
   fill_pathname(tmp, path, ".srm.atm", sizeof(tmp));
   start();
   items[0] = buffer_item("srm", path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   CHECK(wait_holds(path, image(), 12),
         "long_name: not written without another check");
   CHECK(serve_until_requested(h), "long_name: the worker did not ask again");
   CHECK(!exists(tmp), "long_name: a temporary left");

   /* A quiet check first: the change is then written at once. */
   capture(h);
   worker_rename(path, 2);
   CHECK(worker_named(h),
         "long_name: worker_temp not the worker's temporary");
   wram[0] = 2;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 3;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files() && holds(path, newer, 12),
         "long_name: the save of the files not written");
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   wait_worker_done(h);
   worker_rename(NULL, 0);
   CHECK(holds(path, newer, 12),
         "long_name: an older image over the save of the files");
   CHECK(     !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !notice_num,
         "long_name: a copy or a notice");
   autosave_deinit();
   remove(path);
}
#endif

#ifdef HAVE_THREADS
/* A worker whose rename fails (test_item_write_keeps_old_on_failed_rename
 * with a worker): the file keeps its old contents, no temporary is
 * left, and the image, still in memory, is not recovered but written
 * at the next check once it can be. */
static void test_item_worker_failed_rename(void)
{
   char tmp[PATH_MAX_LENGTH];
   unsigned char file[12];
   struct retro_save_item items[1];
   autosave_t *h;
   strlcpy(tmp, srm_path, sizeof(tmp));
   strlcat(tmp, AUTOSAVE_TMP_SUFFIX, sizeof(tmp));
   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   CHECK(holds(srm_path, file, sizeof(file)) && !exists(tmp),
         "worker_failed_rename: the old file not kept, or a temporary left");
   CHECK(!recovered() && !holding(BACKUPS, image(), 12),
         "worker_failed_rename: an image still in memory recovered");
   worker_rename(NULL, 0);
   capture(h);
   CHECK(holds(srm_path, image(), 12) && !saved(srm_path),
         "worker_failed_rename: not written by the worker after");
   autosave_deinit();
}

/* With a worker (test_item_changed_elsewhere's worker half): its own
 * writes are never taken for another program's; another program's
 * write is copied (changed-elsewhere) before the worker goes over it,
 * each time, and shown once a session. */
static void test_item_changed_elsewhere_worker(void)
{
   unsigned char file[12], other[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   int64_t mtime = 0;
   start();
   fill_bytes(file, sizeof(file), 0x80);
   put(srm_path, file, sizeof(file));
   /* Aged: the worker's own writes change its mtime. */
   CHECK(     path_get_mtime(srm_path, &mtime)
         && path_set_mtime(srm_path, mtime - 60),
         "changed_worker: cannot age the file");
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   capture(h);
   wram[0] = 2;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12), "changed_worker: an own write lost");
   CHECK(     !copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
         && !notice_num,
         "changed_worker: an own write copied or shown");
   fill_bytes(other, sizeof(other), 0x90);
   put(srm_path, other, sizeof(other));
   wram[0] = 3;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12) && !saved(srm_path),
         "changed_worker: not written by the worker");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
               sizeof(newest)) == 1
         && holds(newest, other, sizeof(other))
         && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_worker: written over without its copy, or not shown once");
   put(srm_path, other, 8);
   wram[0] = 4;
   capture(h);
   capture(h);
   /* dir_paths_new() does not sort: each copy by what it holds */
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0) == 2
         && holding(BACKUPS, other, 8) == 1
         && holding(BACKUPS, other, sizeof(other)) == 1
         && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1,
         "changed_worker: a second change not copied, or shown again");
   wram[0] = 5;
   capture(h);
   capture(h);
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 2
         && notice_num == 1,
         "changed_worker: an own write after it copied or shown");
   autosave_deinit();
}

/* The main thread's write while the worker has renamed its write in
 * but not yet kept its stat: the worker's write is its own (pass 0),
 * another program's write after it is copied and told (1). */
static void test_item_main_write_landed(void)
{
   unsigned char file[12], other[16];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      int64_t mtime = 0;
      start();
      fill_bytes(file, sizeof(file), 0x80);
      fill_bytes(other, sizeof(other), 0x90);
      put(srm_path, file, sizeof(file));
      /* Aged: the worker's write changes its stat. */
      CHECK(     path_get_mtime(srm_path, &mtime)
            && path_set_mtime(srm_path, mtime - 60),
            "main_write_landed: cannot age the file");
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(srm_path, 4);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      if (pass)
      {
         put(srm_path, other, sizeof(other));
         CHECK(     path_get_mtime(srm_path, &mtime)
               && path_set_mtime(srm_path, mtime + 4),
               "main_write_landed: cannot date the other write");
      }
      wram[0] = 2;
      CHECK(save_files() && holds(srm_path, image(), 12),
            "main_write_landed: the save of the files not written");
      worker_rename(NULL, 0);
      wait_worker_done(h);
      if (pass)
         CHECK(     copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
                     sizeof(newest)) == 1
               && holds(newest, other, sizeof(other))
               && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
               "main_write_landed: another program's write not told");
      else
         CHECK(     !copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0)
               && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
               "main_write_landed: the worker's write taken for another "
               "program's");
      autosave_deinit();
   }
}
#endif

/* A write in place that fails part-way, by the worker (passes 0, 1) or
 * the main thread (2, 3): its image is recovered, and the next write
 * takes what it left for its own, not another program's. Once another
 * program writes the file after it (1, 3), that is copied and told. */
static void test_item_in_place_failed_then(void)
{
   unsigned char file[12], other[16], m1[12];
   char rec[PATH_MAX_LENGTH], newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      int64_t mtime = 0;
#ifdef HAVE_THREADS
      autosave_t *h = NULL;
#else
      if (pass < 2)
         continue;
#endif
      start();
      fill_bytes(file, sizeof(file), 0x80);
      fill_bytes(other, sizeof(other), 0x90);
      put(srm_path, file, sizeof(file));
      CHECK(     path_get_mtime(srm_path, &mtime)
            && path_set_mtime(srm_path, mtime - 60),
            "in_place_failed: cannot age the file");
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      in_place_srm = true;
#ifdef HAVE_THREADS
      if (pass < 2 && !(h = start_autosave(false)))
      {
         in_place_srm = false;
         return;
      }
#endif
      short_write(true);
      wram[0] = 1;
      memcpy(m1, image(), sizeof(m1));
      save_files();
#ifdef HAVE_THREADS
      if (h)
         wait_worker_done(h);
#endif
      short_write(false);
      if (pass & 1)
      {
         put(srm_path, other, sizeof(other));
         CHECK(     path_get_mtime(srm_path, &mtime)
               && path_set_mtime(srm_path, mtime + 4),
               "in_place_failed: cannot date the other write");
      }
      wram[0] = 2;
      save_files();
#ifdef HAVE_THREADS
      /* Its flags shown at the next check */
      if (h)
      {
         wait_worker_done(h);
         capture(h);
      }
#endif
      CHECK(     copies(BACKUPS, SAVE_BACKUP_UNSAVED, rec, sizeof(rec)) == 1
            && holds(rec, m1, sizeof(m1))
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "in_place_failed: the image not recovered, or not told");
      CHECK(holds(srm_path, image(), 12), "in_place_failed: not written");
      if (pass & 1)
         CHECK(     copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
                     sizeof(newest)) == 1
               && holds(newest, other, sizeof(other))
               && notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1,
               "in_place_failed: another program's write not told");
      else
         CHECK(     !copies(BACKUPS, SAVE_BACKUP_CHANGED_ELSEWHERE, NULL, 0)
               && !notices(MSG_SAVE_CHANGED_ELSEWHERE),
               "in_place_failed: what it left taken for another program's");
#ifdef HAVE_THREADS
      if (h)
         autosave_deinit();
#endif
      in_place_srm = false;
   }
}

#ifdef HAVE_THREADS
/* Past any flush the worker has taken */
static void wait_flushed(autosave_t *h)
{
   unsigned i;
   for (i = 0; autosave_flush_waiting(h) && i < 5000; i++)
      retro_sleep(1);
   CHECK(i < 5000, "a flush not taken");
}

/* test_item_flush_points with a worker resting a long interval: the
 * kept flushes hand the item to it, which writes a changed one at once
 * and not an unchanged one. A failed one is shown once and recovers
 * nothing: the image stays in memory, written once it can be. */
static void test_item_flush_points_worker(void)
{
   unsigned char file[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   fill_bytes(file, sizeof(file), 0xa0);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   worker_rename(srm_path, 0);
   if (!(h = start_autosave(false)))
      return;
   CHECK(worker_named(h),
         "flush_worker: worker_temp not the worker's temporary");
   h->interval = 100;
   autosave_lock();
   autosave_unlock();
   wram[0] = 1;
   event_flush_kept_save_files(true, false);
   CHECK(wait_puts(1) && holds(srm_path, image(), 12) && !saved(srm_path),
         "flush_worker: not written by the resting worker");
   filestream_delete(srm_path);
   event_flush_kept_save_files(true, false);
   wait_flushed(h);
   CHECK(!exists(srm_path), "flush_worker: an unchanged image written");
   worker_rename(srm_path, 1);
   wram[0] = 2;
   /* The check's notice pass alone: a full check would hand the
    * worker a copy to write once the rename is let go. */
   event_flush_kept_save_files(true, false);
   wait_flushed(h);
   save_file_check_notices(h->file, h->path, false);
   event_flush_kept_save_files(true, false);
   wait_flushed(h);
   save_file_check_notices(h->file, h->path, false);
   worker_rename(NULL, 0);
   CHECK(     notices(MSG_SAVE_WRITE_FAILED) == 1
         && !recovered() && !holding(BACKUPS, image(), 12)
         && !exists(srm_path),
         "flush_worker: a failure shown twice, or a kept image recovered");
   event_flush_kept_save_files(true, false);
   CHECK(wait_puts(2) && holds(srm_path, image(), 12) && !saved(srm_path),
         "flush_worker: not written once it can be");
   autosave_deinit();
}

/* test_state_load_backs_up_item with a worker resting a long interval:
 * the flush hands the item to it, which writes it at once and owes
 * the copy after; its next write after the load makes it. Pass 1 in
 * place. */
static void test_state_load_backs_up_item_worker(void)
{
   unsigned char file[12], pre[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   bool written;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      in_place_srm = pass == 1;
      fill_bytes(file, sizeof(file), 0xc0);
      put(srm_path, file, sizeof(file));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!in_place_srm)
         worker_rename(srm_path, 0);
      if (!(h = start_autosave(false)))
         break;
      CHECK(in_place_srm || worker_named(h),
            "state_load_worker: worker_temp not the worker's temporary");
      h->interval = 100;
      autosave_lock();
      autosave_unlock();
      wram[0] = 1;
      memcpy(pre, image(), sizeof(pre));
      event_flush_save_files(true, false, bsl);
      CHECK(     (in_place_srm ? wait_holds(srm_path, pre, 12)
                  : wait_puts(1) && holds(srm_path, pre, 12))
            && !saved(srm_path),
            "state_load_worker: not written by the resting worker");
      CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
            "state_load_worker: a copy before the load");
      wram[0] = 2;
      wait_requested(h);
      autosave_lock();
      autosave_unlock();
      written = in_place_srm ? wait_holds(srm_path, image(), 12)
         : wait_puts(2) && holds(srm_path, image(), 12);
      /* The worker logs its copy: the log is read once it is joined. */
      autosave_deinit();
      CHECK(written && !saved(srm_path),
            "state_load_worker: the load not written by the worker");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
                  sizeof(newest)) == 1
            && holds(newest, pre, 12),
            "state_load_worker: no copy of the pre-load save");
   }
   in_place_srm = false;
}

/* The worker writes one state load's image and holds the next: a third
 * load's image takes the next one's place, quietly, and no file holds
 * that one; in place (pass 1), a SAVE_FILES then goes to a recovery
 * file and says it is only in memory. */
static void test_flush_both_slots_out(void)
{
   unsigned char second[12], third[12], fourth[12];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      in_place_srm = pass == 1;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      h->interval = 100;
      autosave_lock();
      autosave_unlock();
      if (in_place_srm)
         open_hold(true);
      else
         worker_rename(srm_path, 2);
      CHECK(in_place_srm || worker_named(h),
            "both_slots_out: worker_temp not the worker's temporary");
      wram[0] = 1;
      event_flush_save_files(true, false, bsl);
      if (in_place_srm)
         wait_open_held();
      else
         wait_rename_held();
      wram[0] = 2;
      memcpy(second, image(), sizeof(second));
      event_flush_save_files(true, false, bsl);
      wram[0] = 3;
      memcpy(third, image(), sizeof(third));
      notice_num = 0;
      event_flush_save_files(true, false, bsl);
      CHECK(     !recovered() && !notice_num
            && !image_files(second, 12) && !image_files(third, 12),
            "both_slots_out: the third load's image refused");
      if (in_place_srm)
      {
         wram[0] = 4;
         memcpy(fourth, image(), sizeof(fourth));
         CHECK(     !event_save_files(true, false, false, true, NULL, NULL)
               && event_save_files_in_memory()
               && !event_save_files_held()
               && image_files(fourth, 12) == 1,
               "both_slots_out: said saved, or the image in no file");
         open_hold(false);
      }
      else
         worker_rename(NULL, 0);
      CHECK(     in_place_srm ? wait_holds(srm_path, third, 12)
               : wait_puts(2) && holds(srm_path, third, 12),
            "both_slots_out: the third load's image not written");
      autosave_deinit();
      CHECK(!image_files(second, 12),
            "both_slots_out: the second load's image kept");
   }
   in_place_srm = false;
}

/* As both_slots_out, the third load's image the second's: the slot
 * filled last holds it, so no recovery file and no notice. */
static void test_flush_both_out_same(void)
{
   unsigned char second[12];
   struct retro_save_item items[1];
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   h->interval = 100;
   autosave_lock();
   autosave_unlock();
   worker_rename(srm_path, 2);
   CHECK(worker_named(h),
         "both_out_same: worker_temp not the worker's temporary");
   wram[0] = 1;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   wram[0] = 2;
   memcpy(second, image(), sizeof(second));
   event_flush_save_files(true, false, bsl);
   notice_num = 0;
   event_flush_save_files(true, false, bsl);
   CHECK(!recovered() && !notice_num,
         "both_out_same: the image the slot holds recovered");
   worker_rename(NULL, 0);
   CHECK(wait_puts(2) && holds(srm_path, second, 12),
         "both_out_same: the second load's image not written");
   autosave_deinit();
}

/* A kept image waits behind one being written, and a larger image
 * finds no memory to grow its slot: that one is refused, and the kept
 * image stays and is written after the first. */
static void test_flush_kept_no_memory(void)
{
   unsigned char file[12], kept[12], larger[20];
   struct retro_save_item items[1];
   autosave_t *h;
   bool took;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   fill_bytes(file, sizeof(file), 0x30);
   put(srm_path, file, sizeof(file));
   items[0] = blob_item("flash", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   h->interval = 100;
   autosave_lock();
   autosave_unlock();
   worker_rename(srm_path, 2);
   CHECK(worker_named(h),
         "kept_no_memory: worker_temp not the worker's temporary");
   blob_state[0] = 0x41;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   fill_bytes(kept, sizeof(kept), 0x50);
   fill_bytes(larger, sizeof(larger), 0x60);
   autosave_flush(h, kept, sizeof(kept), 0, 0, true, false, false);
   fail_realloc_size = sizeof(larger);
   took = autosave_flush(h, larger, sizeof(larger), 0, 0, false, false,
         false);
   fail_realloc_size = 0;
   w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
   CHECK(     !took
         && (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT))
            == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT),
         "kept_no_memory: the kept image not left waiting");
   worker_rename(NULL, 0);
   CHECK(wait_puts(2) && holds(srm_path, kept, sizeof(kept)),
         "kept_no_memory: the kept image not written after the first");
   autosave_deinit();
}

/* As kept_no_memory, the larger image a state load's: the kept image
 * owes the load's copy, and a kept flush after the load replaces it no
 * more. Pass 1, the image waiting was paid by a main thread write that
 * failed and is never written: the copy is owed at once. No copy holds
 * memory from after the load. */
static void test_flush_kept_load_no_memory(void)
{
   unsigned char file[12], kept[12], larger[20], after[20];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   bool took;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      fill_bytes(file, sizeof(file), 0x30);
      put(srm_path, file, sizeof(file));
      items[0] = blob_item("flash", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      h->interval = 100;
      autosave_lock();
      autosave_unlock();
      worker_rename(srm_path, 2);
      CHECK(worker_named(h),
            "kept_load_no_memory: worker_temp not the worker's temporary");
      blob_state[0] = 0x41;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      fill_bytes(kept, sizeof(kept), 0x50);
      if (pass)
      {
         memcpy(blob_state, kept, sizeof(kept));
         event_flush_save_files(true, false, bsl);
         CHECK(autosave_main_pay(h, false),
               "kept_load_no_memory: the waiting image not paid");
      }
      else
         autosave_flush(h, kept, sizeof(kept), 0, 0, true, true,
               false);
      fill_bytes(larger, sizeof(larger), 0x60);
      memcpy(blob_state, larger, sizeof(larger));
      blob_len          = sizeof(larger);
      notice_num        = 0;
      fail_realloc_size = sizeof(larger);
      event_flush_save_files(true, false, bsl);
      fail_realloc_size = 0;
      w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
      CHECK(     image_files(larger, sizeof(larger)) == 1 && notice_num
            &&    (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
                     | AUTOSAVE_FLUSH_PAID | bsl))
               == (pass ? AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_PAID
                        : AUTOSAVE_FLUSH_FULL | bsl)
            && (   !pass
                || (retro_atomic_load_acquire_int(&h->file->owed) & bsl)),
            "kept_load_no_memory: the load's copy not owed before it");
      fill_bytes(after, sizeof(after), 0x70);
      took = autosave_flush(h, after, sizeof(after), 0, 0, true, true,
            false);
      CHECK(took == (pass == 1),
            "kept_load_no_memory: the kept image replaced after the load");
      worker_rename(NULL, 0);
      CHECK(     wait_puts(2)
            && (pass ? holds(srm_path, after, sizeof(after))
                     : holds(srm_path, kept, sizeof(kept))),
            "kept_load_no_memory: not the image expected written");
      autosave_deinit();
      memset(blob_state, 0x7a, sizeof(after));
      blob_len = sizeof(after);
      close_items();
      CHECK(     holding(BACKUPS, kept, sizeof(kept)) == 1
            && !holding(BACKUPS, after, sizeof(after)),
            "kept_load_no_memory: the copy before the load not of the "
            "memory before it");
      event_save_items_deinit();
   }
}

/* As both_slots_out, of a blob grown past the slot the second load's
 * image waits in: the third grows that slot and takes its place,
 * quietly. With no memory to grow it (pass 1), the third is refused
 * and the second is still written after the first. */
static void test_flush_both_out_grown(void)
{
   unsigned char file[12], second[12], third[20];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      fill_bytes(file, sizeof(file), 0x30);
      put(srm_path, file, sizeof(file));
      items[0] = blob_item("flash", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      h->interval = 100;
      autosave_lock();
      autosave_unlock();
      worker_rename(srm_path, 2);
      CHECK(worker_named(h),
            "both_out_grown: worker_temp not the worker's temporary");
      blob_state[0] = 0x41;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      fill_bytes(second, sizeof(second), 0x50);
      memcpy(blob_state, second, sizeof(second));
      event_flush_save_files(true, false, bsl);
      fill_bytes(third, sizeof(third), 0x60);
      memcpy(blob_state, third, sizeof(third));
      blob_len   = sizeof(third);
      notice_num = 0;
      if (pass)
         fail_realloc_size = sizeof(third);
      event_flush_save_files(true, false, bsl);
      fail_realloc_size = 0;
      CHECK(     pass
            || (   !recovered() && !notice_num
                && !image_files(second, sizeof(second))
                && !image_files(third, sizeof(third))),
            "both_out_grown: the grown image refused");
      CHECK(     !pass
            || (   image_files(third, sizeof(third)) == 1 && notice_num
                && !image_files(second, sizeof(second))),
            "both_out_grown: the image with no room not refused");
      worker_rename(NULL, 0);
      CHECK(     wait_puts(2)
            && (pass ? holds(srm_path, second, sizeof(second))
                     : holds(srm_path, third, sizeof(third))),
            "both_out_grown: not the newest image written");
      autosave_deinit();
      CHECK(pass || !image_files(second, sizeof(second)),
            "both_out_grown: the second load's image kept");
   }
}

/* A state load's torn image finds both slots full and a settled one
 * waiting in the newer: that one is written and owes the load's copy,
 * and the torn one then goes to a recovery file, told as an aside is;
 * the file still holds a settled image. A torn image waiting gives
 * way to a torn (pass 1) or settled (pass 2) one. The write before
 * failed, so the torn images are taken. */
static void test_flush_both_out_torn(void)
{
   unsigned char second[12], third[12];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 3; pass++)
   {
      const unsigned char *newest = pass ? third : second;
      const unsigned char *lost   = pass ? second : third;
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      worker_rename(srm_path, 1);
      wram[0] = 1;
      capture(h);
      CHECK(retro_atomic_load_acquire_int(&h->failed),
            "both_out_torn: the refused rename not failed");
      h->interval = 100;
      worker_rename(srm_path, 2);
      wram[0] = 2;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      snapshot_ready = pass == 0;
      wram[0]        = 3;
      memcpy(second, image(), sizeof(second));
      event_flush_save_files(true, false, bsl);
      snapshot_ready = pass == 2;
      wram[0]        = 4;
      memcpy(third, image(), sizeof(third));
      notice_num     = 0;
      event_flush_save_files(true, false, bsl);
      CHECK(     !recovered() && !notice_num
            && !image_files(second, 12) && !image_files(third, 12),
            "both_out_torn: the third load's image refused");
      worker_rename(NULL, 0);
      wait_flushed(h);
      CHECK(holds(srm_path, newest, 12),
            "both_out_torn: not the newest image expected written");
      /* As save_item_keeps() asks it while the game is saving */
      CHECK(     save_item_file_settled(&save_item_files.files[0])
            == (pass != 1),
            "both_out_torn: the newest image not settled as written");
      CHECK(     pass
            || (   holding("cfg/recovery", third, 12) == 1
                && recovered() == 1),
            "both_out_torn: the torn image not set aside");
      autosave_deinit();
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == (pass ? 0u : 1u),
            "both_out_torn: the aside not told once");
      snapshot_ready = true;
      wram[0]        = 5;
      close_items();
      CHECK(     holds(srm_path, image(), 12)
            && holding(BACKUPS, newest, 12) == 1
            && (pass ? !image_files(lost, 12)
                     :    image_files(lost, 12) == 1
                       && holding("cfg/recovery", lost, 12) == 1),
            "both_out_torn: not the newest image expected copied");
      event_save_items_deinit();
   }
}

/* As both_out_torn pass 0, the settled image a kept flush's: the torn
 * one does not take its place, and a kept flush after the load
 * replaces it no more; it is written, and the load's copy holds it.
 * The torn one is set aside after it. */
static void test_flush_kept_torn(void)
{
   unsigned char second[12], third[12], fourth[12];
   struct retro_save_item items[1];
   autosave_t *h;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   CHECK(retro_atomic_load_acquire_int(&h->failed),
         "kept_torn: the refused rename not failed");
   h->interval = 100;
   worker_rename(srm_path, 2);
   wram[0] = 2;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   wram[0] = 3;
   memcpy(second, image(), sizeof(second));
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 4;
   memcpy(third, image(), sizeof(third));
   notice_num     = 0;
   event_flush_save_files(true, false, bsl);
   w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
   CHECK(     !recovered() && !notice_num && !image_files(third, 12)
         && (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
               | AUTOSAVE_FLUSH_ASIDE | bsl))
            == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_ASIDE | bsl),
         "kept_torn: the kept image not left owing the load's copy");
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(fourth, image(), sizeof(fourth));
   event_flush_kept_save_files(true, false);
   worker_rename(NULL, 0);
   CHECK(wait_puts(2) && holds(srm_path, second, 12),
         "kept_torn: not the kept image written");
   CHECK(save_item_file_settled(&save_item_files.files[0]),
         "kept_torn: the kept image not settled as written");
   wait_flushed(h);
   CHECK(holding("cfg/recovery", third, 12) == 1 && recovered() == 1,
         "kept_torn: the torn image not set aside");
   autosave_deinit();
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "kept_torn: the aside not told once");
   wram[0] = 6;
   close_items();
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, second, 12) == 1
         && image_files(third, 12) == 1 && !holding(BACKUPS, fourth, 12),
         "kept_torn: the copy before the load not the kept image");
   event_save_items_deinit();
}

/* A state load's torn image behind a settled kept one waiting: with the
 * file settled the save keeps it and sets the torn one aside (pass 0);
 * after a failed write the worker's kept one keeps its place (pass 1).
 * Both end the same: the kept image written and copied for the load,
 * the torn one in one recovery file, told once. */
static void test_flush_torn_aside_same(void)
{
   unsigned char kept[12], torn[12];
   bool got[2][6];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   memset(got, 0, sizeof(got));
   for (pass = 0; pass < 2; pass++)
   {
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      if (pass)
      {
         worker_rename(srm_path, 1);
         wram[0] = 1;
         capture(h);
         CHECK(retro_atomic_load_acquire_int(&h->failed),
               "torn_aside_same: the refused rename not failed");
      }
      h->interval = 100;
      worker_rename(srm_path, 2);
      wram[0] = 2;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      wram[0] = 3;
      memcpy(kept, image(), sizeof(kept));
      event_flush_kept_save_files(true, false);
      snapshot_ready = false;
      wram[0]        = 4;
      memcpy(torn, image(), sizeof(torn));
      notice_num     = 0;
      event_flush_save_files(true, false, bsl);
      w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
      CHECK(     (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT | bsl))
                 == (AUTOSAVE_FLUSH_FULL | bsl)
            && (pass ? !recovered() && (w & AUTOSAVE_FLUSH_ASIDE)
                     : recovered() == 1 && !(w & AUTOSAVE_FLUSH_ASIDE)),
            "torn_aside_same: not the path expected");
      worker_rename(NULL, 0);
      wait_flushed(h);
      got[pass][0] = holds(srm_path, kept, 12);
      got[pass][1] =    holding("cfg/recovery", torn, 12) == 1
                     && recovered() == 1;
      autosave_deinit();
      ran(60.0);
      got[pass][2] = notices(MSG_SAVE_RECOVERY_NEWER) == 1;
      snapshot_ready = true;
      wram[0]        = 5;
      close_items();
      got[pass][3] = holds(srm_path, image(), 12);
      got[pass][4] =    holding(BACKUPS, kept, 12) == 1
                     && !holding(BACKUPS, torn, 12);
      got[pass][5] = image_files(torn, 12) == 1 && recovered() == 1;
      event_save_items_deinit();
   }
   CHECK(!memcmp(got[0], got[1], sizeof(got[0])),
         "torn_aside_same: the two paths end differently");
   CHECK(got[1][0] && got[1][1] && got[1][2],
         "torn_aside_same: not written and set aside");
   CHECK(got[1][3] && got[1][4] && got[1][5],
         "torn_aside_same: not the kept image copied");
}

/* A settled state load after a torn one takes the place of the kept
 * image the torn one was set aside behind (pass 1, after a failed
 * write), or follows a save that set it aside (pass 0). The torn image
 * is older memory than the newest: on both paths its recovery file is
 * no newer than the save that holds that. */
static void test_flush_aside_carried(void)
{
   unsigned char torn[12], later[12];
   bool newer[2];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   newer[0] = newer[1] = true;
   for (pass = 0; pass < 2; pass++)
   {
      char rec[PATH_MAX_LENGTH];
      int64_t save_mt = 0;
      int64_t rec_mt  = 0;
      *rec = '\0';
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         break;
      if (pass)
      {
         worker_rename(srm_path, 1);
         wram[0] = 1;
         capture(h);
         CHECK(retro_atomic_load_acquire_int(&h->failed),
               "aside_carried: the refused rename not failed");
      }
      h->interval = 100;
      worker_rename(srm_path, 2);
      wram[0] = 2;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      wram[0] = 3;
      event_flush_kept_save_files(true, false);
      snapshot_ready = false;
      wram[0]        = 4;
      memcpy(torn, image(), sizeof(torn));
      notice_num     = 0;
      event_flush_save_files(true, false, bsl);
      snapshot_ready = true;
      wram[0]        = 5;
      memcpy(later, image(), sizeof(later));
      event_flush_save_files(true, false, bsl);
      w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
      CHECK(     !memcmp(h->flush_buf[!h->flush_fill], later, sizeof(later))
            && ((w & AUTOSAVE_FLUSH_ASIDE) != 0) == (pass == 1),
            "aside_carried: not the path expected");
      worker_rename(NULL, 0);
      wait_flushed(h);
      CHECK(holds(srm_path, later, 12),
            "aside_carried: not the newest image written");
      CHECK(     holder("cfg/recovery", torn, 12, rec)
            && holding("cfg/recovery", torn, 12) == 1,
            "aside_carried: the torn image not set aside");
      if (path_get_mtime(srm_path, &save_mt) && path_get_mtime(rec, &rec_mt))
         newer[pass] = rec_mt > save_mt;
      autosave_deinit();
      ran(60.0);
      CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
            "aside_carried: the aside not told once");
      wram[0] = 6;
      close_items();
      event_save_items_deinit();
   }
   CHECK(!newer[0] && !newer[1],
         "aside_carried: the torn image's file newer than the save");
}

/* A carried torn image is put after the newer one it rides on, which
 * takes the disk's last room (pass 0), freeing the old save's for it;
 * or which replaces the save that held the torn image's bytes until
 * then (pass 1). Each image ends on a file. */
static void test_flush_aside_after_newer(void)
{
   unsigned char torn[12], later[12];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   int w;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(srm_path, 1);
      wram[0] = 1;
      capture(h);
      CHECK(retro_atomic_load_acquire_int(&h->failed),
            "aside_after_newer: the refused rename not failed");
      h->interval = 100;
      worker_rename(srm_path, 2);
      /* A kept flush's: no copy of it is owed */
      wram[0] = 2;
      event_flush_kept_save_files(true, false);
      wait_rename_held();
      wram[0] = 3;
      event_flush_kept_save_files(true, false);
      snapshot_ready = false;
      wram[0]        = pass ? 2 : 4;
      memcpy(torn, image(), sizeof(torn));
      /* The refused rename's notice */
      save_file_check_notices(h->file, srm_path, false);
      notice_num     = 0;
      event_flush_save_files(true, false, bsl);
      snapshot_ready = true;
      wram[0]        = 5;
      memcpy(later, image(), sizeof(later));
      event_flush_save_files(true, false, bsl);
      w = retro_atomic_load_acquire_int(&h->flush[!h->flush_fill]);
      CHECK(     (w & AUTOSAVE_FLUSH_ASIDE)
            && !memcmp(h->flush_buf[!h->flush_fill], later, sizeof(later))
            && !image_files(later, 12),
            "aside_after_newer: not the path expected");
      if (!pass)
      {
         /* The held rename frees no room: no file was there */
         retro_atomic_store_release_int(&disk_room, 0);
         room_hooked = true;
      }
      worker_rename(NULL, 0);
      wait_flushed(h);
      room_hooked = false;
      CHECK(holds(srm_path, later, 12),
            "aside_after_newer: the newer image not written");
      CHECK(image_files(torn, 12) == 1,
            "aside_after_newer: the torn image on no file");
      autosave_deinit();
      ran(60.0);
      CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == 1
            && !notices(MSG_SAVE_WRITE_FAILED),
            "aside_after_newer: not told once, or one told as lost");
      wram[0] = 6;
      close_items();
      event_save_items_deinit();
   }
}

/* Lines logged of notice @msg that name @dir (any with NULL) */
static unsigned notice_logged(enum msg_hash_enums msg, const char *dir)
{
   char want[32];
   unsigned i, n = 0;
   unsigned num  = (unsigned)retro_atomic_load_acquire_int(&log_num);
   snprintf(want, sizeof(want), "msg%d ", (int)msg);
   for (i = 0; i < num && i < MAX_LOG; i++)
      if (     log_lines[i][0] == 'W' && strstr(log_lines[i] + 1, want)
            && (!dir || strstr(log_lines[i] + 1, dir)))
         n++;
   return n;
}

/* The keep path's aside is told at the next check, which logs
 * nothing, and not again at the close. */
static void test_flush_aside_check_quiet(void)
{
   unsigned char torn[12];
   struct retro_save_item items[1];
   unsigned logs;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   h->interval = 100;
   worker_rename(srm_path, 2);
   wram[0] = 2;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   wram[0] = 3;
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 4;
   memcpy(torn, image(), sizeof(torn));
   notice_num     = 0;
   event_flush_save_files(true, false, bsl);
   worker_rename(NULL, 0);
   wait_flushed(h);
   CHECK(holding("cfg/recovery", torn, 12) == 1,
         "aside_check_quiet: the torn image not set aside");
   logs = notice_logged(MSG_SAVE_RECOVERY_NEWER, NULL);
   autosave_check();
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "aside_check_quiet: not told at the check");
   CHECK(notice_logged(MSG_SAVE_RECOVERY_NEWER, NULL) == logs,
         "aside_check_quiet: the check logged it");
   autosave_deinit();
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "aside_check_quiet: told again at the close");
   snapshot_ready = true;
   wram[0]        = 5;
   close_items();
   event_save_items_deinit();
}

/* As kept_torn, the kept image's write refused too: it goes to a
 * recovery file beside the save, the torn one to the recovery folder,
 * and each notice names its own folder. */
static void test_flush_aside_own_place(void)
{
   char kept_rec[PATH_MAX_LENGTH], torn_rec[PATH_MAX_LENGTH];
   char kept_dir[PATH_MAX_LENGTH], torn_dir[PATH_MAX_LENGTH];
   unsigned char kept[12], torn[12];
   struct retro_save_item items[1];
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   *kept_rec = *torn_rec = '\0';
   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   h->interval = 100;
   worker_rename(srm_path, 2);
   wram[0] = 2;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   wram[0] = 3;
   memcpy(kept, image(), sizeof(kept));
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 4;
   memcpy(torn, image(), sizeof(torn));
   notice_num     = 0;
   event_flush_save_files(true, false, bsl);
   /* The held rename goes through, the kept image's is refused */
   retro_atomic_store_release_int(&worker_rename_mode, 1);
   wait_flushed(h);
   worker_rename(NULL, 0);
   CHECK(     holder(BACKUPS, kept, 12, kept_rec)
         && holder("cfg/recovery", torn, 12, torn_rec),
         "aside_own_place: the kept and torn images not recovered");
   save_file_place_dir(kept_dir, srm_path,
         (int)save_backups_place_of(kept_rec), false);
   save_file_place_dir(torn_dir, srm_path,
         (int)save_backups_place_of(torn_rec), false);
   CHECK(*kept_dir && *torn_dir && !string_is_equal(kept_dir, torn_dir),
         "aside_own_place: not two folders");
   autosave_deinit();
   CHECK(     notice_logged(MSG_SAVE_WRITE_RECOVERED, kept_dir) == 1
         && notice_logged(MSG_SAVE_RECOVERY_NEWER, torn_dir) == 1,
         "aside_own_place: a notice names the other's folder");
   snapshot_ready = true;
   wram[0]        = 5;
   close_items();
   event_save_items_deinit();
}

/* As kept_torn, the kept image written when a close's save pays its
 * slot and writes the file itself, and hands it again: the torn image
 * is older memory than that save's, and its recovery file is no newer
 * than the file that holds it. */
static void test_flush_aside_paid(void)
{
   unsigned char torn[12], closed[12];
   char rec[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   int64_t save_mt = 0;
   int64_t rec_mt  = 0;
   unsigned x;
   int w, landed;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   *rec = '\0';
   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   CHECK(retro_atomic_load_acquire_int(&h->failed),
         "aside_paid: the refused rename not failed");
   h->interval = 100;
   worker_rename(srm_path, 2);
   wram[0] = 2;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   wram[0] = 3;
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 4;
   memcpy(torn, image(), sizeof(torn));
   notice_num     = 0;
   event_flush_save_files(true, false, bsl);
   /* The kept image lands, its worker then held */
   landed = retro_atomic_load_acquire_int(&worker_puts);
   retro_atomic_store_release_int(&worker_rename_mode, 4);
   CHECK(wait_puts(landed + 2), "aside_paid: the kept image not written");
   wait_rename_held();
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(closed, image(), sizeof(closed));
   CHECK(save_files() && holds(srm_path, closed, 12),
         "aside_paid: the close's save not written");
   x = (retro_atomic_load_acquire_int(&h->flush[0]) & AUTOSAVE_FLUSH_ASIDE)
      ? 0 : 1;
   w = retro_atomic_load_acquire_int(&h->flush[x]);
   CHECK(     (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_ASIDE
               | AUTOSAVE_FLUSH_ASIDE_OLDER))
            == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_ASIDE)
         && (retro_atomic_load_acquire_int(&h->flush[!x])
            & AUTOSAVE_FLUSH_FULL)
         && !memcmp(h->flush_buf[!x], closed, sizeof(closed)),
         "aside_paid: not the path expected");
   worker_rename(NULL, 0);
   wait_flushed(h);
   CHECK(holds(srm_path, closed, 12),
         "aside_paid: not the close's image written last");
   CHECK(     holder("cfg/recovery", torn, 12, rec)
         && holding("cfg/recovery", torn, 12) == 1,
         "aside_paid: the torn image not set aside");
   CHECK(     path_get_mtime(srm_path, &save_mt)
         && path_get_mtime(rec, &rec_mt) && rec_mt <= save_mt,
         "aside_paid: the torn image's file newer than the save");
   autosave_deinit();
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "aside_paid: the aside not told once");
   close_items();
   event_save_items_deinit();
}

/* As aside_paid, of a blob grown past the other slot: with no memory
 * to hand the close's image back, nothing is written after the aside,
 * whose file is still no newer than the save. The save is dated a few
 * seconds back first, as a clock moves on before the worker. */
static void test_flush_aside_paid_refused(void)
{
   unsigned char file[12], torn[12], closed[20];
   char rec[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   int64_t save_mt = 0;
   int64_t rec_mt  = 0;
   unsigned x;
   int w, landed;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   *rec = '\0';
   start();
   fill_bytes(file, sizeof(file), 0x30);
   put(srm_path, file, sizeof(file));
   use_can_snapshot = true;
   items[0]         = blob_item("flash", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   blob_state[0] = 0x41;
   capture(h);
   CHECK(retro_atomic_load_acquire_int(&h->failed),
         "aside_paid_refused: the refused rename not failed");
   h->interval = 100;
   worker_rename(srm_path, 2);
   blob_state[0] = 0x42;
   event_flush_save_files(true, false, bsl);
   wait_rename_held();
   blob_state[0] = 0x43;
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   blob_state[0]  = 0x44;
   memcpy(torn, blob_state, sizeof(torn));
   notice_num     = 0;
   event_flush_save_files(true, false, bsl);
   /* The kept image lands, its worker then held */
   landed = retro_atomic_load_acquire_int(&worker_puts);
   retro_atomic_store_release_int(&worker_rename_mode, 4);
   CHECK(wait_puts(landed + 2),
         "aside_paid_refused: the kept image not written");
   wait_rename_held();
   snapshot_ready = true;
   fill_bytes(closed, sizeof(closed), 0x60);
   memcpy(blob_state, closed, sizeof(closed));
   blob_len          = sizeof(closed);
   fail_realloc_size = sizeof(closed);
   CHECK(save_files() && holds(srm_path, closed, sizeof(closed)),
         "aside_paid_refused: the close's save not written");
   fail_realloc_size = 0;
   x = (retro_atomic_load_acquire_int(&h->flush[0]) & AUTOSAVE_FLUSH_ASIDE)
      ? 0 : 1;
   w = retro_atomic_load_acquire_int(&h->flush[x]);
   CHECK(     (w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_ASIDE
               | AUTOSAVE_FLUSH_ASIDE_OLDER))
            == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_PAID | AUTOSAVE_FLUSH_ASIDE)
         && !(retro_atomic_load_acquire_int(&h->flush[!x])
            & AUTOSAVE_FLUSH_FULL),
         "aside_paid_refused: not the path expected");
   CHECK(     path_get_mtime(srm_path, &save_mt)
         && path_set_mtime(srm_path, save_mt - 5),
         "aside_paid_refused: the save not dated back");
   worker_rename(NULL, 0);
   wait_flushed(h);
   CHECK(holds(srm_path, closed, sizeof(closed)),
         "aside_paid_refused: not the close's image kept");
   CHECK(     holder("cfg/recovery", torn, sizeof(torn), rec)
         && holding("cfg/recovery", torn, sizeof(torn)) == 1,
         "aside_paid_refused: the torn image not set aside");
   CHECK(     path_get_mtime(srm_path, &save_mt)
         && path_get_mtime(rec, &rec_mt) && rec_mt <= save_mt,
         "aside_paid_refused: the torn image's file newer than the save");
   autosave_deinit();
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "aside_paid_refused: the aside not told once");
   close_items();
   event_save_items_deinit();
}

static autosave_t *aside_worker;

/* The worker lets its slot and the aside go, the main write not landed */
static void aside_paid_during(void)
{
   /* Refused at each try */
   retro_atomic_store_release_int(&worker_rename_mode, 1);
   wait_flushed(aside_worker);
   /* The save is handed to it to write again: not over the test's look
    * at the file */
   retro_atomic_store_release_int(&worker_rename_mode, 2);
}

/* The save holds the torn image's bytes while the worker looks, its
 * slot paid by a close's save about to replace them: the kept image's
 * write fails, and the torn one still goes to a recovery file. */
static void test_flush_aside_paid_same(void)
{
   unsigned char torn[12], closed[12];
   struct retro_save_item items[1];
   autosave_t *h;
   int landed;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   use_can_snapshot = true;
   items[0]         = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   CHECK(retro_atomic_load_acquire_int(&h->failed),
         "aside_paid_same: the refused rename not failed");
   h->interval = 100;
   worker_rename(srm_path, 2);
   /* A kept flush's: no copy of it is owed */
   wram[0] = 2;
   event_flush_kept_save_files(true, false);
   wait_rename_held();
   wram[0] = 3;
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 2;
   memcpy(torn, image(), sizeof(torn));
   event_flush_save_files(true, false, bsl);
   CHECK(     retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
            & AUTOSAVE_FLUSH_ASIDE,
         "aside_paid_same: the torn image not set aside");
   /* The first lands; the kept one's rename is held, then refused */
   landed = retro_atomic_load_acquire_int(&worker_puts);
   retro_atomic_store_release_int(&worker_rename_mode, 5);
   CHECK(wait_puts(landed + 1) && holds(srm_path, torn, 12),
         "aside_paid_same: the save does not hold the torn bytes");
   wait_rename_held();
   snapshot_ready     = true;
   wram[0]            = 5;
   memcpy(closed, image(), sizeof(closed));
   aside_worker       = h;
   main_rename_during = aside_paid_during;
   CHECK(save_files() && holds(srm_path, closed, 12) && !main_rename_during,
         "aside_paid_same: the close's save not written");
   wait_rename_held();
   worker_rename(NULL, 0);
   wait_flushed(h);
   CHECK(image_files(torn, 12) == 1,
         "aside_paid_same: the torn image on no file");
   autosave_deinit();
   close_items();
   event_save_items_deinit();
}

/* No memory for a recovery file's name: an image to set aside is told
 * as lost, by the worker (pass 0) and by a save that keeps the finished
 * file (pass 1). */
static void test_flush_aside_no_name(void)
{
   unsigned char torn[12];
   struct retro_save_item items[1];
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h = NULL;
      int landed;
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (pass)
      {
         wram[0] = 3;
         CHECK(save_files(), "aside_no_name: the finished save not written");
      }
      else
      {
         if (!(h = start_autosave(false)))
            return;
         worker_rename(srm_path, 1);
         wram[0] = 1;
         capture(h);
         h->interval = 100;
         worker_rename(srm_path, 2);
         wram[0] = 2;
         event_flush_save_files(true, false, bsl);
         wait_rename_held();
         wram[0] = 3;
         event_flush_kept_save_files(true, false);
      }
      snapshot_ready = false;
      wram[0]        = 4;
      memcpy(torn, image(), sizeof(torn));
      if (!pass)
      {
         event_flush_save_files(true, false, bsl);
         CHECK(     retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
                  & AUTOSAVE_FLUSH_ASIDE,
               "aside_no_name: the torn image not set aside");
         /* The kept image lands, its worker then held */
         landed = retro_atomic_load_acquire_int(&worker_puts);
         retro_atomic_store_release_int(&worker_rename_mode, 4);
         CHECK(wait_puts(landed + 2),
               "aside_no_name: the kept image not written");
         wait_rename_held();
         /* The refused rename's notice */
         save_file_check_notices(h->file, srm_path, false);
      }
      notice_num       = 0;
      fail_malloc_size = PATH_MAX_LENGTH;
      if (pass)
         event_flush_save_files(true, false, bsl);
      else
      {
         worker_rename(NULL, 0);
         wait_flushed(h);
      }
      fail_malloc_size = 0;
      CHECK(!image_files(torn, 12), "aside_no_name: set aside after all");
      autosave_deinit();
      CHECK(     notices(MSG_SAVE_WRITE_FAILED) == 1
            && !notices(MSG_SAVE_RECOVERY_NEWER),
            "aside_no_name: the lost image not told once");
      snapshot_ready = true;
      wram[0]        = 5;
      close_items();
      event_save_items_deinit();
   }
}

/* A carried torn image when the newer one's write fails: the next load
 * tells a file newer than the save, the torn image's with the newer one
 * in no file (pass 0), either with it in a recovery file no newer than
 * the save (pass 1: one second, or FAT's 2 s). */
static void test_flush_aside_newer_fails(void)
{
   static const char lost[] = { 5, 0 };
   unsigned char torn[12], later[12];
   struct retro_save_item items[1];
   unsigned pass;
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   for (pass = 0; pass < 2; pass++)
   {
      char top[PATH_MAX_LENGTH];
      int64_t save_mt = 0;
      int landed;
      *top = '\0';
      start();
      use_can_snapshot = true;
      items[0]         = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(srm_path, 1);
      wram[0] = 1;
      capture(h);
      CHECK(retro_atomic_load_acquire_int(&h->failed),
            "aside_newer_fails: the refused rename not failed");
      h->interval = 100;
      worker_rename(srm_path, 2);
      wram[0] = 2;
      event_flush_save_files(true, false, bsl);
      wait_rename_held();
      wram[0] = 3;
      event_flush_kept_save_files(true, false);
      snapshot_ready = false;
      wram[0]        = 4;
      memcpy(torn, image(), sizeof(torn));
      event_flush_save_files(true, false, bsl);
      snapshot_ready = true;
      wram[0]        = 5;
      memcpy(later, image(), sizeof(later));
      event_flush_save_files(true, false, bsl);
      CHECK(     (retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
               & AUTOSAVE_FLUSH_ASIDE)
            && !memcmp(h->flush_buf[!h->flush_fill], later, sizeof(later)),
            "aside_newer_fails: not the path expected");
      landed = retro_atomic_load_acquire_int(&worker_puts);
      /* The held rename goes through, the newer image's is refused */
      if (pass)
      {
         retro_atomic_store_release_int(&worker_rename_mode, 5);
         CHECK(wait_puts(landed + 1),
               "aside_newer_fails: the held image not written");
         wait_rename_held();
         CHECK(path_set_mtime(srm_path, (int64_t)time(NULL) + 2),
               "aside_newer_fails: the save not dated");
      }
      else
         failing_bytes = lost;
      retro_atomic_store_release_int(&worker_rename_mode, 1);
      wait_flushed(h);
      failing_bytes = NULL;
      worker_rename(NULL, 0);
      CHECK(     retro_atomic_load_acquire_int(&worker_puts) == landed + 1
            && image_files(later, 12) == pass
            && image_files(torn, 12) == 1,
            "aside_newer_fails: not the files expected");
      CHECK(     path_get_mtime(srm_path, &save_mt)
            && save_backups_find_mine(top, sizeof(top), srm_path,
               save_mt, NULL, NULL)
            && (holds(top, torn, 12) || (pass && holds(top, later, 12))),
            "aside_newer_fails: no file newer than the save");
      autosave_deinit();
      wram[0] = 6;
      close_items();
      event_save_items_deinit();
   }
}

/* An item that changed the file's type leaves with its worker: its last
 * image waits behind the one copy owed, with copies and recovery files
 * blocked (pass 1), copies blocked (pass 2) or neither (pass 0). */
static void test_type_record_leaves(void)
{
   unsigned pass;
   unsigned char file[12];
   memset(file, 0x21, sizeof(file));
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char want[12];
      unsigned char last[12];
      struct retro_save_item items[1];
      const char *path = pass ? blk_srm : sav_path;
      const char *dir  = pass ? BLK "/backups" : BACKUPS;
      start();
      path_mkdir(BLK);
      put(path, file, sizeof(file));
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      register_items(NULL, 0);
      items[0]        = buffer_item("b", path);
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      if (!start_autosave(false))
         return;
      wram[2] = 0x77;
      memcpy(last, image(), sizeof(last));
      if (pass)
         block_copies(true);
      if (pass == 1)
         save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL,
               "as_core");
      register_items(NULL, 0);
      retired_gone();
      if (pass)
      {
         save_unsynced();
         if (pass == 1)
            save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL,
                  "as_core");
         block_copies(false);
      }
      save_files();
      retired_gone();
      CHECK(holds(path, last, sizeof(last)),
            "type_record_leaves: the last image not on disk");
      CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && (pass == 2 || holding(dir, want, sizeof(want)) == 1),
            "type_record_leaves: the copy");
      CHECK(notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !errors(),
            "type_record_leaves: not shown once");
      autosave_deinit();
   }
}

/* A state load while the item's file has a retired writer: the flush
 * hands the item to it in place of a last image not yet taken (pass
 * 0), or after the last image while that is being written (pass 1),
 * owed the copy once written. */
static void test_state_load_backs_up_item_retired(void)
{
   unsigned char last[12], pre[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;

   start();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(pre, image(), sizeof(pre));
   event_flush_save_files(true, false, bsl);
   CHECK(logged('I', "is backed up before its next write") == 1,
         "state_load_retired: the copy owed not logged");
   CHECK(!exists(srm_path), "state_load_retired: written beside its writer");
   retired_release();
   CHECK(holds(srm_path, pre, 12) && !saved(srm_path),
         "state_load_retired: not handed over");
   wram[0] = 4;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "state_load_retired: the load not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == 1
         && holds(newest, pre, 12),
         "state_load_retired: no copy of the pre-load save");
   autosave_deinit();

   if (!retire_held(items, last))
      return;
   wram[0] = 2;
   memcpy(pre, image(), sizeof(pre));
   notice_num = 0;
   event_flush_save_files(true, false, bsl);
   CHECK(     logged('I', "is backed up before its next write") == 1
         && !recovered() && !notice_num,
         "state_load_retired: the load's image not handed after the last");
   CHECK(!exists(srm_path),
         "state_load_retired: written while its writer writes");
   retired_release();
   CHECK(holds(srm_path, pre, 12) && !saved(srm_path),
         "state_load_retired: not written after the last image");
   wram[0] = 4;
   CHECK(save_files() && holds(srm_path, image(), 12),
         "state_load_retired: the next save not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, newest,
               sizeof(newest)) == 1
         && holds(newest, pre, 12) && !recovered(),
         "state_load_retired: no copy of the pre-load save");
   autosave_deinit();
}
#endif

#if defined(_WIN32) && !defined(_XBOX)
/* save_backups.c's MAX_PATH, in the full path */
static long deep_item_want(const char *dir, size_t len)
{
   static char full[PATH_MAX_LENGTH];
   strlcpy(full, dir, sizeof(full));
   path_resolve_realpath(full, sizeof(full), false);
   return (long)len + 259 - 29 - (long)strlen(full);
}
#endif

/* A file so deep under s/ that no copy name fits beside it, while it
 * and its temporaries do: its copies go to its folder in
 * <config>/recovery. */
static void deep_item(char *path, size_t len)
{
   static char dir[PATH_MAX_LENGTH];
   long want;
   size_t _len;
   fill_pathname_join(dir, dir_s, "nr", sizeof(dir));
   _len = strlen(dir);
   path_mkdir(dir);
#if defined(_WIN32) && !defined(_XBOX)
   want = deep_item_want(dir, _len);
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
   fill_pathname_join(path, dir, "game.srm", len);
}

static void deep_item_remove(const char *path)
{
   static char dir[PATH_MAX_LENGTH];
   char *slash;
   filestream_delete(path);
   save_backups_place_dir(dir, sizeof(dir), path,
         SAVE_BACKUPS_PLACE_CONFIG, true);
   clear_dir(dir);
   path_rmdir(dir);
   save_backups_dir(dir, sizeof(dir), path);
   clear_dir(dir);
   path_rmdir(dir);
   strlcpy(dir, path, sizeof(dir));
   while ((slash = find_last_slash(dir)) && strlen(dir) > strlen(dir_s))
   {
      *slash = '\0';
      path_rmdir(dir);
   }
}

/* An item so deep that no copy name fits beside its file: a change
 * from outside is copied into its folder in <config>/recovery, by the
 * main thread and by its worker, as save RAM's is; none is made beside
 * it, and the one notice names that folder. */
static void test_item_no_room(void)
{
   static char path[PATH_MAX_LENGTH], dir[PATH_MAX_LENGTH];
   char newest[PATH_MAX_LENGTH];
   unsigned char file[12], other[16];
   struct retro_save_item items[1];
   unsigned pass;
#ifdef HAVE_THREADS
   const unsigned passes = 2;
#else
   const unsigned passes = 1;
#endif
   for (pass = 0; pass < passes; pass++)
   {
      const char *named;
#ifdef HAVE_THREADS
      autosave_t *h = NULL;
#endif
      start();
      deep_item(path, sizeof(path));
      fill_bytes(file, sizeof(file), 0x31);
      put(path, file, sizeof(file));
      items[0] = buffer_item("srm", path);
      register_items(items, 1);
      event_load_save_files(false);
#ifdef HAVE_THREADS
      if (pass && !(h = start_autosave(false)))
      {
         deep_item_remove(path);
         return;
      }
      /* The worker renames onto its resolved target: on Windows, with
       * backslashes only, not the path as given */
      if (h)
         worker_rename(h->target, 0);
#endif
      fill_bytes(other, sizeof(other), 0x32);
      put(path, other, sizeof(other));
      wram[0] = 1;
#ifdef HAVE_THREADS
      if (h)
      {
         capture(h);
         CHECK(wait_puts(1) && holds(path, image(), 12) && !saved(path),
               "no_room: not written by the worker");
         capture(h);
      }
      else
#endif
         CHECK(save_files(), "no_room: not saved");
      CHECK(holds(path, image(), 12), "no_room: not written after the copy");
      save_backups_place_dir(dir, sizeof(dir), path,
            SAVE_BACKUPS_PLACE_CONFIG, true);
      named = strchr(notice_last, '|');
      CHECK(     copies(dir, SAVE_BACKUP_CHANGED_ELSEWHERE, newest,
                  sizeof(newest)) == 1
            && holds(newest, other, sizeof(other)),
            "no_room: no copy in its recovery folder");
      CHECK(     notices(MSG_SAVE_CHANGED_ELSEWHERE) == 1 && notice_num == 1
            && named && string_is_equal(named + 1, dir),
            "no_room: not one notice naming its recovery folder");
      save_backups_dir(dir, sizeof(dir), path);
      CHECK(!copies(dir, SAVE_BACKUP_REASON_LAST, NULL, 0),
            "no_room: a copy beside it");
#ifdef HAVE_THREADS
      if (h)
         autosave_deinit();
#endif
      deep_item_remove(path);
   }
}

/* An item that leaves (passes 0-2, 4) or moves (3) in a mid-game SET
 * while the game saves: the image then is written after a copy of the
 * finished save. Pass 1 is flagged UNLOAD_WRITES; pass 2 leaves while
 * true, with no copy. Pass 4, with threads: its worker's settled copy,
 * not written yet, is written and copied first. */
static void test_leave_saving_backed_up(void)
{
   unsigned pass;
#ifdef HAVE_THREADS
   const unsigned passes = 5;
#else
   const unsigned passes = 4;
#endif
   for (pass = 0; pass < passes; pass++)
   {
      unsigned char done[12], torn[12];
      struct retro_save_item items[1];
#ifdef HAVE_THREADS
      autosave_t *h = NULL;
#endif
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      if (pass == 1)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
#ifdef HAVE_THREADS
      if (pass == 4 && !(h = start_autosave(false)))
         return;
#endif
      wram[0] = 5;
      memcpy(done, image(), sizeof(done));
#ifdef HAVE_THREADS
      if (h)
         CHECK(autosave_fill_item(h), "leave_saving: no snapshot");
      else
#endif
         save_files();
      if (pass != 2)
         snapshot_ready = false;
      wram[0] = 7;
      memcpy(torn, image(), sizeof(torn));
      if (pass == 3)
      {
         items[0].path = b_path;
         register_items(items, 1);
      }
      else
         register_items(NULL, 0);
      save_files();
#ifdef HAVE_THREADS
      autosave_deinit();
#endif
      CHECK(holds(srm_path, torn, 12), "leave_saving: the image not written");
      if (pass == 2)
         CHECK(copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 0,
               "leave_saving: a copy of a finished image");
      else
         CHECK(     holding(BACKUPS, done, 12) == 1
               && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
               "leave_saving: the finished save not backed up");
      event_save_items_deinit();
   }
}

/* The final write over a finished save whose last write failed: taken
 * while the game saves (pass 0, pass 2 for an UNLOAD_WRITES item), one
 * backup of it first; taken while true (pass 1), none. */
static void test_unload_saving_backed_up(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char done[12];
      struct retro_save_item items[1];
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      if (pass == 2)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      wram[0] = 5;
      memcpy(done, image(), sizeof(done));
      save_files();
      wram[0] = 6;
      block_write(srm_path, true);
      save_files();
      block_write(srm_path, false);
      if (pass != 1)
         snapshot_ready = false;
      wram[0] = 7;
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(holds(srm_path, image(), 12),
            "unload_saving: the image not written");
      if (pass == 1)
         CHECK(copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 0,
               "unload_saving: a finished image backed up");
      else
         CHECK(     copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1
               && holding(BACKUPS, done, 12) == 1,
               "unload_saving: the finished save not backed up");
      event_save_items_deinit();
   }
}

#ifdef HAVE_THREADS
/* The close after its workers stop: the save of the files, then the
 * final write around the unload. */
static void close_items(void)
{
   save_files();
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
}

/* can_snapshot() false at the close: the file keeps the last image
 * taken while it said true, logged once until a frame runs. */
static void test_snapshot_close(void)
{
   unsigned char done[12];
   struct retro_save_item items[1];
   autosave_t *h;

   /* Settled: nothing new while running, at the close, or after it. */
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   memcpy(done, image(), sizeof(done));
   CHECK(holds(srm_path, done, 12), "snapshot_close: the worker's write");
   snapshot_ready = false;
   wram[0]        = 2;
   CHECK(save_files() && holds(srm_path, done, 12),
         "snapshot_close: written while running");
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && !notices(MSG_SAVE_RECOVERY_NEWER),
         "snapshot_close: not set aside while running, or told");
   core_frames(1, 60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "snapshot_close: not told at the next frame");
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, done, 12) && !saved(srm_path)
         && logged('I', KEPT) == 2,
         "snapshot_close: the settled image not kept");
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && recovered() == 1 && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "snapshot_close: the image now not set aside once");
   event_save_items_deinit();

   /* True again at the unload: the image now. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   snapshot_ready = false;
   wram[0]        = 2;
   autosave_deinit();
   CHECK(save_files() && !saved(srm_path),
         "snapshot_close: written while saving");
   snapshot_ready = true;
   wram[1]        = 3;
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, image(), 12) && saved(srm_path) == 1,
         "snapshot_close: the image now not written on true");
   event_save_items_deinit();

   /* A settled snapshot the worker took but had not written when the
    * close stopped it: the record takes it and the close writes it. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   CHECK(autosave_fill_item(h), "snapshot_close: no snapshot");
   memcpy(done, image(), sizeof(done));
   /* Quit first: the worker wakes to it, not to the copy. */
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   snapshot_ready = false;
   wram[0]        = 2;
   autosave_deinit();
   CHECK(!exists(srm_path), "snapshot_close: written at the join");
   close_items();
   CHECK(     holds(srm_path, done, 12) && saved(srm_path) == 1
         && logged('I', KEPT) == 1,
         "snapshot_close: the stopped worker's settled snapshot lost");
   event_save_items_deinit();

   /* The same for one still settling when the close stopped it. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   wram[0] = 2;
   capture(h);
   memcpy(done, image(), sizeof(done));
   snapshot_ready = false;
   wram[0]        = 3;
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, done, 12) && saved(srm_path) <= 1,
         "snapshot_close: a settling snapshot lost at the close");
   event_save_items_deinit();

   /* A flush handed after that snapshot is newer: the close keeps the
    * flush's image. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   CHECK(autosave_fill_item(h), "snapshot_close: no snapshot");
   wram[0] = 2;
   memcpy(done, image(), sizeof(done));
   event_flush_kept_save_files(true, false);
   wait_flushed(h);
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   snapshot_ready = false;
   wram[0]        = 3;
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, done, 12) && !saved(srm_path),
         "snapshot_close: an older snapshot written over a flush");
   event_save_items_deinit();

   /* Its last snapshot was taken at the cap: the image now. */
   start();
   use_can_snapshot = true;
   snapshot_ready   = false;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   autosave_check();
   core_frames(600, 60.0);
   capture(h);
   CHECK(holds(srm_path, image(), 12),
         "snapshot_close: not copied at the cap");
   wram[0] = 2;
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, image(), 12) && saved(srm_path) == 1,
         "snapshot_close: an image taken at the cap kept");
   event_save_items_deinit();

   /* Its write of the settled snapshot failed: the image now. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   worker_rename(NULL, 0);
   CHECK(!exists(srm_path), "snapshot_close: the refused write landed");
   snapshot_ready = false;
   wram[0]        = 2;
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, image(), 12) && saved(srm_path) == 1,
         "snapshot_close: kept after a failed write");
   event_save_items_deinit();

   /* Autosave stopped mid-game, then a frame ran: kept. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   memcpy(done, image(), sizeof(done));
   autosave_deinit();
   core_frames(1, 60.0);
   snapshot_ready = false;
   wram[0]        = 2;
   close_items();
   CHECK(     holds(srm_path, done, 12) && !saved(srm_path)
         && logged('I', KEPT) == 1,
         "snapshot_close: not kept across a frame");
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && recovered() == 1,
         "snapshot_close: the image now not set aside across a frame");
   event_save_items_deinit();

   /* The same with a snapshot its stopped worker had not written. */
   start();
   use_can_snapshot = true;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   CHECK(autosave_fill_item(h), "snapshot_close: no snapshot");
   memcpy(done, image(), sizeof(done));
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   autosave_deinit();
   core_frames(1, 60.0);
   snapshot_ready = false;
   wram[0]        = 2;
   close_items();
   CHECK(holds(srm_path, done, 12) && saved(srm_path) == 1,
         "snapshot_close: a stopped worker's snapshot lost across a frame");
   CHECK(     holding("cfg/recovery", image(), 12) == 1
         && recovered() == 1,
         "snapshot_close: the image now not set aside after a stopped "
         "worker");
   event_save_items_deinit();

   /* Autosave off: the image now. */
   start();
   use_can_snapshot = true;
   snapshot_ready   = false;
   register_items(items, 1);
   event_load_save_files(false);
   wram[0] = 1;
   close_items();
   CHECK(     holds(srm_path, image(), 12) && saved(srm_path) == 1
         && !logged('I', KEPT),
         "snapshot_close: kept with autosave off");
   event_save_items_deinit();
}

/* While the game runs, a save on false keeps the file only when the
 * newest image its live worker was handed, copied or written beside it
 * was settled: also after a state load's flush on false, which keeps
 * the file too, owing its copy (pass 0) or none (pass 2), and sets the
 * image aside; after a settled write beside a copy taken at the cap
 * (pass 1). */
static void test_snapshot_close_newest(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char done[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      use_can_snapshot = true;
      snapshot_ready   = pass != 1;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      if (pass != 1)
      {
         unsigned char torn[12];
         capture(h);
         memcpy(done, image(), sizeof(done));
         snapshot_ready = false;
         wram[0]        = 2;
         memcpy(torn, image(), sizeof(torn));
         event_flush_save_files(true, false,
               pass ? 0 : 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         wait_flushed(h);
         wram[0] = 4;
         CHECK(     save_files() && holds(srm_path, done, 12)
               && holding("cfg/recovery", torn, 12) == 1,
               "snapshot_close_newest: written after a flush on false");
         CHECK(     pass
               || (retro_atomic_load_acquire_int(
                     &save_item_files.files[0].file->owed)
                  & (1 << SAVE_BACKUP_BEFORE_STATE_LOAD)),
               "snapshot_close_newest: the finished save's copy not owed");
         /* A settled copy after it: kept again */
         snapshot_ready = true;
         wram[0]        = 5;
         capture(h);
         snapshot_ready = false;
         wram[0]        = 6;
         event_flush_kept_save_files(true, false);
         wait_flushed(h);
         CHECK(!holds(srm_path, image(), 12),
               "snapshot_close_newest: written over a settled copy");
      }
      else
      {
         autosave_check();
         core_frames(600, 60.0);
         capture(h);
         snapshot_ready = true;
         wram[0]        = 2;
         memcpy(done, image(), sizeof(done));
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && holds(srm_path, done, 12),
               "snapshot_close_newest: the settled write");
         snapshot_ready = false;
         wram[0]        = 3;
         event_flush_kept_save_files(true, false);
         wait_flushed(h);
         capture(h);
         CHECK(holds(srm_path, done, 12),
               "snapshot_close_newest: written over a settled write");
      }
      autosave_deinit();
      event_save_items_deinit();
   }
}

/* A copy still settling, zeroed by a later check whose blob_save()
 * fails, is not the close's to write: the loaded file is kept and the
 * image now goes to a recovery file. Pass 1: blob_save() wrote part of
 * it first. */
static void test_snapshot_close_copy_failed(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      fake_clock                  = true;
      fake_now                    = 1000000000;
      use_can_snapshot            = true;
      blob_partial                = pass == 1;
      video_st.av_info.timing.fps = 60.0;
      items[0] = blob_item("flash", flash_path);
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(autosave_init(false, 1), "snapshot_close_copy_failed: autosave_init");
      if (!(h = save_item_files.files[0].autosave))
         break;
      wait_requested(h);
      blob_state[0] = 'X';
      runloop_st.core_frames += 30;
      capture(h);
      blob_fail_save = true;
      runloop_st.core_frames += 30;
      capture(h);
      blob_fail_save = false;
      snapshot_ready = false;
      blob_state[0]  = 'Y';
      autosave_deinit();
      close_items();
      CHECK(     holds(flash_path, "abcdef", 6)
            && !copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0),
            pass ? "snapshot_close_copy_failed: a half-written copy written"
                 : "snapshot_close_copy_failed: a zeroed copy written");
      CHECK(     holding("cfg/recovery", "Ybcdef", 6) == 1
            && recovered() == 1,
            "snapshot_close_copy_failed: the image now not set aside");
      event_save_items_deinit();
   }
   fake_clock   = false;
   blob_partial = false;
}

/* Autosave stops mid-game: netplay (passes 0, 2) or a disk append,
 * which restarts it (1). Its worker had written its copy X (0, 1), or
 * held it while it settled, over a loaded file (2). The game starts a
 * write, a frame runs, the content closes: X is kept, the image now
 * goes to one recovery file. */
static void test_autosave_stopped_kept(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      struct retro_save_item items[1];
      autosave_t *h;
      start();
      fake_clock                  = true;
      fake_now                    = 1000000000;
      use_can_snapshot            = true;
      video_st.av_info.timing.fps = 60.0;
      items[0] = blob_item("flash", flash_path);
      if (pass == 2)
         put(flash_path, "abcdef", 6);
      else
      {
         blob_len = 6;
         memcpy(blob_state, "Abcdef", 6);
      }
      register_items(items, 1);
      event_load_save_files(false);
      if (pass != 2)
      {
         memcpy(blob_state, "Bbcdef", 6);
         event_save_files(true, false, false, true, NULL, NULL);
      }
      CHECK(autosave_init(false, 1), "autosave_stopped: autosave_init");
      if (!(h = save_item_files.files[0].autosave))
         break;
      wait_requested(h);
      blob_state[0] = 'X';
      runloop_st.core_frames += 30;
      capture(h);
      CHECK(holds(flash_path, pass == 2 ? "abcdef" : "Xbcdef", 6),
            "autosave_stopped: the worker's write");
      autosave_deinit();
      if (pass == 1)
         CHECK(autosave_init(false, 1), "autosave_stopped: restart");
      snapshot_ready = false;
      blob_state[0]  = 'Y';
      core_frames(1, 60.0);
      autosave_deinit();
      close_items();
      CHECK(holds(flash_path, "Xbcdef", 6) && logged('I', KEPT),
            "autosave_stopped: the worker's copy lost");
      CHECK(     holding("cfg/recovery", "Ybcdef", 6) == 1
            && recovered() == 1
            && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
            "autosave_stopped: the image now not set aside once");
      event_save_items_deinit();
   }
   fake_clock = false;
}

/* The worker wrote A, then took B and had not written it when autosave
 * stopped mid-game (none taken in pass 3). The game starts a write (C).
 * Pass 0: netplay's stop, a frame, the close; 1: a menu save before the
 * close; 2: a disk append's restart; 3: the same, nothing unwritten;
 * 4: the restarted worker writes D while the game says true. The newest
 * finished save is kept, C goes to one recovery file. */
static void test_stopped_kept_frames(void)
{
   unsigned pass;
   for (pass = 0; pass < 5; pass++)
   {
      unsigned char a[12], b[12], c[12];
      struct retro_save_item items[1];
      autosave_t *h;
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      capture(h);
      memcpy(a, image(), sizeof(a));
      wram[0] = 3;
      memcpy(b, image(), sizeof(b));
      if (pass != 3)
      {
         CHECK(autosave_fill_item(h), "stopped_frames: no snapshot");
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
      }
      autosave_deinit();
      if (pass == 2 || pass == 3)
         CHECK(autosave_init(false, 1), "stopped_frames: restart");
      if (pass == 4)
      {
         if (!(h = start_autosave(false)))
            return;
         wram[0] = 4;
         capture(h);
         memcpy(b, image(), sizeof(b));
      }
      snapshot_ready = false;
      wram[1]        = 2;
      memcpy(c, image(), sizeof(c));
      if (pass != 3)
         core_frames(1, 60.0);
      if (pass == 1)
         CHECK(     event_save_files(true, false, false, true, NULL, NULL)
               && holds(srm_path, b, 12),
               "stopped_frames: a save while saving wrote the image");
      autosave_deinit();
      close_items();
      CHECK(holds(srm_path, pass == 3 ? a : b, 12) && logged('I', KEPT),
            "stopped_frames: the finished save lost");
      CHECK(     holding("cfg/recovery", c, 12) == 1
            && recovered() == 1,
            "stopped_frames: the image now not set aside once");
      event_save_items_deinit();
   }
}

/* A stopped worker's settled copy B, then a re-registration that cuts
 * the item: B is of the old layout, never written, kept in a recovery
 * file. A frame, the game starts a write: the close keeps the worker's
 * write. */
static void test_stopped_reshaped(void)
{
   unsigned char a[12], b[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   memcpy(a, image(), sizeof(a));
   wram[0] = 3;
   memcpy(b, image(), sizeof(b));
   CHECK(autosave_fill_item(h), "stopped_reshaped: no snapshot");
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   autosave_deinit();
   items[0].num_segments = 1;
   register_items(items, 1);
   core_frames(1, 60.0);
   snapshot_ready = false;
   wram[1]        = 2;
   close_items();
   CHECK(holds(srm_path, a, 12) && logged('I', KEPT),
         "stopped_reshaped: the worker's write not kept");
   CHECK(     holding(BACKUPS, b, 12) == 1
         && copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0) == 1
         && recovered() == 1,
         "stopped_reshaped: the stopped copy or the image now not set "
         "aside");
   event_save_items_deinit();
}

/* As test_stopped_reshaped, with a segment appended instead ("sram" ->
 * "sram+rtc"): the stopped copy X is of the old size. Pass 0: netplay's
 * stop; X goes to a recovery file. Pass 1: a disk append's restart; the
 * new worker writes the grown image. The game starts a write, then the
 * content closes. */
static void test_stopped_grown(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      struct retro_save_item items[1];
      unsigned char f0[sizeof(wram)];
      unsigned char x[sizeof(wram)];
      unsigned char xg[sizeof(wram) + sizeof(iram)];
      autosave_t *h;
      start();
      fake_clock       = true;
      fake_now         = 1000000000;
      use_can_snapshot = true;
      video_st.av_info.timing.fps = 60.0;
      memset(f0, 1, sizeof(f0));
      put(srm_path, f0, sizeof(f0));
      items[0]              = buffer_item("srm", srm_path);
      items[0].num_segments = 1;
      items[0].format       = "sram";
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(autosave_init(false, 1), "stopped_grown: autosave_init");
      if (!(h = save_item_files.files[0].autosave))
         break;
      wait_requested(h);
      memset(wram, 2, sizeof(wram));
      memcpy(x, wram, sizeof(x));
      memcpy(xg, x, sizeof(x));
      memcpy(xg + sizeof(x), iram, sizeof(iram));
      runloop_st.core_frames += 30;
      capture(h);
      autosave_deinit();
      CHECK(     holds(srm_path, f0, sizeof(f0))
            && save_item_files.files[0].stopped,
            "stopped_grown: no stopped copy");
      h = NULL;
      if (pass)
      {
         CHECK(autosave_init(false, 1), "stopped_grown: restart");
         if ((h = save_item_files.files[0].autosave))
            wait_requested(h);
      }
      else
         core_frames(1, 60.0);
      items[0].num_segments = 2;
      items[0].format       = "sram+rtc";
      register_items(items, 1);
      core_frames(1, 60.0);
      if (h)
         wait_requested(h);
      snapshot_ready = false;
      memset(wram, 3, sizeof(wram));
      autosave_deinit();
      close_items();
      CHECK(holds(srm_path, pass ? xg : f0, pass ? sizeof(xg) : sizeof(f0)),
            "stopped_grown: the file");
      CHECK(     holding(BACKUPS, x, sizeof(x)) == !pass
            && copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0) == !pass
            && recovered() == 1,
            pass ? "stopped_grown: the old size set aside"
                 : "stopped_grown: the stopped copy lost");
      event_save_items_deinit();
   }
   fake_clock = false;
}

/* A stopped worker's copy X of the old size, then a segment appended.
 * Passes 0-2: a disk append's restart while the game saves, then a
 * close, a suspend or a state load while it still saves: X goes to one
 * recovery file. Pass 3: netplay's stop, a quit while true. Pass 4: a
 * restart while true, appended before its first copy, a quit while
 * true. Neither makes a file or a notice. */
static void test_stopped_grown_saving(void)
{
   unsigned pass;
   for (pass = 0; pass < 5; pass++)
   {
      struct retro_save_item items[1];
      unsigned char f0[sizeof(wram)];
      unsigned char x[sizeof(wram)];
      unsigned n0;
      autosave_t *h;
      start();
      fake_clock       = true;
      fake_now         = 1000000000;
      use_can_snapshot = true;
      video_st.av_info.timing.fps = 60.0;
      memset(f0, 1, sizeof(f0));
      put(srm_path, f0, sizeof(f0));
      items[0]              = buffer_item("srm", srm_path);
      items[0].num_segments = 1;
      items[0].format       = "sram";
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(autosave_init(false, 1), "stopped_saving: autosave_init");
      if (!(h = save_item_files.files[0].autosave))
         break;
      wait_requested(h);
      memset(wram, 2, sizeof(wram));
      memcpy(x, wram, sizeof(x));
      runloop_st.core_frames += 30;
      capture(h);
      autosave_deinit();
      CHECK(save_item_files.files[0].stopped, "stopped_saving: no copy");
      n0 = notice_num;
      h  = NULL;
      if (pass < 3)
         snapshot_ready = false;
      if (pass != 3)
      {
         CHECK(autosave_init(false, 1), "stopped_saving: restart");
         if ((h = save_item_files.files[0].autosave))
            wait_requested(h);
      }
      else
         core_frames(1, 60.0);
      items[0].num_segments = 2;
      items[0].format       = "sram+rtc";
      register_items(items, 1);
      core_frames(1, 60.0);
      if (h)
         wait_requested(h);
      core_frames(1, 60.0);
      if (h)
         wait_requested(h);
      memset(wram, 3, sizeof(wram));
      if (pass == 1)
         save_files();
      else if (pass == 2)
         event_flush_save_files(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      autosave_deinit();
      close_items();
      if (pass < 3)
         CHECK(     (pass == 2 ? holding(BACKUPS, f0, sizeof(f0)) == 1
                               : holds(srm_path, f0, sizeof(f0)))
               && holding(BACKUPS, x, sizeof(x)) == 1
               && copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0) == 1,
               "stopped_saving: the stopped copy lost");
      else
         CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 0
               && recovered() == 0 && notice_num == n0,
               "stopped_saving: a file or a notice on a quit while true");
      event_save_items_deinit();
   }
   fake_clock = false;
}

/* A stopped worker's settled copy B, then the item leaves (pass 0) or
 * moves (1) while the game saves: B goes to a recovery file, and the
 * file is copied before the image then is written. */
static void test_stopped_leave_saving(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char a[12], b[12], torn[12];
      struct retro_save_item items[1];
      autosave_t *h;
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      capture(h);
      memcpy(a, image(), sizeof(a));
      wram[0] = 3;
      memcpy(b, image(), sizeof(b));
      CHECK(autosave_fill_item(h), "stopped_leave: no snapshot");
      retro_atomic_store_release_int(&h->quit, 1);
      retro_atomic_store_release_int(&h->snapshot_requested, 0);
      retro_eventcount_notify(&h->ec);
      autosave_deinit();
      CHECK(     holds(srm_path, a, 12)
            && save_item_files.files[0].stopped,
            "stopped_leave: no stopped copy");
      snapshot_ready = false;
      wram[1]        = 2;
      memcpy(torn, image(), sizeof(torn));
      if (pass)
      {
         items[0].path = b_path;
         register_items(items, 1);
      }
      else
         register_items(NULL, 0);
      save_files();
      CHECK(     holds(srm_path, torn, 12)
            && holding(BACKUPS, a, 12) == 1
            && copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0) == 1,
            "stopped_leave: the finished file not backed up");
      CHECK(     holding(BACKUPS, b, 12) == 1
            && copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0) == 1,
            "stopped_leave: the stopped copy lost");
      event_save_items_deinit();
   }
}

/* A state load while the game is saving: its worker writes A, and the
 * finished save X waits in the slot after it. The copy before the load
 * is owed once X is written, so it holds X. */
static void test_state_load_saving_queued(void)
{
   unsigned char x[12], torn[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   h->interval = 100;
   autosave_lock();
   autosave_unlock();
   worker_rename(srm_path, 2);
   wram[0] = 1;
   event_flush_kept_save_files(true, false);
   wait_rename_held();
   wram[0] = 2;
   memcpy(x, image(), sizeof(x));
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 3;
   memcpy(torn, image(), sizeof(torn));
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   worker_rename(NULL, 0);
   wait_flushed(h);
   CHECK(     holds(srm_path, x, 12)
         && holding("cfg/recovery", torn, 12) == 1,
         "state_load_queued: the finished save not kept");
   snapshot_ready = true;
   wram[0]        = 4;
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, x, 12) == 1
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
         "state_load_queued: the copy before the load not the finished "
         "save");
   event_save_items_deinit();
}

/* As test_state_load_saving_queued, then a save while true before the
 * worker takes X: the copy before the load still holds X. */
static void test_state_load_queued_main_write(void)
{
   unsigned char x[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   h->interval = 100;
   autosave_lock();
   autosave_unlock();
   worker_rename(srm_path, 2);
   wram[0] = 1;
   event_flush_kept_save_files(true, false);
   wait_rename_held();
   wram[0] = 2;
   memcpy(x, image(), sizeof(x));
   event_flush_kept_save_files(true, false);
   snapshot_ready = false;
   wram[0]        = 3;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   snapshot_ready = true;
   wram[0]        = 4;
   save_files();
   worker_rename(NULL, 0);
   wait_flushed(h);
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, x, 12) == 1
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
         "state_load_main_write: the copy before the load lost X");
   event_save_items_deinit();
}

/* A state load while the game saves marks the settled copy X its
 * worker has not written, then a save while true comes before the
 * worker is done with the mark: pass 0 it was writing X, pass 1 it
 * rested on X, pass 2 X was on disk but the worker not back from its
 * write. The save backs X up from the mark first; the copy before the
 * load holds X. */
static void test_state_load_snapshot_main_write(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char x[12], torn[12];
      struct retro_save_item items[1];
      autosave_t *h;
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      h->interval = pass == 1 ? 1 : 0;
      wram[0]     = 1;
      memcpy(x, image(), sizeof(x));
      worker_rename(srm_path, pass == 2 ? 4 : 2);
      autosave_lock();
      autosave_unlock();
      if (pass != 1)
         wait_rename_held();
      snapshot_ready = false;
      wram[0]        = 3;
      memcpy(torn, image(), sizeof(torn));
      event_flush_save_files(true, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      if (pass == 1)
         wait_rename_held();
      CHECK(retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
            & AUTOSAVE_FLUSH_SNAPSHOT, "state_load_snapshot: no mark");
      snapshot_ready = true;
      wram[0]        = 4;
      save_files();
      worker_rename(NULL, 0);
      wait_flushed(h);
      autosave_deinit();
      close_items();
      CHECK(     holds(srm_path, image(), 12)
            && holding(BACKUPS, x, 12) == 1
            && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
            "state_load_snapshot: the copy before the load lost X");
      CHECK(holding("cfg/recovery", torn, 12) == 1,
            "state_load_snapshot: the image then not set aside");
      event_save_items_deinit();
   }
}

/* The finished save E is on disk and the timer's cap holds an
 * unfinished copy unwritten. A state load hands the worker its image;
 * the worker takes it and is held at its look at the file, before it
 * owes the mid-save copy. A save while true then writes Y over E: E is
 * kept in one copy. */
static void test_state_load_taken_main_write(void)
{
   unsigned char e[12], y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   stat_hooked      = true;
   rename_vfs();
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   memcpy(e, image(), sizeof(e));
   capture(h);
   CHECK(holds(srm_path, e, 12),
         "state_load_taken: the finished save not written");
   snapshot_ready = false;
   wram[0]        = 3;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   stat_hold_worker(h);
   autosave_lock();
   autosave_unlock();
   wram[0] = 4;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_stat_held();
   CHECK(   (retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_SNAPSHOT))
         == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT),
         "state_load_taken: the worker not held with the slot taken");
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   save_files();
   retro_atomic_store_release_int(&stat_hold_mode, 0);
   wait_flushed(h);
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, y, 12),
         "state_load_taken: the save while true not kept");
   CHECK(holding(BACKUPS, e, 12) == 1,
         "state_load_taken: the finished save not in one copy");
   CHECK(!holding(BACKUPS, y, 12),
         "state_load_taken: the save while true copied");
   event_save_items_deinit();
}

/* As test_state_load_taken_main_write, the worker held later: it has
 * made its mid-save copy of E and is at the rename of its image. The
 * save while true makes no second copy of E. */
static void test_state_load_copied_main_write(void)
{
   unsigned char e[12], y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   worker_rename(srm_path, 0);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   memcpy(e, image(), sizeof(e));
   capture(h);
   CHECK(holds(srm_path, e, 12),
         "state_load_copied: the finished save not written");
   snapshot_ready = false;
   wram[0]        = 3;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   autosave_lock();
   autosave_unlock();
   wram[0] = 4;
   retro_atomic_store_release_int(&worker_rename_mode, 2);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_rename_held();
   CHECK(   (retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_SNAPSHOT))
         == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT),
         "state_load_copied: the worker not held with the slot taken");
   CHECK(holds(srm_path, e, 12) && holding(BACKUPS, e, 12) == 1,
         "state_load_copied: the worker's own copy not made");
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   save_files();
   worker_rename(NULL, 0);
   wait_flushed(h);
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, y, 12),
         "state_load_copied: the save while true not kept");
   CHECK(holding(BACKUPS, e, 12) == 1,
         "state_load_copied: the finished save not in one copy");
   event_save_items_deinit();
}

/* The worker is held inside its own mid-save copy of E. A synced save
 * while true meets that copy under way and is the worker's to write:
 * when it returns, a recovery file holds its image, untold, and is
 * gone once the save holds it at the close. */
static void test_state_load_copying_synced(void)
{
   unsigned char e[12], y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   bool ok;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   memcpy(e, image(), sizeof(e));
   capture(h);
   CHECK(holds(srm_path, e, 12),
         "state_load_copying: the finished save not written");
   snapshot_ready = false;
   wram[0]        = 3;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   autosave_lock();
   autosave_unlock();
   wram[0] = 4;
   retro_atomic_store_release_int(&copy_rename_mode, 1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_copy_held();
   CHECK(   (retro_atomic_load_acquire_int(&h->flush[!h->flush_fill])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT
               | AUTOSAVE_FLUSH_SNAPSHOT))
         == (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT),
         "state_load_copying: the worker not held with the slot taken");
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   ok = save_files();
   CHECK(ok && holding("cfg/recovery", y, 12) == 1,
         "state_load_copying: no file holds the save on return");
   copy_rename(false);
   wait_flushed(h);
   ran(60.0);
   CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
         "state_load_copying: told though the worker saved it");
   autosave_deinit();
   close_items();
   CHECK(!holding("cfg/recovery", y, 12),
         "state_load_copying: the recovery file left once the save holds it");
   CHECK(holds(srm_path, y, 12),
         "state_load_copying: the save while true not kept");
   CHECK(holding(BACKUPS, e, 12) == 1,
         "state_load_copying: the finished save not in one copy");
   event_save_items_deinit();
}

/* As test_state_load_copying_synced, the worker's write of the save
 * refused: its recovery file is told. */
static void test_state_load_copying_refused(void)
{
   unsigned char y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   snapshot_ready = false;
   wram[0]        = 3;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   autosave_lock();
   autosave_unlock();
   wram[0] = 4;
   retro_atomic_store_release_int(&copy_rename_mode, 1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_copy_held();
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   save_files();
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "state_load_copying_refused: no file holds the save on return");
   worker_rename(srm_path, 1);
   copy_rename(false);
   wait_flushed(h);
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "state_load_copying_refused: not told though the worker failed");
   worker_rename(NULL, 0);
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, y, 12),
         "state_load_copying_refused: not saved at the close");
   event_save_items_deinit();
}

/* As test_state_load_copying_synced, the save file 16 bytes: the item
 * (no EXACT_SIZE) keeps and writes its last 4, so the recovery file
 * holds them too and goes at the close. */
static void test_state_load_copying_kept_end(void)
{
   unsigned char file[16], y[16];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   fill_bytes(file, sizeof(file), 0x20);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   snapshot_ready = false;
   wram[0]        = 3;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   autosave_lock();
   autosave_unlock();
   wram[0] = 4;
   retro_atomic_store_release_int(&copy_rename_mode, 1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_copy_held();
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), 12);
   memcpy(y + 12, file + 12, 4);
   CHECK(save_files() && holding("cfg/recovery", y, 16) == 1,
         "state_load_copying_kept_end: no file holds the save on return");
   copy_rename(false);
   wait_flushed(h);
   ran(60.0);
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, y, 16),
         "state_load_copying_kept_end: the save not kept with its end");
   CHECK(!recovered(),
         "state_load_copying_kept_end: a recovery file after the close");
   event_save_items_deinit();
}

/* The copy a state load owes waits for the worker and cannot be made.
 * A synced save while true is then the worker's to write: when it
 * returns, a recovery file holds its image, and is gone once the save
 * holds it at the close. */
static void test_state_load_unpaid_synced(void)
{
   unsigned char x[12], y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   path_mkdir(BLK);
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   memcpy(x, image(), sizeof(x));
   worker_rename(blk_srm, 2);
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   snapshot_ready = false;
   wram[0]        = 3;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   block_copies(true);
   snapshot_ready = true;
   wram[0]        = 4;
   memcpy(y, image(), sizeof(y));
   save_files();
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "state_load_unpaid: no file holds the save on return");
   block_copies(false);
   worker_rename(NULL, 0);
   wait_flushed(h);
   autosave_deinit();
   close_items();
   CHECK(     holds(blk_srm, y, 12)
         && holding(BLK "/backups", x, 12) == 1,
         "state_load_unpaid: not saved after the copy before the load");
   CHECK(!holding("cfg/recovery", y, 12),
         "state_load_unpaid: the recovery file left once the save holds it");
   event_save_items_deinit();
}

/* As test_state_load_unpaid_synced, the state load made while true:
 * its image waits for the worker and none went aside before. The
 * save's recovery file is not told once the worker has saved it. */
static void test_state_load_unpaid_synced_told(void)
{
   unsigned char y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   path_mkdir(BLK);
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   worker_rename(blk_srm, 2);
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 3;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   block_copies(true);
   wram[0] = 4;
   memcpy(y, image(), sizeof(y));
   save_files();
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "state_load_unpaid_told: no file holds the save on return");
   block_copies(false);
   worker_rename(NULL, 0);
   wait_flushed(h);
   ran(60.0);
   CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
         "state_load_unpaid_told: told though the worker saved it");
   autosave_deinit();
   close_items();
   CHECK(holds(blk_srm, y, 12), "state_load_unpaid_told: not saved");
   CHECK(!holding("cfg/recovery", y, 12),
         "state_load_unpaid_told: the recovery file left once the save "
         "holds it");
   event_save_items_deinit();
}

/* As test_state_load_copying_synced: a state load while false at
 * @before, the worker held inside its own mid-save copy */
static void hold_state_load_copy(autosave_t *h, unsigned char before)
{
   snapshot_ready = false;
   wram[0]        = before;
   capture(h);
   runloop_st.core_frames += 5 * AUTOSAVE_SETTLE_FRAMES + 1;
   autosave_lock();
   autosave_unlock();
   wram[0] = before + 1;
   retro_atomic_store_release_int(&copy_rename_mode, 1);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wait_copy_held();
}

/* As test_state_load_copying_synced: once the worker has saved the
 * image a recovery file holds, a later save, not synced, removes that
 * file before it writes. */
static void test_item_aside_retired_landed(void)
{
   unsigned char y[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   hold_state_load_copy(h, 3);
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   CHECK(save_files() && holding("cfg/recovery", y, 12) == 1,
         "aside_retired_landed: no file holds the save on return");
   copy_rename(false);
   wait_flushed(h);
   ran(60.0);
   wram[0] = 6;
   CHECK(event_save_files(true, false, false, true, NULL, NULL),
         "aside_retired_landed: the unsynced save failed");
   CHECK(!holding("cfg/recovery", y, 12),
         "aside_retired_landed: the aside left once the worker saved it");
   autosave_deinit();
   close_items();
   event_save_items_deinit();
}

/* As test_state_load_unpaid_synced: once the worker has saved the
 * image, a later synced save removes its recovery file. */
static void test_state_load_unpaid_retired(void)
{
   unsigned char y[12], z[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   path_mkdir(BLK);
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   worker_rename(blk_srm, 2);
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   snapshot_ready = false;
   wram[0]        = 3;
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   block_copies(true);
   snapshot_ready = true;
   wram[0]        = 4;
   memcpy(y, image(), sizeof(y));
   save_files();
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "unpaid_retired: no file holds the save on return");
   block_copies(false);
   worker_rename(NULL, 0);
   wait_flushed(h);
   wram[0] = 5;
   memcpy(z, image(), sizeof(z));
   CHECK(save_files() && holds(blk_srm, z, 12),
         "unpaid_retired: the later synced save not written");
   CHECK(!holding("cfg/recovery", y, 12),
         "unpaid_retired: the aside left after a later synced save");
   autosave_deinit();
   close_items();
   CHECK(!holding("cfg/recovery", y, 12),
         "unpaid_retired: the aside left after the close");
   event_save_items_deinit();
}

/* As test_state_load_copying_refused: the worker's write refused, a
 * save not synced keeps the recovery file and a synced one removes
 * it. */
static void test_item_aside_kept_unsynced(void)
{
   unsigned char y[12], w[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   hold_state_load_copy(h, 3);
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y, image(), sizeof(y));
   save_files();
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "aside_kept_unsynced: no file holds the save on return");
   worker_rename(srm_path, 1);
   copy_rename(false);
   wait_flushed(h);
   ran(60.0);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "aside_kept_unsynced: not told though the worker failed");
   worker_rename(NULL, 0);
   wram[0] = 6;
   CHECK(event_save_files(true, false, false, true, NULL, NULL),
         "aside_kept_unsynced: the unsynced save failed");
   CHECK(holding("cfg/recovery", y, 12) == 1,
         "aside_kept_unsynced: an unsynced save removed the aside");
   wram[0] = 7;
   memcpy(w, image(), sizeof(w));
   CHECK(save_files() && holds(srm_path, w, 12),
         "aside_kept_unsynced: the synced save not written");
   CHECK(!holding("cfg/recovery", y, 12),
         "aside_kept_unsynced: a synced save left the aside");
   autosave_deinit();
   close_items();
   event_save_items_deinit();
}

/* A suspend's save while false sets aside the image it never got, and
 * the close while false the image then: a later synced save keeps
 * both files. */
static void test_item_keep_aside_kept(void)
{
   unsigned char e[12], t[12], z[12], c[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   memcpy(e, image(), sizeof(e));
   capture(h);
   CHECK(holds(srm_path, e, 12),
         "keep_aside_kept: the finished save not written");
   snapshot_ready = false;
   wram[0]        = 3;
   memcpy(t, image(), sizeof(t));
   CHECK(save_files() && holding("cfg/recovery", t, 12) == 1,
         "keep_aside_kept: the image the save never got not set aside");
   snapshot_ready = true;
   wram[0]        = 4;
   memcpy(z, image(), sizeof(z));
   CHECK(save_files() && holds(srm_path, z, 12),
         "keep_aside_kept: the later synced save not written");
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "keep_aside_kept: a later synced save removed the keep aside");
   snapshot_ready = false;
   wram[0]        = 5;
   memcpy(c, image(), sizeof(c));
   autosave_deinit();
   close_items();
   CHECK(   holding("cfg/recovery", c, 12) == 1
         && holding("cfg/recovery", t, 12) == 1,
         "keep_aside_kept: the close's aside or the keep aside removed");
   event_save_items_deinit();
}

/* Two suspends whose saves are the worker's to write, the first image
 * saved before the second suspend: each recovery file goes once a
 * newer one is made or the worker has saved its image. */
static void test_item_aside_second_suspend(void)
{
   unsigned char y1[12], y2[12];
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   copy_rename(true);
   copy_rename(false);
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   hold_state_load_copy(h, 3);
   snapshot_ready = true;
   wram[0]        = 5;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "aside_second_suspend: the first save not set aside");
   copy_rename(false);
   wait_flushed(h);
   hold_state_load_copy(h, 6);
   snapshot_ready = true;
   wram[0]        = 8;
   memcpy(y2, image(), sizeof(y2));
   save_files();
   CHECK(!holding("cfg/recovery", y1, 12),
         "aside_second_suspend: the first aside left after a newer one "
         "was made, or after its image landed");
   CHECK(holding("cfg/recovery", y2, 12) == 1,
         "aside_second_suspend: the second save not set aside");
   copy_rename(false);
   wait_flushed(h);
   wram[0] = 9;
   CHECK(   event_save_files(true, false, false, true, NULL, NULL)
         && !holding("cfg/recovery", y2, 12),
         "aside_second_suspend: the second aside left once saved");
   autosave_deinit();
   close_items();
   event_save_items_deinit();
}

/* As test_hand_off_both_slots_out pass 1: the worker held in its own
 * write's copy (the file changed elsewhere), both slots free */
static autosave_t *hold_own_copy(bool snap)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];
   autosave_t *h;
   int64_t mtime = 0;
   start();
   use_can_snapshot = snap;
   fill_bytes(file, sizeof(file), 0x20);
   fill_bytes(other, sizeof(other), 0x90);
   put(sav_path, file, sizeof(file));
   CHECK(   path_get_mtime(sav_path, &mtime)
         && path_set_mtime(sav_path, mtime - 60),
         "hold_own_copy: cannot age the file");
   items[0] = buffer_item("a", sav_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return NULL;
   put(sav_path, other, sizeof(other));
   copy_rename(true);
   wram[0] = 0x55;
   iram[0] = 0x77;
   autosave_lock();
   autosave_unlock();
   wait_copy_held();
   return h;
}

static void end_own_copy(autosave_t *h)
{
   fail_writes_of(NULL);
   copy_rename(false);
   wait_worker_done(h);
   autosave_deinit();
   close_items();
   event_save_items_deinit();
}

/* Two suspends handed to the worker: the second's recovery file
 * made, the first's goes; once both are saved, the second's goes. */
static void test_item_aside_two_handed(void)
{
   unsigned char y1[12], y2[12];
   autosave_t *h = hold_own_copy(false);
   if (!h)
      return;
   wram[1] = 2;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "two_handed: the first save not set aside");
   wram[1] = 3;
   memcpy(y2, image(), sizeof(y2));
   CHECK(save_files() && holding("cfg/recovery", y2, 12) == 1,
         "two_handed: the second save not set aside");
   CHECK(!holding("cfg/recovery", y1, 12),
         "two_handed: the first aside left after a newer one was made");
   copy_rename(false);
   wait_worker_done(h);
   CHECK(holds(sav_path, y2, 12), "two_handed: the second not saved");
   wram[1] = 4;
   CHECK(   event_save_files(true, false, false, true, NULL, NULL)
         && !holding("cfg/recovery", y2, 12),
         "two_handed: the second aside left once saved");
   end_own_copy(h);
}

/* The second suspend's recovery file cannot be written: the
 * first's stays. */
static void test_item_aside_newer_fails(void)
{
   unsigned char y1[12];
   autosave_t *h = hold_own_copy(false);
   if (!h)
      return;
   wram[1] = 2;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "newer_fails: the first save not set aside");
   wram[1] = 3;
   fail_writes_of("\x55\x03");
   save_files();
   CHECK(holding("cfg/recovery", y1, 12) == 1,
         "newer_fails: the first aside removed though no newer one "
         "was written");
   end_own_copy(h);
}

/* A save while the handed image still waits keeps its aside. */
static void test_item_aside_waits_kept(void)
{
   unsigned char y1[12];
   autosave_t *h = hold_own_copy(false);
   if (!h)
      return;
   wram[1] = 2;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "waits_kept: the first save not set aside");
   wram[1] = 5;
   event_save_files(true, false, false, true, NULL, NULL);
   CHECK(holding("cfg/recovery", y1, 12) == 1,
         "waits_kept: removed while its image waited");
   end_own_copy(h);
}

/* A keep aside after an insurance aside: once the worker has saved
 * the handed image, a synced save removes its aside, not the keep
 * aside. */
static void test_item_aside_then_keep(void)
{
   unsigned char y1[12], t[12];
   autosave_t *h = hold_own_copy(true);
   if (!h)
      return;
   wram[1] = 2;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "then_keep: the first save not set aside");
   snapshot_ready = false;
   wram[1]        = 3;
   memcpy(t, image(), sizeof(t));
   save_files();
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "then_keep: the image the save never got not set aside");
   copy_rename(false);
   wait_worker_done(h);
   snapshot_ready = true;
   wram[1]        = 4;
   CHECK(save_files() && holds(sav_path, image(), 12),
         "then_keep: the synced save not written");
   CHECK(!holding("cfg/recovery", y1, 12),
         "then_keep: the insurance aside left after a synced save");
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "then_keep: the keep aside removed");
   end_own_copy(h);
   CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "then_keep: the keep aside not told");
}

/* A keep aside, then its image handed to the worker: the keep aside's
 * file is that image's insurance and goes once it is saved. */
static void test_item_keep_aside_handed(void)
{
   unsigned char t[12];
   autosave_t *h = hold_own_copy(true);
   if (!h)
      return;
   snapshot_ready = false;
   wram[1]        = 3;
   memcpy(t, image(), sizeof(t));
   save_files();
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "keep_aside_handed: the image the save never got not set aside");
   snapshot_ready = true;
   CHECK(save_files() && holding("cfg/recovery", t, 12) == 1,
         "keep_aside_handed: the handed save not set aside");
   copy_rename(false);
   wait_worker_done(h);
   CHECK(holds(sav_path, t, 12), "keep_aside_handed: the image not saved");
   wram[1] = 4;
   CHECK(   event_save_files(true, false, false, true, NULL, NULL)
         && !holding("cfg/recovery", t, 12),
         "keep_aside_handed: the aside left once saved");
   end_own_copy(h);
}

/* The worker's write of a handed image fails, then a suspend writes a
 * torn image: the handed image's aside stays. */
static void test_item_aside_failed_torn(void)
{
   unsigned char y1[12];
   autosave_t *h = hold_own_copy(true);
   if (!h)
      return;
   wram[1] = 2;
   memcpy(y1, image(), sizeof(y1));
   CHECK(save_files() && holding("cfg/recovery", y1, 12) == 1,
         "aside_failed_torn: the save not set aside");
   fail_writes_of("\x55\x02");
   copy_rename(false);
   wait_worker_done(h);
   fail_writes_of(NULL);
   CHECK(!holds(sav_path, y1, 12), "aside_failed_torn: written though failing");
   snapshot_ready = false;
   wram[1]        = 5;
   save_files();
   CHECK(holding("cfg/recovery", y1, 12) == 1,
         "aside_failed_torn: the aside removed by a torn save");
   end_own_copy(h);
   CHECK(holding("cfg/recovery", y1, 12) == 1,
         "aside_failed_torn: the aside removed at the close");
}

/* As test_item_aside_failed_torn, the handed image's aside a keep
 * aside. */
static void test_item_keep_aside_failed_torn(void)
{
   unsigned char t[12];
   autosave_t *h = hold_own_copy(true);
   if (!h)
      return;
   snapshot_ready = false;
   wram[1]        = 3;
   memcpy(t, image(), sizeof(t));
   save_files();
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "keep_aside_failed_torn: the image the save never got not set "
         "aside");
   snapshot_ready = true;
   CHECK(save_files() && holding("cfg/recovery", t, 12) == 1,
         "keep_aside_failed_torn: the handed save not set aside");
   fail_writes_of("\x55\x03");
   copy_rename(false);
   wait_worker_done(h);
   fail_writes_of(NULL);
   CHECK(!holds(sav_path, t, 12),
         "keep_aside_failed_torn: written though failing");
   snapshot_ready = false;
   wram[1]        = 5;
   save_files();
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "keep_aside_failed_torn: the aside removed by a torn save");
   end_own_copy(h);
   CHECK(holding("cfg/recovery", t, 12) == 1,
         "keep_aside_failed_torn: the aside removed at the close");
}

/* A new game with no file: its worker's first copy, settling and not
 * written, is lent to a suspend's save that has nothing to write. A
 * state load then has no image waiting, and no empty copy is made
 * before it. */
static void test_state_load_lent_untouched(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   video_st.av_info.timing.fps = 60.0;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "state_load_lent: autosave_init");
   if (!(h = save_item_files.files ? save_item_files.files[0].autosave
                                   : NULL))
   {
      CHECK(0, "state_load_lent: no item worker");
      return;
   }
   wait_requested(h);
   capture(h);
   snapshot_ready = false;
   CHECK(save_files() && !exists(srm_path),
         "state_load_lent: an untouched image written");
   CHECK(!h->snapshot_last,
         "state_load_lent: the lent copy still counted as waiting");
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   snapshot_ready = true;
   wram[0]        = 1;
   save_files();
   wait_flushed(h);
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, image(), 12), "state_load_lent: not saved");
   CHECK(!copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0),
         "state_load_lent: a copy made of a save with no file");
   event_save_items_deinit();
}

/* test_loaded_kept with a worker that has copied nothing yet. Pass 1:
 * get_generation, unchanged while the game said true, so the worker
 * only checked. */
static void test_loaded_kept_worker(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char loaded[12], torn[12];
      struct retro_save_item items[1];
      autosave_t *h;
      start();
      use_can_snapshot = true;
      use_generation   = pass == 1;
      fill_bytes(loaded, sizeof(loaded), 0x40);
      put(srm_path, loaded, sizeof(loaded));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      if (pass)
      {
         core_frames(2, 60.0);
         capture(h);
         core_frames(2, 60.0);
      }
      generation++;
      snapshot_ready = false;
      wram[1]        = 2;
      memcpy(torn, image(), sizeof(torn));
      core_frames(2, 60.0);
      autosave_deinit();
      close_items();
      CHECK(holds(srm_path, loaded, 12) && logged('I', KEPT),
            "loaded_kept_worker: the loaded save lost");
      CHECK(     holding("cfg/recovery", torn, 12) == 1
            && recovered() == 1,
            "loaded_kept_worker: the image now not set aside once");
      event_save_items_deinit();
   }
}

/* The close writes the image now because the file owes its copy: the
 * final write keeps that image only if it was taken while the game said
 * true. Pass 0: it was not, so the image after it is written. Pass 1:
 * it was. */
static void test_snapshot_close_owed(void)
{
   unsigned char file[16], cut[16], closed[12];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;

   fill_bytes(file, sizeof(file), 0x60);
   for (pass = 0; pass < 2; pass++)
   {
      start();
      use_can_snapshot = true;
      path_mkdir(BLK);
      put(blk_srm, file, sizeof(file));
      items[0]       = buffer_item("srm", blk_srm);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      block_copies(true);
      if (!(h = start_autosave(false)))
         return;
      wram[0] = 1;
      capture(h);
      /* Settled, written with its end: the cut's copy failed. */
      memcpy(cut, image(), 12);
      memcpy(cut + 12, file + 12, 4);
      CHECK(holds(blk_srm, cut, 16), "close_owed: the worker's write");
      block_copies(false);
      snapshot_ready = pass == 1;
      wram[0]        = 2;
      autosave_deinit();
      CHECK(save_files(), "close_owed: the close's save");
      memcpy(closed, image(), 12);
      CHECK(     holds(blk_srm, closed, 12)
            && copies(BLK "/backups", SAVE_BACKUP_CUT, NULL, 0) == 1
            && holding(BLK "/backups", cut, 16) == 1,
            "close_owed: the owed copy's image kept");
      /* Changed after the close's save */
      snapshot_ready = false;
      wram[1]        = 3;
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(     holds(blk_srm, pass ? closed : image(), 12)
            && logged('I', KEPT) == pass,
            pass ? "close_owed: the settled close image not kept"
                 : "close_owed: an image taken while saving kept");
      event_save_items_deinit();
      clear_dir(BLK "/backups");
      path_rmdir(BLK "/backups");
   }
}

/* After a failed write, the save of the files writes the image now
 * while the game is still saving, before the worker's settled
 * snapshot, which is then dropped: the close does not keep that
 * image. */
static void test_snapshot_close_superseded(void)
{
   unsigned char mid[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 1);
   wram[0] = 1;
   capture(h);
   worker_rename(NULL, 0);
   CHECK(!exists(srm_path), "close_superseded: the refused write landed");
   wram[0] = 2;
   /* Taken; the worker gets it after the save below. */
   CHECK(autosave_fill_item(h), "close_superseded: no snapshot");
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   snapshot_ready = false;
   wram[0]        = 3;
   memcpy(mid, image(), sizeof(mid));
   CHECK(save_files() && holds(srm_path, mid, 12),
         "close_superseded: the image now not written");
   retro_eventcount_notify(&h->ec);
   wait_requested(h);
   CHECK(holds(srm_path, mid, 12), "close_superseded: the older one landed");
   autosave_deinit();
   CHECK(save_files() && holds(srm_path, mid, 12),
         "close_superseded: the close's save");
   wram[1] = 4;
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
   CHECK(holds(srm_path, image(), 12) && !logged('I', KEPT),
         "close_superseded: the dropped snapshot's image kept");
   event_save_items_deinit();
}

/* The save of the files writes a settled image while the worker writes
 * an older settled snapshot: pass 0 drops that write, pass 1 renames it
 * first and the worker writes the newer one again, pass 2 quits before
 * the worker takes it. The game then saves and the user quits: the
 * close keeps the settled image. */
static void test_snapshot_close_main_settled(void)
{
   unsigned char settled[12];
   struct retro_save_item items[1];
   autosave_t *h;
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      /* One change: written at once, not left to settle. */
      wram[0] = 2;
      if (pass == 1)
      {
         worker_rename(srm_path, 2);
         autosave_lock();
         autosave_unlock();
         wait_rename_held();
      }
      else
         CHECK(autosave_fill_item(h), "close_main_settled: no snapshot");
      wram[0] = 3;
      memcpy(settled, image(), sizeof(settled));
      CHECK(save_files(), "close_main_settled: the save of the files");
      if (pass == 1)
      {
         retro_atomic_store_release_int(&worker_rename_mode, 0);
         wait_worker_done(h);
         worker_rename(NULL, 0);
      }
      else if (pass == 2)
      {
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
      }
      else
      {
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
         wait_requested(h);
      }
      CHECK(holds(srm_path, settled, 12),
            "close_main_settled: the older snapshot last");
      snapshot_ready = false;
      wram[0]        = 4;
      autosave_lock();
      autosave_unlock();
      autosave_deinit();
      close_items();
      CHECK(     holds(srm_path, settled, 12) && saved(srm_path) == 1
            && logged('I', KEPT) == 1,
            pass == 1
            ? "close_main_settled: the image written again not kept"
            : pass == 2
            ? "close_main_settled: an older snapshot written at the close"
            : "close_main_settled: the main thread's image not kept");
      event_save_items_deinit();
   }
}

/* The worker's older snapshot lands over a settled image the save of
 * the files wrote, and writing that image again fails: the file holds
 * the older one, so the close writes the image now. */
static void test_snapshot_close_reissue_failed(void)
{
   unsigned char older[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 2;
   memcpy(older, image(), sizeof(older));
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 3;
   CHECK(save_files(), "close_reissue_failed: the save of the files");
   /* The held rename lands; the next one is refused. */
   retro_atomic_store_release_int(&worker_rename_mode, 1);
   wait_worker_done(h);
   worker_rename(NULL, 0);
   CHECK(holds(srm_path, older, 12),
         "close_reissue_failed: the older snapshot did not land");
   snapshot_ready = false;
   wram[0]        = 4;
   autosave_lock();
   autosave_unlock();
   autosave_deinit();
   close_items();
   CHECK(holds(srm_path, image(), 12) && !logged('I', KEPT),
         "close_reissue_failed: the older snapshot kept");
   event_save_items_deinit();
}

/* A settled save of the files handed to the item's worker, held in
 * the cut copy its own write owes: the close keeps the image the
 * worker wrote. */
static void test_snapshot_close_handed_worker(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[16];
      unsigned char want[12];
      struct retro_save_item items[1];
      autosave_t *h;
      unsigned n;

      start();
      use_can_snapshot = true;
      fill_bytes(file, sizeof(file), 0x20);
      put(sav_path, file, sizeof(file));
      items[0]       = buffer_item("a", sav_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      copy_rename(true);
      iram[0] = 0x77;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      iram[0] = 0x78;
      memcpy(want, image(), sizeof(want));
      CHECK(     event_save_files(true, false, !pass, true, NULL, NULL)
            && holds(sav_path, file, 16),
            "close_handed_worker: not handed to the worker");
      copy_rename(false);
      wait_worker_done(h);
      CHECK(holds(sav_path, want, 12),
            "close_handed_worker: the handed image not last");
      snapshot_ready = false;
      iram[0]        = 0x79;
      n              = saved(sav_path);
      autosave_deinit();
      close_items();
      CHECK(     holds(sav_path, want, 12) && saved(sav_path) == n
            && logged('I', KEPT) == 1,
            "close_handed_worker: the handed image not kept");
      event_save_items_deinit();
   }

   /* No end to drop, the worker held copying another program's write:
    * handed through content_save_image(). */
   {
      unsigned char file[12];
      unsigned char other[16];
      unsigned char want[12];
      struct retro_save_item items[1];
      autosave_t *h;
      int64_t mtime = 0;
      unsigned n;

      start();
      use_can_snapshot = true;
      fill_bytes(file, sizeof(file), 0x80);
      put(sav_path, file, sizeof(file));
      CHECK(     path_get_mtime(sav_path, &mtime)
            && path_set_mtime(sav_path, mtime - 60),
            "close_handed_worker: cannot age the file");
      items[0] = buffer_item("a", sav_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      fill_bytes(other, sizeof(other), 0x90);
      put(sav_path, other, sizeof(other));
      copy_rename(true);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      wram[0] = 2;
      memcpy(want, image(), sizeof(want));
      CHECK(     event_save_files(true, false, false, true, NULL, NULL)
            && holds(sav_path, other, 16),
            "close_handed_worker: not handed past the changed file");
      copy_rename(false);
      wait_worker_done(h);
      CHECK(holds(sav_path, want, 12),
            "close_handed_worker: the image handed past the changed file not last");
      snapshot_ready = false;
      wram[0]        = 3;
      n              = saved(sav_path);
      autosave_deinit();
      close_items();
      CHECK(     holds(sav_path, want, 12) && saved(sav_path) == n
            && logged('I', KEPT) == 1,
            "close_handed_worker: the image handed past the changed file not kept");
      event_save_items_deinit();
   }
}

/* The held rename let go; the worker's next one held */
static void worker_rename_next(void)
{
   unsigned i;
   retro_atomic_store_release_int(&worker_rename_mode, 3);
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&worker_rename_mode) == 2)
         break;
      retro_sleep(1);
   }
   wait_rename_held();
}

/* A settled save of the files handed to its file's retired writer,
 * the item with no live worker: the close keeps the image the retired
 * writer wrote. */
static void test_snapshot_close_handed_retired(void)
{
   unsigned char newer[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files() && !exists(srm_path),
         "close_handed_retired: written beside its writer");
   retired_release();
   CHECK(     holds(srm_path, newer, 12) && !saved(srm_path)
         && !save_item_files.files[0].autosave,
         "close_handed_retired: not handed over");
   snapshot_ready = false;
   wram[0]        = 4;
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, newer, 12) && !saved(srm_path)
         && logged('I', KEPT) == 1,
         "close_handed_retired: the handed image not kept");
   event_save_items_deinit();
}

/* A hand the retired writer refuses, its last image still being
 * written. Pass 0: the close while the game is saving writes the
 * refused image, not the memory; pass 1, nothing settled: the memory. */
static void test_snapshot_close_refused_retired(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char newer[12];
      unsigned char refused[12];
      unsigned char mid[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(srm_path, 2);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      wram[0] = 2;
      register_items(NULL, 0);
      register_items(items, 1);
      event_save_items_fill(false);
      snapshot_ready = !pass;
      wram[0]        = 3;
      memcpy(newer, image(), sizeof(newer));
      CHECK(save_files() && !exists(srm_path),
            "close_refused_retired: written beside its writer");
      worker_rename_next();
      wram[0] = 4;
      memcpy(refused, image(), sizeof(refused));
      CHECK(     !save_files() && event_save_files_in_memory()
            && !holds(srm_path, newer, 12) && !saved(srm_path),
            "close_refused_retired: written beside its writer, or said saved");
      snapshot_ready = false;
      wram[0]        = 5;
      memcpy(mid, image(), sizeof(mid));
      retired_release();
      CHECK(     holds(srm_path, newer, 12) && !saved(srm_path)
            && !save_item_files.files[0].autosave,
            "close_refused_retired: the second hand taken");
      autosave_deinit();
      close_items();
      if (pass)
         CHECK(holds(srm_path, mid, 12),
               "close_refused_retired: an unsettled refused image written");
      else
      {
         CHECK(!holds(srm_path, mid, 12),
               "close_refused_retired: mid-save memory over the finished image");
         CHECK(holds(srm_path, refused, 12),
               "close_refused_retired: the refused image not written");
      }
      event_save_items_deinit();
   }
}

/* A state load's image the retired writer cannot take yet is written
 * after its last image, owed the copy: the close after the load, the
 * game still saving and no frame run, writes the loaded memory, not
 * the image it replaced. */
static void test_state_load_after_retired(void)
{
   unsigned char newer[12];
   unsigned char refused[12];
   unsigned char loaded[12];
   char copy[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(newer, image(), sizeof(newer));
   CHECK(save_files() && !exists(srm_path),
         "state_load_after: written beside its writer");
   worker_rename_next();
   wram[0] = 4;
   memcpy(refused, image(), sizeof(refused));
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(     !holds(srm_path, newer, 12) && !saved(srm_path)
         && !holding(BACKUPS, refused, 12)
         && !copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0),
         "state_load_after: the flush written beside its writer, or "
         "recovered");
   snapshot_ready = false;
   wram[0]        = 5;
   memcpy(loaded, image(), sizeof(loaded));
   retired_release();
   CHECK(     holds(srm_path, refused, 12) && !saved(srm_path)
         && !save_item_files.files[0].autosave,
         "state_load_after: the load's image not written after the last");
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, loaded, 12)
         && !holds(srm_path, refused, 12),
         "state_load_after: the replaced image over the loaded memory");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, copy,
               sizeof(copy)) == 1
         && holds(copy, refused, 12)
         && !copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0),
         "state_load_after: no copy of the image before the load");
   event_save_items_deinit();
}

/* Two state loads while the item's retired writer is held on an older
 * write: the first hands it the image from before it (owed a copy of
 * itself once written); the second's image, as that one waits with its
 * copy owed, is written after it and owed its own copy. */
static void test_state_load_after_retired_waiting(void)
{
   unsigned char first[12], refused[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(first, image(), sizeof(first));
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   wram[0] = 4;
   memcpy(refused, image(), sizeof(refused));
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   CHECK(     !saved(srm_path)
         && !holding(BACKUPS, refused, 12)
         && !copies(BACKUPS, SAVE_BACKUP_UNSAVED, NULL, 0),
         "after_waiting: the second load's image recovered");
   retired_release();
   CHECK(holds(srm_path, refused, 12),
         "after_waiting: the second load's image not written last");
   autosave_deinit();
   wram[0] = 5;
   close_items();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2
         && holding(BACKUPS, first, 12) == 1
         && holding(BACKUPS, refused, 12) == 1,
         "after_waiting: not a copy before each load");
   event_save_items_deinit();
}

/* A state load while the game is saving, the item's retired writer
 * holding the finished save X it was handed: the copy before the load
 * is owed once X is written, so it holds X. */
static void test_state_load_saving_retired(void)
{
   unsigned char x[12], torn[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   worker_rename(srm_path, 2);
   wram[0] = 1;
   autosave_lock();
   autosave_unlock();
   wait_rename_held();
   wram[0] = 2;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[0] = 3;
   memcpy(x, image(), sizeof(x));
   CHECK(save_files(), "state_load_retired: the save not handed");
   snapshot_ready = false;
   wram[0]        = 4;
   memcpy(torn, image(), sizeof(torn));
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   retired_release();
   CHECK(     holds(srm_path, x, 12)
         && holding("cfg/recovery", torn, 12) == 1,
         "state_load_retired: the finished save not kept");
   snapshot_ready = true;
   wram[0]        = 5;
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, image(), 12)
         && holding(BACKUPS, x, 12) == 1
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1,
         "state_load_retired: the copy before the load not the finished "
         "save");
   event_save_items_deinit();
}

/* The close writes the image lent to it, then sets the image now
 * aside. Pass 0: a stopped worker's, at the final write; 1: the same
 * at the close's save of the files; 2: one its retired writer
 * refused. */
static void test_close_aside_stopped(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char lent[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      if (pass < 2)
      {
         wram[0] = 1;
         CHECK(autosave_fill_item(h), "close_aside_stopped: no snapshot");
         memcpy(lent, image(), sizeof(lent));
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
      }
      else
      {
         worker_rename(srm_path, 2);
         wram[0] = 1;
         autosave_lock();
         autosave_unlock();
         wait_rename_held();
         wram[0] = 2;
         register_items(NULL, 0);
         register_items(items, 1);
         event_save_items_fill(false);
         wram[0] = 3;
         CHECK(save_files() && !exists(srm_path),
               "close_aside_stopped: written beside its writer");
         worker_rename_next();
         wram[0] = 4;
         memcpy(lent, image(), sizeof(lent));
         CHECK(     !save_files() && event_save_files_in_memory()
               && !saved(srm_path),
               "close_aside_stopped: written beside its writer, or said saved");
         retired_release();
      }
      snapshot_ready = false;
      wram[1]        = 5;
      autosave_deinit();
      if (pass == 1)
         save_files();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(holds(srm_path, lent, 12), "close_aside_stopped: not lent");
      CHECK(     recovered() == 1
            && holding("cfg/recovery", image(), 12) == 1
            && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
            "close_aside_stopped: the image now not set aside");
      event_save_items_deinit();
   }
}

/* A SET inside the unload adding UNLOAD_WRITES while the image its
 * retired writer refused waits, the game still saving, changes nothing:
 * the file gets that image, the one at the unload start goes aside and
 * the power-off write is in no file. Pass 1: flagged throughout, the
 * power-off write goes aside too. */
static void test_unload_adds_flag_stopped(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char refused[12];
      unsigned char mid[12];
      unsigned char off[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      use_can_snapshot = true;
      items[0] = buffer_item("srm", srm_path);
      if (pass)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(srm_path, 2);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_rename_held();
      wram[0] = 2;
      register_items(NULL, 0);
      register_items(items, 1);
      event_save_items_fill(false);
      snapshot_ready = true;
      wram[0]        = 3;
      save_files();
      worker_rename_next();
      wram[0] = 4;
      memcpy(refused, image(), sizeof(refused));
      save_files();
      snapshot_ready = false;
      wram[0]        = 5;
      memcpy(mid, image(), sizeof(mid));
      save_files();
      event_save_items_unloading(true, false);
      /* retro_unload_game(): the SET, the power-off write */
      if (!pass)
      {
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
         register_items(items, 1);
      }
      wram[0] = 6;
      memcpy(off, image(), sizeof(off));
      retired_release();
      event_save_items_final(true, false, false);
      autosave_deinit();
      CHECK(holds(srm_path, refused, 12) && image_files(refused, 12) == 1,
            "unload_adds_flag_stopped: not the last finished save");
      CHECK(     holding("cfg/recovery", mid, 12) == 1
            && holding("cfg/recovery", off, 12) == pass,
            "unload_adds_flag_stopped: not each image set aside once");
      event_save_items_deinit();
   }
}

/* A stopped worker's snapshot of an item the game never touched: no
 * file, and the close sets nothing aside. */
static void test_close_aside_untouched(void)
{
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   CHECK(autosave_fill_item(h), "close_aside_untouched: no snapshot");
   retro_atomic_store_release_int(&h->quit, 1);
   retro_atomic_store_release_int(&h->snapshot_requested, 0);
   retro_eventcount_notify(&h->ec);
   snapshot_ready = false;
   autosave_deinit();
   close_items();
   CHECK(!exists(srm_path) && !recovered() && !notice_num,
         "close_aside_untouched: an untouched image set aside");
   event_save_items_deinit();
}

/* An EXACT_SIZE item its worker alone wrote, cut to the item: the
 * close sets nothing aside for the bytes the file gave up. */
static void test_close_aside_exact_tail(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   use_can_snapshot = true;
   fill_bytes(file, sizeof(file), 0x20);
   put(srm_path, file, sizeof(file));
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   wram[0] = 1;
   capture(h);
   CHECK(     path_get_size(srm_path) == 12 && holds(srm_path, image(), 12),
         "close_aside_exact_tail: the worker's cut write");
   snapshot_ready = false;
   autosave_deinit();
   close_items();
   CHECK(     holds(srm_path, image(), 12) && !recovered()
         && !notices(MSG_SAVE_RECOVERY_NEWER),
         "close_aside_exact_tail: the file's image set aside");
   event_save_items_deinit();
}
#endif

/* A state load while the game is saving (can_snapshot() false): the
 * file keeps the last finished save X, which the copy before its next
 * write holds; the image now goes to one recovery file. X: pass 0, held
 * unwritten by the worker, over the loaded file; 1, written by it; 2, a
 * disk append's restart and 3, netplay's stop left it unwritten; 4, a
 * menu save with no worker; 5, the loaded file. */
static void test_state_load_saving(void)
{
   unsigned pass;
   for (pass = 0; pass < 6; pass++)
   {
      const char *x = pass == 5 ? "abcdef" : "Xbcdef";
      struct retro_save_item items[1];
#ifdef HAVE_THREADS
      autosave_t *h = NULL;
#else
      if (pass < 4)
         continue;
#endif
      start();
      use_can_snapshot = true;
      items[0] = blob_item("flash", flash_path);
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      event_load_save_files(false);
#ifdef HAVE_THREADS
      if (pass < 4)
      {
         CHECK(autosave_init(false, 1),
               "state_load_saving: autosave_init");
         if (!(h = save_item_files.files[0].autosave))
            break;
         wait_requested(h);
         if (pass == 1)
            h->interval = 0;
      }
#endif
      memcpy(blob_state, x, 6);
#ifdef HAVE_THREADS
      /* It copies X and rests: the flush comes before it asks again */
      if (pass == 0)
         autosave_check();
      else if (pass == 1)
         capture(h);
      else if (pass < 4)
      {
         CHECK(autosave_fill_item(h), "state_load_saving: no snapshot");
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
         autosave_deinit();
         h = NULL;
         if (pass == 2)
         {
            CHECK(autosave_init(false, 1), "state_load_saving: restart");
            h = save_item_files.files[0].autosave;
         }
      }
#endif
      if (pass == 4)
         CHECK(event_save_files(true, false, false, true, NULL, NULL),
               "state_load_saving: menu save");
      snapshot_ready = false;
      blob_state[0]  = 'Y';
      event_flush_save_files(true, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
#ifdef HAVE_THREADS
      if (h)
         wait_flushed(h);
#endif
      CHECK(     holds(flash_path, x, 6)
            && holding("cfg/recovery", "Ybcdef", 6) == 1,
            "state_load_saving: the finished save not kept");
      /* The loaded state's save, finished; the close */
      memcpy(blob_state, "Sbcdef", 6);
      snapshot_ready = true;
#ifdef HAVE_THREADS
      autosave_deinit();
#endif
      save_files();
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(     holds(flash_path, "Sbcdef", 6)
            && holding(BACKUPS, x, 6) == 1
            && !holding(BACKUPS, "Ybcdef", 6),
            "state_load_saving: no copy of the finished save");
      CHECK(     holding("cfg/recovery", "Ybcdef", 6) == 1
            && recovered() == 1
            && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
            "state_load_saving: the image now not set aside once");
      event_save_items_deinit();
   }
}

/* As test_state_load_saving(), the item shared: the image put back after
 * the load is the finished save X the file keeps, wherever X waits, not
 * the image then. Pass 6: pass 3 with saves off. */
static void test_state_load_saving_puts_back(void)
{
   unsigned pass;
   for (pass = 0; pass < 7; pass++)
   {
      const char *x = pass == 5 ? "abcdef" : "Xbcdef";
      unsigned kind  = pass == 6 ? 3 : pass;
      struct retro_save_item items[1];
#ifdef HAVE_THREADS
      autosave_t *h = NULL;
#else
      if (kind < 4)
         continue;
#endif
      start();
      use_can_snapshot = true;
      items[0] = blob_item("flash", flash_path);
      items[0].scope = RETRO_SAVE_SCOPE_SHARED;
      put(flash_path, "abcdef", 6);
      register_items(items, 1);
      event_load_save_files(false);
#ifdef HAVE_THREADS
      if (kind < 4)
      {
         CHECK(autosave_init(false, 1),
               "saving_puts_back: autosave_init");
         if (!(h = save_item_files.files[0].autosave))
            break;
         wait_requested(h);
         if (kind == 1)
            h->interval = 0;
      }
#endif
      memcpy(blob_state, x, 6);
#ifdef HAVE_THREADS
      /* It copies X and rests: the flush comes before it asks again */
      if (kind == 0)
         autosave_check();
      else if (kind == 1)
         capture(h);
      else if (kind < 4)
      {
         CHECK(autosave_fill_item(h), "saving_puts_back: no snapshot");
         retro_atomic_store_release_int(&h->quit, 1);
         retro_atomic_store_release_int(&h->snapshot_requested, 0);
         retro_eventcount_notify(&h->ec);
         autosave_deinit();
         h = NULL;
         if (kind == 2)
         {
            CHECK(autosave_init(false, 1), "saving_puts_back: restart");
            h = save_item_files.files[0].autosave;
         }
      }
#endif
      if (kind == 4)
         CHECK(event_save_files(true, false, false, true, NULL, NULL),
               "saving_puts_back: menu save");
      snapshot_ready = false;
      blob_state[0]  = 'Y';
      event_save_items_back_begin(false);
      event_flush_save_files(pass != 6, false,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      event_save_items_back_take();
      memcpy(blob_state, "Sbcdef", 6);
      loaded_calls = 0;
      event_save_items_back_put(true);
      CHECK(!memcmp(blob_state, x, 6) && loaded_calls == 1,
            "saving_puts_back: not the finished save put back");
#ifdef HAVE_THREADS
      if (h)
         wait_flushed(h);
#endif
      CHECK(pass == 6 || holds(flash_path, x, 6),
            "saving_puts_back: the finished save not kept");
      snapshot_ready = true;
#ifdef HAVE_THREADS
      autosave_deinit();
#endif
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
   }
}

#ifdef HAVE_THREADS
/* As pass 0 of test_state_load_saving_puts_back(), with can_snapshot()
 * turning true between the flush and the take (the core's own thread
 * finishing its write): the image put back is still X, the one the
 * flush kept and owed the copy of. */
static void test_state_load_saving_kept_flush(void)
{
   struct retro_save_item items[1];
   autosave_t *h;
   start();
   use_can_snapshot = true;
   items[0] = blob_item("flash", flash_path);
   items[0].scope = RETRO_SAVE_SCOPE_SHARED;
   put(flash_path, "abcdef", 6);
   register_items(items, 1);
   event_load_save_files(false);
   CHECK(autosave_init(false, 1), "saving_kept_flush: autosave_init");
   if (!(h = save_item_files.files[0].autosave))
      return;
   wait_requested(h);
   memcpy(blob_state, "Xbcdef", 6);
   autosave_check();
   snapshot_ready = false;
   blob_state[0]  = 'Y';
   event_save_items_back_begin(false);
   event_flush_save_files(true, false, 1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   snapshot_ready = true;
   event_save_items_back_take();
   memcpy(blob_state, "Sbcdef", 6);
   loaded_calls = 0;
   event_save_items_back_put(true);
   CHECK(!memcmp(blob_state, "Xbcdef", 6) && loaded_calls == 1,
         "saving_kept_flush: not the image the flush kept put back");
   wait_flushed(h);
   autosave_deinit();
   event_save_items_unloading(true, false);
   event_save_items_final(true, false, false);
}
#endif

/* A user's state load puts back each frontend-owned item of a shared
 * scope after retro_unserialize(), and per-game and unstated ones too
 * with the user's setting (pass 1), telling each; the copy before the
 * load is owed in every case. Pass 2: saves off. */
static void test_state_load_puts_back(void)
{
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char pre[12], pre_card[6];
      struct retro_save_item items[3];
      bool game = pass == 1;
      start();
      items[0]       = buffer_item("srm", srm_path);
      items[0].scope = RETRO_SAVE_SCOPE_GAME;
      items[1]       = card_item("card", card2_path);
      items[1].scope = RETRO_SAVE_SCOPE_SHARED;
      items[2]       = blob_item("flash", flash_path);
      items[2].scope = RETRO_SAVE_SCOPE_ACCESSORY;
      register_items(items, 3);
      event_load_save_files(false);
      wram[0]  = 1;
      card[0]  = 2;
      memcpy(blob_state, "Pbcdef", 6);
      blob_len = 6;
      memcpy(pre, image(), sizeof(pre));
      memcpy(pre_card, card, sizeof(pre_card));
      loaded_calls = 0;
      event_save_items_back_begin(game);
      if (game)
         event_flush_save_items(true, false, bsl);
      else
         event_flush_save_files(pass == 0, false, bsl);
      event_save_items_back_take();
      /* retro_unserialize() */
      wram[0] = 0x51;
      card[0] = 0x52;
      memcpy(blob_state, "Sbcdef", 6);
      event_save_items_back_put(true);
      CHECK(card[0] == 2 && !memcmp(blob_state, "Pbcdef", 6),
            "puts_back: a shared item keeps the state's bytes");
      CHECK(wram[0] == (game ? 1 : 0x51),
            "puts_back: a per-game item against the setting");
      CHECK(loaded_calls == (game ? 3u : 2u),
            "puts_back: an item put back not told");
      if (pass == 2)
         continue;
      wram[1]       = 9;
      card[1]       = 9;
      blob_state[1] = '9';
      CHECK(     save_files()
            && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 3
            && holding(BACKUPS, pre, 12) == 1
            && holding(BACKUPS, pre_card, 6) == 1
            && holding(BACKUPS, "Pbcdef", 6) == 1,
            "puts_back: a save before the load not copied");
   }
}

/* An UNLOAD_WRITES item the close sets aside, the unload then saying
 * true with the same image: the final write saves it, and the recovery
 * file goes, untold, once that write is synced; nothing older goes.
 * Pass 0: quit after the load; 1: after a save while true; 2: the
 * newest recovery file, older, holds the image; 3: one holds another;
 * 4: a suspend made it, told at the next frame. */
static void test_close_aside_saved(void)
{
   unsigned pass;
   for (pass = 0; pass < 5; pass++)
   {
      char rec[PATH_MAX_LENGTH];
      unsigned char file[12], torn[12], other[12];
      struct retro_save_item items[1];
      int64_t now = (int64_t)time(NULL);

      start();
      use_can_snapshot = true;
      fill_bytes(file, sizeof(file), 0x40);
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      ran(60.0);
      if (pass == 1)
      {
         wram[0] = 0x21;
         CHECK(save_files() && holds(srm_path, image(), 12),
               "close_aside_saved: the save while true");
         ran(60.0);
      }
      wram[1] = 0x77;
      memcpy(torn, image(), sizeof(torn));
      memcpy(other, torn, sizeof(other));
      other[2] = 0x99;
      if (pass == 2 || pass == 3)
         CHECK(     save_backups_recover_away(rec, sizeof(rec), srm_path,
                     pass == 2 ? torn : other, 12, true)
               && path_set_mtime(rec, now - 100),
               "close_aside_saved: an older recovery file");
      snapshot_ready = false;
      notice_num     = 0;
      if (pass == 4)
      {
         save_files();
         ran(60.0);
         CHECK(notices(MSG_SAVE_RECOVERY_NEWER) == 1,
               "close_aside_saved: not told at the frame after a suspend");
         notice_num = 0;
      }
      save_files();
      CHECK(     holding("cfg/recovery", torn, 12) == 1
            && !notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved: not set aside before the unload, or told");
      event_save_items_unloading(true, false);
      snapshot_ready = true;
      remove_watch   = torn;
      remove_syncs   = syncs();
      rename_vfs();
      event_save_items_final(true, false, false);
      CHECK(holds(srm_path, torn, 12), "close_aside_saved: not saved");
      if (pass == 2)
         CHECK(     holding("cfg/recovery", torn, 12) == 1
               && recovered() == 1 && !removed,
               "close_aside_saved: an older recovery file removed");
      else
      {
         CHECK(     removed == 1 && !removed_early
               && !holding("cfg/recovery", torn, 12),
               "close_aside_saved: not removed after the synced save");
         CHECK(recovered() == (pass == 3),
               "close_aside_saved: another recovery file removed");
      }
      CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved: told at the close");
      unhook_vfs();
      event_save_items_deinit();
      relaunch();
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved: told at the next load");
      event_save_items_deinit();
   }
}

/* As above, the final write not saving the image set aside: the
 * recovery file stays, told once, and the next load names it. Pass 0:
 * the unload changes the image; 1: the final write fails; 2: the
 * process ends during the unload; 3: no image to write, told as the
 * items close. */
static void test_close_aside_unsaved(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char file[12], torn[12];
      struct retro_save_item items[1];
      int64_t mtime = 0;

      start();
      use_can_snapshot = true;
      fill_bytes(file, sizeof(file), 0x40);
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      ran(60.0);
      snapshot_ready = false;
      wram[1]        = 0x77;
      memcpy(torn, image(), sizeof(torn));
      notice_num     = 0;
      /* Dated past the final write, as when a clock second passes */
      CHECK(     path_get_mtime(srm_path, &mtime)
            && path_set_mtime(srm_path, mtime + 5) && save_files()
            && path_set_mtime(srm_path, mtime - 5),
            "close_aside_unsaved: the close's save");
      CHECK(holding("cfg/recovery", torn, 12) == 1,
            "close_aside_unsaved: not set aside before the unload");
      if (pass < 2)
      {
         event_save_items_unloading(true, false);
         snapshot_ready = true;
         if (pass)
            fail_writes_of("\x40\x77");
         else
            wram[2] = 0x78;
         event_save_items_final(true, false, false);
         unhook_vfs();
         CHECK(holds(srm_path, pass ? file : image(), 12),
               "close_aside_unsaved: not the final write's");
         CHECK(     holding("cfg/recovery", torn, 12) == 1
               && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
               "close_aside_unsaved: the image set aside lost or not told "
               "once");
      }
      if (pass == 3)
      {
         event_save_items_unloading(true, false);
         snapshot_ready   = true;
         fail_malloc_size = sizeof(torn);
         event_save_items_final(true, false, false);
         fail_malloc_size = 0;
         event_save_items_deinit();
         CHECK(     holds(srm_path, file, 12)
               && holding("cfg/recovery", torn, 12) == 1
               && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
               "close_aside_unsaved: not told as the items close");
      }
      event_save_items_deinit();
      relaunch();
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(     holding("cfg/recovery", torn, 12) == 1
            && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
            "close_aside_unsaved: not told at the next load");
      event_save_items_deinit();
   }
}

#ifdef HAVE_THREADS
/* test_close_aside_saved() with a worker. Pass 0: it copied while true;
 * 1: a blob's stopped (netplay) with a settled copy not written; 2: it
 * took nothing while true. */
static void test_close_aside_saved_worker(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char file[12], torn[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      use_can_snapshot = true;
      if (pass == 1)
      {
         fake_clock                  = true;
         fake_now                    = 1000000000;
         video_st.av_info.timing.fps = 60.0;
         items[0] = blob_item("flash", flash_path);
         put(flash_path, "abcdef", 6);
      }
      else
      {
         fill_bytes(file, sizeof(file), 0x40);
         put(srm_path, file, sizeof(file));
         items[0] = buffer_item("srm", srm_path);
      }
      items[0].flags |= RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      if (pass == 1)
      {
         if (     !autosave_init(false, 1)
               || !(h = save_item_files.files[0].autosave))
         {
            CHECK(0, "close_aside_saved_worker: no worker");
            fake_clock = false;
            return;
         }
         wait_requested(h);
         blob_state[0] = 'X';
         runloop_st.core_frames += 30;
         capture(h);
         autosave_deinit();
         CHECK(save_item_files.files[0].stopped != NULL,
               "close_aside_saved_worker: no stopped copy");
         core_frames(3, 60.0);
         snapshot_ready = false;
         blob_state[0]  = 'Y';
      }
      else
      {
         if (!(h = start_autosave(false)))
            return;
         if (!pass)
            core_frames(2, 60.0);
         snapshot_ready = false;
         wram[1]        = 0x77;
         memcpy(torn, image(), sizeof(torn));
         core_frames(2, 60.0);
         autosave_deinit();
      }
      notice_num = 0;
      save_files();
      CHECK(     (pass == 1 ? holding("cfg/recovery", "Ybcdef", 6)
                            : holding("cfg/recovery", torn, 12)) == 1
            && !notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved_worker: not set aside before the unload, or "
            "told");
      event_save_items_unloading(true, false);
      snapshot_ready = true;
      if (pass != 1)
      {
         remove_watch = torn;
         remove_syncs = syncs();
         rename_vfs();
      }
      event_save_items_final(true, false, false);
      CHECK(     pass == 1 ? holds(flash_path, "Ybcdef", 6)
                           : holds(srm_path, torn, 12),
            "close_aside_saved_worker: not saved");
      CHECK(pass == 1 || (removed == 1 && !removed_early),
            "close_aside_saved_worker: removed before the synced save");
      CHECK(!recovered() && !notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved_worker: kept aside or told at the close");
      unhook_vfs();
      fake_clock = false;
      event_save_items_deinit();
      relaunch();
      register_items(items, 1);
      event_load_save_files(false);
      CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
            "close_aside_saved_worker: told at the next load");
      event_save_items_deinit();
   }
}
#endif

/* An unsynced save of the files, as a network or web request makes */
static bool save_files_now(void)
{
   return event_save_files(true, false, false, true, NULL, NULL);
}

/* A file with nonblank bytes, loaded into a buffer item and blanked:
 * its next write owes the blanked copy. */
static void blanked_item(const char *path, unsigned char *file, size_t len)
{
   struct retro_save_item items[1];
   fill_bytes(file, len, 0x60);
   put(path, file, len);
   items[0] = buffer_item("srm", path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "blanked item: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
}

#ifdef HAVE_THREADS
static retro_atomic_int_t save_returned  = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t save_timed_out = RETRO_ATOMIC_INT_INITIALIZER(0);

/* Lets a held copy go when the save has not returned in 5 s: the main
 * thread was making it. */
static void copy_watchdog(void *data)
{
   unsigned i;
   (void)data;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&save_returned))
         return;
      retro_sleep(1);
   }
   retro_atomic_store_release_int(&save_timed_out, 1);
   retro_atomic_store_release_int(&copy_rename_mode, 0);
}

/* save_files_now() with a copy held: false in @main when the main
 * thread made a copy itself. */
static bool save_files_copy_held(bool *main)
{
   bool ok;
   sthread_t *t;
   retro_atomic_store_release_int(&save_returned, 0);
   retro_atomic_store_release_int(&save_timed_out, 0);
   t  = sthread_create(copy_watchdog, NULL);
   ok = save_files_now();
   retro_atomic_store_release_int(&save_returned, 1);
   sthread_join(t);
   *main = retro_atomic_load_acquire_int(&save_timed_out) != 0;
   return ok;
}

/* Until every copy job has written its last, then the next frame's
 * fill, which frees them with autosave off */
static void jobs_done(void)
{
   unsigned i;
   for (i = 0; i < autosave_state.num_retired; i++)
      if (autosave_state.retired[i]->job)
      {
         sthread_join(autosave_state.retired[i]->thread);
         autosave_state.retired[i]->thread = NULL;
      }
   event_save_items_fill(false);
}

static bool one_job(void)
{
   return   autosave_state.num_retired == 1
         && autosave_state.retired[0]->job;
}

static void release_copy(void *data)
{
   (void)data;
   retro_sleep(100);
   copy_rename(false);
}
#endif

/* A copy an item's file owes is made off the main thread, by a copy
 * job that writes the image after it; the main thread copies nothing.
 * Without threads the save makes it itself. */
static void test_copy_off_main(void)
{
   unsigned char file[12];
   char newest[PATH_MAX_LENGTH];
#ifdef HAVE_THREADS
   bool main = false;
#endif

   start();
   blanked_item(srm_path, file, sizeof(file));
#ifdef HAVE_THREADS
   copy_rename(true);
   CHECK(save_files_copy_held(&main), "copy_off_main: the save failed");
   CHECK(!main, "copy_off_main: the main thread made the copy");
   CHECK(one_job(), "copy_off_main: no copy job");
   wait_copy_held();
   CHECK(     holds(srm_path, file, sizeof(file))
         && !copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0),
         "copy_off_main: written before its copy");
   copy_rename(false);
   jobs_done();
   CHECK(!autosave_state.num_retired, "copy_off_main: the job not freed");
#else
   CHECK(save_files_now(), "copy_off_main: the save failed");
#endif
   CHECK(holds(srm_path, image(), 12), "copy_off_main: not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, newest, sizeof(newest))
               == 1
         && holds(newest, file, sizeof(file)) && !recovered(),
         "copy_off_main: written over without its copy");
}

/* A copy job's image taken while the game saves leaves its file torn,
 * as its item's write does: the finished file is backed up once, the
 * torn one after it not as a finished one. */
static void test_copy_job_torn(void)
{
   unsigned char file[12];
   char newest[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   use_can_snapshot = true;
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "copy_job_torn: not loaded");
   /* As a state load leaves it; its copy is the mid-save one too */
   save_file_owe(save_file_at(srm_path), SAVE_BACKUP_BEFORE_STATE_LOAD);
   snapshot_ready = false;
   wram[0]        = 0x42;
#ifdef HAVE_THREADS
   CHECK(save_files_now() && one_job(), "copy_job_torn: no copy job");
   jobs_done();
#else
   CHECK(save_files_now(), "copy_job_torn: the save failed");
#endif
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_REASON_LAST, newest, sizeof(newest))
            == 1
         && holds(newest, file, sizeof(file)),
         "copy_job_torn: the finished file not backed up once first");
   wram[0] = 0x43;
   CHECK(save_files_now(), "copy_job_torn: the second save failed");
   CHECK(     holds(srm_path, image(), 12)
         && !copies(BACKUPS, SAVE_BACKUP_MID_SAVE, NULL, 0),
         "copy_job_torn: the torn file backed up as a finished one");
}

#ifdef HAVE_THREADS
/* A save while the job makes its copy hands it the newer image, which
 * takes the older one's place: the job writes only the newest, after
 * the copy; nothing is recovered or shown. */
static void test_copy_job_handoff(void)
{
   unsigned char file[12];
   bool main = false;
   unsigned n;

   start();
   blanked_item(srm_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main, "job_handoff: no job");
   wait_copy_held();
   n       = notice_num;
   wram[0] = 0x31;
   CHECK(save_files_now(), "job_handoff: the second save");
   CHECK(one_job(), "job_handoff: a second writer");
   wram[0] = 0x32;
   CHECK(save_files_now(), "job_handoff: the third save");
   CHECK(     holds(srm_path, file, sizeof(file)) && !recovered()
         && notice_num == n, "job_handoff: written before its copy");
   copy_rename(false);
   jobs_done();
   CHECK(holds(srm_path, image(), 12), "job_handoff: newest not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && !recovered() && notice_num == n && !errors(),
         "job_handoff: copied twice, recovered or shown");
}

/* A job that has ended leaves nothing owed: the next save writes on the
 * main thread. One whose copy fails (pass 1) keeps the file, recovers
 * the image, names it, and the next save owes the copy again: it
 * fails while the file holds an image. */
static void test_copy_job_done(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12];
      const char *path = pass ? blk_srm : srm_path;
      start();
      if (pass)
      {
         path_mkdir(BLK);
         block_copies(true);
      }
      blanked_item(path, file, sizeof(file));
      CHECK(save_files_now() && one_job(), "job_done: no job");
      jobs_done();
      if (!pass)
      {
         wram[0] = 0x41;
         CHECK(     save_files_now() && !autosave_state.num_retired
               && holds(path, image(), 12), "job_done: not written");
         continue;
      }
      CHECK(     holds(path, file, sizeof(file)) && recovered() == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "job_done: failed copy not recovered or named");
      block_copies(false);
      CHECK(!save_files_now() && one_job(), "job_done: not owed again");
      jobs_done();
      CHECK(     holds(path, image(), 12)
            && copies(BLK "/backups", SAVE_BACKUP_BLANKED, NULL, 0) == 1,
            "job_done: copy not made later");
   }
}

/* A job whose copy fails holds its image in the file's one held file,
 * named once: the next failing job's image replaces it, with no second
 * file or notice. In pass 1 a synced save comes once that job has
 * closed, before a check frees it: the job's image is held first, so
 * the newer one replaces it. Pass 2: a save handing its image to that
 * job fails, the file holding one already. */
static void test_copy_job_held(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char file[12];
      start();
      path_mkdir(BLK);
      block_copies(true);
      blanked_item(blk_srm, file, sizeof(file));
      CHECK(save_files_now() && one_job(), "job_held: no job");
      jobs_done();
      CHECK(     holds(blk_srm, file, sizeof(file)) && recovered() == 1
            && holding("cfg/recovery", image(), 12) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "job_held: not held, or not named");
      wram[0] = 0x51;
      if (pass == 2)
      {
         held_start_fn = NULL;
         retro_atomic_store_release_int(&thread_start_hold, 1);
      }
      save_files_now();
      if (pass == 1)
      {
         sthread_join(autosave_state.retired[0]->thread);
         autosave_state.retired[0]->thread = NULL;
         wram[0] = 0x52;
         save_files();
      }
      /* Handed to its job, which has not started */
      if (pass == 2)
      {
         wram[0] = 0x53;
         CHECK(!save_files_now() && one_job(),
               "job_held: a handed image's save not failed");
         retro_atomic_store_release_int(&thread_start_hold, 0);
      }
      jobs_done();
      CHECK(     holds(blk_srm, file, sizeof(file)) && recovered() == 1
            && holding("cfg/recovery", image(), 12) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && !notices(MSG_SAVE_BACKUP_FAILED),
            "job_held: not replaced, or named again");
      block_copies(false);
      CHECK(!save_files_now() && one_job(), "job_held: no job once copied");
      jobs_done();
      CHECK(     holds(blk_srm, image(), 12)
            && copies(BLK "/backups", SAVE_BACKUP_BLANKED, NULL, 0) == 1,
            "job_held: not written once copied");
   }
}

/* A save whose image goes to a copy job fails while the file's last
 * copy failed, the first save once copies work too; once a copy is
 * made it succeeds, the held file still there: the job started (pass
 * 0) or handed the image before it starts (pass 1). */
static void test_copy_made_after_held(void)
{
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12];
      start();
      path_mkdir(BLK);
      block_copies(true);
      blanked_item(blk_srm, file, sizeof(file));
      CHECK(save_files_now() && one_job(), "made_after_held: no job");
      jobs_done();
      wram[0] = 0x51;
      CHECK(!save_files_now() && one_job(),
            "made_after_held: a save after a failed copy not failed");
      jobs_done();
      CHECK(     holds(blk_srm, file, sizeof(file)) && recovered() == 1
            && holding("cfg/recovery", image(), 12) == 1,
            "made_after_held: not held");
      block_copies(false);
      wram[0] = 0x52;
      CHECK(!save_files_now() && one_job(),
            "made_after_held: the first save once copies work not failed");
      jobs_done();
      CHECK(     holds(blk_srm, image(), 12)
            && copies(BLK "/backups", SAVE_BACKUP_BLANKED, NULL, 0) == 1,
            "made_after_held: not copied, then written");
      event_flush_save_files(true, 0, bsl);
      wram[0] = 0x53;
      if (pass)
      {
         held_start_fn = NULL;
         retro_atomic_store_release_int(&thread_start_hold, 1);
      }
      CHECK(save_files_now() && one_job(),
            "made_after_held: a save once copied failed");
      if (pass)
      {
         wram[0] = 0x54;
         CHECK(save_files_now() && one_job(),
               "made_after_held: a handed save once copied failed");
         retro_atomic_store_release_int(&thread_start_hold, 0);
      }
      jobs_done();
      CHECK(     holds(blk_srm, image(), 12)
            && copies(BLK "/backups", SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0)
               == 1,
            "made_after_held: the state load's copy not made, then written");
   }
}

/* A save whose cut end goes to the worker making the file's cut copy
 * fails while the file's last copy failed. */
static void test_cut_hand_failing(void)
{
   unsigned char file[16];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x20);
   put(sav_path, file, sizeof(file));
   items[0]       = buffer_item("a", sav_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   event_load_save_files(false);
   if (!(h = start_autosave(false)))
      return;
   copies_fail(true);
   iram[0] = 0x76;
   autosave_lock();
   autosave_unlock();
   wait_worker_done(h);
   autosave_check();
   wait_worker_done(h);
   copies_fail(false);
   copy_rename(true);
   iram[0] = 0x77;
   autosave_lock();
   autosave_unlock();
   wait_copy_held();
   items[0].num_segments = 1;
   register_items(items, 1);
   iram[0] = 0x78;
   CHECK(!save_files_now(),
         "cut_hand_failing: a save handed to the worker's cut copy after "
         "a failed copy not failed");
   copy_rename(false);
   wait_worker_done(h);
   CHECK(holds(sav_path, image(), 8), "cut_hand_failing: not written");
   autosave_deinit();
}

/* A save handed to an item's live worker (pass 0) or to its retired
 * writer (pass 1) fails while the file's last copy failed; once a
 * copy is made, saves succeed again. */
static void test_copy_failed_hands_writer(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      fill_bytes(file, sizeof(file), 0xb0);
      put(srm_path, file, sizeof(file));
      items[0] = buffer_item("srm", srm_path);
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      memset(wram, 0, sizeof(wram));
      memset(iram, 0, sizeof(iram));
      copies_fail(true);
      CHECK(save_unsynced(), "hands_writer: the first failure failed");
      wait_worker_done(h);
      autosave_check();
      wait_worker_done(h);
      CHECK(     holds(srm_path, file, sizeof(file)) && recovered() == 1
            && holding("cfg/recovery", image(), 12) == 1,
            "hands_writer: not held");
      if (!pass)
      {
         wram[0] = 1;
         CHECK(!save_unsynced(),
               "hands_writer: a save handed to its worker after a failed "
               "copy not failed");
         wait_worker_done(h);
         autosave_check();
         wait_worker_done(h);
         /* Synced, in place: its worker writes it */
         in_place_srm = true;
         wram[0] = 4;
         CHECK(!save_files(),
               "hands_writer: a synced save its worker writes after a "
               "failed copy not failed");
         wait_worker_done(h);
         autosave_check();
         wait_worker_done(h);
         in_place_srm = false;
         copies_fail(false);
         wram[0] = 2;
         CHECK(!save_unsynced(),
               "hands_writer: the first save once copies work not failed");
         wait_worker_done(h);
         autosave_check();
         CHECK(holds(srm_path, image(), 12),
               "hands_writer: not written once copied");
         wram[0] = 3;
         CHECK(save_unsynced(), "hands_writer: a save once copied failed");
         wait_worker_done(h);
         CHECK(holds(srm_path, image(), 12),
               "hands_writer: not written after");
         autosave_deinit();
         continue;
      }
      /* Its worker held in the blanked copy, then retired */
      copies_fail(false);
      copy_rename(true);
      wram[0] = 1;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      register_items(NULL, 0);
      register_items(items, 1);
      event_save_items_fill(false);
      wram[0] = 2;
      CHECK(!save_files_now() && autosave_state.num_retired == 1,
            "hands_writer: a save handed to its retired writer after a "
            "failed copy not failed");
      copy_rename(false);
      retired_gone();
      CHECK(     holds(srm_path, image(), 12)
            && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1,
            "hands_writer: the retired writer's image not written");
      wram[0] = 3;
      CHECK(save_files_now(), "hands_writer: a save once copied failed");
      autosave_deinit();
   }
}

/* Two jobs of one save whose copies fail, freed at one check: a held
 * file each, one notice for both. */
static void test_copy_jobs_held_one_notice(void)
{
   unsigned char file[12], cfile[6];
   struct retro_save_item items[2];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(cfile, sizeof(cfile), 0x60);
   put(blk_srm, file, sizeof(file));
   put(blk_flash, cfile, sizeof(cfile));
   items[0] = buffer_item("srm", blk_srm);
   items[1] = card_item("card", blk_flash);
   register_items(items, 2);
   CHECK(!event_load_save_files(true), "jobs_one_notice: loaded");
   block_copies(true);
   wram[0] = 1;
   card[0] = 1;
   CHECK(     save_files_now() && autosave_state.num_retired == 2,
         "jobs_one_notice: no jobs");
   jobs_done();
   CHECK(     holds(blk_srm, file, sizeof(file))
         && holds(blk_flash, cfile, sizeof(cfile)) && recovered() == 2
         && holding("cfg/recovery", image(), 12) == 1
         && holding("cfg/recovery", card, sizeof(card)) == 1
         && notices(MSG_SAVES_WRITE_RECOVERED) == 1
         && !notices(MSG_SAVE_WRITE_RECOVERED),
         "jobs_one_notice: not held, or not one notice");
   block_copies(false);
}


/* The close joins a job still making its copy before it writes: its
 * image lands, after the copy, with no notice. */
static void test_close_joins_copy(void)
{
   unsigned char file[12];
   bool main = false;
   sthread_t *t;
   unsigned n;

   start();
   blanked_item(srm_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(), "close_joins: no job");
   wait_copy_held();
   n = notice_num;
   t = sthread_create(release_copy, NULL);
   autosave_deinit();
   sthread_join(t);
   CHECK(!autosave_state.num_retired, "close_joins: the job not joined");
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && !recovered() && notice_num == n,
         "close_joins: image lost, uncopied or shown");
}

/* No room for a job on the retired list: the main thread makes the
 * copy and writes. */
static void test_copy_job_start_fails(void)
{
   unsigned char file[12];

   start();
   blanked_item(srm_path, file, sizeof(file));
   fail_save_reallocs = true;
   CHECK(save_files_now(), "job_start_fails: the save failed");
   fail_save_reallocs = false;
   CHECK(!autosave_state.num_retired, "job_start_fails: a job");
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && !recovered(), "job_start_fails: not copied and written");
}

/* An item's worker makes the copy its file owes: the save hands it the
 * image, which it writes after the copy. */
static void test_worker_woken_for_copy(void)
{
   unsigned char file[12];
   bool main = false;
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false), "worker_copy: not loaded");
   if (!(h = start_autosave(false)))
      return;
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main, "worker_copy: the save");
   CHECK(!autosave_state.num_retired, "worker_copy: a job beside the worker");
   wait_copy_held();
   CHECK(holds(srm_path, file, sizeof(file)), "worker_copy: written first");
   copy_rename(false);
   CHECK(serve_until_requested(h) && holds(srm_path, image(), 12),
         "worker_copy: not written");
   autosave_deinit();
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1 && !recovered(),
         "worker_copy: written over without its copy");
}

/* An old type's last image a type change left is copied by a job,
 * from the image, not the file; the new type's image, handed to the
 * job in the same save, is written after it. A copy that fails
 * (pass 1) recovers the old image, and the new one, whose file still
 * owes the copy; each is named once, and the next save copies the
 * file and writes. */
static void test_type_change_copy_job(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12];
      unsigned char old[12];
      bool main = false;
      struct retro_save_item items[1];
      const char *path = pass ? blk_srm : srm_path;
      const char *dir  = pass ? BLK "/backups" : BACKUPS;

      start();
      if (pass)
         path_mkdir(BLK);
      fill_bytes(file, sizeof(file), 0x70);
      put(path, file, sizeof(file));
      items[0] = card_item("a", path);
      register_items(items, 1);
      event_load_save_files(false);
      card[0] ^= 0xff;
      memcpy(old, file, sizeof(old));
      old[0]   = card[0];
      items[0] = buffer_item("b", path);
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] ^= 0xff;
      if (pass)
         block_copies(true);
      /* The job waits to start: the new type's image finds the old
       * one's waiting. */
      held_start_fn = NULL;
      retro_atomic_store_release_int(&thread_start_hold, 1);
      CHECK(save_files_now() && one_job(),
            "copy_job: no job for the old type");
      retro_atomic_store_release_int(&thread_start_hold, 0);
      jobs_done();
      if (pass)
      {
         CHECK(holds(path, file, sizeof(file)), "copy_job: written first");
         CHECK(     !copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
               && holding("cfg/recovery", old, sizeof(old)) == 1
               && holding("cfg/recovery", image(), 12) == 1
               && recovered() == 2
               && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
               "copy_job: failed copy's images not recovered or named");
         block_copies(false);
         CHECK(!save_files_copy_held(&main) && !main, "copy_job: the save");
         jobs_done();
         CHECK(holds(path, image(), 12), "copy_job: new type not written");
         CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holding(dir, file, sizeof(file)) == 1,
               "copy_job: the file not copied once owed again");
         continue;
      }
      CHECK(holds(path, image(), 12), "copy_job: new type not written");
      CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(dir, old, sizeof(old)) == 1
            && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !recovered(),
            "copy_job: old type not copied from its image, or not named");
      wram[0] ^= 0x0f;
      CHECK(     save_files_now() && !autosave_state.num_retired
            && holds(path, image(), 12), "copy_job: next save not written");
      CHECK(copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1,
            "copy_job: copied twice");
   }
}

/* A copy job still making its copy when autosave starts: its item has
 * no worker beside it. Once the job has ended, the next frame's fill
 * frees it and starts the worker, which writes the item's next
 * change. */
static void test_copy_job_then_worker(void)
{
   unsigned char file[12];
   autosave_t *h;

   start();
   blanked_item(srm_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_now() && one_job(), "job_then_worker: no job");
   wait_copy_held();
   CHECK(     autosave_init(false, 1) && save_item_files.files
         && !save_item_files.files[0].autosave,
         "job_then_worker: a worker beside the job");
   copy_rename(false);
   sthread_join(autosave_state.retired[0]->thread);
   autosave_state.retired[0]->thread = NULL;
   event_save_items_fill(false);
   h = save_item_files.files[0].autosave;
   CHECK(!autosave_state.num_retired && h,
         "job_then_worker: no worker once the job ended");
   if (!h)
   {
      autosave_deinit();
      return;
   }
   wait_requested(h);
   h->interval = 0;
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1,
         "job_then_worker: the job's image not written after its copy");
   wram[0] = 0x31;
   capture(h);
   runloop_st.core_frames += AUTOSAVE_SETTLE_FRAMES;
   capture(h);
   capture(h);
   CHECK(holds(srm_path, image(), 12),
         "job_then_worker: the next change not written");
   autosave_deinit();
}

/* An item's live worker given an unsynced save's image whose copy
 * fails holds it in the file's held file, as a copy job does: the
 * first (pass 0, a blanked save's first), or replacing what the main
 * thread held there (pass 1); later failures replace it, named once.
 * Pass 2: two items' workers fail in one save, one notice. */
static void test_worker_held(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char file[12], other[20], cfile[6];
      struct retro_save_item items[2];
      autosave_t *h;
      autosave_t *h2 = NULL;
      unsigned n     = pass == 2 ? 2 : 1;
      unsigned k;

      start();
      path_mkdir(BLK);
      fill_bytes(file, sizeof(file), 0xb0);
      fill_bytes(other, sizeof(other), 0xd0);
      fill_bytes(cfile, sizeof(cfile), 0x60);
      put(blk_srm, file, sizeof(file));
      put(blk_flash, cfile, sizeof(cfile));
      items[0] = buffer_item("srm", blk_srm);
      items[1] = card_item("card", blk_flash);
      register_items(items, n);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      if (n == 2)
      {
         if (!(h2 = save_item_files.files[1].autosave))
         {
            CHECK(0, "worker_held: no second worker");
            autosave_deinit();
            return;
         }
         wait_requested(h2);
         h2->interval = 0;
      }
      if (pass == 1)
         put(blk_srm, other, sizeof(other));
      else
      {
         memset(wram, 0, sizeof(wram));
         memset(iram, 0, sizeof(iram));
         memset(card, 0, sizeof(card));
      }
      block_copies(true);
      for (k = 1; k < 4; k++)
      {
         wram[0] = (unsigned char)(k - 1);
         card[0] = (unsigned char)(k - 1);
         save_unsynced();
         wait_worker_done(h);
         if (h2)
            wait_worker_done(h2);
         autosave_check();
         wait_worker_done(h);
         if (h2)
            wait_worker_done(h2);
         CHECK(     recovered() == n
               && holding("cfg/recovery", image(), 12) == 1
               && (n == 1 || holding("cfg/recovery", card, sizeof(card))
                  == 1)
               && notices(n == 2 ? MSG_SAVES_WRITE_RECOVERED
                  : MSG_SAVE_WRITE_RECOVERED) == 1
               && (n == 1 || !notices(MSG_SAVE_WRITE_RECOVERED))
               && !notices(MSG_SAVE_BACKUP_FAILED),
               k == 1
               ? "worker_held: not held, or not named"
               : "worker_held: piled up, or named again");
      }
      block_copies(false);
      wram[0] = 9;
      save_unsynced();
      wait_worker_done(h);
      CHECK(holds(blk_srm, image(), 12),
            "worker_held: not written once copied");
      autosave_deinit();
   }
}

static autosave_t *closing_job;
/* 1 while closing_job is held before it closes, 2 to let it go */
static retro_atomic_int_t close_held = RETRO_ATOMIC_INT_INITIALIZER(0);

/* cas_before: holds closing_job at its swap to closed only */
static void hold_job_close(void)
{
   if (retro_atomic_load_acquire_int(&closing_job->final_state))
   {
      retro_atomic_store_release_int(&cas_before_armed, 1);
      return;
   }
   retro_atomic_store_release_int(&close_held, 1);
   while (retro_atomic_load_acquire_int(&close_held) == 1)
      retro_sleep(1);
}

/* A state load with autosave off, its file owing a copy: the flush's
 * copy job takes the image the put-back puts back, which reads it in
 * place, no copy made. Let go while the job copies (pass 0); a save
 * after the job wrote it, before it closed, hands a newer image (1);
 * the job freed first (2); the load failed (3). */
static void test_state_load_job_borrow(void)
{
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char file[12], pre[12], second[12];
      sthread_t *t;
      bool main;

      start();
      blanked_item(srm_path, file, sizeof(file));
      memcpy(pre, image(), sizeof(pre));
      copy_rename(true);
      retro_atomic_store_release_int(&save_returned, 0);
      retro_atomic_store_release_int(&save_timed_out, 0);
      t = sthread_create(copy_watchdog, NULL);
      event_save_items_back_begin(true);
      event_flush_save_items(true, false, bsl);
      retro_atomic_store_release_int(&save_returned, 1);
      sthread_join(t);
      main = retro_atomic_load_acquire_int(&save_timed_out) != 0;
      event_save_items_back_take();
      CHECK(!main && one_job(), "job_borrow: no job, or copied on main");
      wait_copy_held();
      /* retro_unserialize() */
      wram[0] = 0x71;
      if (pass == 1 && one_job())
      {
         closing_job = autosave_state.retired[0];
         retro_atomic_store_release_int(&close_held, 0);
         cas_watch  = &closing_job->final_state;
         cas_before = hold_job_close;
         retro_atomic_store_release_int(&cas_before_armed, 1);
         copy_rename(false);
         while (retro_atomic_load_acquire_int(&close_held) != 1)
            retro_sleep(1);
         wram[0] = 0x72;
         memcpy(second, image(), sizeof(second));
         CHECK(save_files_now(), "job_borrow: the newer save refused");
         retro_atomic_store_release_int(&close_held, 2);
         wram[0] = 0x71;
      }
      else if (pass == 2)
      {
         copy_rename(false);
         jobs_done();
         CHECK(!autosave_state.num_retired, "job_borrow: the job not freed");
      }
      event_save_items_back_put(pass != 3);
      CHECK(     pass == 3 ? wram[0] == 0x71
               : !memcmp(image(), pre, sizeof(pre)),
            "job_borrow: not the flush's image put back");
      copy_rename(false);
      jobs_done();
      retro_atomic_store_release_int(&cas_before_armed, 0);
      cas_watch = NULL;
      CHECK(     !autosave_state.num_retired
            && holds(srm_path, pass == 1 ? second : pre, 12)
            && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1 && !recovered(),
            "job_borrow: not written after its copy");
   }
}

/* No memory for a save handed to a state load's copy job, not yet
 * run, whose image the put-back holds: the put-back keeps that image,
 * the job writes none, and the next save writes the memory. */
static void test_job_borrow_no_memory(void)
{
   unsigned char file[12];
   autosave_t *h;

   start();
   blanked_item(srm_path, file, sizeof(file));
   held_start_fn = NULL;
   retro_atomic_store_release_int(&thread_start_hold, 1);
   event_save_items_back_begin(true);
   event_flush_save_items(true, false, 0);
   event_save_items_back_take();
   if (!one_job())
   {
      CHECK(0, "job_borrow_no_memory: no job");
      retro_atomic_store_release_int(&thread_start_hold, 0);
      event_save_items_back_put(true);
      jobs_done();
      return;
   }
   h       = autosave_state.retired[0];
   wram[0] = 0x71;
   fail_realloc_size = 12;
   save_files_now();
   fail_realloc_size = 0;
   CHECK(!h->final, "job_borrow_no_memory: the image not let go");
   CHECK(!(retro_atomic_load_acquire_int(&h->final_state)
            & AUTOSAVE_FLUSH_FULL),
         "job_borrow_no_memory: the job left to write an image it let go");
   /* Else the job writes from NULL: fail here, not in the job */
   if (!h->final)
      retro_atomic_fetch_and_int(&h->final_state, ~AUTOSAVE_FLUSH_FULL);
   event_save_items_back_put(true);
   retro_atomic_store_release_int(&thread_start_hold, 0);
   jobs_done();
   CHECK(!autosave_state.num_retired && holds(srm_path, file, 12),
         "job_borrow_no_memory: the job wrote");
   CHECK(save_files_now(), "job_borrow_no_memory: the next save refused");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1 && !recovered(),
         "job_borrow_no_memory: the memory not written after its copy");
}

/* A type change's old image, the new type gone: its copy job borrows
 * it, and it stays listed, no wait for a save, until the job ends:
 * then it goes once copied (pass 0) or recovered (2). Copied and
 * recovered nowhere (1), it waits in memory, the first save saying
 * saved and later ones only in memory until a copy is made. Pass 3:
 * the set ends while the job copies, which keeps the image. */
static void test_type_change_job_borrow(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char file[12];
      unsigned char want[12];
      struct retro_save_item items[1];
      const char *path = pass % 3 ? blk_srm : srm_path;
      const char *dir  = pass % 3 ? BLK "/backups" : BACKUPS;
      autosave_t *h;

      start();
      path_mkdir(BLK);
      memcpy(file, image(), sizeof(file));
      put(path, file, sizeof(file));
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0] = blob_item("b", path);
      register_items(items, 1);
      event_save_items_fill(false);
      blob_len = 0;
      register_items(NULL, 0);
      if (pass % 3)
         block_copies(true);
      if (pass == 1)
         save_backups_set_roots(NULL, NULL, NULL, NULL, NULL, NULL,
               "as_core");
      if (pass % 3 == 0)
         copy_rename(true);
      CHECK(     save_files_now() && !event_save_files_in_memory()
            && one_job(), "type_job_borrow: no job, or not saved");
      h = one_job() ? autosave_state.retired[0] : NULL;
      CHECK(     save_item_files.num_orphans == 1 && h
            && h->copy == save_item_files.orphans[0].data,
            "type_job_borrow: the image not borrowed from its orphan");
      if (pass == 3)
      {
         wait_copy_held();
         event_save_items_deinit();
         copy_rename(false);
         jobs_done();
         CHECK(     !autosave_state.num_retired
               && copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holding(dir, want, 12) == 1,
               "type_job_borrow: the job's copy at the end");
         continue;
      }
      if (!pass)
      {
         wait_copy_held();
         CHECK(     save_files_now() && !event_save_files_in_memory()
               && save_item_files.num_orphans == 1,
               "type_job_borrow: its own copy counted as a wait");
         copy_rename(false);
      }
      jobs_done();
      if (pass == 1)
      {
         CHECK(     save_item_files.num_orphans == 1 && !recovered()
               && notices(MSG_SAVE_WRITE_FAILED),
               "type_job_borrow: not kept in memory");
         CHECK(     !save_files_now() && event_save_files_in_memory()
               && one_job(),
               "type_job_borrow: a later save not only in memory");
         jobs_done();
         save_backups_set_roots(NULL, NULL, NULL, NULL, "cfg", NULL,
               "as_core");
         block_copies(false);
         save_files_now();
         jobs_done();
      }
      CHECK(     !save_item_files.num_orphans
            && holds(path, file, sizeof(file))
            && copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
               == (pass == 2 ? 0u : 1u)
            && (pass == 2 ? recovered() : holding(dir, want, 12)) == 1,
            "type_job_borrow: kept once copied or recovered");
      if (pass == 1)
         CHECK(save_files_now() && !event_save_files_in_memory(),
               "type_job_borrow: only in memory once copied");
   }
}

/* A synced save handed to a copy job is set aside on return, and the
 * aside goes once the job has written it (pass 0); it stays when the
 * job's write fails (1). Two saves (2): the newer aside replaces the
 * older. Pass 3: handed to a retired item writer. */
static void test_handed_aside(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char file[12];
      char rec[PATH_MAX_LENGTH];
      struct retro_save_item items[1];
      struct save_item_file *r;

      start();
      if (pass < 3)
      {
         bool main = false;
         blanked_item(srm_path, file, sizeof(file));
         copy_rename(true);
         CHECK(save_files_copy_held(&main) && !main && one_job(),
               "handed_aside: no job");
         wait_copy_held();
      }
      else
      {
         items[0] = buffer_item("srm", srm_path);
         register_items(items, 1);
         event_load_save_files(false);
         if (!start_autosave(false))
            return;
         worker_rename(srm_path, 2);
         wram[0] = 1;
         autosave_lock();
         autosave_unlock();
         wait_rename_held();
         wram[0] = 2;
         register_items(NULL, 0);
         register_items(items, 1);
         event_save_items_fill(false);
      }
      wram[0] = 0x31;
      CHECK(save_files(), "handed_aside: the synced save failed");
      r = &save_item_files.files[0];
      CHECK(     r->handed_rec && holding("cfg/recovery", image(), 12) == 1,
            "handed_aside: not set aside on return");
      strlcpy(rec, r->handed_rec ? r->handed_rec : "", sizeof(rec));
      if (pass == 2)
      {
         wram[0] = 0x32;
         CHECK(     save_files() && r->handed_rec && !path_is_valid(rec)
               && holding("cfg/recovery", image(), 12) == 1,
               "handed_aside: the older aside kept");
         if (r->handed_rec)
            strlcpy(rec, r->handed_rec, sizeof(rec));
      }
      if (pass == 1)
         fail_writes_of("\x31");
      if (pass < 3)
      {
         copy_rename(false);
         jobs_done();
      }
      else
      {
         retired_release();
         autosave_deinit();
      }
      fail_writes_of(NULL);
      if (pass == 1)
         CHECK(     r->handed_rec && path_is_valid(rec)
               && !holds(srm_path, image(), 12),
               "handed_aside: removed though the write failed");
      else
         CHECK(     *rec && !r->handed_rec && !path_is_valid(rec)
               && holds(srm_path, image(), 12),
               "handed_aside: kept once written");
   }
}

/* A state load's flush taken by a copy job whose copy fails: the image
 * the load replaces goes to a recovery file, never the held one, as
 * the main thread's flush does. Pass 1: the put-back borrows it. */
static void test_state_load_job_recovered(void)
{
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12], pre[12];
      struct save_file *f;

      start();
      path_mkdir(BLK);
      block_copies(true);
      blanked_item(blk_srm, file, sizeof(file));
      memcpy(pre, image(), sizeof(pre));
      if (pass)
         event_save_items_back_begin(true);
      event_flush_save_items(true, false, bsl);
      CHECK(one_job(), "job_recovered: no job");
      if (pass)
      {
         event_save_items_back_take();
         wram[0] = 0x71;
         event_save_items_back_put(true);
         CHECK(!memcmp(image(), pre, sizeof(pre)),
               "job_recovered: not put back");
      }
      jobs_done();
      f = save_file_at(blk_srm);
      CHECK(     holds(blk_srm, file, sizeof(file))
            && recovered() == 1
            && holding("cfg/recovery", pre, sizeof(pre)) == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1
            && f && retro_atomic_load_acquire_int(&f->held)
               == SAVE_FILE_HELD_NONE,
            "job_recovered: held, or not recovered");
   }
}

/* Until every copy job has written its last, with no fill: closed,
 * each stays listed */
static void jobs_joined(void)
{
   unsigned i;
   for (i = 0; i < autosave_state.num_retired; i++)
      if (autosave_state.retired[i]->job)
      {
         sthread_join(autosave_state.retired[i]->thread);
         autosave_state.retired[i]->thread = NULL;
      }
}

/* A copy job closed but not yet freed is still its file's one writer:
 * a state load's flush (pass 0) or an unsynced save (1) whose file owes
 * a copy starts no second job beside it, the main thread writing it as
 * at a closed retired writer. */
static void test_copy_job_closed_writer(void)
{
   unsigned pass;
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12], first[12], pre[12];

      start();
      blanked_item(srm_path, file, sizeof(file));
      memcpy(first, image(), sizeof(first));
      event_save_items_back_begin(true);
      event_flush_save_items(true, false, bsl);
      event_save_items_back_take();
      wram[0] = 0x71;
      event_save_items_back_put(true);
      CHECK(one_job(), "closed_writer: no job");
      jobs_joined();
      wram[0] = 0x72;
      memcpy(pre, image(), sizeof(pre));
      if (pass == 0)
      {
         event_save_items_back_begin(true);
         event_flush_save_items(true, false, bsl);
         event_save_items_back_take();
         CHECK(autosave_state.num_retired == 1,
               "closed_writer: a second writer beside the closed job");
         /* retro_unserialize() */
         wram[0] = 0x73;
         event_save_items_back_put(true);
         CHECK(!memcmp(image(), pre, sizeof(pre)),
               "closed_writer: not the flush's image put back");
      }
      else
         CHECK(     save_files_now() && autosave_state.num_retired == 1,
               "closed_writer: a second writer beside the closed job");
      jobs_done();
      CHECK(     !autosave_state.num_retired
            && holds(srm_path, pre, sizeof(pre))
            && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1
            && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1
            && holding(BACKUPS, first, sizeof(first)) == 1
            && !recovered(),
            "closed_writer: not written after its copy");
   }
}

/* A type change's old image of an item that named save RAM, left out:
 * its copy job, freed after an earlier job at one fill (pass 0) or at
 * autosave_deinit() (1), gives save RAM back, and save RAM's first
 * write copies the file first. */
static void test_type_job_gives_back(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12], want[12], cfile[6];
      struct retro_save_item items[3];

      start();
      path_init_savefile_rtc(srm_path);
      memcpy(file, image(), sizeof(file));
      put(srm_path, file, sizeof(file));
      fill_bytes(cfile, sizeof(cfile), 0x50);
      put(card_path, cfile, sizeof(cfile));
      items[0]               = buffer_item("a", srm_path);
      items[0].format        = "core:a";
      items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
      items[1]               = card_item("c", card_path);
      register_items(items, 2);
      event_load_save_files(false);
      /* An earlier job: the card's blanked write */
      memset(card, 0, sizeof(card));
      copy_rename(true);
      save_files_now();
      CHECK(one_job(), "gives_back_job: no card job");
      wait_copy_held();
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].path = NULL;
      items[2]      = blob_item("b", srm_path);
      register_items(items, 3);
      event_save_items_fill(false);
      blob_len = 0;
      register_items(items, 2);
      CHECK(     save_item_files.num_orphans == 1
            && save_item_files.orphans[0].copy_only
            && save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "gives_back_job: no type change's image keeping save RAM");
      save_files_now();
      CHECK(     autosave_state.num_retired == 2
            &&    save_item_files.orphans[0].job
               == autosave_state.retired[1],
            "gives_back_job: no copy job after the card's");
      copy_rename(false);
      jobs_joined();
      if (pass)
         autosave_deinit();
      else
         event_save_items_fill(false);
      CHECK(     !autosave_state.num_retired && !save_item_files.num_orphans
            && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, want, sizeof(want)) == 1
            && !save_items_legacy_retired(RETRO_MEMORY_SAVE_RAM),
            "gives_back_job: not copied, or save RAM not given back");
      memset(legacy_ram, 0x3c, sizeof(legacy_ram));
      save_files();
      CHECK(     holds(srm_path, legacy_ram, sizeof(legacy_ram))
            && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1,
            "gives_back_job: save RAM wrote over the file uncopied");
   }
}

/* A synced save handed to a copy job is set aside; an unsynced write
 * after the job closed, before it is freed, can still be undone: the
 * aside stays at the free, and goes once a synced save writes. */
static void test_handed_aside_unsynced(void)
{
   unsigned char file[12];
   char rec[PATH_MAX_LENGTH];
   bool main = false;
   struct save_item_file *r;

   start();
   blanked_item(srm_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "aside_unsynced: no job");
   wait_copy_held();
   wram[0] = 0x31;
   CHECK(save_files(), "aside_unsynced: the synced save failed");
   r = &save_item_files.files[0];
   CHECK(     r->handed_rec && holding("cfg/recovery", image(), 12) == 1,
         "aside_unsynced: not set aside on return");
   strlcpy(rec, r->handed_rec ? r->handed_rec : "", sizeof(rec));
   copy_rename(false);
   jobs_joined();
   wram[0] = 0x32;
   CHECK(     save_files_now() && holds(srm_path, image(), 12),
         "aside_unsynced: the unsynced save not written");
   event_save_items_fill(false);
   CHECK(     !autosave_state.num_retired && *rec && r->handed_rec
         && path_is_valid(rec),
         "aside_unsynced: removed though a write since can be undone");
   wram[0] = 0x33;
   CHECK(     save_files() && !r->handed_rec && !path_is_valid(rec)
         && holds(srm_path, image(), 12),
         "aside_unsynced: kept once a synced save wrote");
}

/* A type change while a copy job still makes its copy: the save lends
 * the job the old type's last image, which it copies after its own
 * copy, then writes the new type's image the same save handed it.
 * Nothing is recovered; the type change is named once. */
static void test_type_change_while_job_runs(void)
{
   unsigned char file[12];
   unsigned char old[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "job_type_change: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "job_type_change: no job");
   wait_copy_held();
   wram[1] = 0x45;
   memcpy(old, image(), sizeof(old));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(     save_item_files.num_orphans == 1
         && save_item_files.orphans[0].copy_only,
         "job_type_change: no old type's image");
   wram[2] = 9;
   CHECK(save_files_now() && one_job(), "job_type_change: the save");
   CHECK(     save_item_files.num_orphans == 1
         && save_item_files.orphans[0].job == autosave_state.retired[0]
         && autosave_state.retired[0]->copy
            == save_item_files.orphans[0].data,
         "job_type_change: the old image not lent to the job");
   CHECK(holds(srm_path, file, sizeof(file)),
         "job_type_change: written before its copies");
   copy_rename(false);
   jobs_done();
   CHECK(holds(srm_path, image(), 12),
         "job_type_change: new type not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && holding(BACKUPS, old, sizeof(old)) == 1,
         "job_type_change: a copy missing or of the wrong image");
   CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !recovered()
         && !errors(), "job_type_change: recovered, or not named once");
}

/* An item that leaves while a copy job holds its file: its last image
 * waits for the job, and the save after the job ends writes it. */
static void test_orphan_while_job_runs(void)
{
   unsigned char file[12];
   unsigned char last[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   blanked_item(srm_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "orphan_job: no job");
   wait_copy_held();
   wram[0] = 0x51;
   memcpy(last, image(), sizeof(last));
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_item_files.num_orphans == 1, "orphan_job: no orphan");
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && save_item_files.num_orphans == 1 && one_job(),
         "orphan_job: written beside the job");
   CHECK(holds(srm_path, file, sizeof(file)),
         "orphan_job: written before the copy");
   copy_rename(false);
   jobs_done();
   CHECK(save_files_now() && !save_item_files.num_orphans,
         "orphan_job: still waiting");
   CHECK(     holds(srm_path, last, sizeof(last))
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1 && !recovered(),
         "orphan_job: the last image lost, or the copy missing");
}

/* A suspend's save while a departed item's writer is on its last write,
 * which can't take the image: the platform may end the process before
 * another save, so a recovery file has to hold it. */
static void test_refused_hand_suspended(void)
{
   unsigned char last[12];
   unsigned char newer[12];
   struct retro_save_item items[1];

   if (!retire_held(items, last))
      return;
   wram[0] = 2;
   memcpy(newer, image(), sizeof(newer));
   CHECK(     !save_files() && event_save_files_in_memory()
         && !exists(srm_path),
         "refused_suspended: said saved, or written beside its writer");
   CHECK(     holding("cfg/recovery", newer, 12)
            + holding(BACKUPS, newer, 12) == 1,
         "refused_suspended: the suspend's image is in no file");
   /* Suspended again: the same image needs no second file */
   CHECK(     !save_files()
         && holding("cfg/recovery", newer, 12) == 1,
         "refused_suspended: a second suspend made another file");
   retired_release();
   CHECK(holds(srm_path, last, 12),
         "refused_suspended: the last image not written");
   CHECK(holding("cfg/recovery", newer, 12) == 1,
         "refused_suspended: the aside went with an older image's write");
   CHECK(     save_files() && holds(srm_path, newer, 12)
         && !holding("cfg/recovery", newer, 12),
         "refused_suspended: the newer image not written after, or its "
         "aside kept");
   CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
         "refused_suspended: told of a written image");
   autosave_deinit();
}

/* Two type changes, the second while the first's job still waits to
 * copy: the second's old image waits for that job, the job writes the
 * newest image, and the next save's job copies the second's image.
 * Each copy holds its own type's image and is named once. */
static void test_type_changes_each_told(void)
{
   unsigned char file[12];
   unsigned char a_last[12];
   unsigned char b_last[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(srm_path, file, sizeof(file));
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "each_told: not loaded");
   wram[1] = 0x45;
   memcpy(a_last, image(), sizeof(a_last));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 0x46;
   held_start_fn = NULL;
   retro_atomic_store_release_int(&thread_start_hold, 1);
   CHECK(save_files_now() && one_job(), "each_told: no job");
   wram[3] = 0x47;
   memcpy(b_last, image(), sizeof(b_last));
   items[0].id     = "c";
   items[0].format = "core:c";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[4] = 0x48;
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && one_job() && save_item_files.num_orphans == 2,
         "each_told: the second old image not waiting");
   retro_atomic_store_release_int(&thread_start_hold, 0);
   jobs_done();
   CHECK(holds(srm_path, image(), 12), "each_told: newest not written");
   CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
         && holding(BACKUPS, a_last, sizeof(a_last)) == 1,
         "each_told: the first copy not made or named");
   CHECK(save_files_now() && one_job(), "each_told: no job for the second");
   jobs_done();
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
         && holding(BACKUPS, b_last, sizeof(b_last)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 2
         && !save_item_files.num_orphans && !recovered(),
         "each_told: the second copy not made or named once");
}

/* Two more state loads while the first load's copy job still makes its
 * copy, autosave off: each image the busy job cannot take waits in its
 * later slot, the newer in place of the older, and is written right
 * after the job's write. Nothing is recovered or told, no copy is made
 * on the main thread, and each put-back restores its own load's
 * image. The next save backs up the newest load's image first. */
static void test_state_load_job_later(void)
{
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   unsigned char file[12], pre[12], older[12], newest[12];
   unsigned n;
   unsigned told = 0;

   start();
   blanked_item(srm_path, file, sizeof(file));
   memcpy(pre, image(), sizeof(pre));
   copy_rename(true);
   for (n = 0; n < 3; n++)
   {
      sthread_t *t;
      bool main;
      if (n)
      {
         /* The game played on after the last load */
         wram[0] = 0x70 + n;
         memcpy(n == 1 ? older : newest, image(), sizeof(newest));
      }
      retro_atomic_store_release_int(&save_returned, 0);
      retro_atomic_store_release_int(&save_timed_out, 0);
      t = sthread_create(copy_watchdog, NULL);
      event_save_items_back_begin(true);
      event_flush_save_items(true, false, bsl);
      retro_atomic_store_release_int(&save_returned, 1);
      sthread_join(t);
      main = retro_atomic_load_acquire_int(&save_timed_out) != 0;
      event_save_items_back_take();
      CHECK(!main && one_job(), "job_later: no job, or copied on main");
      if (!n)
      {
         wait_copy_held();
         told = notice_num;
      }
      /* retro_unserialize() */
      wram[0] = 0x10 + n;
      event_save_items_back_put(true);
      CHECK(     !memcmp(image(), n ? (n == 1 ? older : newest) : pre,
                  sizeof(pre)),
            "job_later: not the flush's image put back");
      CHECK(     !recovered() && notice_num == told,
            "job_later: a busy job's image recovered or told");
   }
   copy_rename(false);
   jobs_done();
   CHECK(     !autosave_state.num_retired && holds(srm_path, newest, 12),
         "job_later: the newest image not written last");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1
         && holding(BACKUPS, pre, sizeof(pre)) == 1
         && !holding(BACKUPS, older, sizeof(older)),
         "job_later: a copy missing, or of the older image");
   CHECK(     !recovered() && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !notices(MSG_SAVE_WRITE_FAILED)
         && !notices(MSG_SAVE_BACKUP_FAILED),
         "job_later: recovered or told at the end");
   wram[0] = 0x40;
   CHECK(save_files_now() && one_job(), "job_later: no job after");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2
         && holding(BACKUPS, newest, sizeof(newest)) == 1,
         "job_later: the newest load's save not backed up");
}

/* A replay played twice within a copy job's run: the second playback's
 * first load, refused by the busy job, waits in its later slot, whose
 * write makes the copies the file owes first. Each playback's save from
 * before it is backed up once. */
static void test_replay_job_later(void)
{
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   unsigned char file[12], first[12], second[12];
   unsigned n;

   start();
   blanked_item(srm_path, file, sizeof(file));
   memcpy(first, image(), sizeof(first));
   copy_rename(true);
   for (n = 0; n < 2; n++)
   {
      sthread_t *t;
      bool main;
      if (n)
      {
         wram[0] = 0x31;
         memcpy(second, image(), sizeof(second));
      }
      retro_atomic_store_release_int(&save_returned, 0);
      retro_atomic_store_release_int(&save_timed_out, 0);
      t = sthread_create(copy_watchdog, NULL);
      event_flush_save_files(true, false, bsl);
      retro_atomic_store_release_int(&save_returned, 1);
      sthread_join(t);
      main = retro_atomic_load_acquire_int(&save_timed_out) != 0;
      CHECK(!main && one_job(), "replay_later: no job, or copied on main");
      if (!n)
         wait_copy_held();
   }
   copy_rename(false);
   jobs_done();
   CHECK(     !autosave_state.num_retired && holds(srm_path, second, 12)
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 1
         && holding(BACKUPS, first, sizeof(first)) == 1,
         "replay_later: written before the first playback's copy");
   wram[0] = 0x40;
   CHECK(save_files_now() && one_job(), "replay_later: no job after");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BEFORE_STATE_LOAD, NULL, 0) == 2
         && holding(BACKUPS, second, sizeof(second)) == 1
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && !recovered() && !notices(MSG_SAVE_WRITE_RECOVERED),
         "replay_later: a playback's save not backed up once");
}

/* Two state loads within a copy job's run, the copy the second load's
 * waiting image owes failing: that image, never written, goes to a
 * recovery file once the job has closed, named once, and the first
 * load's image, written, is not recovered too. */
static void test_job_later_copy_failed(void)
{
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   unsigned char file[12], pre[12], newest[12];

   start();
   blanked_item(srm_path, file, sizeof(file));
   memcpy(pre, image(), sizeof(pre));
   copy_rename(true);
   event_flush_save_items(true, false, bsl);
   CHECK(one_job(), "later_copy_failed: no job");
   wait_copy_held();
   wram[0] = 0x72;
   memcpy(newest, image(), sizeof(newest));
   event_flush_save_items(true, false, bsl);
   CHECK(     one_job() && autosave_state.retired[0]->later,
         "later_copy_failed: the second load's image not waiting");
   worker_rename(srm_path, 2);
   copy_rename(false);
   wait_rename_held();
   copies_fail(true);
   worker_rename(NULL, 0);
   jobs_done();
   copies_fail(false);
   CHECK(     !autosave_state.num_retired && holds(srm_path, pre, 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1,
         "later_copy_failed: the first load's image not written");
   CHECK(     recovered() == 1
         && holding("cfg/recovery", newest, sizeof(newest)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "later_copy_failed: the waiting image not recovered and named "
         "once");
}

/* A state load while the game saves, a copy job's later slot holding
 * the last finished save: the put-back restores that image, the
 * newest, not the one the job writes before it; the unfinished image
 * goes aside. */
static void test_job_later_put_back(void)
{
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   unsigned char file[12], newest[12], mid[12];

   start();
   use_can_snapshot = true;
   blanked_item(srm_path, file, sizeof(file));
   /* Its copy made, so its file owes none and the saves are finished */
   worker_rename(srm_path, 2);
   event_flush_save_items(true, false, bsl);
   CHECK(one_job(), "later_put_back: no job");
   wait_rename_held();
   wram[0] = 0x72;
   memcpy(newest, image(), sizeof(newest));
   event_flush_save_items(true, false, bsl);
   CHECK(     one_job() && autosave_state.retired[0]->later,
         "later_put_back: the second load's image not waiting");
   wram[1] = 0x73;
   memcpy(mid, image(), sizeof(mid));
   snapshot_ready = false;
   event_save_items_back_begin(true);
   event_flush_save_items(true, false, bsl);
   event_save_items_back_take();
   wram[0] = 0x10;
   event_save_items_back_put(true);
   CHECK(!memcmp(image(), newest, sizeof(newest)),
         "later_put_back: not the newest finished save put back");
   worker_rename(NULL, 0);
   jobs_done();
   CHECK(     !autosave_state.num_retired
         && holds(srm_path, newest, sizeof(newest)) && recovered() == 1
         && holding("cfg/recovery", mid, sizeof(mid)) == 1,
         "later_put_back: the newest image not written last, or the "
         "unfinished one not set aside");
}

/* A type change while a flush's image waits in a state load's copy
 * job's later slot, the old type's item gone with no image: the new
 * type's item is filled from that image, the newest, and the
 * core-changed copy owed once it is written holds it. */
static void test_type_change_job_later(void)
{
   const int bsl = 1 << SAVE_BACKUP_BEFORE_STATE_LOAD;
   unsigned char file[12], newest[12];
   char name[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = blob_item("a", srm_path);
   register_items(items, 1);
   CHECK(event_load_save_files(false) && blob_len == sizeof(file),
         "type_later: not loaded");
   memset(blob_state, 0, blob_len);
   copy_rename(true);
   event_flush_save_items(true, false, bsl);
   CHECK(one_job(), "type_later: no job");
   wait_copy_held();
   blob_state[0] = 0x32;
   memcpy(newest, blob_state, sizeof(newest));
   /* Owing nothing, so its copy is the type change's alone */
   event_flush_save_items(true, false, 0);
   CHECK(     one_job() && autosave_state.retired[0]->later,
         "type_later: the flush's image not waiting");
   blob_len = 0;
   items[0] = buffer_item("b", srm_path);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(!memcmp(image(), newest, sizeof(newest)),
         "type_later: not filled from the newest image");
   copy_rename(false);
   jobs_done();
   CHECK(     !autosave_state.num_retired
         && holds(srm_path, newest, sizeof(newest)),
         "type_later: the newest image not written last");
   wram[2] ^= 0xff;
   CHECK(save_files_now(), "type_later: the new type's save");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, name,
            sizeof(name)) == 1
         && holds(name, newest, sizeof(newest)),
         "type_later: the core-changed copy missing, or not of the "
         "newest image");
   CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 && !recovered()
         && !errors(), "type_later: recovered, or not named once");
}

/* A refused image's copy-only orphan, its file held by a running copy
 * job: lent to that job, which copies it as unreadable, not as a type
 * change. */
static void test_refused_lent_to_job(void)
{
   unsigned char file[12];
   unsigned char a[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   blanked_item(sav_path, file, sizeof(file));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "refused_job: no job");
   wait_copy_held();
   wram[1] = 0x44;
   memcpy(a, image(), sizeof(a));
   register_items(NULL, 0);
   items[0] = blob_item("b", sav_path);
   register_items(items, 1);
   memcpy(blob_state, "keep", 4);
   blob_len    = 4;
   blob_refuse = true;
   event_save_items_fill(false);
   blob_refuse = false;
   register_items(NULL, 0);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(     save_item_files.num_orphans == 1
         && save_item_files.orphans[0].copy_only
         && save_item_files.orphans[0].copy_reason
            == SAVE_BACKUP_UNREADABLE,
         "refused_job: no refused image");
   save_files_now();
   CHECK(     save_item_files.num_orphans == 1 && one_job()
         && save_item_files.orphans[0].job == autosave_state.retired[0],
         "refused_job: not lent to the job");
   copy_rename(false);
   jobs_done();
   CHECK(     copies(BACKUPS, SAVE_BACKUP_UNREADABLE, NULL, 0) == 1
         && holding(BACKUPS, a, sizeof(a)) == 1
         && !copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0)
         && !save_item_files.num_orphans,
         "refused_job: not copied as unreadable");
}

/* An item that left is written, then another file's old type goes to a
 * copy job, in one unsynced save. */
static void test_copy_job_after_written(void)
{
   unsigned char last[6];
   unsigned char old[12];
   struct retro_save_item items[2];

   start();
   items[0]        = card_item("card", a_sav);
   items[1]        = buffer_item("a", srm_path);
   items[1].format = "core:a";
   register_items(items, 2);
   event_load_save_files(false);
   wram[1] = 0x44;
   card[0] = 0x45;
   memcpy(old, image(), sizeof(old));
   memcpy(last, card, sizeof(last));
   items[1].id     = "b";
   items[1].format = "core:b";
   register_items(items + 1, 1);
   event_save_items_fill(false);
   CHECK(     save_item_files.num_orphans == 2
         && !save_item_files.orphans[0].copy_only
         && save_item_files.orphans[1].copy_only,
         "job_after_written: not a last image, then a copy");
   held_start_fn = NULL;
   retro_atomic_store_release_int(&thread_start_hold, 1);
   CHECK(     save_files_now() && one_job()
         && save_item_files.num_orphans == 1
         && holds(a_sav, last, sizeof(last)),
         "job_after_written: not written, or no job");
   CHECK(!content_savefile_is_live(a_sav),
         "job_after_written: the written file still owned");
   retro_atomic_store_release_int(&thread_start_hold, 0);
   jobs_done();
   CHECK(holding(BACKUPS, old, sizeof(old)) == 1,
         "job_after_written: the old type not copied");
}

/* A copy job's file is owned until the job ends, its item gone with no
 * last image. */
static void test_ownership_copy_job(void)
{
   unsigned char file[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = blob_item("blob", srm_path);
   register_items(items, 1);
   CHECK(!event_load_save_files(true), "ownership_job: loaded");
   memcpy(blob_state, "keep", 4);
   blob_len = 4;
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "ownership_job: no job");
   wait_copy_held();
   blob_len = 0;
   register_items(NULL, 0);
   CHECK(     !save_item_files.num_orphans && one_job()
         && content_savefile_is_live(srm_path),
         "ownership_job: a job's file not owned");
   copy_rename(false);
   jobs_done();
   CHECK(!content_savefile_is_live(srm_path),
         "ownership_job: owned once the job ended");
}

/* A file not loaded, whose copy keeps failing: each unsynced save's
 * job holds its newest image in the file's one held file, named once,
 * and leaves the file as it is; once the copy can be made, the next
 * save's job makes it, then writes, and nothing of the failures is
 * left: the save after writes on the main thread. */
static void test_copy_failed_again(void)
{
   unsigned char file[12];
   unsigned char first[12];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x60);
   put(blk_srm, file, sizeof(file));
   items[0] = buffer_item("srm", blk_srm);
   register_items(items, 1);
   CHECK(!event_load_save_files(true), "failed_again: loaded");
   block_copies(true);
   wram[0] = 0x21;
   memcpy(first, image(), sizeof(first));
   CHECK(save_files_now() && one_job(), "failed_again: no job");
   jobs_done();
   wram[0] = 0x22;
   CHECK(!save_files_now() && one_job(), "failed_again: no job again");
   jobs_done();
   CHECK(     holds(blk_srm, file, sizeof(file)) && recovered() == 1
         && !holding("cfg/recovery", first, sizeof(first))
         && holding("cfg/recovery", image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "failed_again: not held, replaced or named once");
   block_copies(false);
   wram[0] = 0x23;
   CHECK(!save_files_now() && one_job(), "failed_again: not owed again");
   jobs_done();
   CHECK(     holds(blk_srm, image(), 12)
         && copies(BLK "/backups", SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BLK "/backups", file, sizeof(file)) == 1,
         "failed_again: not copied, then written");
   wram[0] = 0x24;
   CHECK(     save_files_now() && !autosave_state.num_retired
         && holds(blk_srm, image(), 12) && recovered() == 1
         && copies(BLK "/backups", SAVE_BACKUP_REASON_LAST, NULL, 0) == 1,
         "failed_again: a failure left behind");
}

/* A job handed a newer image while it makes its copy, which then
 * fails: the newest image goes to a recovery file, named once; the
 * file stays as it is and still owes the copy. */
static void test_copy_job_fails_handed(void)
{
   unsigned char file[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0] = buffer_item("srm", srm_path);
   register_items(items, 1);
   CHECK(!event_load_save_files(true), "fails_handed: loaded");
   wram[0] = 0x31;
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "fails_handed: no job");
   wait_copy_held();
   wram[0] = 0x32;
   CHECK(save_files_now() && one_job(), "fails_handed: not handed");
   copies_fail(true);
   copy_rename(false);
   jobs_done();
   copies_fail(false);
   CHECK(     holds(srm_path, file, sizeof(file)) && recovered() == 1
         && holding("cfg/recovery", image(), 12) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
         "fails_handed: the newest image lost, or not named once");
   CHECK(!save_files_now() && one_job(), "fails_handed: copy not owed again");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1,
         "fails_handed: not copied, then written");
}

/* An old type's copy job whose copy fails, and an item that left the
 * new type's last image meanwhile: the old image goes to a recovery
 * file; the last image waits in memory while its file's copy fails,
 * and is written once the copy is made. */
static void test_orphan_job_fails_handed(void)
{
   unsigned char file[12];
   unsigned char old[12];
   unsigned char last[12];
   struct retro_save_item items[1];

   start();
   path_mkdir(BLK);
   fill_bytes(file, sizeof(file), 0x70);
   put(blk_srm, file, sizeof(file));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "orphan_fails: not loaded");
   wram[1] = 0x44;
   memcpy(old, image(), sizeof(old));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 0x45;
   memcpy(last, image(), sizeof(last));
   items[0] = card_item("card", card_path);
   register_items(items, 1);
   event_save_items_fill(false);
   CHECK(save_item_files.num_orphans == 2, "orphan_fails: no orphans");
   block_copies(true);
   held_start_fn = NULL;
   retro_atomic_store_release_int(&thread_start_hold, 1);
   /* The last image waits behind the job */
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && one_job(),
         "orphan_fails: no job, or the waiting image not said");
   retro_atomic_store_release_int(&thread_start_hold, 0);
   jobs_done();
   CHECK(     holds(blk_srm, file, sizeof(file)) && recovered() == 1
         && holding("cfg/recovery", old, sizeof(old)) == 1
         && save_item_files.num_orphans == 1,
         "orphan_fails: the old image not recovered, or the last lost");
   CHECK(     !save_files_now() && save_item_files.num_orphans == 1
         && holds(blk_srm, file, sizeof(file)),
         "orphan_fails: the last image written uncopied, or dropped");
   block_copies(false);
   CHECK(save_files_now() && !save_item_files.num_orphans,
         "orphan_fails: the last image still waits");
   CHECK(     holds(blk_srm, last, sizeof(last))
         && copies(BLK "/backups", SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BLK "/backups", file, sizeof(file)) == 1,
         "orphan_fails: not copied, then written");
}

/* A type change while the old type's retired writer still writes its
 * last image: a save meanwhile leaves the new type's image in memory,
 * and says so. Once the writer is freed, a save's job copies the file,
 * which then holds that last image, and writes the new type's (pass
 * 0). Ended but not yet freed, the writer stays the file's one writer:
 * the main thread copies and writes, and so does a second save (pass
 * 1). Nothing recovered; the type change named once. */
static void test_type_change_retired_busy(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char last[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(sav_path, 2);
      wram[1] = 0x44;
      memcpy(last, image(), sizeof(last));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      wait_rename_held();
      event_save_items_fill(false);
      wram[2] = 9;
      CHECK(     !save_files_now() && event_save_files_in_memory()
            && autosave_state.num_retired == 1 && !recovered(),
            "retired_busy: handed past the last image");
      writer_ended(h);
      CHECK(holds(sav_path, last, sizeof(last)),
            "retired_busy: the last image not written");
      if (!pass)
      {
         autosave_deinit();
         CHECK(save_files_now() && one_job(), "retired_busy: no job");
      }
      else
      {
         CHECK(     save_files_now() && autosave_state.num_retired == 1
               && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holds(sav_path, image(), 12),
               "retired_busy: a job beside the ended writer");
         wram[3] = 0x0a;
         CHECK(     save_files_now() && autosave_state.num_retired == 1
               && holds(sav_path, image(), 12),
               "retired_busy: the second save not written");
      }
      jobs_done();
      autosave_deinit();
      CHECK(holds(sav_path, image(), 12),
            "retired_busy: new type not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, last, sizeof(last)) == 1
            && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
            && !recovered() && !errors(),
            "retired_busy: the last image not copied once, or recovered");
   }
}

/* A type change while the old type's worker still makes a copy its
 * file owes: the worker makes that copy, writes its flush and then
 * its last image; the next save's job copies the file for the type
 * change, then writes. Each copy holds its own image. */
static void test_retired_owes_and_type_change(void)
{
   unsigned char file[12];
   unsigned char last[12];
   bool main = false;
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(sav_path, file, sizeof(file));
   items[0]        = buffer_item("a", sav_path);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "retired_owes: not loaded");
   if (!(h = start_autosave(false)))
      return;
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main, "retired_owes: the save");
   wait_copy_held();
   wram[1] = 0x44;
   memcpy(last, image(), sizeof(last));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && autosave_state.num_retired == 1
         && holds(sav_path, file, sizeof(file)),
         "retired_owes: written before the worker's copy");
   copy_rename(false);
   autosave_deinit();
   CHECK(holds(sav_path, last, sizeof(last)),
         "retired_owes: the last image not written");
   CHECK(save_files_now() && one_job(), "retired_owes: no job");
   jobs_done();
   CHECK(holds(sav_path, image(), 12), "retired_owes: new type not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
         && !recovered() && !errors(),
         "retired_owes: a copy missing or of the wrong image");
}

/* Two type changes while the oldest type's retired writer still
 * writes its last image (pass 0), or has written it and not yet been
 * freed (pass 1): the middle type's image waits to be copied, and the
 * file owes a copy of the oldest. Once the writer is freed, a save's
 * job copies the middle image, then the file, before it writes the
 * newest: a copy of each old type, nothing recovered. With the job
 * closed before the newest is handed (passes 2 and 3), no second job
 * starts beside it: the main thread copies the file and writes it. */
static void test_two_type_changes_while_retired_writes(void)
{
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned char a1[12];
      unsigned char b1[12];
      struct retro_save_item items[1];
      autosave_t *h;

      start();
      items[0]        = buffer_item("a", sav_path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(sav_path, 2);
      wram[1] = 0x44;
      memcpy(a1, image(), sizeof(a1));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      wait_rename_held();
      event_save_items_fill(false);
      wram[2] = 9;
      memcpy(b1, image(), sizeof(b1));
      if (pass & 1)
         writer_ended(h);
      items[0].id     = "c";
      items[0].format = "core:c";
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(     save_item_files.num_orphans == 1
            && save_item_files.orphans[0].copy_only,
            "two_changes: the middle image not kept to copy");
      wram[3] = 5;
      if (!(pass & 1))
      {
         CHECK(     !save_files_now() && event_save_files_in_memory()
               && save_item_files.num_orphans == 1
               && autosave_state.num_retired == 1,
               "two_changes: copied or written beside the writer");
         writer_ended(h);
      }
      autosave_deinit();
      CHECK(holds(sav_path, a1, sizeof(a1)),
            "two_changes: the oldest type's last image not written");
      /* The job waits to start, or has closed, when the newest is
       * handed. */
      held_start_fn = NULL;
      if (pass & 2)
         thread_start_run = true;
      else
         retro_atomic_store_release_int(&thread_start_hold, 1);
      CHECK(     save_files_now() && one_job()
            && save_item_files.num_orphans == 1
            && save_item_files.orphans[0].job
               == autosave_state.retired[0]
            && (!(pass & 2) || holds(sav_path, image(), 12)),
            "two_changes: no job, or none after a closed one");
      thread_start_run = false;
      retro_atomic_store_release_int(&thread_start_hold, 0);
      jobs_done();
      CHECK(holds(sav_path, image(), 12), "two_changes: newest not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 2
            && holding(BACKUPS, a1, sizeof(a1)) == 1
            && holding(BACKUPS, b1, sizeof(b1)) == 1,
            "two_changes: an old type's image not copied");
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
            && !recovered() && !errors(),
            "two_changes: not named once, or recovered");
   }
}

/* Checks until @path holds @data: the worker writes its next copy. */
static bool checked_holds(const char *path, const void *data, size_t len)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      autosave_check();
      if (holds(path, data, len))
         return true;
      retro_sleep(1);
   }
   return false;
}

/* A type change whose old image waits to be copied while the new
 * type's worker runs: the save copies it itself, with no job beside
 * the worker, and the new type is written after it with no second
 * copy. A copy that fails (pass 1) recovers the old image, named, the
 * file left as it was and owing its copy; once copies work, the
 * worker copies the file and writes. */
static void test_worker_copy_fails(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      autosave_t *h;
      unsigned char file[12];
      unsigned char old[12];
      struct retro_save_item items[1];
      const char *path = pass ? blk_srm : srm_path;
      const char *dir  = pass ? BLK "/backups" : BACKUPS;

      start();
      if (pass)
         path_mkdir(BLK);
      fill_bytes(file, sizeof(file), 0x70);
      put(path, file, sizeof(file));
      items[0] = card_item("a", path);
      register_items(items, 1);
      event_load_save_files(false);
      card[0] ^= 0xff;
      memcpy(old, file, sizeof(old));
      old[0]   = card[0];
      items[0] = buffer_item("b", path);
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(     save_item_files.num_orphans == 1
            && save_item_files.orphans[0].copy_only,
            "worker_copy_fails: no old image to copy");
      if (!(h = start_autosave(false)))
         return;
      if (pass)
         block_copies(true);
      wram[1] ^= 0xff;
      save_files_now();
      CHECK(     !autosave_state.num_retired
            && !save_item_files.num_orphans,
            "worker_copy_fails: a job beside the worker, or not copied");
      if (!pass)
      {
         CHECK(serve_until_requested(h) && holds(path, image(), 12),
               "worker_copy_fails: new type not written");
         autosave_deinit();
         CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
               && holding(dir, old, sizeof(old)) == 1
               && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
               && !recovered() && !errors(),
               "worker_copy_fails: not copied once from the old image");
         continue;
      }
      CHECK(     holds(path, file, sizeof(file))
            && holding("cfg/recovery", old, sizeof(old)) == 1,
            "worker_copy_fails: the old image not recovered");
      block_copies(false);
      wram[2] ^= 0xff;
      CHECK(checked_holds(path, image(), 12),
            "worker_copy_fails: not written once copies work");
      autosave_deinit();
      CHECK(     copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(dir, file, sizeof(file)) == 1
            && holding("cfg/recovery", old, sizeof(old)) == 1,
            "worker_copy_fails: the file not copied once copies work");
   }
}

/* The old type's retired writer fails its last write, and the next
 * save's job fails the type change's copy: each image is in one
 * recovery file, named once, the file as it was; once copies work,
 * the file is copied and the newest image written. */
static void test_carrier_final_and_copy_fail(void)
{
   char tmp[PATH_MAX_LENGTH];
   unsigned char first[12];
   unsigned char want[12];
   unsigned char last[12];
   struct retro_save_item items[1];
   autosave_t *h;

   start();
   path_mkdir(BLK);
   fill_bytes(first, sizeof(first), 0x30);
   put(blk_srm, first, sizeof(first));
   items[0]        = buffer_item("a", blk_srm);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "final_and_copy: not loaded");
   if (!(h = start_autosave(false)))
      return;
   worker_rename(blk_srm, 2);
   wram[1] = 0x44;
   memcpy(want, image(), sizeof(want));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   wait_rename_held();
   event_save_items_fill(false);
   wram[2] = 9;
   memcpy(last, image(), sizeof(last));
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && !recovered(), "final_and_copy: the save");
   /* Its last write's rename fails */
   strlcpy(tmp, blk_srm, sizeof(tmp));
   strlcat(tmp, AUTOSAVE_TMP_SUFFIX, sizeof(tmp));
   filestream_delete(tmp);
   block_copies(true);
   writer_ended(h);
   CHECK(     holds(blk_srm, first, sizeof(first)) && recovered() == 1
         && holding("cfg/recovery", want, sizeof(want)) == 1,
         "final_and_copy: the last image not recovered");
   autosave_deinit();
   CHECK(save_files_now() && one_job(), "final_and_copy: no job");
   jobs_done();
   CHECK(     holds(blk_srm, first, sizeof(first)) && recovered() == 2
         && holding("cfg/recovery", want, sizeof(want)) == 1
         && holding("cfg/recovery", last, sizeof(last)) == 1
         && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "final_and_copy: an image lost, recovered twice or not named");
   block_copies(false);
   wram[3] = 7;
   /* Saves fail until a copy is made */
   CHECK(!save_files_now() && one_job(), "final_and_copy: not owed again");
   jobs_done();
   CHECK(     holds(blk_srm, image(), 12)
         && copies(BLK "/backups", SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BLK "/backups", first, sizeof(first)) == 1
         && recovered() == 2 && notices(MSG_SAVE_WRITE_RECOVERED) == 2,
         "final_and_copy: not copied, then written");
}

/* A type change while a copy job writes its last image: the old
 * type's image is not lent to it then, and waits; the next save's job
 * copies it before writing the new type. */
static void test_copy_lent_while_job_writes(void)
{
   unsigned char file[12];
   unsigned char old[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "lent_writing: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   worker_rename(srm_path, 2);
   CHECK(save_files_now() && one_job(), "lent_writing: no job");
   wait_rename_held();
   wram[1] = 0x45;
   memcpy(old, image(), sizeof(old));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && save_item_files.num_orphans == 1
         && !save_item_files.orphans[0].job && one_job(),
         "lent_writing: lent to a job writing its last");
   retro_atomic_store_release_int(&worker_rename_mode, 0);
   jobs_done();
   worker_rename(NULL, 0);
   CHECK(save_files_now() && one_job(), "lent_writing: no second job");
   jobs_done();
   CHECK(     holds(srm_path, image(), 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, old, sizeof(old)) == 1
         && !save_item_files.num_orphans && !recovered(),
         "lent_writing: the old image lost, or not copied");
}

/* A cut while a copy job writes its image: a save meanwhile leaves the
 * shorter image in memory (pass 0); once the job has ended (pass 1:
 * before the cut), a save's job copies the file, which holds the cut
 * bytes, then writes. Each cut's copy holds what the file held. */
static void test_cut_after_handed(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[16];
      unsigned char first[12];
      struct retro_save_item items[1];

      start();
      fill_bytes(file, sizeof(file), 0x30);
      put(srm_path, file, sizeof(file));
      items[0]       = buffer_item("srm", srm_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      CHECK(event_load_save_files(false), "cut_after_handed: not loaded");
      wram[0] = 0x11;
      memcpy(first, image(), sizeof(first));
      if (!pass)
         worker_rename(srm_path, 2);
      CHECK(save_files_now() && one_job(), "cut_after_handed: no job");
      if (!pass)
         wait_rename_held();
      else
         jobs_done();
      items[0].num_segments = 1;
      register_items(items, 1);
      event_save_items_fill(false);
      wram[1] = 0x22;
      CHECK(pass ? save_files_now()
                 : !save_files_now() && event_save_files_in_memory(),
            "cut_after_handed: the save");
      if (!pass)
      {
         CHECK(     one_job() && holds(srm_path, file, sizeof(file))
               && !recovered(), "cut_after_handed: handed past the cut");
         retro_atomic_store_release_int(&worker_rename_mode, 0);
         jobs_done();
         worker_rename(NULL, 0);
         CHECK(holds(srm_path, first, sizeof(first)),
               "cut_after_handed: the job's image not written");
         CHECK(save_files_now(), "cut_after_handed: the next save");
      }
      jobs_done();
      CHECK(holds(srm_path, wram, 8), "cut_after_handed: not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 2
            && holding(BACKUPS, file, sizeof(file)) == 1
            && holding(BACKUPS, first, sizeof(first)) == 1
            && !recovered() && !errors(),
            "cut_after_handed: the cut bytes not copied first");
   }
}

/* A type change while a copy job makes its copy, then two saves: the
 * first lends the job the old type's image, listed until it is
 * copied, and hands it the new type's; the second's image takes that
 * one's place and keeps the lent copy. One copy of each, the newest
 * written, the type change named once. */
static void test_handed_twice_keeps_copy(void)
{
   unsigned char file[12];
   unsigned char old[12];
   bool main = false;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0]        = buffer_item("a", srm_path);
   items[0].format = "core:a";
   register_items(items, 1);
   CHECK(event_load_save_files(false), "handed_twice: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(),
         "handed_twice: no job");
   wait_copy_held();
   wram[1] = 0x45;
   memcpy(old, image(), sizeof(old));
   items[0].id     = "b";
   items[0].format = "core:b";
   register_items(items, 1);
   event_save_items_fill(false);
   wram[2] = 9;
   CHECK(     save_files_now() && one_job()
         && save_item_files.num_orphans == 1
         && save_item_files.orphans[0].job == autosave_state.retired[0]
         && autosave_state.retired[0]->copy
            == save_item_files.orphans[0].data,
         "handed_twice: the old image not lent");
   wram[3] = 0x55;
   CHECK(     save_files_now() && one_job()
         && save_item_files.num_orphans == 1,
         "handed_twice: the second save");
   CHECK(holds(srm_path, file, sizeof(file)) && !recovered(),
         "handed_twice: written before its copies");
   copy_rename(false);
   jobs_done();
   CHECK(holds(srm_path, image(), 12), "handed_twice: newest not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && holding(BACKUPS, old, sizeof(old)) == 1
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
         && !save_item_files.num_orphans && !recovered() && !errors(),
         "handed_twice: the lent copy lost, or a copy named twice");
}

/* Two saves after a cut while a copy job holds its image in its copy:
 * each newer image takes the older one's place, and the job copies
 * the file once, then writes the newest. */
static void test_cut_handed_twice(void)
{
   unsigned char file[16];
   bool main = false;
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x30);
   put(srm_path, file, sizeof(file));
   items[0]       = buffer_item("srm", srm_path);
   items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "cut_twice: not loaded");
   wram[0] = 0x11;
   copy_rename(true);
   CHECK(save_files_copy_held(&main) && !main && one_job(), "cut_twice: no job");
   wait_copy_held();
   items[0].num_segments = 1;
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] = 0x22;
   CHECK(save_files_now() && one_job(), "cut_twice: the first save");
   wram[2] = 0x33;
   CHECK(save_files_now() && one_job(), "cut_twice: the second save");
   CHECK(holds(srm_path, file, sizeof(file)), "cut_twice: written first");
   copy_rename(false);
   jobs_done();
   CHECK(holds(srm_path, wram, 8), "cut_twice: newest not written");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && !recovered() && !errors(),
         "cut_twice: the file not copied once");
   wram[3] = 0x44;
   CHECK(     save_files_now() && !autosave_state.num_retired
         && holds(srm_path, wram, 8)
         && copies(BACKUPS, SAVE_BACKUP_CUT, NULL, 0) == 1,
         "cut_twice: copied again");
}

/* No memory to hand the new type's image to the copy job a state
 * load's flush started for the old type's: the image, which the load
 * will replace, waits in the job's later slot, taken by pointer, and
 * is written once the job has copied the old image. Nothing recovered,
 * the type change named once. The next save writes the memory. */
static void test_hand_no_memory(void)
{
   unsigned char file[12];
   unsigned char old[12];
   unsigned char want[12];
   struct retro_save_item items[1];

   start();
   fill_bytes(file, sizeof(file), 0x70);
   put(srm_path, file, sizeof(file));
   items[0] = card_item("a", srm_path);
   register_items(items, 1);
   event_load_save_files(false);
   card[0] ^= 0xff;
   memcpy(old, file, sizeof(old));
   old[0]   = card[0];
   items[0] = buffer_item("b", srm_path);
   register_items(items, 1);
   event_save_items_fill(false);
   wram[1] ^= 0xff;
   memcpy(want, image(), sizeof(want));
   /* Room on the retired list, so only the hand allocates */
   autosave_state.retired = (autosave_t**)realloc(autosave_state.retired,
         4 * sizeof(*autosave_state.retired));
   autosave_state.retired_cap = 4;
   held_start_fn = NULL;
   retro_atomic_store_release_int(&thread_start_hold, 1);
   fail_realloc_size = sizeof(want);
   event_flush_save_files(true, false, 0);
   fail_realloc_size = 0;
   CHECK(     one_job() && autosave_state.retired[0]->later
         && !autosave_state.retired[0]->final,
         "hand_no_memory: no job, or the image not waiting");
   retro_atomic_store_release_int(&thread_start_hold, 0);
   jobs_done();
   CHECK(     holds(srm_path, want, sizeof(want))
         && holding(BACKUPS, old, sizeof(old)) == 1,
         "hand_no_memory: the flush's image lost, or the old not copied");
   CHECK(     !recovered() && !notices(MSG_SAVE_WRITE_RECOVERED)
         && !errors(),
         "hand_no_memory: the flush's image recovered, or told");
   wram[2] ^= 0xff;
   CHECK(     save_files_now() && !autosave_state.num_retired
         && holds(srm_path, image(), 12),
         "hand_no_memory: not written by the next save");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
         && !holding(BACKUPS, want, sizeof(want)) && !recovered()
         && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1,
         "hand_no_memory: copied twice, or not named once");
}

/* A type change while the old type's retired writer still writes its
 * last image, then the new type's item leaves: its last image waits
 * for the writer, only in memory, and the save after it ends copies
 * the file, which holds the old type's last image, then writes it.
 * When that copy fails (pass 1), it waits in memory and in the held
 * file, and is written once the copy is made. */
static void test_carried_orphan(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char want[12];
      unsigned char last[12];
      struct retro_save_item items[1];
      const char *path = pass ? blk_srm : sav_path;
      const char *dir  = pass ? BLK "/backups" : BACKUPS;
      autosave_t *h;

      start();
      if (pass)
         path_mkdir(BLK);
      items[0]        = buffer_item("a", path);
      items[0].format = "core:a";
      register_items(items, 1);
      event_load_save_files(false);
      if (!(h = start_autosave(false)))
         return;
      worker_rename(path, 2);
      wram[1] = 0x44;
      memcpy(want, image(), sizeof(want));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      wait_rename_held();
      event_save_items_fill(false);
      wram[2] = 9;
      memcpy(last, image(), sizeof(last));
      items[0] = card_item("card", card_path);
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(save_item_files.num_orphans == 1, "carried_orphan: no orphan");
      CHECK(     !save_files_now() && event_save_files_in_memory()
            && save_item_files.num_orphans == 1
            && autosave_state.num_retired == 1,
            "carried_orphan: written beside the writer");
      writer_ended(h);
      autosave_deinit();
      CHECK(holds(path, want, sizeof(want)),
            "carried_orphan: the old type's last image not written");
      if (pass)
      {
         block_copies(true);
         CHECK(     !save_files_now() && save_item_files.num_orphans == 1
               && holds(path, want, sizeof(want)) && recovered() == 1
               && holding("cfg/recovery", last, sizeof(last)) == 1
               && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
               "carried_orphan: written uncopied, not held, or dropped");
         block_copies(false);
      }
      CHECK(save_files_now() && !save_item_files.num_orphans,
            "carried_orphan: still waiting");
      CHECK(     holds(path, last, sizeof(last))
            && copies(dir, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(dir, want, sizeof(want)) == 1
            && notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1
            && recovered() == pass,
            "carried_orphan: the old type not copied, or the last lost");
   }
}

/* Lets the held copy go once the close joins a thread, or after 5 s
 * when none does. */
static void release_at_join(void *data)
{
   unsigned i;
   (void)data;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&thread_joined))
         break;
      retro_sleep(1);
   }
   copy_rename(false);
}

static sthread_t *close_at_join(void)
{
   retro_atomic_store_release_int(&thread_joined, 0);
   return sthread_create(release_at_join, NULL);
}

/* The close joins a job still making its copy before its own save,
 * which writes the newest image itself, copying nothing again. The
 * game still saving at the close (passes 1-4), the file keeps what the
 * job left, and the memory it did not take goes to a recovery file,
 * named once, unless one holds it: the job's own image (1) or one
 * handed to it (2), the memory changed since; the job's write failed,
 * its image recovered (3); a synced save handed to the job, set aside
 * until the final write saves it (4). */
static void test_close_join_copies(void)
{
   unsigned pass;
   for (pass = 0; pass < 5; pass++)
   {
      unsigned char file[12];
      unsigned char put_by_job[12];
      unsigned char kept[12];
      bool main  = false;
      bool aside = pass == 1 || pass == 2;
      sthread_t *t;
      unsigned n;

      start();
      use_can_snapshot = pass > 0;
      blanked_item(srm_path, file, sizeof(file));
      copy_rename(true);
      CHECK(save_files_copy_held(&main) && !main && one_job(),
            "close_join: no job");
      wait_copy_held();
      n = notice_num;
      if (pass == 2)
      {
         wram[0] = 0x51;
         CHECK(save_files_now() && one_job(), "close_join: not handed");
      }
      if (pass == 4)
      {
         wram[0] = 0x51;
         CHECK(save_files() && one_job() && recovered() == 1,
               "close_join: a synced hand not set aside");
      }
      memcpy(put_by_job, image(), sizeof(put_by_job));
      memcpy(kept, pass == 3 ? file : put_by_job, sizeof(kept));
      snapshot_ready = !pass;
      if (pass < 3)
         wram[1] = 0x52;
      if (pass == 3)
         worker_rename(srm_path, 1);
      t = close_at_join();
      autosave_deinit();
      CHECK(     !autosave_state.num_retired && holds(srm_path, kept, 12)
            && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1,
            "close_join: the job's image not landed at the join");
      CHECK(save_files(), "close_join: the close's save failed");
      CHECK(holds(srm_path, pass ? kept : image(), 12),
            pass ? "close_join: the settled image not kept"
                 : "close_join: the newest not written");
      snapshot_ready = !pass || pass == 4;
      event_save_items_unloading(true, false);
      event_save_items_final(true, false, false);
      CHECK(holds(srm_path, pass ? kept : image(), 12),
            "close_join: the final write changed the file");
      copy_rename(false);
      worker_rename(NULL, 0);
      sthread_join(t);
      jobs_done();
      CHECK(     copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1
            &&    copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0)
               == 1u + (pass == 3)
            && holding(BACKUPS, put_by_job, 12) == (pass == 3)
            && !errors(),
            "close_join: copied twice, or the job's image not recovered");
      CHECK(     recovered() == (aside ? 1u : 0u)
            && holding("cfg/recovery", image(), 12) == (aside ? 1u : 0u)
            && notices(MSG_SAVE_RECOVERY_NEWER) == (aside ? 1u : 0u)
            && notices(MSG_SAVE_WRITE_RECOVERED) == (pass == 3)
            && notice_num == n + (aside || pass == 3),
            "close_join: the memory not set aside once, or shown");
      CHECK(logged('I', KEPT) == (pass ? 1u : 0u),
            "close_join: kept not logged once");
      event_save_items_deinit();
   }
}

/* A synced save handed to a copy job, set aside: once the job has
 * written it, no recovery notice for it, as for a live worker. The
 * close kept through the final write: the memory unchanged (pass 0),
 * or changed since and told for its own aside (1). Pass 2: the job
 * freed while a write since can be undone, then a frame. A frame while
 * the job writes it: not told before it ends (3), then told only if its
 * write failed (4). A state load after the hand, its image in the
 * handed one's place (5) or waiting behind its write (6): the job
 * writes a newer image, so not told either. */
static void test_close_job_aside_told(void)
{
   unsigned pass;
   for (pass = 0; pass < 7; pass++)
   {
      unsigned char file[12];
      unsigned char put_by_job[12];
      bool main = false;
      sthread_t *t;

      start();
      use_can_snapshot = true;
      blanked_item(srm_path, file, sizeof(file));
      copy_rename(true);
      CHECK(save_files_copy_held(&main) && !main && one_job(),
            "job_aside_told: no job");
      wait_copy_held();
      wram[0] = 0x51;
      memcpy(put_by_job, image(), sizeof(put_by_job));
      CHECK(save_files() && one_job() && recovered() == 1,
            "job_aside_told: a synced hand not set aside");
      if (pass == 2)
      {
         copy_rename(false);
         jobs_joined();
         wram[0] = 0x52;
         CHECK(save_files_now(), "job_aside_told: the unsynced save failed");
         event_save_items_fill(false);
         ran(60.0);
         CHECK(     !autosave_state.num_retired
               && !notices(MSG_SAVE_RECOVERY_NEWER),
               "job_aside_told: told once the job wrote it");
         event_save_items_deinit();
         continue;
      }
      if (pass >= 5)
      {
         if (pass == 6)
         {
            worker_rename(srm_path, 2);
            copy_rename(false);
            wait_rename_held();
         }
         wram[1] = 0x53;
         event_flush_save_items(true, false,
               1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
         CHECK(     one_job()
               && (autosave_state.retired[0]->later != NULL) == (pass == 6),
               "job_aside_told: the load's image not where it should be");
         worker_rename(NULL, 0);
         copy_rename(false);
         jobs_done();
         ran(60.0);
         CHECK(     !autosave_state.num_retired
               && holds(srm_path, image(), 12)
               && !notices(MSG_SAVE_RECOVERY_NEWER),
               "job_aside_told: told after the job wrote a state load's "
               "newer image");
         event_save_items_deinit();
         continue;
      }
      if (pass >= 3)
      {
         if (pass == 4)
            fail_writes_of("\x51");
         ran(60.0);
         CHECK(!notices(MSG_SAVE_RECOVERY_NEWER),
               "job_aside_told: told while the job may write it");
         copy_rename(false);
         jobs_done();
         fail_writes_of(NULL);
         ran(60.0);
         CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == (pass == 4)
               && recovered() == (pass == 4),
               "job_aside_told: told though written, or not though its "
               "write failed");
         event_save_items_deinit();
         continue;
      }
      snapshot_ready = false;
      if (pass == 1)
         wram[1] = 0x52;
      t = close_at_join();
      autosave_deinit();
      CHECK(     !autosave_state.num_retired
            && holds(srm_path, put_by_job, 12),
            "job_aside_told: the job's image not landed at the join");
      close_items();
      copy_rename(false);
      sthread_join(t);
      CHECK(holds(srm_path, put_by_job, 12) && logged('I', KEPT) == 1,
            "job_aside_told: the job's image not kept");
      CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == pass
            && (!pass || holding("cfg/recovery", image(), 12) == 1)
            && !errors(),
            "job_aside_told: the job's written image told, or the "
            "memory not set aside and told");
      event_save_items_deinit();
   }
}

/* test_close_job_aside_told's passes 0-1 with the item's live worker,
 * held in the cut copy its own write owes: once the worker has written
 * the synced save handed to it, the kept close does not tell it. Pass
 * 2: the worker's write fails, and it is told. */
static void test_close_worker_aside_told(void)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned char file[16];
      unsigned char handed[12];
      struct retro_save_item items[1];
      sthread_t *t;

      start();
      use_can_snapshot = true;
      fill_bytes(file, sizeof(file), 0x20);
      put(sav_path, file, sizeof(file));
      items[0]       = buffer_item("a", sav_path);
      items[0].flags = RETRO_SAVE_FLAG_EXACT_SIZE;
      register_items(items, 1);
      event_load_save_files(false);
      if (!start_autosave(false))
         return;
      copy_rename(true);
      iram[0] = 0x77;
      autosave_lock();
      autosave_unlock();
      wait_copy_held();
      wram[0] = 0x4f;
      CHECK(save_files_now(), "worker_aside_told: the unsynced save failed");
      wram[0] = 0x51;
      memcpy(handed, image(), sizeof(handed));
      CHECK(     save_files() && holds(sav_path, file, 16)
            && holding("cfg/recovery", handed, 12) == 1,
            "worker_aside_told: a synced hand not set aside");
      snapshot_ready = false;
      if (pass == 1)
         wram[1] = 0x52;
      if (pass == 2)
         fail_writes_of("\x51");
      t = close_at_join();
      autosave_deinit();
      CHECK(pass == 2 || holds(sav_path, handed, 12),
            "worker_aside_told: the handed image not written at the join");
      close_items();
      fail_writes_of(NULL);
      copy_rename(false);
      sthread_join(t);
      CHECK(     pass == 2
            || (holds(sav_path, handed, 12) && logged('I', KEPT) == 1),
            "worker_aside_told: the handed image not kept");
      /* The memory with the file's end it does not cover */
      memcpy(file, image(), 12);
      CHECK(     notices(MSG_SAVE_RECOVERY_NEWER) == (pass != 0)
            && (pass != 1 || holding("cfg/recovery", file, 16) == 1),
            "worker_aside_told: the worker's written image told, or the "
            "memory not set aside and told");
      event_save_items_deinit();
   }
}

/* A save a copy job refuses while it writes its image, not a state
 * load's (that waits in the job's later slot), is kept as the item's
 * stopped image, only in memory: the close while the game is saving
 * writes it, not the memory, which goes to a recovery file. */
static void test_close_job_refused(void)
{
   unsigned char file[12];
   unsigned char put_by_job[12];
   unsigned char refused[12];
   unsigned char mid[12];

   start();
   use_can_snapshot = true;
   blanked_item(srm_path, file, sizeof(file));
   worker_rename(srm_path, 2);
   CHECK(save_files_now() && one_job(), "job_refused: no job");
   memcpy(put_by_job, image(), sizeof(put_by_job));
   wait_rename_held();
   wram[0] = 0x51;
   memcpy(refused, image(), sizeof(refused));
   CHECK(     !save_files_now() && event_save_files_in_memory()
         && one_job() && save_item_files.files[0].stopped
         && !holds(srm_path, put_by_job, 12),
         "job_refused: written beside its job, or not kept");
   snapshot_ready = false;
   wram[1]        = 0x52;
   memcpy(mid, image(), sizeof(mid));
   retired_release();
   CHECK(holds(srm_path, put_by_job, 12),
         "job_refused: the second hand taken");
   autosave_deinit();
   close_items();
   CHECK(!holds(srm_path, mid, 12),
         "job_refused: mid-save memory over the job's image");
   CHECK(holds(srm_path, refused, 12),
         "job_refused: the refused image not written");
   CHECK(     recovered() == 1 && holding("cfg/recovery", mid, 12) == 1
         && notices(MSG_SAVE_RECOVERY_NEWER) == 1,
         "job_refused: the memory not set aside once, or not told");
   event_save_items_deinit();
}

/* At the close, an old type's image waiting to be copied and the new
 * type's blank image, whose file owes a copy: the close joins any job
 * first (pass 1: one still copying the file from an earlier save),
 * then its save copies the old image, then the file if still owed, on
 * the main thread, and writes. Each copy once, the change named
 * once. */
static void test_close_orphan_and_record_owe_copy(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      unsigned char file[12];
      unsigned char old[12];
      bool main = false;
      struct retro_save_item items[1];
      sthread_t *t = NULL;

      start();
      fill_bytes(file, sizeof(file), 0x60);
      put(srm_path, file, sizeof(file));
      items[0]        = buffer_item("a", srm_path);
      items[0].format = "core:a";
      register_items(items, 1);
      CHECK(event_load_save_files(false), "close_orphan: not loaded");
      if (pass)
      {
         memset(wram, 0, sizeof(wram));
         memset(iram, 0, sizeof(iram));
         copy_rename(true);
         CHECK(save_files_copy_held(&main) && !main && one_job(),
               "close_orphan: no job");
         wait_copy_held();
      }
      wram[1] = 0x45;
      memcpy(old, image(), sizeof(old));
      items[0].id     = "b";
      items[0].format = "core:b";
      register_items(items, 1);
      event_save_items_fill(false);
      CHECK(     save_item_files.num_orphans == 1
            && save_item_files.orphans[0].copy_only,
            "close_orphan: no old type's image");
      memset(wram, 0, sizeof(wram));
      memset(iram, 0, sizeof(iram));
      if (pass)
         t = close_at_join();
      /* A job the close's save started stays at its start. */
      held_start_fn = NULL;
      retro_atomic_store_release_int(&thread_start_hold, 1);
      autosave_deinit();
      CHECK(!autosave_state.num_retired, "close_orphan: a job not joined");
      CHECK(     save_files() && !save_item_files.num_orphans
            && !autosave_state.num_retired,
            "close_orphan: a job at the close, or the old image left");
      retro_atomic_store_release_int(&thread_start_hold, 0);
      if (t)
      {
         copy_rename(false);
         sthread_join(t);
      }
      jobs_done();
      CHECK(holds(srm_path, image(), 12), "close_orphan: new type not written");
      CHECK(     copies(BACKUPS, SAVE_BACKUP_CORE_CHANGED, NULL, 0) == 1
            && holding(BACKUPS, old, sizeof(old)) == 1
            && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
            && holding(BACKUPS, file, sizeof(file)) == 1,
            "close_orphan: a copy missing, twice or of the wrong image");
      /* Pass 1: the job pays the file's own debt first, from the file,
       * named too. */
      CHECK(     notices(MSG_SAVE_ITEM_TYPE_CHANGED) == 1 + pass
            && !recovered() && !errors(),
            "close_orphan: recovered, or not named once");
   }
}

/* Save RAM given back by an item that left while a job still copied
 * its file: the close joins the job, then its save writes the item's
 * last image and save RAM after it, the last image copied first;
 * nothing waits for a later write. */
static void test_given_back_close(void)
{
   static const unsigned char blank[12] = {0};
   unsigned char file[12];
   unsigned char last[12];
   bool main = false;
   struct retro_save_item items[1];
   sthread_t *t;

   start();
   legacy_size = 12;
   path_init_savefile_rtc(srm_path);
   fill_bytes(file, sizeof(file), 0x60);
   put(srm_path, file, sizeof(file));
   items[0]               = buffer_item("srm", srm_path);
   items[0].legacy_memory = RETRO_MEMORY_SAVE_RAM;
   register_items(items, 1);
   CHECK(event_load_save_files(false), "given_back_close: not loaded");
   memset(wram, 0, sizeof(wram));
   memset(iram, 0, sizeof(iram));
   copy_rename(true);
   save_files_copy_held(&main);
   CHECK(!main && one_job(), "given_back_close: no job");
   wait_copy_held();
   wram[0] = 0x51;
   memcpy(last, image(), sizeof(last));
   register_items(NULL, 0);
   event_save_items_fill(false);
   memset(legacy_ram, 9, sizeof(legacy_ram));
   t = close_at_join();
   autosave_deinit();
   CHECK(     !autosave_state.num_retired && holds(srm_path, blank, 12)
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1,
         "given_back_close: the job's image not landed at the join");
   save_files();
   copy_rename(false);
   sthread_join(t);
   jobs_done();
   CHECK(holds(srm_path, legacy_ram, 12) && !save_item_files.num_orphans,
         "given_back_close: save RAM or the last image left for later");
   CHECK(     copies(BACKUPS, SAVE_BACKUP_REASON_LAST, NULL, 0) == 2
         && copies(BACKUPS, SAVE_BACKUP_BLANKED, NULL, 0) == 1
         && holding(BACKUPS, file, sizeof(file)) == 1
         && copies(BACKUPS, SAVE_BACKUP_NOT_LOADED, NULL, 0) == 1
         && holding(BACKUPS, last, sizeof(last)) == 1 && !recovered()
         && !errors(),
         "given_back_close: a copy missing or twice, or recovered");
}

#endif

/* @name made a link to @to; false, said, where there are none */
static bool link_make(const char *to, const char *name)
{
#ifdef _WIN32
   (void)to;
   (void)name;
   puts("[skip] a lane with a symbolic link: none made on Windows");
   return false;
#else
   bool made;
   filestream_delete(name);
   made = symlink(to, name) == 0;
   CHECK(made, "no symbolic link made");
   return made;
#endif
}

/* A link to the save folder, outside it, and @file by it */
static bool link_folder(char *link, char *name, const char *file, size_t len)
{
   path_mkdir("cfg");
   strlcpy(link, dir_s, len);
   path_basedir(link);
   strlcat(link, "cfg/link", len);
   fill_pathname_join(name, link, file, len);
   return link_make(dir_s, link);
}

/* An item takes the file a card left by another name of it: a link to
 * the file (passes 0, 1) or to its folder, with no file there yet (2, 3).
 * The card's last image waits, or its writer is at the rename (1, 3). The
 * card itself goes on from that image; the core finds it in the file, and
 * no older one lands on what it saves. */
static void test_taken_by_link(bool core)
{
   static const unsigned char first[6]  = {1, 0, 0, 0, 0, 0};
   static const unsigned char newest[6] = {1, 7, 0, 0, 0, 0};
   static const unsigned char played[6] = {1, 7, 9, 0, 0, 0};
   char link[PATH_MAX_LENGTH];
   char by_dir[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 4; pass++)
   {
      bool slow        = (pass & 1) != 0;
      const char *name = pass < 2 ? b_sav : by_dir;
#ifndef HAVE_THREADS
      if (slow)
         continue;
#endif
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      if (pass < 2)
         put(a_sav, first, sizeof(first));
      if (!(pass < 2 ? link_make(a_sav, b_sav)
            : link_folder(link, by_dir, "a.sav", sizeof(link))))
         break;
      items[0] = card_item("card", a_sav);
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_ran();
#ifdef HAVE_THREADS
      if (slow && !start_autosave(false))
         return;
      if (slow)
         worker_rename(a_sav, 2);
#endif
      memcpy(card, newest, sizeof(card));
#ifdef HAVE_THREADS
      if (slow)
      {
         autosave_lock();
         autosave_unlock();
         wait_rename_held();
         join_before = rename_let_go;
      }
#endif
      items[0] = core ? core_item("card", name) : card_item("card", name);
      register_items(items, 1);
#ifdef HAVE_THREADS
      join_before = NULL;
#endif
      if (core)
      {
         CHECK(holds(a_sav, newest, sizeof(newest)),
               "taken_by_link: not the newest in the file for the core");
         put(name, core_save, sizeof(core_save));
      }
      else
      {
         memset(card, 0, sizeof(card));
         event_save_items_fill(false);
         CHECK(!memcmp(card, newest, sizeof(newest)),
               "taken_by_link: not filled from the newest image");
         memcpy(card, played, sizeof(card));
      }
#ifdef HAVE_THREADS
      if (slow)
         retired_release();
#endif
      save_files();
#ifdef HAVE_THREADS
      autosave_deinit();
#endif
      save_files();
      CHECK(holds(a_sav, core ? core_save : played, sizeof(played)),
            "taken_by_link: not the last save in the file");
      CHECK(!kept_files() && !notice_num,
            "taken_by_link: a needless copy or notice");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      filestream_delete(pass < 2 ? b_sav : link);
   }
   relaunch();
}

/* As test_core_takes_unwritten(), the card taking its own file by a link:
 * filled from the file, with its last image in one recovery file */
static void test_link_unwritten(void)
{
   static const unsigned char first[6]  = {1, 0, 0, 0, 0, 0};
   static const unsigned char newest[6] = {1, 7, 0, 0, 0, 0};
   static const unsigned char played[6] = {1, 0, 9, 0, 0, 0};
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      put(a_sav, first, sizeof(first));
      if (!link_make(a_sav, b_sav))
         break;
      items[0] = card_item("card", a_sav);
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_ran();
      memcpy(card, newest, sizeof(card));
      if (pass != 1)
         runloop_st.flags         |= RUNLOOP_FLAG_USE_SRAM;
      if (pass == 0)
         runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
      if (pass == 2)
         refuse_rename(a_sav);
      items[0] = card_item("card", b_sav);
      register_items(items, 1);
      runloop_st.save_load_hold    = 0;
      if (pass == 2)
         refuse_rename(NULL);
      event_save_items_fill(false);
      CHECK(!memcmp(card, first, sizeof(first)),
            "link_unwritten: not filled from the file");
      memcpy(card, played, sizeof(card));
      save_files();
      save_files();
      CHECK(     holds(a_sav, played, sizeof(played))
            && !save_item_files.num_orphans,
            "link_unwritten: over the card's save, or still waiting");
      CHECK(     kept_files() == 1
            && holding(BACKUPS, newest, sizeof(newest))
               + holding("cfg/recovery", newest, sizeof(newest)) == 1,
            "link_unwritten: not in one recovery file");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      filestream_delete(b_sav);
   }
   relaunch();
}

/* A core folder that is a link to the card's */
static void test_link_core_folder(void)
{
   static const char *const inc[] = {"*.bin", NULL};
   char link[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   unsigned char last[6];
   struct retro_save_item items[1];

   start();
   if (!link_folder(link, name, "card2.bin", sizeof(link)))
      return;
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   leave_waiting(last);
   items[0]          = core_item("cards", link);
   items[0].storage  = RETRO_SAVE_STORAGE_CORE_FOLDER;
   items[0].include  = inc;
   register_items(items, 1);
   CHECK(holds(card2_path, last, sizeof(last)),
         "link_core_folder: not in the file for the core");
   put(name, core_save, sizeof(core_save));
   save_files();
   CHECK(     holds(card2_path, core_save, sizeof(core_save))
         && !kept_files() && !notice_num,
         "link_core_folder: over the core's save, or a copy or notice");
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   filestream_delete(link);
   relaunch();
}

/* The card's file taken from loaded(), during the content load: by its own
 * name (passes 0, 1) or a link to it (2, 3), by the core (1, 3) or the
 * card. The save it was filled from stays, and is what is read. */
static void test_taken_in_loaded(void)
{
   struct retro_save_item items[1], again[1];
   unsigned pass;

   for (pass = 0; pass < 4; pass++)
   {
      const char *name = pass & 2 ? b_sav : a_sav;
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      put(a_sav, "FIRST!", 6);
      if ((pass & 2) && !link_make(a_sav, b_sav))
         break;
      legacy_size       = 12;
      path_init_savefile_rtc(srm_path);
      put(srm_path, "ABCDEFGHIJKL", 12);
      items[0]          = card_item("card", a_sav);
      again[0]          = pass & 1 ? core_item("card", name)
                                   : card_item("card", name);
      rereg_items       = again;
      rereg_n           = 1;
      loaded_reregister = true;
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_fill(false);
      CHECK(!loaded_reregister && !memcmp(card, "FIRST!", 6),
            "taken_in_loaded: not filled from the file");
      save_files();
      CHECK(     holds(a_sav, "FIRST!", 6)
            && holds(srm_path, "ABCDEFGHIJKL", 12)
            && !kept_files() && !notice_num,
            "taken_in_loaded: a save changed, or a copy or notice");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      filestream_delete(b_sav);
   }
   relaunch();
}

/* As above from retro_unserialize(), the state's older bytes being in the
 * card by then: the newest save is in one place, its file or a copy or a
 * recovery file, whichever name takes it, and the card goes on from its
 * file. It leaves in the load, or before it, its write refused (4 to 7). */
static void test_taken_in_unserialize(void)
{
   static const unsigned char newest[6] = {1, 7, 0, 0, 0, 0};
   static const unsigned char state[6]  = {1, 2, 0, 0, 0, 0};
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 8; pass++)
   {
      const char *name = pass & 2 ? b_sav : a_sav;
      bool left        = pass >= 4;
      start();
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      put(a_sav, "FIRST!", 6);
      if ((pass & 2) && !link_make(a_sav, b_sav))
         break;
      items[0] = card_item("card", a_sav);
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_ran();
      memcpy(card, newest, sizeof(card));
      if (left)
      {
         register_items(NULL, 0);
         refuse_rename(a_sav);
      }
      event_save_items_back_begin(true);
      event_flush_save_items(true, RETRO_SAVE_COMPRESSION_OFF,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
      event_save_items_back_take();
      refuse_rename(NULL);
      memcpy(card, state, sizeof(card));
      items[0] = pass & 1 ? core_item("card", name) : card_item("card", name);
      register_items(items, 1);
      event_save_items_back_put(true);
      event_save_items_fill(false);
      CHECK(  holds(a_sav, newest, sizeof(newest))
            + holding(BACKUPS, newest, sizeof(newest))
            + holding("cfg/recovery", newest, sizeof(newest)) == 1,
            "taken_in_unserialize: the newest save not in one place");
      /* Pass 0: the same card, at its file, as it was */
      CHECK(!pass || (pass & 1) || holds(a_sav, card, sizeof(card)),
            "taken_in_unserialize: not filled from the file");
      CHECK(kept_files() == (pass ? 1 : 0),
            "taken_in_unserialize: a needless copy");
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      filestream_delete(b_sav);
   }
   relaunch();
}

/* A name is resolved only at a registration that takes a new one while an
 * image waits: once each */
/* An item at the .srm by a link, registered before the save file list is
 * made (pass 0) or after the load (1), the memory never named: the item's
 * save is the one in the file. Once it left, the memory goes over it with
 * a copy kept. A core's folder that holds the .srm by a link leaves it to
 * the memory (2). */
static void test_slot_linked(void)
{
   static const unsigned char mine[6] = {5, 6, 7, 8, 9, 1};
   unsigned char last[6];
   char link[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;

   for (pass = 0; pass < 3; pass++)
   {
      start();
      if (!link_folder(link, name, "game.srm", sizeof(link)))
         break;
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      legacy_size       = 12;
      put(srm_path, "FIRST!", 6);
      items[0]          = card_item("card", name);
      if (pass == 2)
      {
         items[0]         = core_item("cards", link);
         items[0].storage = RETRO_SAVE_STORAGE_CORE_FOLDER;
      }
      if (pass != 1)
         register_items(items, 1);
      path_init_savefile_rtc(srm_path);
      event_load_save_files(false);
      event_save_items_ran();
      if (pass == 1)
      {
         register_items(items, 1);
         event_save_items_fill(false);
      }
      CHECK(pass == 2 || !memcmp(card, "FIRST!", 6),
            "slot_linked: not filled from the .srm");
      memcpy(card, mine, sizeof(card));
      legacy_ram[0]     = 9;
      save_files();
      CHECK(holds(srm_path, pass == 2 ? legacy_ram : mine,
               pass == 2 ? 12 : sizeof(mine)),
            "slot_linked: not the save of the file's owner");
      save_files();
      CHECK(holds(srm_path, pass == 2 ? legacy_ram : mine,
               pass == 2 ? 12 : sizeof(mine)) && !kept_files()
            && !notice_num,
            "slot_linked: written over later, or a copy or notice");
      if (pass != 2)
      {
         card[0]        = 6;
         memcpy(last, card, sizeof(last));
         register_items(NULL, 0);
         legacy_ram[0]  = 10;
         save_files();
         CHECK(holds(srm_path, legacy_ram, 12),
               "slot_linked: the memory given back is not saved");
         CHECK(holding(BACKUPS, last, sizeof(last))
                  + holding("cfg/recovery", last, sizeof(last)) == 1,
               "slot_linked: not one copy of the item's last save");
      }
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      filestream_delete(link);
   }
   relaunch();
}

/* A close: the save of the files, retro_unload_game(), where the core
 * writes @data to @path itself unless NULL, and the last write */
static void close_content(const char *path, const void *data, unsigned len)
{
#ifdef HAVE_THREADS
   autosave_deinit();
#endif
   save_files();
   event_save_items_unloading(true, false);
   if (path)
      put(path, data, len);
   event_save_items_final(true, false, false);
}

/* Content whose .srm, or .rtc with @rtc, an item has: by its own name, or
 * by a link with @linked. No item names the memory, which the core reports
 * only after the load, blank (@when 0), by the load but after the
 * registration (1), or first (2); at 3 the item comes after the load.
 * The memory, or NULL where no link can be made; @path is its file. */
static unsigned char *slot_kept_start(bool rtc, bool linked, unsigned when,
      char *path)
{
   static char link[PATH_MAX_LENGTH];
   static char name[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned char *mem = rtc ? rtc_ram : legacy_ram;
   size_t len         = rtc ? sizeof(rtc_ram) : 12;

   start();
   strlcpy(path, srm_path, PATH_MAX_LENGTH);
   if (rtc)
   {
      path_remove_extension(path);
      strlcat(path, ".rtc", PATH_MAX_LENGTH);
   }
   strlcpy(name, path, sizeof(name));
   if (linked && !link_folder(link, name, path_basename(path), sizeof(link)))
      return NULL;
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   legacy_size       = 12;
   no_ram            = rtc || when < 2;
   late_rtc          = rtc && when >= 2;
   put(path, "ABCDEFGHIJKL", (unsigned)len);
   path_init_savefile_rtc(srm_path);
   items[0]          = buffer_item("b", name);
   if (when != 3)
      register_items(items, 1);
   if (when)
   {
      no_ram         = rtc;
      late_rtc       = rtc;
   }
   event_load_save_files(false);
   event_save_items_ran();
   no_ram            = rtc;
   late_rtc          = rtc;
   if (when == 3)
   {
      register_items(items, 1);
      event_save_items_fill(false);
   }
   else if (!when)
      memset(mem, 0, len);
   CHECK(!when || !memcmp(mem, "ABCDEFGHIJKL", len),
         "slot_kept: not loaded");
   return mem;
}

static void slot_kept_end(void)
{
   char link[PATH_MAX_LENGTH];
   relaunch();
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   strlcpy(link, dir_s, sizeof(link));
   path_basedir(link);
   strlcat(link, "cfg/link", sizeof(link));
   filestream_delete(link);
}

/* A LOAD_FILES that reads nothing, loading being off (pass 1) or the file
 * gone (2), leaves what was played to be recovered */
static void test_slot_kept_load_files(void)
{
   char path[PATH_MAX_LENGTH];
   unsigned pass;
   for (pass = 0; pass < 6; pass++)
   {
      unsigned char now[12];
      if (!slot_kept_start(false, pass >= 3, 1, path))
         return;
      legacy_ram[0] = 9;
      memcpy(now, legacy_ram, 12);
      if (pass % 3 == 1)
         event_load_save_files(true);
      else if (pass % 3 == 2)
      {
         filestream_delete(srm_path);
         event_load_save_files(false);
      }
      close_content(NULL, NULL, 0);
      CHECK(     holding(BACKUPS, now, 12) + holding("cfg/recovery", now, 12)
               == 1
            && notices(MSG_SAVE_WRITE_RECOVERED) == 1,
            "slot_kept_load_files: what was played is lost");
      slot_kept_end();
   }
}

/* The item's own last image goes to a recovery file too, as no copy of
 * its file can be made (pass 0), nor at first with other bytes than the
 * memory (1), or as the write fails (2): neither takes the other's place */
static void test_slot_kept_beside(void)
{
   unsigned char file[12], other[16];
   struct retro_save_item items[1];
   unsigned pass;

   fill_bytes(file, sizeof(file), 0xb0);
   fill_bytes(other, sizeof(other), 0xd0);
   for (pass = 0; pass < 6; pass++)
   {
      start();
      path_mkdir(BLK);
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      no_ram      = true;
      legacy_size = 12;
      put(blk_srm, file, sizeof(file));
      path_init_savefile_rtc(blk_srm);
      items[0]    = buffer_item("b", blk_srm);
      if (pass >= 3)
         items[0].flags = RETRO_SAVE_FLAG_UNLOAD_WRITES;
      register_items(items, 1);
      event_load_save_files(false);
      event_save_items_ran();
      no_ram      = false;
      if (pass % 3 == 2)
         refuse_rename(blk_srm);
      else
      {
         put(blk_srm, other, sizeof(other));
         block_copies(true);
      }
      wram[0]     = 1;
      memcpy(legacy_ram, image(), 12);
      if (pass % 3 == 0)
         save_unsynced();
      legacy_ram[1] ^= 0x55;
      wram[2]     = 3;
      close_content(NULL, NULL, 0);
      CHECK(     holding("cfg/recovery", image(), 12)
                  + holding(BLK "/backups", image(), 12)
            && holding("cfg/recovery", legacy_ram, 12)
                  + holding(BLK "/backups", legacy_ram, 12),
            "slot_kept_beside: the item's or the memory's image lost");
      CHECK(notices(MSG_SAVE_WRITE_RECOVERED), "slot_kept_beside: not told");
      refuse_rename(NULL);
      block_copies(false);
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   }
   relaunch();
}

/* Saves off (pass 0, 1): the item's image and that memory go to a file
 * each, once, also when a save retired the memory before (1). Held (2),
 * or before the first frame (3), neither does. */
static void test_slot_kept_saves_off(void)
{
   char path[PATH_MAX_LENGTH];
   unsigned pass;
   for (pass = 0; pass < 4; pass++)
   {
      unsigned want = pass < 2 ? 1 : 0;
      if (!slot_kept_start(false, false, 1, path))
         return;
      if (pass == 1)
         save_files();
      runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
      if (pass < 2)
         event_seed_recovered_save_files();
      else if (pass == 2)
         runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
      wram[0]           = 0x51;
      legacy_ram[0]     = 9;
      event_recover_save_files(true);
      event_save_items_unloading(pass == 2, pass != 2);
      event_save_items_final(pass == 2, false, pass != 2);
      runloop_st.save_load_hold = 0;
      CHECK(     holding("cfg/recovery", image(), 12) == want
            && holding("cfg/recovery", legacy_ram, 12) == want
            && recovered() == 2 * want && !holding(BACKUPS, legacy_ram, 12)
            && !holds(path, legacy_ram, 12) && !holds(path, image(), 12),
            "slot_kept_saves_off: not a file each, or a needless one");
      slot_kept_end();
   }
}

/* No memory to look for the link at the registration, from each of its
 * names in turn, the item's and the slot's: the next finds it, so save RAM
 * is not written over the core's own save */
static void test_slot_link_no_memory(void)
{
   char link[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   unsigned left = 0;
   for (pass = 0; !left; pass++)
   {
      start();
      if (!link_folder(link, name, "game.srm", sizeof(link)))
         return;
      runloop_st.flags     |= RUNLOOP_FLAG_USE_SRAM;
      legacy_size           = 12;
      put(srm_path, "ABCDEFGHIJKL", 12);
      path_init_savefile_rtc(srm_path);
      event_load_save_files(false);
      items[0]              = card_item("c", name);
      items[0].storage      = RETRO_SAVE_STORAGE_CORE_FILE;
      items[0].segments     = NULL;
      items[0].num_segments = 0;
      fail_malloc_after     = pass;
      fail_malloc_size      = PATH_MAX_LENGTH;
      register_items(items, 1);
      left                  = fail_malloc_after;
      fail_malloc_size      = 0;
      register_items(items, 1);
      put(srm_path, "CORECORECORE", 12);
      legacy_ram[0]         = 9;
      save_files();
      CHECK(holds(srm_path, "CORECORECORE", 12),
            "slot_link_no_memory: save RAM written over the core's save");
      slot_kept_end();
   }
   CHECK(pass > 2, "slot_link_no_memory: the slot's name not looked up");
}

/* A list made anew holds other files: the item's link is looked for again,
 * and is not that of the slot now in its place */
static void test_slot_link_new_list(void)
{
   char link[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   char other[PATH_MAX_LENGTH];
   struct retro_save_item items[1];
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      start();
      if (!link_folder(link, name, "game.srm", sizeof(link)))
         return;
      fill_pathname_join(other, dir_s, "other.srm", sizeof(other));
      runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
      legacy_size       = 12;
      path_init_savefile_rtc(pass ? other : srm_path);
      items[0]          = buffer_item("b", name);
      register_items(items, 1);
      path_deinit_savefile();
      path_init_savefile_new();
      path_init_savefile_rtc(pass ? srm_path : other);
      event_load_save_files(false);
      wram[0]           = 5;
      legacy_ram[0]     = 9;
      save_files();
      CHECK(holds(srm_path, image(), 12),
            "slot_link_new_list: the item's file is not the item's");
      CHECK(pass || holds(other, legacy_ram, 12),
            "slot_link_new_list: the new slot not written");
      slot_kept_end();
   }
}

/* The last image of a netplay session's item, whose folder the first
 * write makes, is in the file for a core that names it by a link */
static void test_session_folder_linked(void)
{
   static const unsigned char newest[6] = {1, 7, 0, 0, 0, 0};
   static const char *const file        = ".netplay/outside/0badf00d/x.sav";
   char link[PATH_MAX_LENGTH];
   char name[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   struct retro_save_item items[1];

   start();
   if (!link_folder(link, name, file, sizeof(link)))
      return;
   fill_pathname_join(path, dir_s, file, sizeof(path));
   runloop_st.flags |= RUNLOOP_FLAG_USE_SRAM;
   items[0]          = card_item("card", path);
   register_items(items, 1);
   event_load_save_files(false);
   event_save_items_ran();
   memcpy(card, newest, sizeof(card));
   items[0]          = core_item("card", name);
   register_items(items, 1);
   CHECK(holds(path, newest, sizeof(newest)),
         "session_folder: the last image not in the file for the core");
   put(name, core_save, sizeof(core_save));
   save_files();
   CHECK(     holds(path, core_save, sizeof(core_save))
         && !kept_files() && !notice_num,
         "session_folder: over the core's save, or a copy or notice");
   runloop_st.flags &= ~RUNLOOP_FLAG_USE_SRAM;
   filestream_delete(path);
   while (strlen(path) > strlen(dir_s) + 1)
   {
      path_rmdir(path);
      path_parent_dir(path, strlen(path));
      path[strlen(path) - 1] = '\0';
   }
   filestream_delete(link);
   relaunch();
}

static void test_set_home(const char *home)
{
#ifdef _WIN32
   char var[PATH_MAX_LENGTH];
   snprintf(var, sizeof(var), "HOME=%s", home);
   _putenv(var);
#else
   setenv("HOME", home, 1);
#endif
}

/* A file in a netplay session's folder keeps its name there when the home
 * is elsewhere the next time */
static void test_session_name_home(void)
{
   static const char *const homes[] = { "/homes/one", "/homes/two" };
   char home[PATH_MAX_LENGTH];
   char buf[PATH_MAX_LENGTH];
   char *path[2];
   unsigned i;
   strlcpy(home, getenv("HOME") ? getenv("HOME") : "", sizeof(home));
   for (i = 0; i < 2; i++)
   {
      snprintf(buf, sizeof(buf), "%s/cards/cart.sav", homes[i]);
      path[i] = strdup(buf);
      test_set_home(homes[i]);
      CHECK(save_items_session_name(&path[i], dir_s, buf),
            "session_name_home: no name");
   }
   CHECK(string_is_equal(path[0], path[1]),
         "session_name_home: another name in another home");
   test_set_home(home);
   free(path[0]);
   free(path[1]);
}

static void test_names_resolved(void)
{
   struct retro_save_item items[2];

   start();
   put(a_sav, "FIRST!", 6);
   put(b_sav, "SECOND", 6);
   items[0] = card_item("card", a_sav);
   register_items(items, 1);
   event_load_save_files(false);
   resolves = 0;
   items[1] = core_item("core", card2_path);
   register_items(items, 2);
   CHECK(!resolves, "names_resolved: with nothing waiting");
   items[0].path = b_sav;
   register_items(items, 2);
   CHECK(resolves == 2 && save_item_files.num_orphans == 1,
         "names_resolved: not once for the card and its new name");
   resolves = 0;
   register_items(items, 2);
   event_save_items_fill(false);
   CHECK(!resolves && !memcmp(card, "SECOND", 6),
         "names_resolved: with no new name, or in a fill");

   start();
   path_init_savefile_rtc(srm_path);
   items[0] = card_item("card", a_sav);
   register_items(items, 2);
   event_load_save_files(false);
   resolves = 0;
   register_items(items, 2);
   CHECK(!save_item_slot_held(0) && !resolves,
         "names_resolved: again for the .srm");
   relaunch();
}

#if !defined(_WIN32) && !defined(__APPLE__)
/* Two files whose names differ by case: with the saves held as the core
 * takes one, the other's image still reaches its own file */
static void test_other_case_held(void)
{
   char other[PATH_MAX_LENGTH];
   unsigned char last[6];
   struct retro_save_item items[1];

   fill_pathname_join(other, dir_s, "CARD2.BIN", sizeof(other));
   start();
   runloop_st.flags         |= RUNLOOP_FLAG_USE_SRAM;
   put(other, "OTHER", 5);
   leave_waiting(last);
   runloop_st.save_load_hold = SAVE_LOAD_HOLD_CLOUD_SYNC;
   items[0]                  = core_item("core", other);
   register_items(items, 1);
   runloop_st.save_load_hold = 0;
   save_files();
   CHECK(     holds(card2_path, last, sizeof(last))
         && holds(other, "OTHER", 5) && !kept_files() && !notice_num,
         "other_case_held: not in its own file, or a copy or notice");
   runloop_st.flags         &= ~RUNLOOP_FLAG_USE_SRAM;
   relaunch();
}
#endif

int main(void)
{
   char cwd[PATH_MAX_LENGTH];
#ifdef HAVE_THREADS
   if (!retro_eventcount_init(&wait_ec))
      return 2;
#endif
   strlcpy(cwd, ".", sizeof(cwd));
   path_resolve_realpath(cwd, sizeof(cwd), false);
   fill_pathname_join(dir_s, cwd, DIR_S, sizeof(dir_s));
   if (!path_mkdir(dir_s))
   {
      puts("FAIL save_items_io_test: no run folder");
      return 1;
   }
   fill_pathname_join(srm_path, dir_s, "game.srm", sizeof(srm_path));
   fill_pathname_join(backups_dir, dir_s, "backups", sizeof(backups_dir));
   fill_pathname_join(flash_path, dir_s, "game.flash", sizeof(flash_path));
   fill_pathname_join(card_path, dir_s, "card.bin", sizeof(card_path));
   fill_pathname_join(cart_path, dir_s, "cart.sav", sizeof(cart_path));
   fill_pathname_join(sav_path, dir_s, "game.sav", sizeof(sav_path));
   fill_pathname_join(size_path, dir_s, "size.srm", sizeof(size_path));
   fill_pathname_join(b_path, dir_s, "b.srm", sizeof(b_path));
   fill_pathname_join(core_path, dir_s, "core.dat", sizeof(core_path));
   fill_pathname_join(eep_path, dir_s, "game.eep", sizeof(eep_path));
#if defined(_WIN32) && !defined(_XBOX)
   if (deep_item_want(dir_s, strlen(dir_s)) <= (long)strlen(dir_s) + 4)
   {
      puts("FAIL save_items_io_test: run folder too long");
      return 1;
   }
#endif
   fill_pathname_join(card2_path, dir_s, "card2.bin", sizeof(card2_path));
   fill_pathname_join(old_srm, dir_s, "old.srm", sizeof(old_srm));
   fill_pathname_join(a_sav, dir_s, "a.sav", sizeof(a_sav));
   fill_pathname_join(b_sav, dir_s, "b.sav", sizeof(b_sav));
   fill_pathname_join(blk_srm, dir_s, "blk", sizeof(blk_srm));
   fill_pathname_join(blk_flash, blk_srm, "game.flash", sizeof(blk_flash));
   fill_pathname_join(blk_srm, blk_srm, "game.srm", sizeof(blk_srm));

   test_write_on_difference();
   test_untouched_buffer_no_file();
   test_raw_by_default();
   test_legacy_retired();
   test_load_prefix_and_cut();
   test_blob();
   test_blob_reregister_refused();
   test_blob_no_callbacks();
   test_told_no_memory();
   test_memory_size();
   test_blob_unsaved_logged();
   test_tail_written_back();
   test_port_move_tail();
   test_storage_change_tail();
   test_flag_change_tail();
   test_close_no_memory_tail();
   test_cut_no_memory_tail();
   test_cut_no_memory_kept();
   test_reshape();
   test_exact_size_cut_after_copy();
   test_rzip_read();
   test_save_files_pending_grow();
   test_untouched_pending_grow();
   test_tail_no_memory();
   test_close_pending_grow();
   test_reshapes_before_fill();
   test_cut_before_fill();
   test_grow_told();
   test_loaded();
   test_port_move();
   test_blob_reregister_taken();
   test_reregister_in_callback();
   test_blob_leaves();
   test_blob_load_drops();
   test_given_back_saved();
   test_given_back_shorter();
   test_given_back_unsized();
   test_left_out_item_gives_back();
   test_left_out_no_image();
   test_left_out_keeps_held();
   test_left_out_copies_srm();
   test_left_out_at_fill_copies_srm();
   test_left_out_in_load_no_copy();
   test_left_out_taken_copies_srm();
   test_given_back_copies_srm();
   test_given_back_before_fill();
   test_given_back_at_srm();
   test_given_back_item_returns();
   test_reported_at_fill();
   test_left_late_copied();
   test_old_file_unlisted();
   test_legacy_load();
   test_legacy_unreadable();
   test_legacy_raw();
   test_legacy_newer();
   test_item_at_srm_load();
   test_item_at_memory_file();
   test_legacy_newer_written();
   test_legacy_reregister();
   test_legacy_paths();
   test_late_loaded();
   test_loaded_reregister_moves();
   test_left_out_back();
   test_orphans();
   test_orphan_core_folder();
#if !defined(_WIN32) && !defined(__APPLE__)
   test_orphan_core_other_case();
#endif
   test_orphan_core_after_close();
   test_core_takes_waiting();
   test_core_takes_unwritten();
   test_core_takes_untouched();
   test_core_takes_changed_elsewhere();
   test_core_takes_refused();
   test_core_takes_owed();
   test_core_takes_older_memory();
   test_not_loaded_unsized_close();
   test_core_takes_in_blob_load();
   test_late_fill();
   test_orphan_no_memory();
   test_orphan_waits_for_copy();
   test_orphan_lands_after_given_back();
   test_orphan_held_file_kept();
   test_orphan_failed_gives_back();
   test_orphan_no_file_waits();
   test_orphan_no_file_close();
   test_orphan_no_file_one_image();
   test_orphan_no_file_told();
   test_same_name_bounded();
   test_same_name_cut();
   test_orphan_left_told_next_load();
   test_waiting_taken_core_owned();
   test_orphan_recovered_unwritten();
   test_item_scheme_folder();
   test_final_write();
   test_final_write_synced();
   test_close_while_held_writes_nothing();
   test_final_write_saves_off();
   test_final_write_saves_off_departed();
   test_final_write_saves_off_no_frame();
   test_final_write_saves_off_type_no_frame();
   test_set_in_unload();
   test_cut_in_unload();
   test_unload_set_frozen();
   test_unload_set_keeps_buffer();
   test_deinit_set_ignored();
   test_snapshot_close_unthreaded();
   test_unthreaded_kept_across_frames();
   test_loaded_kept();
   test_close_aside();
   test_close_aside_one_take();
   test_close_aside_refused();
   test_aside_no_copy();
   test_aside_found_synced();
   test_suspend_aside();
   test_save_no_image();
   test_close_unfilled();
   test_type_change_copy_named();
   test_same_name_two_folders();
   test_waiting_refused();
   test_refused_kept();
   test_waiting_untouched();
   test_type_change_waiting();
   test_type_change_registered_again();
   test_type_back();
   test_type_change_untouched();
   test_waiting_untouched_larger();
   test_type_change_nowhere();
   test_two_types_one_notice();
   test_type_change_nowhere_gone();
   test_type_change_empty_between();
   test_type_record_gap();
   test_type_record_kept();
   test_type_record_never_filled();
   test_type_record_written_between();
   test_type_record_cut_append();
   test_type_record_cut_resized();
   test_type_record_exact_cut_record();
   test_type_record_exact_at_cut_other_id();
   test_exact_gives_up_kept_cut();
   test_exact_drop_copied();
   test_exact_drop_copied_compressed();
   test_exact_tail_stays_given_up();
   test_exact_tail_left_and_back();
   test_type_record_exact_cut();
   test_type_record_image_back();
   test_type_record_storage();
   test_type_record_relaunch();
   test_type_record_debt_behind_image();
   test_type_record_unread();
   test_type_record_other_file();
   test_refused_twice();
   test_type_change_twice();
   test_type_change_blob_gone();
   test_type_change_no_memory();
   test_type_change_uncopied_once();
   test_orphan_no_memory_type_change();
   test_kept_move_type_change();
   test_refused_before_fill();
   test_ownership_patterns();
#ifdef HAVE_THREADS
   test_live_off_thread();
#endif
   test_live_while_leaving();
   test_ownership();
   test_refused();
   test_noload_item_copied_first();
   test_unreadable_file();
   test_save_write_fails();
   test_fill_waits_for_hold();
   test_saves_off_late_item();
   test_saves_off_given_back();
   test_saves_off_shared_path();
   test_saves_off_untouched_beside();
   test_saves_off_left_out_image();
   test_saves_off_left_out_kept();
   test_saves_off_core_owned_leaves();
   test_saves_off_departed();
   test_saves_off_live_synced();
   test_saves_off_item_recovered_once();
   test_item_recovery_announced();
   test_item_empty_at_load();
   test_blanked_item_copied();
   test_item_write_keeps_old_on_failed_rename();
   test_item_changed_elsewhere();
   test_item_flush_points();
   test_explicit_write_fails_reply();
   test_state_load_backs_up_item();
   test_item_cut_noticed();
   test_item_held_unsynced();
   test_item_held_close();
   test_items_held_one_notice();
   test_items_held_final_one_notice();
   test_item_held_unwritable();
   test_held_named_flush();
   test_ram_item_held_one_notice();
   test_item_held_said();
   test_item_memory_said();
   test_ram_memory_item_held_said();
#ifdef HAVE_THREADS
   test_autosave_item();
   test_item_held_worker();
   test_held_named_close();
   test_items_held_two_checks();
   test_generation();
   test_generation_stuck();
   test_generation_resized();
   test_generation_stuck_untouched();
   test_blob_autosave_unsaved();
   test_snapshot_wait();
   test_snapshot_cap();
   test_settle_burst();
   test_settle_changed_asked();
   test_settle_asked_rest();
   test_settle_mid_save();
   test_settle_cap_backup();
   test_settle_cap_backup_once();
   test_settle_cap_backup_torn();
   test_settle_stopped_resized();
   test_settle_cap_backup_quiet_end();
   test_settle_cap_quiet_end_failed();
   test_settle_cap_backup_next_wait();
   test_settle_cap_saved_in_wait();
   test_settle_cap_torn_save_restart();
   test_settle_restart_from_off();
   test_settle_cap_then_close();
   test_settle_cap_orphan();
   test_settle_handed_finished();
   test_settle_main_write_newer();
   test_settle_cap_saved_unchanged();
   test_settle_restart_torn_file();
   test_settle_restart_on_missed();
   test_settle_cap_replaced_outside();
   test_settle_cap_failed_save();
   test_settle_cap_save_in_commit();
   test_settle_cap_backup_took_image();
   test_settle_frames();
   test_settle_busy();
   test_settle_cap();
   test_settle_off();
   test_settle_retry();
   test_settle_flush();
   test_snapshot_reregister();
   test_start_after_empty();
   test_start_retry();
   test_empty_retry();
   test_load_files_mid_session();
   test_start_retry_settings();
   test_start_late_unwritten();
   test_item_save_files_mid_worker_write();
   test_item_writer_retired_at_set();
   test_core_takes_from_writer();
   test_item_back_beside_writer();
   test_core_takes_in_final_load();
   test_item_worker_flush();
   test_fill_beside_flush();
   test_refused_final_progress();
   test_refused_landed_progress();
   test_worker_cut_stays_owed();
   test_worker_beside_other_copy();
   test_worker_warns_once();
   test_main_cut_stays_owed();
   test_late_memory_no_worker();
   test_late_memory_unsized_start();
   test_retire_without_join();
   test_retire_no_memory();
   test_retired_then_new_item();
   test_save_files_hands_to_retired();
   test_explicit_save_refused_retired();
   test_explicit_save_same_retired();
   test_explicit_save_orphan_retired();
   test_left_out_back_retired();
   test_retired_other_spelling();
   test_waiting_image();
   test_waiting_other_spelling();
   test_retired_type_change();
   test_two_type_changes_retired();
   test_flag_change_tail_worker();
   test_copy_owed_again();
   test_copy_then_cut();
   test_retired_copy_passes();
   test_save_files_retired_copy();
   test_reap_before_fill();
   test_retired_take_refused();
   test_given_back_unsized_worker();
   test_ownership_retired();
   test_given_back_held();
   test_explicit_save_given_back();
   test_explicit_save_late_memory();
   test_given_back_state_load();
   test_cut_owed_during_claim();
   test_item_write_hands_to_worker();
   test_item_write_synced_drops_end();
   test_item_write_hands_to_worker_changed();
   test_hand_off_both_slots_out();
   test_item_write_cut_unpaid_stays();
   test_given_back_autosave();
   test_given_back_reinit();
   test_given_back_reinit_subsystem();
   test_given_back_starts_clear();
   test_given_back_deinit();
   test_given_back_returns_worker();
   test_left_out_worker_keeps_held();
   test_left_out_no_memory_keeps_held();
   test_left_out_no_memory_worker_keeps_held();
   test_moved_item_keeps_held();
   test_moved_item_worker_keeps_held();
   test_moved_item_mid_write();
   test_moved_item_same_bytes();
   test_hold_makes_own_file();
   test_found_notice_held_elsewhere();
   test_aside_same_bytes_one_file();
   test_aside_keeps_to_its_own();
   test_two_writers_one_name();
   test_held_file_read_outside_hold();
   test_slot_writer_files_bounded();
   test_moved_item_kept_flush();
   test_slot_worker_era();
   test_hold_eras();
   test_same_name_recovery();
   test_same_name_own_files();
   test_left_out_at_fill_worker();
   test_cut_owed_inside_copy();
   test_refused_image_keeps_type_debt();
   test_type_changes_after_owing();
   test_type_change_copy_named_worker();
   test_type_change_waiting_worker();
   test_type_change_left_again();
   test_type_record_retired();
   test_type_record_cut_final();
   test_type_record_kept_worker();
   test_waiting_refused_worker();
   test_tail_written_back_worker();
   test_cut_no_memory_kept_worker();
   test_exact_size_cut_after_copy_worker();
   test_close_pending_grow_worker();
   test_port_move_worker();
   test_reregister_in_generation();
   test_blob_leaves_worker();
   test_unreadable_file_worker();
#endif
   test_type_record_keeps_held();
   test_type_change_uncopied();
#ifdef HAVE_THREADS
   test_item_in_place_worker();
   test_item_long_name();
   test_item_worker_failed_rename();
   test_item_changed_elsewhere_worker();
   test_item_main_write_landed();
   test_item_flush_points_worker();
   test_state_load_backs_up_item_worker();
   test_flush_both_slots_out();
   test_flush_both_out_same();
   test_flush_kept_no_memory();
   test_flush_kept_load_no_memory();
   test_flush_both_out_grown();
   test_flush_both_out_torn();
   test_flush_kept_torn();
   test_flush_torn_aside_same();
   test_flush_aside_carried();
   test_flush_aside_after_newer();
   test_flush_aside_check_quiet();
   test_flush_aside_own_place();
   test_flush_aside_paid();
   test_flush_aside_paid_refused();
   test_flush_aside_paid_same();
   test_flush_aside_no_name();
   test_flush_aside_newer_fails();
   test_type_record_leaves();
   test_state_load_backs_up_item_retired();
   test_snapshot_close();
   test_snapshot_close_copy_failed();
   test_autosave_stopped_kept();
   test_stopped_kept_frames();
   test_stopped_reshaped();
   test_stopped_grown();
   test_stopped_grown_saving();
   test_stopped_leave_saving();
   test_state_load_saving_queued();
   test_state_load_queued_main_write();
   test_state_load_snapshot_main_write();
   test_state_load_taken_main_write();
   test_state_load_copied_main_write();
   test_state_load_copying_synced();
   test_state_load_copying_refused();
   test_state_load_copying_kept_end();
   test_state_load_unpaid_synced();
   test_state_load_unpaid_synced_told();
   test_item_aside_retired_landed();
   test_state_load_unpaid_retired();
   test_item_aside_kept_unsynced();
   test_item_keep_aside_kept();
   test_item_aside_second_suspend();
   test_item_aside_two_handed();
   test_item_aside_newer_fails();
   test_item_aside_waits_kept();
   test_item_aside_then_keep();
   test_item_keep_aside_handed();
   test_item_aside_failed_torn();
   test_item_keep_aside_failed_torn();
   test_state_load_lent_untouched();
   test_loaded_kept_worker();
   test_snapshot_close_newest();
   test_snapshot_close_owed();
   test_snapshot_close_superseded();
   test_snapshot_close_main_settled();
   test_snapshot_close_reissue_failed();
   test_snapshot_close_handed_worker();
   test_snapshot_close_handed_retired();
   test_snapshot_close_refused_retired();
   test_state_load_after_retired();
   test_state_load_after_retired_waiting();
   test_state_load_saving_retired();
   test_close_aside_stopped();
   test_unload_adds_flag_stopped();
   test_close_aside_untouched();
   test_close_aside_exact_tail();
#endif
   test_close_aside_saved();
   test_close_aside_unsaved();
   test_state_load_saving();
   test_state_load_saving_puts_back();
#ifdef HAVE_THREADS
   test_state_load_saving_kept_flush();
#endif
   test_state_load_puts_back();
   test_leave_saving_backed_up();
   test_unload_saving_backed_up();
#ifdef HAVE_THREADS
   test_close_aside_saved_worker();
#endif
   test_item_in_place_failed_then();
   test_item_no_room();
   test_copy_off_main();
   test_copy_job_torn();
#ifdef HAVE_THREADS
   test_copy_job_handoff();
   test_copy_job_done();
   test_copy_job_held();
   test_copy_made_after_held();
   test_copy_failed_hands_writer();
   test_cut_hand_failing();
   test_copy_jobs_held_one_notice();
   test_close_joins_copy();
   test_copy_job_start_fails();
   test_worker_woken_for_copy();
   test_type_change_copy_job();
   test_worker_held();
   test_copy_job_then_worker();
   test_state_load_job_borrow();
   test_job_borrow_no_memory();
   test_type_change_job_borrow();
   test_handed_aside();
   test_state_load_job_recovered();
   test_copy_job_closed_writer();
   test_type_job_gives_back();
   test_handed_aside_unsynced();
   test_type_change_while_job_runs();
   test_orphan_while_job_runs();
   test_refused_hand_suspended();
   test_type_changes_each_told();
   test_state_load_job_later();
   test_replay_job_later();
   test_job_later_copy_failed();
   test_job_later_put_back();
   test_type_change_job_later();
   test_refused_lent_to_job();
   test_copy_job_after_written();
   test_ownership_copy_job();
   test_copy_failed_again();
   test_copy_job_fails_handed();
   test_orphan_job_fails_handed();
   test_type_change_retired_busy();
   test_retired_owes_and_type_change();
   test_two_type_changes_while_retired_writes();
   test_worker_copy_fails();
   test_carrier_final_and_copy_fail();
   test_copy_lent_while_job_writes();
   test_cut_after_handed();
   test_handed_twice_keeps_copy();
   test_cut_handed_twice();
   test_hand_no_memory();
   test_carried_orphan();
   test_close_join_copies();
   test_close_job_aside_told();
   test_close_worker_aside_told();
   test_close_job_refused();
   test_close_orphan_and_record_owe_copy();
   test_given_back_close();
#endif
   test_taken_by_link(false);
   test_taken_by_link(true);
   test_link_unwritten();
   test_link_core_folder();
   test_slot_linked();
   test_slot_kept_load_files();
   test_slot_kept_beside();
   test_slot_kept_saves_off();
   test_slot_link_no_memory();
   test_slot_link_new_list();
   test_session_folder_linked();
   test_session_name_home();
   test_taken_in_loaded();
   test_taken_in_unserialize();
   test_names_resolved();
#if !defined(_WIN32) && !defined(__APPLE__)
   test_other_case_held();
#endif

   save_items_clear();
   event_save_items_deinit();
   path_deinit_savefile();
   clear_dir(BACKUPS);
   clear_dir(BLK "/backups");
   clear_dir(BLK "/one");
   clear_dir(BLK "/two");
   clear_dir(BLK);
   clear_dir(DIR_S);
   clear_dir("cfg/recovery");
   if (failures)
   {
      printf("save items io: %d failure(s)\n", failures);
      return 1;
   }
   puts("save items io tests passed");
   return 0;
}
