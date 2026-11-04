/* Stream stubs control the autosave thread's I/O failures, and record
 * what is renamed over the save; the SRAM files the session lanes read and
 * write are real. */
#include <assert.h>
#include <stdio.h>
#include <retro_timers.h>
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
static unsigned char disk_image1[2 * SRAM_SIZE]; /* a "(P2)" file's */
static autosave_t *current;
static unsigned char ram_storage[SRAM_SIZE + 1];
static unsigned char *ram = ram_storage + 1;
static size_t ram_size = SRAM_SIZE;
static size_t written_size;
/* The files the workers write, and the saves' own once renamed */
static unsigned char temp_image[2 * SRAM_SIZE];
static unsigned char temp_image1[2 * SRAM_SIZE];
static bool opened_save;

void RARCH_ERR(const char *fmt, ...)
{
   (void)fmt;
}

intfstream_t *intfstream_open_file(const char *path,
      unsigned mode, unsigned hints)
{
   bool fail;
   unsigned char *image;
   (void)mode;
   (void)hints;
   slock_lock(io_lock);
   opens++;
   if (!strstr(path, ".tmp"))
      opened_save = true;
   fail = fail_stage == 1;
   slock_unlock(io_lock);
   if (fail || !(image = (unsigned char*)malloc(1)))
      return NULL;
   *image = strstr(path, "(P2)") != NULL;
   return (intfstream_t*)image;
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
   assert(len == SRAM_SIZE || len == 2 * SRAM_SIZE);
   slock_lock(io_lock);
   writes++;
   scond_signal(io_cond);
   while (hold_write)
      scond_wait(io_cond, io_lock);
   memcpy(*(unsigned char*)file ? temp_image1 : temp_image, data, (size_t)len);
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

/* file_stream.c's, for a worker's save: the stubs make no file */
int __real_filestream_finish_atomic_temp(const char *path,
      const char *temp_path, bool ok);
int __wrap_filestream_finish_atomic_temp(const char *path,
      const char *temp_path, bool ok)
{
   int ret;
   bool second = strstr(path, "(P2)") != NULL;
   if (path_is_valid(temp_path))
      return __real_filestream_finish_atomic_temp(path, temp_path, ok);
   assert(!strncmp(temp_path, path, strlen(path)));
   slock_lock(io_lock);
   ret = ok ? (fail_stage == 5 ? 1 : 0) : -1;
   if (ret == 0)
      memcpy(second ? disk_image1 : disk_image,
            second ? temp_image1 : temp_image, sizeof(disk_image));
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

/* A session's consoles 0 and 1, SRAM_SIZE bytes of SRAM each */
#define T "save_consoles_tmp"
static runloop_state_t test_runloop;
static unsigned char mem0[SRAM_SIZE];
static unsigned char mem1[SRAM_SIZE];
static bool console1_up;

runloop_state_t *runloop_state_get_ptr(void) { return &test_runloop; }
void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   (void)msg;
   return "";
}
bool fill_pathname_application_data(char *s, size_t len)
{
   (void)len;
   *s = '\0';
   return false;
}

/* As runloop.c's: a console that is not up has no memory */
bool core_get_memory(retro_ctx_memory_info_t *info)
{
   unsigned console = RUNLOOP_MEMORY_CONSOLE(info->id);
   info->data = NULL;
   info->size = 0;
   if (info->id == RAM_TYPE)
   {
      info->data = ram;
      info->size = ram_size;
   }
   else if (RUNLOOP_MEMORY_TYPE(info->id) == RETRO_MEMORY_SAVE_RAM
         && (!console || (console == 1 && console1_up)))
   {
      info->data = console ? mem1 : mem0;
      info->size = sizeof(mem0);
   }
   return true;
}

static unsigned osd_errors;
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)prio; (void)duration; (void)flush; (void)title; (void)icon;
   assert(strlen(msg) == len);
   if (category == MESSAGE_QUEUE_CATEGORY_ERROR)
      osd_errors++;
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

