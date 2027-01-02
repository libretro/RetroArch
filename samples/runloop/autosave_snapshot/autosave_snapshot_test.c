/* Stream stubs control the autosave thread's I/O failures, and record
 * what is renamed over the save; the SRAM files test_save_consoles reads
 * and writes are real. */
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif
#include <retro_timers.h>
#include <file/file_path.h>

/* The saves of the test's own folder count as on a share */
static bool on_share;
#define path_is_share(path) (on_share)
#include "../../../save.c"

#define SRAM_SIZE 17

static slock_t *io_lock;
static scond_t *io_cond;
static unsigned opens;
static unsigned writes;
static unsigned compressed_opens;
static bool hold_write;
static unsigned fail_stage;
static unsigned char disk_image[2 * SRAM_SIZE];
static autosave_t *current;
static unsigned char ram_storage[SRAM_SIZE + 1];
static unsigned char *ram = ram_storage + 1;
static size_t ram_size = SRAM_SIZE;
static size_t written_size;
/* The file the worker writes, and the save's own once it is renamed */
static unsigned char temp_image[2 * SRAM_SIZE];
static bool opened_save;

void RARCH_ERR(const char *fmt, ...)
{
   (void)fmt;
}

intfstream_t *intfstream_open_file(const char *path,
      unsigned mode, unsigned hints)
{
   bool fail;
   (void)mode;
   (void)hints;
   slock_lock(io_lock);
   opens++;
   if (strcmp(path, "unused.srm.tmp"))
      opened_save = true;
   fail = fail_stage == 1;
   slock_unlock(io_lock);
   return fail ? NULL : (intfstream_t*)malloc(1);
}

intfstream_t *intfstream_open_rzip_file(const char *path, unsigned mode)
{
   slock_lock(io_lock);
   compressed_opens++;
   slock_unlock(io_lock);
   return intfstream_open_file(path, mode, 0);
}

int64_t intfstream_write(intfstream_t *file, const void *data, uint64_t len)
{
   bool fail;
   (void)file;
   assert(len == SRAM_SIZE || len == 2 * SRAM_SIZE);
   slock_lock(io_lock);
   writes++;
   scond_signal(io_cond);
   while (hold_write)
      scond_wait(io_cond, io_lock);
   memcpy(temp_image, data, (size_t)len);
   written_size = (size_t)len;
   fail = fail_stage == 2;
   slock_unlock(io_lock);
   return fail ? (int64_t)len - 1 : (int64_t)len;
}

int intfstream_flush(intfstream_t *file)
{
   int result;
   (void)file;
   slock_lock(io_lock);
   result = fail_stage == 3 ? -1 : 0;
   slock_unlock(io_lock);
   return result;
}

int intfstream_close(intfstream_t *file)
{
   int result;
   (void)file;
   slock_lock(io_lock);
   result = fail_stage == 4 ? -1 : 0;
   slock_unlock(io_lock);
   return result;
}

static char synced[PATH_MAX_LENGTH];
static bool fail_sync;
static char sync_list[1024];
bool __wrap_path_sync(const char *path)
{
   size_t _len = strlcat(sync_list, path, sizeof(sync_list));
   if (_len < sizeof(sync_list))
      strlcpy(sync_list + _len, "\n", sizeof(sync_list) - _len);
   strlcpy(synced, path, sizeof(synced));
   return !fail_sync;
}

/* file_stream.c's, for the worker's save */
int __real_filestream_finish_atomic_temp(const char *path,
      const char *temp_path, bool ok);
int __wrap_filestream_finish_atomic_temp(const char *path,
      const char *temp_path, bool ok)
{
   int ret;
   /* A save is on the disk before it takes the place of another */
   if (ok && string_ends_with(path, ".srm"))
   {
      assert(!strcmp(synced, temp_path) && "a save was not synced");
      *synced = '\0';
   }
   if (strcmp(path, "unused.srm"))
      return __real_filestream_finish_atomic_temp(path, temp_path, ok);
   assert(!strcmp(temp_path, "unused.srm.tmp"));
   slock_lock(io_lock);
   ret = ok ? (fail_stage == 5 ? 1 : 0) : -1;
   if (ret == 0)
      memcpy(disk_image, temp_image, sizeof(disk_image));
   slock_unlock(io_lock);
   return ret;
}

/* The type the core stub answers with ram */
#define RAM_TYPE 77

static void wait_requested(void)
{
   unsigned i;
   for (i = 0; i < 5000; i++)
   {
      if (retro_atomic_load_acquire_int(&current->snapshot_requested))
         return;
      retro_sleep(1);
   }
   assert(!"snapshot request timed out");
}

static void capture_and_wait(void)
{
   autosave_lock();
   autosave_unlock();
   wait_requested();
}

static void start_save(bool compress)
{
   memset(ram, 0, SRAM_SIZE);
   current = autosave_new("unused.srm", ram, SRAM_SIZE, RAM_TYPE, 0,
         compress, false);
   assert(current);
   autosave_state.list = &current;
   autosave_state.num  = 1;
   wait_requested();
}

static void stop_save(void)
{
   /* No further frames: shutdown must wake a worker awaiting a copy. */
   autosave_free(current);
   current = NULL;
   autosave_state.list = NULL;
   autosave_state.num  = 0;
}

/* A session's consoles: 8 bytes of SRAM each, console 0's 0x11 and
 * console 1's 0x22. */
#define T "save_consoles_tmp"
static runloop_state_t test_runloop;
static unsigned char mem0[8];
static unsigned char mem1[8];

