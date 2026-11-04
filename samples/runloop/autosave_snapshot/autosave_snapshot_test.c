/* Stream stubs control the autosave thread's I/O failures; the SRAM
 * files the session lanes read and write are real. */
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
static unsigned char disk_image[SRAM_SIZE];
static unsigned char disk_image1[SRAM_SIZE]; /* a "(P2)" file's */
static autosave_t *current;
static unsigned char ram_storage[SRAM_SIZE + 1];
static unsigned char *ram = ram_storage + 1;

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
   assert(len == SRAM_SIZE);
   slock_lock(io_lock);
   writes++;
   scond_signal(io_cond);
   while (hold_write)
      scond_wait(io_cond, io_lock);
   memcpy(*(unsigned char*)file ? disk_image1 : disk_image, data, SRAM_SIZE);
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
   current = autosave_new("unused.srm", ram, SRAM_SIZE, 0, compress);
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
   if (     RUNLOOP_MEMORY_TYPE(info->id) == RETRO_MEMORY_SAVE_RAM
         && (!console || (console == 1 && console1_up)))
   {
      info->data = console ? mem1 : mem0;
      info->size = sizeof(mem0);
   }
   return true;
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
   assert(!autosave_new("unused.srm", ram, SIZE_MAX / 2, 0, false));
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
   for (i = 1; i <= 4; i++)
   {
      memset(ram, (int)i + 2, SRAM_SIZE);
      slock_lock(io_lock);
      fail_stage = i;
      before = opens;
      slock_unlock(io_lock);
      capture_and_wait();
      assert(opens == before + 1);
      assert(memcmp(current->buffer, ram, SRAM_SIZE) != 0);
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
   test_savefile_slot_growth();
   test_save_consoles();
   test_console_added_late();
   test_console_gone();
   scond_free(io_cond);
   slock_free(io_lock);
   puts("autosave snapshot tests passed");
   return 0;
}