static void remove_save_files(void)
{
   filestream_delete(T "/a.srm");
   filestream_delete(T "/b (P2).srm");
   filestream_delete(T);
}

static void start_consoles(void)
{
   remove_save_files();
   assert(path_mkdir(T));
   memset(mem0, 0x11, sizeof(mem0));
   memset(mem1, 0x22, sizeof(mem1));
   console1_up = true;
   path_init_savefile_new();
   path_init_savefile_rtc(T "/a.srm");
}

static void stop_consoles(void)
{
   path_deinit_savefile();
   assert(!content_savefile_is_live(T "/b (P2).srm")
         && !test_runloop.savefile_consoles
         && "a console's saves outlived the list");
   remove_save_files();
}

static void test_savefile_slot_growth(void)
{
   unsigned i;
   char path[64];
   path_init_savefile_new();
   path_init_savefile_rtc("dir.with.dot/game");
   assert(strcmp(task_save_files->elems[1].data,
         "dir.with.dot/game.rtc") == 0);
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      savefile_add(path, i);
   }
   for (i = 0; i < 32; i++)
   {
      snprintf(path, sizeof(path), "dir.with.dot/game.%u", i);
      assert(strcmp(task_save_files->elems[i + 2].data, path) == 0);
      assert(savefile_memory_type(0, i + 2) == i);
   }
   assert(strcmp(task_save_files->elems[0].data, "dir.with.dot/game") == 0);
   assert(strcmp(task_save_files->elems[1].data, "dir.with.dot/game.rtc") == 0);
   path_deinit_savefile();
}