runloop_state_t *runloop_state_get_ptr(void) { return &test_runloop; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
/* Where a recovery copy was written */
static char recovered[8][PATH_MAX_LENGTH];
static unsigned recovered_count;
void RARCH_WARN(const char *fmt, ...)
{
   if (strstr(fmt, "saving RAM data to") && recovered_count < 8)
   {
      va_list ap;
      va_start(ap, fmt);
      strlcpy(recovered[recovered_count++], va_arg(ap, const char*),
            sizeof(recovered[0]));
      va_end(ap);
   }
}
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   switch (msg)
   {
      case MSG_SAVE_WRITE_RECOVERED_TO: return "%s|%s";
      case MSG_SAVE_RECOVERED_FROM:     return "%s<";
      case MSG_SAVE_RECOVERED_NOT_USED: return "%s!%s";
      default:                          break;
   }
   return "";
}
static bool app_data;
static const char *config_path = "";
const char *path_get(enum rarch_path_type type)
{
   return type == RARCH_PATH_CONFIG ? config_path : "";
}
bool fill_pathname_application_data(char *s, size_t len)
{
   strlcpy(s, app_data ? T : "", len);
   return app_data;
}

static settings_t test_settings;
settings_t *config_get_ptr(void) { return &test_settings; }
/* The other two kinds that are kept have tests of their own */
enum kept_result content_send_kept_state(const char *kept,
      bool show_hidden_files, unsigned savestate_max_keep)
{
   (void)kept; (void)show_hidden_files; (void)savestate_max_keep;
   return KEPT_LEFT;
}
enum kept_result runtime_log_send_aside(const char *file)
{
   (void)file;
   return KEPT_LEFT;
}

/* file_path_special.c's, with a plainer name */
bool fill_pathname_local_note(char *s, size_t len, const char *config,
      const char *dir, const char *path, const char *ext)
{
   unsigned sum = 0;
   (void)config;
   for (; *path; path++)
      sum = sum * 31 + (unsigned char)*path;
   return snprintf(s, len, T "/%s/%u%s", dir, sum, ext) > 0;
}

bool core_get_memory_console(unsigned console, retro_ctx_memory_info_t *info)
{
   info->data = NULL;
   info->size = 0;
   if (info->id == RAM_TYPE)
   {
      info->data = ram;
      info->size = ram_size;
   }
   else if (info->id == RETRO_MEMORY_SAVE_RAM && console < 2)
   {
      info->data = console ? mem1 : mem0;
      info->size = sizeof(mem0);
   }
   return true;
}

static unsigned osd_errors;
/* What the last load said of a recovery file: '<' loaded, '!' not */
static char told_load;
/* Where the player was last told a save went */
static char told_path[PATH_MAX_LENGTH];
/* and of newer saves that are not used */
static unsigned told;
static char told_last[PATH_MAX_LENGTH];
static bool told_flush; /* taking the place of what was told before */
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)prio; (void)duration; (void)title; (void)icon;
   assert(strlen(msg) == len);
   if (category == MESSAGE_QUEUE_CATEGORY_ERROR)
      osd_errors++;
   else if (!strncmp(msg, "a.srm|", 6))
   {
      strlcpy(told_path, msg + 6, sizeof(told_path));
      told_flush = flush;
   }
   else if (!strncmp(msg, "a.srm<", 6) || !strncmp(msg, "a.srm!", 6))
      told_load = msg[5];
   else if (!strncmp(msg, " \"", 2))
   {
      told++;
      strlcpy(told_last, msg, sizeof(told_last));
   }
}

/* A file that is there and cannot be read, or cannot be moved */
static bool fail_read;
static bool fail_rename;
int64_t __real_filestream_read_file(const char *path, void **buf, int64_t *len);
int64_t __wrap_filestream_read_file(const char *path, void **buf, int64_t *len)
{
   return fail_read ? 0 : __real_filestream_read_file(path, buf, len);
}
bool __real_filestream_matches_buf(const char *path, const void *data, size_t len);
bool __wrap_filestream_matches_buf(const char *path, const void *data, size_t len)
{
   return !fail_read && __real_filestream_matches_buf(path, data, len);
}
int __real_filestream_rename(const char *from, const char *to);
int __wrap_filestream_rename(const char *from, const char *to)
{
   return fail_rename ? -1 : __real_filestream_rename(from, to);
}

/* The paths whose share does not answer: those ending in it */
static const char *silent;
int __real_path_presence(const char *path);
int __wrap_path_presence(const char *path)
{
   return silent && string_ends_with(path, silent) ? -1
      : __real_path_presence(path);
}

static bool bytes_are(const unsigned char *data, size_t len, int value)
{
   size_t i;
   for (i = 0; i < len; i++)
      if (data[i] != value)
         return false;
   return true;
}

static bool file_is(const char *path, int value)
{
   void *buf   = NULL;
   int64_t len = 0;
   bool ok     = filestream_read_file(path, &buf, &len)
      && len == (int64_t)sizeof(mem0)
      && bytes_are((const unsigned char*)buf, sizeof(mem0), value);
   free(buf);
   return ok;
}

/* As in tasks/task_save.c */
bool content_finish_tmp(const char *path, bool ok)
{
   char tmp_path[PATH_MAX_LENGTH];
   int ret;
   assert(filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path));
   ret = filestream_finish_atomic_temp(path, tmp_path, ok);
   if (ret == 1 && path_is_valid(path))
      filestream_delete(tmp_path);
   return ret == 0;
}

static void remove_save_files(void)
{
   static const char *const saves[] = { T "/a.srm", T "/b (P2).srm",
      T "/none/a.srm", T "/none/a (P2).srm" };
   unsigned i;
   for (i = 0; i < sizeof(saves) / sizeof(saves[0]); i++)
   {
      char note[256];
      if (savefile_note_path(note, sizeof(note), saves[i]))
         filestream_delete(note);
   }
   filestream_delete(T "/saves_unsaved");
   filestream_delete(T "/a.srm");
   filestream_delete(T "/b (P2).srm");
   filestream_delete(T);
}

