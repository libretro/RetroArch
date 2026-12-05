/* Build with function sections and --gc-sections: only the autosave
 * portion of save.c is linked. Stream stubs control I/O failures. */
#include <assert.h>
#include <stdio.h>
#include <retro_timers.h>
/* No busy cap: these lanes change save RAM at consecutive checks. */
#define AUTOSAVE_BUSY_USEC 0
#include "../../../save.c"

/* The lanes' saves are plain files: written where they are */
size_t content_write_target(char *s, size_t len, const char *path)
{
   size_t _len = strlen(path);
   if (_len >= len)
      return 0;
   memcpy(s, path, _len + 1);
   return _len;
}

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

intfstream_t *intfstream_open_file(const char *path,
      unsigned mode, unsigned hints)
{
   bool fail;
   (void)mode;
   (void)hints;
   slock_lock(io_lock);
   opens++;
   if (strcmp(path, "unused.srm.auto.tmp"))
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

int filestream_finish_atomic_suffix(const char *path, const char *suffix,
      bool ok, bool sync)
{
   int ret;
   (void)path;
   (void)suffix;
   (void)sync;
   slock_lock(io_lock);
   ret = ok && fail_stage != 5 ? 0 : -1;
   if (ret == 0)
      memcpy(disk_image, temp_image, sizeof(disk_image));
   slock_unlock(io_lock);
   return ret;
}

bool filestream_write_file_atomic_synced(const char *path, const void *data,
      int64_t size)
{
   (void)path;
   (void)data;
   (void)size;
   return false;
}

bool filestream_atomic_temp_name(char *s, size_t len, const char *path)
{
   size_t path_len = strlen(path);
   if (path_len + sizeof(".tmp") > len)
      return false;
   memcpy(s, path, path_len);
   memcpy(s + path_len, ".tmp", sizeof(".tmp"));
   return true;
}

bool filestream_atomic_in_place(const char *path)
{
   (void)path;
   return false;
}

int filestream_delete(const char *path)
{
   (void)path;
   return 0;
}

bool path_is_valid(const char *path)
{
   (void)path;
   return true;
}

int64_t path_get_size(const char *path)
{
   (void)path;
   return -1;
}

bool path_get_mtime(const char *path, int64_t *mtime)
{
   (void)path;
   (void)mtime;
   return false;
}

/* No copy is ever owed here: the handles have no session state. */
enum save_backup_result save_backups_copy_file_at(const char *path,
      enum save_backup_reason reason, bool sync, unsigned *seq,
      enum save_backups_place *place)
{
   (void)path;
   (void)reason;
   (void)sync;
   (void)seq;
   *place = SAVE_BACKUPS_PLACE_COPIES;
   return SAVE_BACKUP_FAILED;
}

enum save_backup_result save_backups_copy_image_at(const char *path,
      enum save_backup_reason reason, const void *data, size_t len,
      bool sync, unsigned *seq, enum save_backups_place *place)
{
   (void)path;
   (void)reason;
   (void)data;
   (void)len;
   (void)sync;
   (void)seq;
   *place = SAVE_BACKUPS_PLACE_COPIES;
   return SAVE_BACKUP_FAILED;
}

enum save_backups_place save_backups_place_of(const char *file)
{
   (void)file;
   return SAVE_BACKUPS_PLACE_COPIES;
}

void save_backups_changed(void) { }

size_t save_backups_place_dir(char *s, size_t len, const char *path,
      enum save_backups_place place, bool own)
{
   (void)path;
   (void)place;
   (void)own;
   if (len)
      s[0] = '\0';
   return 0;
}

/* No flush runs here. */
size_t save_backups_recover(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   (void)s;
   (void)len;
   (void)path;
   (void)data;
   (void)data_len;
   (void)sync;
   return 0;
}

size_t save_backups_recover_away(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   return save_backups_recover(s, len, path, data, data_len, sync);
}

size_t save_backups_recover_found(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool *existing,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data)
{
   (void)mine;
   (void)mine_data;
   (void)prune;
   (void)told;
   (void)prune_data;
   *existing = false;
   return save_backups_recover(s, len, path, data, data_len, sync);
}

bool save_backups_recovery_settle(const char *s, bool sync, bool beside)
{
   (void)s;
   (void)sync;
   (void)beside;
   return true;
}

bool save_backups_recovered(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data)
{
   (void)path;
   (void)data;
   (void)data_len;
   (void)sync;
   (void)beside;
   (void)mine;
   (void)mine_data;
   if (len)
      s[0] = '\0';
   return false;
}

size_t save_backups_recover_new(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync)
{
   return save_backups_recover(s, len, path, data, data_len, sync);
}

size_t save_backups_find_mine(char *s, size_t len, const char *path,
      int64_t mtime, save_backups_mine_t mine, void *mine_data)
{
   (void)path;
   (void)mtime;
   (void)mine;
   (void)mine_data;
   if (len)
      s[0] = '\0';
   return 0;
}

size_t save_backups_recover_mine(char *s, size_t len, const char *path,
      const void *data, size_t data_len, bool sync, bool beside,
      save_backups_mine_t mine, void *mine_data, save_backups_mine_t prune,
      save_backups_told_t told, void *prune_data)
{
   (void)beside;
   (void)mine;
   (void)mine_data;
   (void)prune;
   (void)told;
   (void)prune_data;
   if (len)
      s[0] = '\0';
   return save_backups_recover(s, len, path, data, data_len, sync);
}

bool save_backups_recovery_alike(const char *a, const char *b)
{
   (void)a;
   (void)b;
   return false;
}

/* No session facts are set here, so no record is kept */
bool save_backups_record_write(const char *file, const struct save_record *r,
      const char *now, bool sync)
{
   (void)file;
   (void)r;
   (void)now;
   (void)sync;
   return false;
}

/* save_file_hold()'s: no recovery file is made here, so none holds an
 * image or is replaced. */
bool filestream_matches_buf(const char *path, const void *data, size_t len)
{
   (void)path;
   (void)data;
   (void)len;
   return false;
}

bool filestream_write_file_atomic(const char *path, const void *data,
      int64_t size)
{
   (void)path;
   (void)data;
   (void)size;
   return false;
}

/* save_file_starts()'s: no save here is longer than its memory */
RFILE *filestream_open(const char *path, unsigned mode, unsigned hints)
{
   (void)path;
   (void)mode;
   (void)hints;
   return NULL;
}

int64_t filestream_read(RFILE *stream, void *data, int64_t len)
{
   (void)stream;
   (void)data;
   (void)len;
   return -1;
}

int filestream_close(RFILE *stream)
{
   (void)stream;
   return -1;
}

/* For a netplay session's folder: no save here is in one */
size_t path_basedir(char *path)
{
   (void)path;
   return 0;
}

bool path_mkdir(const char *dir)
{
   (void)dir;
   return false;
}

const char *save_backups_reason_name(enum save_backup_reason reason)
{
   (void)reason;
   return "";
}

const char *path_basename_nocompression(const char *path)
{
   return path;
}

const char *path_basename(const char *path)
{
   const char *slash = strrchr(path, '/');
   return slash ? slash + 1 : path;
}

bool path_is_absolute(const char *path)
{
   return path && path[0] == '/';
}

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

const char *msg_hash_to_str(enum msg_hash_enums msg)
{
   (void)msg;
   return "";
}

/* runloop.c's notice of a left-out save item */
void runloop_save_items_notice(const char *name)
{
   (void)name;
}

void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg;
   (void)len;
   (void)prio;
   (void)duration;
   (void)flush;
   (void)title;
   (void)icon;
   (void)category;
}