static void test_save_consoles(void)
{
   size_t i;
   unsigned plain = 0;
   unsigned char changed[SRAM_SIZE];

   start_consoles();
   assert(!test_runloop.savefile_consoles
         && "one console's types read as a session's");
   path_init_savefile_rtc_console(1, T "/b (P2).srm");
   assert(test_runloop.savefile_consoles);
   assert(content_savefile_is_live(T "/B (P2).SRM")
         && content_savefile_is_live(T "/b (P2).rtc")
         && content_savefile_is_live(T "/a.srm")
         && "a console's saves are not live");
   for (i = 0; i < task_save_files->size; i++)
      if (task_save_files->elems[i].attr.i == RETRO_MEMORY_SAVE_RAM)
      {
         plain++;
         assert(!strcmp(task_save_files->elems[i].data, T "/a.srm"));
      }
   assert(plain == 1 && "a plain memory type is not console 0's alone");
   event_save_files(true, false, false, NULL, NULL);
   assert(file_is(T "/b (P2).srm", 0x22) && file_is(T "/a.srm", 0x11)
         && "each console did not write its own SRAM");

   memset(changed, 0x33, sizeof(changed));
   assert(filestream_write_file(T "/b (P2).srm", changed, sizeof(changed)));
   assert(event_load_save_files_console(1, false)
         && bytes_are(mem1, sizeof(mem1), 0x33)
         && bytes_are(mem0, sizeof(mem0), 0x11)
         && "console 2's load touched console 1");
   memset(mem1, 0, sizeof(mem1));
   assert(event_load_save_files(false)
         && bytes_are(mem1, sizeof(mem1), 0x33)
         && bytes_are(mem0, sizeof(mem0), 0x11)
         && "a load of every file mixed the consoles up");
   stop_consoles();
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
   event_save_files(true, false, false, NULL, NULL);
   assert(current->superseded && current->write_due);
   path_deinit_savefile();
   stop_save();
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
      assert(event_save_files(true, false, false, NULL, NULL));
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
   assert(!event_save_files(true, false, false, NULL, NULL));
   assert((fail_read = false, file_is(T "/a.srm", 0x63))
         && "a save that could not be moved was written over");
   /* Movable by then: moved, and the save made */
   fail_rename = false;
   assert(event_save_files(true, false, false, NULL, NULL)
         && file_is(T "/a.srm", 0) && file_is(T "/a.srm.unreadable", 0x63));
   filestream_delete(T "/a.srm.unreadable");

   /* Loaded again and read: an ordinary save from then on */
   memset(mem0, 0x64, sizeof(mem0));
   assert(event_save_files(true, false, false, NULL, NULL));
   fail_read = fail_rename = true;
   assert(!event_load_save_files(false));
   fail_read = fail_rename = false;
   assert(event_load_save_files(false));
   memset(mem0, 0x65, sizeof(mem0));
   assert(event_save_files(true, false, false, NULL, NULL)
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
   assert(event_save_files(true, false, false, NULL, NULL));
   assert(image_is(T "/a.srm", data, len)
         && !path_is_valid(T "/a.srm.larger")
         && "a save the game left alone was cut");

   mem0[7] = '!';
   assert(event_save_files(true, false, false, NULL, NULL));
   assert(image_is(T "/a.srm", mem0, sizeof(mem0))
         && image_is(T "/a.srm.larger", data, len)
         && "what the save lost was not kept");

   /* No more copies of a save that is this core's own */
   mem0[7] = '?';
   assert(event_save_files(true, false, false, NULL, NULL)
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

/* Frames until the workers have written @value0 and @value1 */
static bool autosaved(int value0, int value1)
{
   unsigned i;
   bool done = false;
   for (i = 0; !done && i < 5000; i++)
   {
      autosave_check();
      slock_lock(io_lock);
      done =   bytes_are(disk_image, SRAM_SIZE, value0)
            && bytes_are(disk_image1, SRAM_SIZE, value1);
      slock_unlock(io_lock);
      retro_sleep(1);
   }
   return done;
}

/* Console 1 comes up while autosave runs over console 0 alone */
static void test_console_added_late(void)
{
   start_consoles();
   memset(disk_image, 0, SRAM_SIZE);
   memset(disk_image1, 0, SRAM_SIZE);
   assert(autosave_init(false, 1));
   memset(mem0, 0x44, sizeof(mem0));
   assert(autosaved(0x44, 0) && "console 1's autosave");

   path_init_savefile_rtc_console(1, T "/b (P2).srm");
   autosave_lock();
   autosave_unlock();
   autosave_check();
   /* as core_session_poll() once every console is up */
   autosave_deinit();
   assert(autosave_init(false, 1));
   memset(mem0, 0x55, sizeof(mem0));
   memset(mem1, 0x66, sizeof(mem1));
   assert(autosaved(0x55, 0x66)
         && "a console added late was not autosaved to its own file");
   autosave_deinit();
   stop_consoles();
}

/* Console 1 unloads first: console 0's close leaves its file alone */
static void test_console_gone(void)
{
   start_consoles();
   path_init_savefile_rtc_console(1, T "/b (P2).srm");
   event_save_files(true, false, false, NULL, NULL);
   console1_up = false;
   memset(mem0, 0x77, sizeof(mem0));
   memset(mem1, 0x88, sizeof(mem1));
   event_save_files(true, false, false, NULL, NULL);
   assert(file_is(T "/a.srm", 0x77) && file_is(T "/b (P2).srm", 0x22)
         && "a gone console's file was written");
   memset(mem0, 0, sizeof(mem0));
   assert(event_load_save_files(false)
         && !event_load_save_files_console(1, false)
         && bytes_are(mem0, sizeof(mem0), 0x77)
         && bytes_are(mem1, sizeof(mem1), 0x88)
         && "a gone console's file was loaded");
   assert(autosave_init(false, 1));
   memset(mem0, 0x99, sizeof(mem0));
   memset(disk_image1, 0, SRAM_SIZE);
   assert(autosaved(0x99, 0) && "a gone console was autosaved");
   autosave_deinit();
   stop_consoles();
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
   }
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
   test_larger_save();
   test_console_added_late();
   test_console_gone();
   scond_free(io_cond);
   slock_free(io_lock);
   puts("autosave snapshot tests passed");
   return 0;
}