static void test_savefile_slot_growth(void)
{
   unsigned i;
   char path[64];
   path_init_savefile_rtc("dir.with.dot/game");
   assert(strcmp(savefile_list_path(task_save_files, 1),
         "dir.with.dot/game.rtc") == 0);
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      savefile_add(path, i);
   }
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      assert(strcmp(savefile_list_path(task_save_files, i + 2), path) == 0);
      assert(savefile_memory_type(0, i + 2) == i);
   }
   assert(strcmp(savefile_list_path(task_save_files, 0), "dir.with.dot/game") == 0);
   assert(strcmp(savefile_list_path(task_save_files, 1), "dir.with.dot/game.rtc") == 0);
   path_deinit_savefile();
}

static void test_save_consoles(void)
{
   size_t size0;
   unsigned char changed[8];

   remove_save_files();
   assert(path_mkdir(T));
   memset(mem0, 0x11, sizeof(mem0));
   memset(mem1, 0x22, sizeof(mem1));
   path_init_savefile_rtc(T "/a.srm");
   size0 = savefile_count_console(0);
   assert(size0 == 2 && savefile_memory_type(0, 0) == RETRO_MEMORY_SAVE_RAM
         && savefile_memory_type(0, 1) == RETRO_MEMORY_RTC);

   assert(save_console_files(0) == &task_save_files
         && "console 1's save list is not task_save_files itself");
   test_runloop.consoles[1].save = save_console_new();
   assert(test_runloop.consoles[1].save);
   path_init_savefile_rtc_console(1, T "/b (P2).srm");
   assert(content_savefile_is_live(T "/B (P2).SRM")
         && content_savefile_is_live(T "/b (P2).rtc")
         && "a console's saves are not live");
   assert(savefile_count_console(0) == size0
         && "console 2's saves went into console 1's list");
   event_save_files(true, false, NULL, NULL);
   assert(file_is(T "/b (P2).srm", 0x22) && file_is(T "/a.srm", 0x11)
         && "each console did not write its own SRAM");

   memset(changed, 0x33, sizeof(changed));
   assert(filestream_write_file(T "/b (P2).srm", changed, sizeof(changed)));
   assert(event_load_save_files_console(1, false)
         && bytes_are(mem1, sizeof(mem1), 0x33)
         && bytes_are(mem0, sizeof(mem0), 0x11)
         && "console 2's load touched console 1");

   path_deinit_savefile_console(1);
   save_console_free(test_runloop.consoles[1].save);
   test_runloop.consoles[1].save = NULL;
   path_deinit_savefile();
   remove_save_files();
}

/* A core may move its memory, change its size, or have none for a
 * while. */
static void test_core_moves_ram(void)
{
   unsigned i;
   unsigned before;
   unsigned char *old  = ram;
   unsigned char *away = (unsigned char*)malloc(SRAM_SIZE);
   unsigned char *grown = (unsigned char*)malloc(2 * SRAM_SIZE);
   assert(away && grown);

   ram = away;
   start_save(false);
   ram = old;
   free(away);
   memset(ram, 0x21, SRAM_SIZE);
   capture_and_wait();
   assert(bytes_are(disk_image, SRAM_SIZE, 0x21)
         && "the save is not of the memory the core moved to");

   ram      = NULL;
   ram_size = 0;
   before   = opens;
   for (i = 0; i < 3; i++)
   {
      autosave_lock();
      autosave_unlock();
   }
   assert(retro_atomic_load_acquire_int(&current->snapshot_requested)
         && opens == before && "a core without memory was saved");

   memset(grown, 0x42, 2 * SRAM_SIZE);
   ram      = grown;
   ram_size = 2 * SRAM_SIZE;
   autosave_check();
   wait_requested();
   assert(current->bufsize == 2 * SRAM_SIZE);
   capture_and_wait();
   assert(opens == before + 1 && written_size == 2 * SRAM_SIZE
         && bytes_are(disk_image, 2 * SRAM_SIZE, 0x42)
         && "the grown memory was not saved whole");
   stop_save();
   ram      = old;
   ram_size = SRAM_SIZE;
   free(grown);
}

/* event_save_files() while the worker holds a copy it has yet to write:
 * the file keeps the later save, and the worker's next copy is written
 * whatever was last. */
static void test_save_during_autosave(void)
{
   unsigned before;
   struct autosave_st *st = &autosave_state;
   start_save(false);
   path_init_savefile_new();
   savefile_add("", RAM_TYPE);

   /* As the worker is about to look at its copy, the save is made */
   slock_lock(current->io_lock);
   memset(ram, 0x51, SRAM_SIZE);
   autosave_check();
   retro_sleep(20);
   slock_unlock(current->io_lock);
   wait_requested();
   assert(bytes_are(disk_image, SRAM_SIZE, 0x51));

   memset(ram, 0x52, SRAM_SIZE);
   slock_lock(current->io_lock);
   autosave_check();
   current->superseded = true;
   current->write_due  = true;
   before = opens;
   slock_unlock(current->io_lock);
   wait_requested();
   assert(opens == before && "the older copy went over a later save");

   memset(ram, 0x51, SRAM_SIZE);
   capture_and_wait();
   assert(opens == before + 1 && bytes_are(disk_image, SRAM_SIZE, 0x51)
         && "the save was not brought up to date");

   /* and event_save_files() is what marks it */
   assert(!current->write_due && st->num == 1);
   event_save_files(true, false, NULL, NULL);
   assert(current->superseded && current->write_due);
   path_deinit_savefile();
   stop_save();
}

/* A game started while the save's share did not answer does not take
 * the place of a save that was there all along. */