bool core_get_memory(retro_ctx_memory_info_t *info)
{
   info->data = ram;
   info->size = ram_size;
   return true;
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
   current = autosave_new("unused.srm", ram, SRAM_SIZE, 0, compress,
         RETRO_MEMORY_SAVE_RAM, false, NULL);
   assert(current);
   autosave_state.list = &current;
   autosave_state.num  = 1;
   wait_requested();
}

static void stop_save(void)
{
   /* No further frames: shutdown must wake a worker awaiting a copy. */
   autosave_free_chain(current, NULL);
   current = NULL;
   autosave_state.list = NULL;
   autosave_state.num  = 0;
}

static bool bytes_are(const unsigned char *data, size_t len, int value)
{
   size_t i;
   for (i = 0; i < len; i++)
      if (data[i] != value)
         return false;
   return true;
}

/* A core may move its memory, change its size, or have none for a
 * while. */
static void test_core_moves_ram(void)
{
   unsigned i;
   unsigned before;
   unsigned char *old   = ram;
   unsigned char *away  = (unsigned char*)malloc(SRAM_SIZE);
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
   assert(opens == before && "a core without memory was saved");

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

/* event_save_files() while the worker writes a copy: the worker's next
 * is written whatever was last. A copy not yet being written is dropped
 * (autosave_io_test's lane_suspend_race). */
static void test_save_during_autosave(void)
{
   unsigned i, before;
   start_save(false);
   slock_lock(io_lock);
   hold_write = true;
   writes     = 0;
   slock_unlock(io_lock);
   memset(ram, 0x51, SRAM_SIZE);
   autosave_check();
   slock_lock(io_lock);
   for (i = 0; !writes && i < 5; i++)
      scond_wait_timeout(io_cond, io_lock, 1000000);
   assert(writes == 1);
   slock_unlock(io_lock);

   /* The main thread's write, which the worker's then lands over */
   assert(autosave_main_write(0) == current);
   slock_lock(io_lock);
   memset(disk_image, 0x52, SRAM_SIZE);
   hold_write = false;
   scond_signal(io_cond);
   before = opens;
   slock_unlock(io_lock);
   wait_requested();
   capture_and_wait();
   assert(opens == before + 1 && bytes_are(disk_image, SRAM_SIZE, 0x51)
         && "the save was not brought up to date");
   capture_and_wait();
   assert(opens == before + 1);
   stop_save();
}

int main(void)
{
   unsigned i;
   unsigned before;
   io_lock = slock_new();
   io_cond = scond_new();
   assert(io_lock && io_cond);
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
   scond_free(io_cond);
   slock_free(io_lock);
   puts("autosave snapshot tests passed");
   return 0;
}