static void test_silent_share(void)
{
   remove_save_files();
   assert(path_mkdir(T));
   path_init_savefile_new();
   savefile_add(T "/a.srm", RETRO_MEMORY_SAVE_RAM);
   memset(mem0, 0x71, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   memset(mem0, 0, sizeof(mem0));

   osd_errors = 0;
   silent     = ".srm";
   assert(!event_load_save_files(false));
   assert(osd_errors == 1 && "a share that did not answer read as no save");
   assert(autosave_init(false, 1) && !autosave_state.list[0]);
   autosave_deinit();
   assert(!event_save_files(true, false, NULL, NULL));
   assert(file_is(T "/a.srm", 0x71));

   /* Gone again before a free name was found: nothing is replaced */
   silent = ".unreadable";
   assert(!event_save_files(true, false, NULL, NULL));
   assert(file_is(T "/a.srm", 0x71));

   silent = NULL;
   assert(event_save_files(true, false, NULL, NULL));
   assert(file_is(T "/a.srm", 0));
   assert(file_is(T "/a.srm.unreadable", 0x71)
         && "a save its share did not tell of was lost");
   filestream_delete(T "/a.srm.unreadable");
   filestream_delete(T "/a.srm");

   /* None there after all: an ordinary first save */
   silent = ".srm";
   assert(!event_load_save_files(false));
   silent = NULL;
   assert(event_save_files(true, false, NULL, NULL));
   assert(file_is(T "/a.srm", 0)
         && !path_is_valid(T "/a.srm.unreadable"));

   path_deinit_savefile();
   remove_save_files();
}

/* A save that is there and cannot be read is not written over by the
 * game that started without it. */
static void test_unreadable_save(void)
{
   unsigned i;
   remove_save_files();
   assert(path_mkdir(T));
   path_init_savefile_new();
   savefile_add(T "/a.srm", RETRO_MEMORY_SAVE_RAM);

   /* None there is a first run: nothing to say or keep */
   osd_errors = 0;
   assert(!event_load_save_files(false) && !osd_errors);

   for (i = 0; i < 2; i++)
   {
      memset(mem0, 0x61 + i, sizeof(mem0));
      assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
      memset(mem0, 0, sizeof(mem0));
      fail_read = true;
      assert(!event_load_save_files(false) && osd_errors == i + 1);
      fail_read = false;
      assert(event_save_files(true, false, NULL, NULL));
      assert(file_is(T "/a.srm", 0));
      filestream_delete(T "/a.srm");
   }
   assert(file_is(T "/a.srm.unreadable", 0x61)
         && file_is(T "/a.srm.unreadable1", 0x62)
         && "a save that could not be read was lost");
   filestream_delete(T "/a.srm.unreadable");
   filestream_delete(T "/a.srm.unreadable1");

   /* Not movable either: it stays, autosave leaves it alone, and the
    * save at close fails rather than replace it */
   memset(mem0, 0x63, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   memset(mem0, 0, sizeof(mem0));
   fail_read = fail_rename = true;
   assert(!event_load_save_files(false));
   assert(autosave_init(false, 1) && !autosave_state.list[0]);
   autosave_deinit();
   assert(!event_save_files(true, false, NULL, NULL));
   assert((fail_read = false, file_is(T "/a.srm", 0x63))
         && "a save that could not be moved was written over");
   /* Movable by then: moved, and the save made */
   fail_rename = false;
   assert(event_save_files(true, false, NULL, NULL)
         && file_is(T "/a.srm", 0) && file_is(T "/a.srm.unreadable", 0x63));
   filestream_delete(T "/a.srm.unreadable");

   /* Loaded again and read: an ordinary save from then on */
   memset(mem0, 0x64, sizeof(mem0));
   assert(event_save_files(true, false, NULL, NULL));
   fail_read = fail_rename = true;
   assert(!event_load_save_files(false));
   fail_read = fail_rename = false;
   assert(event_load_save_files(false));
   memset(mem0, 0x65, sizeof(mem0));
   assert(event_save_files(true, false, NULL, NULL)
         && file_is(T "/a.srm", 0x65)
         && !path_is_valid(T "/a.srm.unreadable"));

   path_deinit_savefile();
   remove_save_files();
}

static bool image_is(const char *path, const void *data, size_t len)
{
   void *buf   = NULL;
   int64_t got = 0;
   bool ok     = filestream_read_file(path, &buf, &got)
      && got == (int64_t)len && !memcmp(buf, data, len);
   free(buf);
   return ok;
}

/* Another core's save, larger than this one's: cut only once the game
 * has saved, and then whole beside it. */
static void test_larger_save(void)
{
   static const char data[] = "8 bytes.and what this core has no room for";
   const size_t len         = sizeof(data);
   unsigned opened;
   remove_save_files();
   assert(path_mkdir(T));
   path_init_savefile_new();
   savefile_add(T "/a.srm", RETRO_MEMORY_SAVE_RAM);

   assert(filestream_write_file(T "/a.srm", data, len));
   assert(event_load_save_files(false) && !memcmp(mem0, data, sizeof(mem0)));
   assert(event_save_files(true, false, NULL, NULL));
   assert(image_is(T "/a.srm", data, len)
         && !path_is_valid(T "/a.srm.larger")
         && "a save the game left alone was cut");

   mem0[7] = '!';
   assert(event_save_files(true, false, NULL, NULL));
   assert(image_is(T "/a.srm", mem0, sizeof(mem0))
         && image_is(T "/a.srm.larger", data, len)
         && "what the save lost was not kept");

   /* No more copies of a save that is this core's own */
   mem0[7] = '?';
   assert(event_save_files(true, false, NULL, NULL)
         && image_is(T "/a.srm", mem0, sizeof(mem0))
         && !path_is_valid(T "/a.srm.larger1"));
   filestream_delete(T "/a.srm.larger");
   path_deinit_savefile();

   /* Autosave, whose file is the stubs' "unused.srm", on a disk with a
    * larger one there */
   memset(ram, 0x31, SRAM_SIZE);
   assert(filestream_write_file("unused.srm", data, len));
   start_save(false);
   opened = opens;
   memcpy(ram, data, SRAM_SIZE);
   capture_and_wait();
   assert(opens == opened && !path_is_valid("unused.srm.larger")
         && "autosave cut a save that starts with the same");
   ram[0] = 'X';
   capture_and_wait();
   assert(opens == opened + 1 && image_is("unused.srm.larger", data, len)
         && "autosave did not keep the larger save");
   ram[0] = 'Y';
   capture_and_wait();
   assert(opens == opened + 2 && !path_is_valid("unused.srm.larger1"));
   stop_save();
   filestream_delete("unused.srm");
   filestream_delete("unused.srm.larger");
   remove_save_files();
}

/* The recovery copy of a save that cannot be written goes beside the
 * config file, or else into the application's folder, and never over
 * another one. */
static void test_recovery_file(void)
{
   static const struct { const char *config; bool data; const char *dir; } row[] = {
      { T "/cfg/retroarch.cfg",   true,  T "/cfg/" },
      { T "/cfg/retroarch.cfg",   false, T "/cfg/" },
      { T "/gone/retroarch.cfg",  true,  T "/" },
      { "",                       true,  T "/" },
      { "smb://host/s/retro.cfg", true,  T "/" },
      { T "/gone/retroarch.cfg",  false, NULL },
      { "",                       false, NULL }
   };
   unsigned i;
   size_t _len;
   remove_save_files();
   assert(path_mkdir(T "/cfg"));
   path_init_savefile_new();
   savefile_add(T "/none/a.srm", RETRO_MEMORY_SAVE_RAM);
   memset(mem0, 0x55, sizeof(mem0));
   memset(mem1, 0x66, sizeof(mem1));
   for (i = 0; i < sizeof(row) / sizeof(row[0]); i++)
   {
      config_path     = row[i].config;
      app_data        = row[i].data;
      recovered_count = osd_errors = 0;
      assert(!event_save_files(true, false, NULL, NULL));
      if (!row[i].dir)
      {
         assert(!recovered_count && osd_errors == 1
               && "the player was not told that the save is lost");
         continue;
      }
      _len = strlen(row[i].dir);
      assert(recovered_count == 1 && !osd_errors);
      assert(!strncmp(recovered[0], row[i].dir, _len)
            && !strncmp(recovered[0] + _len, "RetroArch-recovery-0-",
               STRLEN_CONST("RetroArch-recovery-0-"))
            && image_is(recovered[0], mem0, sizeof(mem0)));
      filestream_delete(recovered[0]);
   }

   /* Both consoles of a session, and then twice more */
   config_path                   = row[0].config;
   recovered_count               = 0;
   test_runloop.consoles[1].save = save_console_new();
   assert(test_runloop.consoles[1].save);
   path_init_savefile_new_console(1);
   savefile_list_append(save_console_files(1), T "/none/a (P2).srm",
         RETRO_MEMORY_SAVE_RAM);
   for (i = 0; i < 3; i++)
      assert(!event_save_files(true, false, NULL, NULL));
   assert(recovered_count == 6);
   for (i = 0; i < 6; i++)
      assert(image_is(recovered[i], (i & 1) ? mem1 : mem0, sizeof(mem0))
            && !strstr(recovered[i], "-P2-") == !(i & 1)
            && "a recovery file was written over");
   for (i = 0; i < 6; i++)
      assert(filestream_delete(recovered[i]) == 0
            && "two saves had one recovery file");
   path_deinit_savefile_console(1);
   save_console_free(test_runloop.consoles[1].save);
   test_runloop.consoles[1].save = NULL;
   config_path = "";
   app_data    = false;
   path_deinit_savefile();
   filestream_delete(T "/cfg");
   remove_save_files();
}

/* Starts the game over, whose save the last session could not write */
static bool started_with(int value)
{
   path_deinit_savefile();
   path_init_savefile_new();
   savefile_add(T "/a.srm", RETRO_MEMORY_SAVE_RAM);
   memset(mem0, 0, sizeof(mem0));
   told_load = '\0';
   event_load_save_files(false);
   return bytes_are(mem0, sizeof(mem0), value);
}

/* One session: what the save was, what the game made of it, and the
 * share gone by the time it is written */
static void session_not_saved(int was, int made)
{
   if (was)
   {
      memset(mem0, was, sizeof(mem0));
      assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   }
   else
      filestream_delete(T "/a.srm");
   assert(started_with(was) && !told_load);
   memset(mem0, made, sizeof(mem0));
   silent       = ".srm";
   told_path[0] = '\0';
   assert(!event_save_files(true, false, NULL, NULL) && *told_path);
   silent       = NULL;
}

/* What a save could not take is loaded the next time, but never in the
 * place of a save that has changed since. */
static void test_recovery_loaded(void)
{
   unsigned i;
   char kept[PATH_MAX_LENGTH];
   remove_save_files();
   assert(path_mkdir(T));
   on_share = app_data = true;

   /* The save as it was, and none as there was none */
   for (i = 0; i < 2; i++)
   {
      session_not_saved(i ? 0 : 0x11, 0x12);
      assert(started_with(0x12) && told_load == '<');
      assert(path_is_valid(told_path) && "gone before it was saved");
      mem0[0] = 0x13;
      assert(event_save_files(true, false, NULL, NULL)
            && image_is(T "/a.srm", mem0, sizeof(mem0))
            && !path_is_valid(told_path));
      memset(mem0, 0x14, sizeof(mem0));
      assert(event_save_files(true, false, NULL, NULL)
            && started_with(0x14) && !told_load);
   }

   /* The disk did not take it: the save before it stays */
   memset(mem0, 0x11, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   assert(started_with(0x11) && !told_load);
   memset(mem0, 0x12, sizeof(mem0));
   fail_sync    = true;
   told_path[0] = '\0';
   assert(!event_save_files(true, false, NULL, NULL) && *told_path);
   fail_sync    = false;
   assert(file_is(T "/a.srm", 0x11) && file_is(told_path, 0x12));
   assert(!path_is_valid(T "/a.srm.tmp"));
   assert(event_save_files(true, false, NULL, NULL)
         && file_is(T "/a.srm", 0x12) && !path_is_valid(told_path));

   /* Another device saved meanwhile */
   session_not_saved(0x11, 0x12);
   memset(mem0, 0x21, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   assert(started_with(0x21) && told_load == '!'
         && "a recovery file took a newer save's place");
   assert(file_is(T "/a.srm", 0x21) && file_is(told_path, 0x12));
   assert(started_with(0x21) && !told_load && "told twice");
   filestream_delete(told_path);

   /* So did the save itself: deleted by the player */
   session_not_saved(0x11, 0x12);
   filestream_delete(T "/a.srm");
   assert(started_with(0) && told_load == '!' && file_is(told_path, 0x12));
   filestream_delete(told_path);

   /* The save was written, and only the answer lost */
   session_not_saved(0x11, 0x12);
   memset(mem0, 0x12, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   assert(started_with(0x12) && !told_load && !path_is_valid(told_path));

   /* Away for the next start too: the game goes on, and again */
   session_not_saved(0x11, 0x12);
   silent = ".srm";
   strlcpy(kept, told_path, sizeof(kept));
   assert(started_with(0x12) && told_load == '<');
   memset(mem0, 0x13, sizeof(mem0));
   assert(!event_save_files(true, false, NULL, NULL)
         && strcmp(kept, told_path));
   silent = NULL;
   assert(started_with(0x13) && told_load == '<' && file_is(T "/a.srm", 0x11));
   filestream_delete(kept);
   /* and back as the third one ends */
   silent = ".srm";
   assert(started_with(0x13));
   silent = NULL;
   memset(mem0, 0x15, sizeof(mem0));
   assert(event_save_files(true, false, NULL, NULL)
         && file_is(T "/a.srm", 0x15) && !path_is_valid(told_path)
         && "the save the game went on from was not known again");

   /* Not another's by then */
   session_not_saved(0x11, 0x12);
   silent = ".srm";
   assert(started_with(0x12));
   silent = NULL;
   memset(mem0, 0x21, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   memset(mem0, 0x13, sizeof(mem0));
   strlcpy(kept, told_path, sizeof(kept));
   assert(!event_save_files(true, false, NULL, NULL)
         && file_is(T "/a.srm", 0x21));
   filestream_delete(kept);
   filestream_delete(told_path);

   /* What the autosave wrote is what the save then holds */
   session_not_saved(0x11, 0x12);
   filestream_delete(told_path);
   assert(started_with(0x11));
   assert(autosave_init(false, 1) && autosave_state.list[0]);
   memset(mem0, 0x16, sizeof(mem0));
   savefile_file_set(&autosave_state.list[0]->file, mem0, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
   autosave_deinit();
   memset(mem0, 0x17, sizeof(mem0));
   silent = ".srm";
   assert(!event_save_files(true, false, NULL, NULL));
   silent = NULL;
   assert(started_with(0x17) && told_load == '<');
   assert(event_save_files(true, false, NULL, NULL));

   /* In the background, with no game running */
   {
      char note[256];
      savefile_note_path(note, sizeof(note), T "/a.srm");
      session_not_saved(0x11, 0x12);
      silent = ".srm";
      assert(savefile_send_kept(note, false) == KEPT_NO_ANSWER
            && path_is_valid(told_path));
      silent = NULL;
      assert(savefile_send_kept(note, false) == KEPT_SENT
            && file_is(T "/a.srm", 0x12) && !path_is_valid(told_path)
            && started_with(0x12) && !told_load);
      assert(savefile_send_kept(note, false) == KEPT_LEFT);

      session_not_saved(0x11, 0x12);
      memset(mem0, 0x21, sizeof(mem0));
      assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));
      assert(savefile_send_kept(note, false) == KEPT_LEFT
            && file_is(T "/a.srm", 0x21) && path_is_valid(told_path)
            && "the background took a newer save's place");
      assert(started_with(0x21) && told_load == '!');
      filestream_delete(told_path);

      /* and by the thread itself, which ends when all is sent, or at once */
      session_not_saved(0x11, 0x12);
      kept_sender_start();
      assert(kept_sender_st);
      for (i = 0; i < 5000 && path_is_valid(told_path); i++)
         retro_sleep(1);
      kept_sender_stop();
      assert(file_is(T "/a.srm", 0x12) && !kept_sender_st);
      session_not_saved(0x11, 0x12);
      silent = ".srm";
      kept_sender_start();
      retro_sleep(20);
      kept_sender_stop();
      silent = NULL;
      assert(file_is(T "/a.srm", 0x11) && path_is_valid(told_path));
      assert(started_with(0x12) && told_load == '<');
      assert(event_save_files(true, false, NULL, NULL));
      kept_sender_start();
      kept_sender_stop();
   }

   path_deinit_savefile();
   on_share = app_data = false;
   remove_save_files();
}

/* A save on a share that was away, or broke off, as the game started may
 * be sound: neither the autosave, which was running by then, nor the
 * close moves it or takes its place, with the share back or not. */
static void test_save_stays_on_share(void)
{
   unsigned i, opened;
   remove_save_files();
   assert(path_mkdir(T));
   on_share = app_data = true;
   memset(mem0, 0x71, sizeof(mem0));
   assert(filestream_write_file(T "/a.srm", mem0, sizeof(mem0)));

   for (i = 0; i < 2; i++)
   {
      path_deinit_savefile();
      path_init_savefile_new();
      savefile_add(T "/a.srm", RETRO_MEMORY_SAVE_RAM);
      memset(mem0, 0, sizeof(mem0));
      assert(autosave_init(false, 1) && autosave_state.list[0]);
      current   = autosave_state.list[0];
      if (i)
         fail_read = true;
      else
         silent    = ".srm";
      assert(!event_load_save_files(false));
      fail_read = false;
      silent    = NULL;
      wait_requested();
      autosave_check();
      assert(retro_atomic_load_acquire_int(&current->snapshot_requested)
            && "autosave took the place of an unread save");
      autosave_deinit();

      told_path[0] = '\0';
      told_flush   = true;
      mem0[0]      = 0x70 + i;
      assert(!event_save_files(true, false, NULL, NULL));
      assert(image_is(told_path, mem0, sizeof(mem0))
            && !told_flush
            && "the player was not told where the save went");
      filestream_delete(told_path);
      assert(file_is(T "/a.srm", 0x71)
            && !path_is_valid(T "/a.srm.unreadable")
            && "the close moved or replaced an unread save");
   }

   /* Read again, it is this game's own */
   assert(event_load_save_files(false) && mem0[0] == 0x71);
   mem0[0] = 0x72;
   assert(event_save_files(true, false, NULL, NULL)
         && image_is(T "/a.srm", mem0, sizeof(mem0)));

   /* A larger one the share does not tell of is not cut */
   path_deinit_savefile();
   memset(ram, 0x31, SRAM_SIZE);
   start_save(false);
   opened = opens;
   silent = ".srm";
   ram[0] = 'X';
   capture_and_wait();
   assert(opens == opened && "autosave wrote with the share away");
   silent = NULL;
   ram[0] = 'Y';
   capture_and_wait();
   assert(opens == opened + 1);
   stop_save();

   on_share = app_data = false;
   filestream_delete(T "/a.srm");
   remove_save_files();
}

/* The folders in use and the default ones, and what is told */
struct defaults g_defaults;
static char test_dir[2][256];
char *dir_get_ptr(enum rarch_dir_type type)
{
   return test_dir[type == RARCH_DIR_SAVESTATE];
}

static void dated(const char *path, int64_t age)
{
   struct utimbuf t;
   FILE *f = fopen(path, "wb");
   assert(f);
   fputs("x", f);
   fclose(f);
   t.actime = t.modtime = time(NULL) - (time_t)age;
   assert(!utime(path, &t));
}

static void test_saves_elsewhere(void)
{
   static const char *const files[] = {
      "elsewhere_def/c/g.srm", "elsewhere_def/c/g.state",
      "elsewhere_def/c/g.state2", "elsewhere_def/c/g.state.auto",
      "elsewhere_def/c/g.state2.png", "elsewhere_def/c/g2.state",
      "elsewhere_use/c/g.srm", "elsewhere_use/c/g.state2" };
   unsigned i;
   bool was_share = on_share;
   on_share       = false;
   assert(path_mkdir("elsewhere_def/c") && path_mkdir("elsewhere_use/c"));
   strcpy(test_dir[0], "elsewhere_use/");
   strcpy(test_dir[1], "elsewhere_use");
   strcpy(g_defaults.dirs[DEFAULT_DIR_SRAM],      "elsewhere_def");
   strcpy(g_defaults.dirs[DEFAULT_DIR_SAVESTATE], "elsewhere_def/");
   strcpy(test_runloop.name.savefile,  "elsewhere_use/c/g.srm");
   strcpy(test_runloop.name.savestate, "elsewhere_use/c/g.state");

   told = 0;
   content_saves_elsewhere_check();
   assert(told == 0);

   /* none in use, and other files than a state of it that are newer */
   dated(files[0], 50);
   dated(files[1], 40);
   dated(files[2], 30);
   dated(files[3], 35);
   dated(files[4], 1);
   dated(files[5], 1);
   content_saves_elsewhere_check();
   assert(told == 2);
   assert(strstr(told_last, "elsewhere_def/c/g.state2\""));

   /* older ones in use, then newer, then the same */
   dated(files[6], 60);
   dated(files[7], 60);
   told = 0;
   content_saves_elsewhere_check();
   assert(told == 2);
   dated(files[6], 10);
   dated(files[7], 10);
   told = 0;
   content_saves_elsewhere_check();
   assert(told == 0);
   dated(files[0], 0);
   strcpy(test_dir[0], "elsewhere_def/");
   strcpy(test_runloop.name.savefile, "elsewhere_def/c/g.srm");
   content_saves_elsewhere_check();
   assert(told == 0);

   for (i = 0; i < sizeof(files) / sizeof(files[0]); i++)
      remove(files[i]);
   remove("elsewhere_def/c");
   remove("elsewhere_use/c");
   remove("elsewhere_def");
   remove("elsewhere_use");
   on_share = was_share;
}

static void put_dated(const char *path, int64_t mtime)
{
   FILE *f = fopen(path, "wb");
   struct utimbuf t;
   assert(f);
   fputs("card", f);
   fclose(f);
   t.actime = t.modtime = (time_t)mtime;
   assert(!utime(path, &t));
}

/* What the core has written in the session, and nothing else */
static void test_sync_written(void)
{
   const char *dirs[4];
   int64_t now = 1700000000;
   dirs[0] = "sync_test/saves";
   dirs[1] = NULL;
   dirs[2] = "sync_test/saves";
   dirs[3] = "sync_test/system/";
   assert(path_mkdir("sync_test/saves/User/GC") && path_mkdir("sync_test/system"));
   put_dated("sync_test/saves/old.srm", now - 100);
   put_dated("sync_test/saves/User/GC/MemoryCardA.raw", now + 5);
   put_dated("sync_test/system/Mcd001.ps2", now);
   put_dated("sync_test/system/bios.bin", now - 3);
   *sync_list = '\0';
   savefile_sync_written(dirs, 4, now);
   assert(!strcmp(sync_list,
         "sync_test/saves/User/GC/MemoryCardA.raw\n"
         "sync_test/system//Mcd001.ps2\n"));
   *sync_list = '\0';
   dirs[0] = "smb://host/saves";
   dirs[2] = "sync_test/none";
   savefile_sync_written(dirs, 3, 0);
   assert(!*sync_list && !path_is_directory("sync_test/none"));
   filestream_delete("sync_test/saves/old.srm");
   filestream_delete("sync_test/saves/User/GC/MemoryCardA.raw");
   filestream_delete("sync_test/system/Mcd001.ps2");
   filestream_delete("sync_test/system/bios.bin");
   filestream_delete("sync_test/saves/User/GC");
   filestream_delete("sync_test/saves/User");
   filestream_delete("sync_test/saves");
   filestream_delete("sync_test/system");
   filestream_delete("sync_test");
}

int main(void)
{
   unsigned i;
   unsigned before;
   io_lock = slock_new();
   io_cond = scond_new();
   assert(io_lock && io_cond);
   assert(!autosave_new("unused.srm", ram, SIZE_MAX / 2, RAM_TYPE, 0,
            false, false));
   start_save(false);

   /* Netplay may nest an SRAM scope inside the runloop's frame. */
   autosave_lock();
   autosave_lock();
   autosave_check();
   autosave_unlock();
   assert(retro_atomic_load_acquire_int(&current->snapshot_requested));
   autosave_unlock();
   wait_requested();

   capture_and_wait();
   assert(opens == 0);

   /* Paused/menu iterations service requests without a core frame. */
   memset(ram, 8, SRAM_SIZE);
   autosave_check();
   wait_requested();
   assert(memcmp(disk_image, ram, SRAM_SIZE) == 0);
   slock_lock(io_lock);
   writes = 0;
   slock_unlock(io_lock);

   slock_lock(io_lock);
   hold_write = true;
   slock_unlock(io_lock);
   memset(ram, 1, SRAM_SIZE);
   autosave_lock();
   autosave_unlock();
   slock_lock(io_lock);
   for (i = 0; !writes && i < 5; i++)
      scond_wait_timeout(io_cond, io_lock, 1000000);
   assert(writes == 1);
   slock_unlock(io_lock);

   /* A slow disk must neither stall frames nor observe subsequent SRAM. */
   for (i = 0; i < 100; i++)
   {
      memset(ram, 2, SRAM_SIZE);
      autosave_lock();
      autosave_unlock();
   }
   slock_lock(io_lock);
   hold_write = false;
   scond_signal(io_cond);
   slock_unlock(io_lock);
   wait_requested();
   for (i = 0; i < SRAM_SIZE; i++)
      assert(disk_image[i] == 1);
   capture_and_wait();
   assert(memcmp(disk_image, ram, SRAM_SIZE) == 0);
   before = opens;
   capture_and_wait();
   assert(opens == before);

   /* An unchanged image must be retried after any I/O failure. */
   for (i = 1; i <= 5; i++)
   {
      memset(ram, (int)i + 2, SRAM_SIZE);
      slock_lock(io_lock);
      fail_stage = i;
      before = opens;
      slock_unlock(io_lock);
      capture_and_wait();
      assert(opens == before + 1);
      assert(memcmp(current->buffer, ram, SRAM_SIZE) != 0);
      /* The save on disk is the one before it, whole */
      assert(memcmp(current->buffer, disk_image, SRAM_SIZE) == 0);
      slock_lock(io_lock);
      fail_stage = 0;
      slock_unlock(io_lock);
      capture_and_wait();
      assert(opens == before + 2);
      assert(memcmp(current->buffer, ram, SRAM_SIZE) == 0);
      assert(osd_errors == i && "a failed autosave was not told of");
   }
   /* once, however often it fails until it works again */
   memset(ram, 0x31, SRAM_SIZE);
   slock_lock(io_lock);
   fail_stage = 1;
   slock_unlock(io_lock);
   for (i = 0; i < 4; i++)
      capture_and_wait();
   assert(osd_errors == 6);
   slock_lock(io_lock);
   fail_stage = 0;
   slock_unlock(io_lock);
   capture_and_wait();
   capture_and_wait();
   assert(osd_errors == 6 && memcmp(disk_image, ram, SRAM_SIZE) == 0);
   /* A partial write also needs repair if SRAM reverts to the last
    * successfully saved image before the next request. */
   memset(ram, 9, SRAM_SIZE);
   slock_lock(io_lock);
   fail_stage = 2;
   before = opens;
   slock_unlock(io_lock);
   capture_and_wait();
   memcpy(ram, current->buffer, SRAM_SIZE);
   slock_lock(io_lock);
   fail_stage = 0;
   slock_unlock(io_lock);
   capture_and_wait();
   assert(opens == before + 2);
   assert(memcmp(disk_image, ram, SRAM_SIZE) == 0);
   stop_save();

   start_save(true);
   memset(ram, 7, SRAM_SIZE);
   capture_and_wait();
   assert(compressed_opens == 1);
   stop_save();
   /* Shutdown is also safe before the first snapshot is published. */
   start_save(false);
   stop_save();
   test_core_moves_ram();
   test_save_during_autosave();
   assert(!opened_save && "the worker wrote over the save in place");
   test_savefile_slot_growth();
   test_save_consoles();
   test_unreadable_save();
   test_recovery_file();
   test_silent_share();
   test_save_stays_on_share();
   test_recovery_loaded();
   test_larger_save();
   test_saves_elsewhere();
   test_sync_written();
   scond_free(io_cond);
   slock_free(io_lock);
   puts("autosave snapshot tests passed");
   return 0;
}
