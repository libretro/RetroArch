/* In-memory VFS for the save matrix. All mutable state is under the
 * disk mutex; without worker threads the same callbacks run inline. */
#ifndef SAVE_MATRIX_DISK_H
#define SAVE_MATRIX_DISK_H

#include <retro_dirent.h>

#define DISK_FILES 192
#define DISK_PATH  PATH_MAX_LENGTH
#define DISK_LIMIT (4 * 1024 * 1024)

struct disk_entry
{
   unsigned char *bytes;
   size_t size;
   int64_t mtime;
#ifdef HAVE_THREADS
   uintptr_t rename_thread;
#endif
   unsigned handles;
   bool directory;
   char path[DISK_PATH];
};

struct retro_vfs_file_handle
{
   struct disk_entry *entry;
   size_t offset;
   bool writable;
   bool full;
   char path[DISK_PATH];
};

struct retro_vfs_dir_handle
{
   size_t next;
   bool is_dir;
   char path[DISK_PATH];
   char name[DISK_PATH];
};

enum disk_gate
{
   DISK_GATE_NONE,
   DISK_GATE_TEMP,
   DISK_GATE_RENAME,
   DISK_GATE_RENAMED,
   DISK_GATE_RETRY
};

enum disk_fault
{
   DISK_FAULT_NONE,
   DISK_FAULT_RENAME,
   DISK_FAULT_SHORT,
   DISK_FAULT_WORKER_SHORT,
   DISK_FAULT_WORKER_WRITE,
   DISK_FAULT_WRITE_ONCE,
   DISK_FAULT_READ
};

static struct disk_entry disk_live[DISK_FILES];
static struct disk_entry *disk = disk_live;
static enum disk_gate disk_armed;
static unsigned disk_arm_id, disk_reached_id;
static char disk_hold_path[DISK_PATH];
static char disk_fault_path[DISK_PATH];
static enum disk_fault disk_fault;
static bool disk_frozen;
static unsigned disk_fault_hits;

enum disk_recovery_fault
{
   DISK_RECOVERY_OFF,
   DISK_RECOVERY_ONCE,
   DISK_RECOVERY_STREAK
};

static struct
{
   char primary[256];
   char paths[4][256];
   char sites[5];
   unsigned writes;
   enum disk_recovery_fault fault;
   bool metadata, tracing, beside_failed;
} disk_recovery;

enum disk_undo_fault
{
   DISK_UNDO_OFF,
   DISK_UNDO_ONCE,
   DISK_UNDO_STREAK
};

struct disk_undo_receipt
{
   char path[256];
   char site, image, result;
};

static struct
{
   unsigned char *images[3];
   size_t size;
   struct disk_undo_receipt receipts[16];
   char primary[256];
   unsigned count;
   enum disk_undo_fault fault;
   bool tracing;
} disk_undo;
static int64_t disk_mtime;

#ifdef HAVE_THREADS
static slock_t *disk_mutex;
static scond_t *disk_cond;
static retro_time_t disk_drain_deadline;
static uintptr_t disk_main;
static uintptr_t disk_gate_thread;
static uintptr_t disk_fault_writer;
static unsigned disk_fault_left;
static uint32_t disk_fault_gens[4];
static unsigned disk_fault_gen_num;
static const char *disk_watch_path;
static bool (*disk_decode_gen)(const unsigned char *buf, size_t len,
      uint32_t *gen);
static bool disk_drain_expired;
static bool disk_fault_retry_pending;
#define DISK_FLUSH_MAX 32
struct disk_flush_record
{
   uintptr_t thread;
   uint32_t gen;
   size_t size;
   char path[256];
};
static struct disk_flush_record disk_flushes[DISK_FLUSH_MAX];
static unsigned disk_flush_count;
static bool disk_flush_recording;
#define disk_lock() slock_lock(disk_mutex)
#define disk_unlock() slock_unlock(disk_mutex)
#else
#define disk_lock() ((void)0)
#define disk_unlock() ((void)0)
#endif

static size_t disk_normalize(char *out, const char *path)
{
   size_t i, n = strlen(path);
   if (!n || n >= DISK_PATH)
      return 0;
   while (n > 1 && PATH_CHAR_IS_SLASH(path[n - 1]))
      n--;
   for (i = 0; i < n; i++)
      out[i] = PATH_CHAR_IS_SLASH(path[i]) ? '/' : path[i];
   out[n] = '\0';
   return n;
}

static struct disk_entry *disk_find_normalized(const char *name)
{
   size_t i;
   for (i = 0; i < DISK_FILES; i++)
      if (!strcmp(disk[i].path, name))
         return &disk[i];
   return NULL;
}

static struct disk_entry *disk_find(const char *path)
{
   char name[DISK_PATH];
   return disk_normalize(name, path) ? disk_find_normalized(name) : NULL;
}

/* The caller holds the disk lock. */
static bool disk_parent_is_directory(const char *path)
{
   char name[DISK_PATH];
   char *slash;
   struct disk_entry *parent;
   if (!disk_normalize(name, path))
      return false;
   slash = strrchr(name, '/');
   if (!slash || slash == name)
      parent = disk_find_normalized("/");
   else
   {
      while (slash > name + 1 && slash[-1] == '/')
         slash--;
      *slash = '\0';
      parent = disk_find_normalized(name);
   }
   return parent && parent->directory;
}

static void disk_unlink(struct disk_entry *entry)
{
   entry->path[0] = '\0';
   if (!entry->handles)
   {
      free(entry->bytes);
      memset(entry, 0, sizeof(*entry));
   }
}

static struct disk_entry *disk_create(const char *path, bool directory)
{
   size_t i;
   for (i = 0; i < DISK_FILES; i++)
      if (!disk[i].path[0] && !disk[i].handles)
      {
         if (!disk_normalize(disk[i].path, path))
            return NULL;
         disk[i].directory = directory;
         return &disk[i];
      }
   return NULL;
}

/* The caller holds the disk lock. */
static void disk_release_locked(void)
{
   disk_armed = DISK_GATE_NONE;
#ifdef HAVE_THREADS
   disk_drain_deadline = 0;
   scond_broadcast(disk_cond);
#endif
}

/* Invoked with the disk locked, at exactly one named worker operation. */
static void disk_gate_at(enum disk_gate gate, const char *path)
{
#ifdef HAVE_THREADS
   if (disk_armed == gate && disk_reached_id != disk_arm_id
         && sthread_get_current_thread_id() != disk_main
         && !strcmp(disk_hold_path, path))
   {
      unsigned arm = disk_arm_id;
      disk_gate_thread = sthread_get_current_thread_id();
      disk_reached_id = arm;
      scond_broadcast(disk_cond);
      while (disk_armed && disk_arm_id == arm)
      {
         if (disk_drain_deadline)
         {
            retro_time_t remaining = disk_drain_deadline
               - cpu_features_get_time_usec();
            if (remaining > 0)
               scond_wait_timeout(disk_cond, disk_mutex, remaining);
            else
            {
               disk_drain_expired = true;
               disk_release_locked();
            }
         }
         else
            scond_wait(disk_cond, disk_mutex);
      }
   }
#else
   (void)gate;
   (void)path;
#endif
}

static void disk_release(void)
{
   disk_lock();
   disk_release_locked();
   disk_unlock();
}

static const char *RETRO_CALLCONV disk_path(struct retro_vfs_file_handle *h)
{
   return h->path;
}

static struct retro_vfs_file_handle *RETRO_CALLCONV disk_open(
      const char *path, unsigned mode, unsigned hints)
{
   struct disk_entry *entry;
   struct retro_vfs_file_handle *h;
   bool write = (mode & RETRO_VFS_FILE_ACCESS_WRITE) != 0;
   bool replace = write && !(mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING);
   (void)hints;
   if (!(h = malloc(sizeof(*h))))
      return NULL;
   if (!disk_normalize(h->path, path))
   {
      free(h);
      return NULL;
   }
   disk_lock();
   entry = write && disk_frozen ? NULL : disk_find_normalized(h->path);
   if (!entry && replace && !disk_frozen && disk_parent_is_directory(h->path))
      entry = disk_create(path, false);
   if (!entry || entry->directory)
   {
      disk_unlock();
      free(h);
      return NULL;
   }
   if (replace)
   {
      free(entry->bytes);
      entry->bytes = NULL;
      entry->size = 0;
#ifdef HAVE_THREADS
      entry->rename_thread = 0;
#endif
   }
   entry->handles++;
   disk_unlock();
   h->entry = entry;
   h->offset = 0;
   h->writable = write;
   h->full = false;
   return h;
}

static int RETRO_CALLCONV disk_close(struct retro_vfs_file_handle *h)
{
   struct disk_entry *entry = h->entry;
   disk_lock();
   if (!--entry->handles && !entry->path[0])
      disk_unlink(entry);
   disk_unlock();
   free(h);
   return 0;
}

static int64_t RETRO_CALLCONV disk_size(struct retro_vfs_file_handle *h)
{
   size_t size;
   disk_lock();
   size = h->entry->size;
   disk_unlock();
   return size;
}

static int64_t RETRO_CALLCONV disk_tell(struct retro_vfs_file_handle *h)
{
   return h->offset;
}

static int64_t RETRO_CALLCONV disk_seek(struct retro_vfs_file_handle *h,
      int64_t offset, int whence)
{
   int64_t base = 0;
   if (whence == RETRO_VFS_SEEK_POSITION_CURRENT)
      base = h->offset;
   else if (whence == RETRO_VFS_SEEK_POSITION_END)
      base = disk_size(h);
   else if (whence != RETRO_VFS_SEEK_POSITION_START)
      return -1;
   if (offset < -base || offset > DISK_LIMIT - base)
      return -1;
   h->offset = (size_t)(base + offset);
   return h->offset;
}

static int64_t RETRO_CALLCONV disk_read(struct retro_vfs_file_handle *h,
      void *buf, uint64_t len)
{
   size_t left;
   disk_lock();
   if (len && disk_fault == DISK_FAULT_READ
         && !strcmp(h->path, disk_fault_path))
   {
      disk_fault_hits++;
      disk_fault = DISK_FAULT_NONE;
      disk_unlock();
      return -1;
   }
   left = h->offset < h->entry->size ? h->entry->size - h->offset : 0;
   if (len > left)
      len = left;
   if (len)
      memcpy(buf, h->entry->bytes + h->offset, (size_t)len);
   h->offset += (size_t)len;
   disk_unlock();
   return (int64_t)len;
}

static bool disk_resize(struct disk_entry *entry, size_t size)
{
   if (size > entry->size)
   {
      unsigned char *bytes = realloc(entry->bytes, size);
      if (!bytes)
         return false;
      memset(bytes + entry->size, 0, size - entry->size);
      entry->bytes = bytes;
   }
   entry->size = size;
#ifdef HAVE_THREADS
   entry->rename_thread = 0;
#endif
   return true;
}

static char disk_save_site(const char *name, const char *primary, bool undo)
{
   static const char core[] = "save_matrix";
   static const char *const dirs[] = {
      "/s/backups/", "/cfg/recovery/", "/app/recovery/"
   };
   struct save_backup_name backup;
   const char *base = path_basename(name);
   unsigned i;
   if (!strcmp(name, primary))
      return 'p';
   for (i = 0; i < ARRAY_SIZE(dirs); i++)
      if ((size_t)(base - name) == strlen(dirs[i])
            && !memcmp(name, dirs[i], (size_t)(base - name)))
         break;
   if (i == ARRAY_SIZE(dirs) || !save_backups_parse(base, &backup)
         || backup.core_len != sizeof(core) - 1
         || memcmp(base + backup.core_off, core, sizeof(core) - 1)
         || !save_backups_copy_of(base, primary))
      return '\0';
   if (undo && i == 0 && backup.reason == SAVE_BACKUP_CORE_CHANGED)
      return 'u';
   return backup.reason == SAVE_BACKUP_UNSAVED ? "bca"[i] : '\0';
}

static char disk_save_temp_site(const char *path, const char *primary, bool undo)
{
   char name[sizeof(disk_recovery.paths[0])];
   size_t len = strlen(path);
   if (len >= sizeof(name) || !string_ends_with(path, ".tmp"))
      return '\0';
   memcpy(name, path, len - 4);
   name[len - 4] = '\0';
   return disk_save_site(name, primary, undo);
}

/* The caller holds the disk lock. Trace only this save's full-image streams. */
static bool disk_recovery_short(const char *path)
{
   unsigned i;
   bool deny;
   char site = disk_recovery.tracing
      ? disk_save_temp_site(path, disk_recovery.primary, false) : '\0';
   if (!site)
      return false;
   deny = disk_recovery.fault == DISK_RECOVERY_STREAK
      || (disk_recovery.fault == DISK_RECOVERY_ONCE
         && (site == 'p' || (site == 'b' && !disk_recovery.beside_failed)));
   if (deny && site == 'b')
      disk_recovery.beside_failed = true;
   i = disk_recovery.writes++;
   if (i < ARRAY_SIZE(disk_recovery.paths))
   {
      disk_recovery.sites[i] = deny ? (char)toupper((unsigned char)site) : site;
      strlcpy(disk_recovery.paths[i], path, sizeof(disk_recovery.paths[i]));
   }
   return deny;
}

static char disk_undo_image(const void *data, size_t len)
{
   unsigned i;
   if (len == disk_undo.size)
      for (i = 0; i < ARRAY_SIZE(disk_undo.images); i++)
         if (!memcmp(data, disk_undo.images[i], len))
            return (char)('A' + i);
   return '?';
}

/* Receipts share the VFS lock, so a publication is ordered at its rename. */
static void disk_undo_receipt(const char *path, char site, char image, char result)
{
   unsigned i = disk_undo.count++;
   if (i < ARRAY_SIZE(disk_undo.receipts))
   {
      struct disk_undo_receipt *receipt = &disk_undo.receipts[i];
      strlcpy(receipt->path, path, sizeof(receipt->path));
      receipt->site   = site;
      receipt->image  = image;
      receipt->result = result;
   }
}

static int64_t RETRO_CALLCONV disk_write(struct retro_vfs_file_handle *h,
      const void *buf, uint64_t len)
{
   size_t end;
   bool short_write;
   bool recovery_short;
   bool worker_short = false;
   char undo_site = '\0', undo_image = '?';
   if (!h->writable || len > DISK_LIMIT - h->offset)
      return -1;
   disk_lock();
   /* A full disk: a short write, then an error. */
   if (disk_frozen || (len && h->full))
   {
      disk_unlock();
      return -1;
   }
   if (len && disk_fault == DISK_FAULT_WRITE_ONCE
         && !strcmp(h->path, disk_fault_path))
   {
      disk_fault = DISK_FAULT_NONE;
      disk_fault_hits++;
      disk_unlock();
      return -1;
   }
#ifdef HAVE_THREADS
   if (len && disk_fault == DISK_FAULT_WORKER_WRITE
         && disk_fault_left
         && sthread_get_current_thread_id() != disk_main
         && !strcmp(h->path, disk_fault_path))
   {
      uint32_t gen = 0;
      disk_fault_writer = sthread_get_current_thread_id();
      if (disk_decode_gen)
         disk_decode_gen((const unsigned char*)buf, (size_t)len, &gen);
      if (disk_fault_gen_num < ARRAY_SIZE(disk_fault_gens))
         disk_fault_gens[disk_fault_gen_num++] = gen;
      disk_fault_hits++;
      disk_fault_retry_pending = true;
      if (!--disk_fault_left)
         disk_fault = DISK_FAULT_NONE;
      disk_unlock();
      return -1;
   }
#endif
   if (len && disk_undo.tracing)
      undo_site = disk_save_temp_site(h->path, disk_undo.primary, true);
   if (undo_site)
   {
      bool deny = disk_undo.fault == DISK_UNDO_STREAK && undo_site != 'p';
      if (!h->offset)
         undo_image = disk_undo_image(buf, (size_t)len);
      if (disk_undo.fault == DISK_UNDO_ONCE && undo_site == 'u' && undo_image == 'B')
      {
         deny = true;
         disk_undo.fault = DISK_UNDO_OFF;
      }
      if (deny)
      {
         disk_undo_receipt(h->path, undo_site, undo_image, '-');
         disk_unlock();
         return -1;
      }
   }
#ifdef HAVE_THREADS
   worker_short = disk_fault == DISK_FAULT_WORKER_SHORT
      && sthread_get_current_thread_id() != disk_main;
#endif
   short_write = len && (disk_fault == DISK_FAULT_SHORT || worker_short)
       && !strcmp(h->path, disk_fault_path);
   recovery_short = len && disk_recovery_short(h->path);
   if (short_write || recovery_short)
   {
      len /= 2;
      h->full = true;
   }
   end = h->offset + (size_t)len;
   if (end > h->entry->size && !disk_resize(h->entry, end))
   {
      disk_unlock();
      return -1;
   }
   if (len)
   {
      memcpy(h->entry->bytes + h->offset, buf, (size_t)len);
      h->entry->mtime = ++disk_mtime;
#ifdef HAVE_THREADS
      h->entry->rename_thread = 0;
#endif
   }
   h->offset = end;
   if (undo_site)
      disk_undo_receipt(h->path, undo_site, undo_image, '+');
   if (short_write)
   {
      disk_fault_hits++;
#ifdef HAVE_THREADS
      if (worker_short)
      {
         disk_fault_writer = sthread_get_current_thread_id();
         disk_fault_retry_pending = true;
         disk_fault = DISK_FAULT_NONE;
      }
#endif
   }
   disk_gate_at(DISK_GATE_TEMP, h->path);
   disk_unlock();
   return (int64_t)len;
}

static int64_t RETRO_CALLCONV disk_truncate(struct retro_vfs_file_handle *h,
      int64_t size)
{
   bool ok;
   if (!h->writable || size < 0 || size > DISK_LIMIT)
      return -1;
   disk_lock();
   ok = !disk_frozen && disk_resize(h->entry, (size_t)size);
   disk_unlock();
   return ok ? size : -1;
}

static int RETRO_CALLCONV disk_flush(struct retro_vfs_file_handle *h)
{
   (void)h;
   return 0;
}

static int RETRO_CALLCONV disk_remove(const char *path)
{
   int result = -1;
   struct disk_entry *entry;
   disk_lock();
   if (!disk_frozen && (entry = disk_find(path)) && !entry->directory)
   {
      disk_unlink(entry);
      result = 0;
   }
   disk_unlock();
   return result;
}

static int RETRO_CALLCONV disk_rename(const char *from, const char *to)
{
   struct disk_entry *src, *dst;
   int result = -1;
   char source[DISK_PATH];
   if (!disk_normalize(source, from))
      return -1;
   disk_lock();
   disk_gate_at(DISK_GATE_RENAME, source);
   if (disk_frozen)
   {
      disk_unlock();
      return -1;
   }
   src = disk_find(source);
   dst = disk_find(to);
   if (disk_fault == DISK_FAULT_RENAME && !strcmp(source, disk_fault_path))
      disk_fault_hits++;
   else if (src && !src->directory && (!dst || !dst->directory)
          && disk_parent_is_directory(to) && disk_normalize(src->path, to))
   {
      if (dst && dst != src)
         disk_unlink(dst);
      result = 0;
      if (disk_undo.tracing)
      {
         char site = disk_save_site(src->path, disk_undo.primary, true);
         if (site)
            disk_undo_receipt(src->path, site,
                  disk_undo_image(src->bytes, src->size), '=');
      }
#ifdef HAVE_THREADS
      src->rename_thread = sthread_get_current_thread_id();
      if (disk_flush_recording && disk_decode_gen
            && disk_flush_count < DISK_FLUSH_MAX)
      {
         uint32_t gen = 0;
         if (disk_decode_gen(src->bytes, src->size, &gen))
         {
            struct disk_flush_record *rec = &disk_flushes[disk_flush_count++];
            rec->thread = src->rename_thread;
            rec->gen    = gen;
            rec->size   = src->size;
            strlcpy(rec->path, src->path, sizeof(rec->path));
         }
      }
      if (disk_watch_path && !strcmp(src->path, disk_watch_path))
         scond_broadcast(disk_cond);
#endif
      disk_gate_at(DISK_GATE_RENAMED, source);
   }
   disk_unlock();
   return result;
}

static int RETRO_CALLCONV disk_stat64(const char *path, int64_t *size)
{
   struct disk_entry *entry;
   int flags = 0;
   disk_lock();
   if ((entry = disk_find(path)))
   {
      if (size)
         *size = entry->size;
      flags = RETRO_VFS_STAT_IS_VALID;
      if (entry->directory)
         flags |= RETRO_VFS_STAT_IS_DIRECTORY;
   }
   disk_unlock();
   return flags;
}

static int RETRO_CALLCONV disk_stat(const char *path, int32_t *size)
{
   int64_t len = 0;
   int flags = disk_stat64(path, &len);
   if (size)
      *size = (int32_t)len;
   return flags;
}

/* Older rows use a VFS without timestamp metadata. */
static int RETRO_CALLCONV disk_get_mtime(const char *path, int64_t *mtime)
{
   int result = -1;
   const struct disk_entry *entry;
   disk_lock();
   if (disk_recovery.metadata && (entry = disk_find(path)))
   {
      *mtime = entry->mtime;
      result = 0;
   }
   disk_unlock();
   return result;
}

static int RETRO_CALLCONV disk_set_mtime(const char *path, int64_t mtime)
{
   int result = -1;
   struct disk_entry *entry;
   disk_lock();
   if (disk_recovery.metadata && (entry = disk_find(path)))
   {
      entry->mtime = mtime;
      if (disk_mtime < mtime)
         disk_mtime = mtime;
      result = 0;
   }
   disk_unlock();
   return result;
}

static int RETRO_CALLCONV disk_mkdir(const char *path)
{
   struct disk_entry *entry;
   int result;
   disk_lock();
   entry = disk_find(path);
   if (entry)
      result = entry->directory ? -2 : -1;
   else if (!disk_frozen && (!strcmp(path, "/") || disk_parent_is_directory(path))
         && disk_create(path, true))
      result = 0;
   else
      result = -1;
   disk_unlock();
   return result;
}

static struct retro_vfs_dir_handle *RETRO_CALLCONV disk_opendir(
      const char *path, bool include_hidden)
{
   struct retro_vfs_dir_handle *h;
   size_t n;
   (void)include_hidden;
   if (!(disk_stat64(path, NULL) & RETRO_VFS_STAT_IS_DIRECTORY)
         || !(h = calloc(1, sizeof(*h))))
      return NULL;
   n = disk_normalize(h->path, path);
   if (!n || n + 1 >= DISK_PATH)
   {
      free(h);
      return NULL;
   }
   if (h->path[n - 1] != '/')
      h->path[n] = '/';
   return h;
}

static bool RETRO_CALLCONV disk_readdir(struct retro_vfs_dir_handle *h)
{
   size_t n = strlen(h->path);
   bool found = false;
   disk_lock();
   while (h->next < DISK_FILES && !found)
   {
      struct disk_entry *entry = &disk[h->next++];
      if (!strncmp(entry->path, h->path, n) && entry->path[n]
            && !strchr(entry->path + n, '/') && !strchr(entry->path + n, '\\'))
      {
         strlcpy(h->name, entry->path + n, sizeof(h->name));
         h->is_dir = entry->directory;
         found = true;
      }
   }
   disk_unlock();
   return found;
}

static const char *RETRO_CALLCONV disk_dir_name(struct retro_vfs_dir_handle *h)
{
   return h->name;
}

static bool RETRO_CALLCONV disk_is_dir(struct retro_vfs_dir_handle *h)
{
   return h->is_dir;
}

static int RETRO_CALLCONV disk_closedir(struct retro_vfs_dir_handle *h)
{
   free(h);
   return 0;
}

static void disk_init(void)
{
   static struct retro_vfs_interface iface;
   struct retro_vfs_interface_info info;
   iface.get_path        = disk_path;
   iface.open            = disk_open;
   iface.close           = disk_close;
   iface.size            = disk_size;
   iface.tell            = disk_tell;
   iface.seek            = disk_seek;
   iface.read            = disk_read;
   iface.write           = disk_write;
   iface.flush           = disk_flush;
   iface.remove          = disk_remove;
   iface.rename          = disk_rename;
   iface.truncate        = disk_truncate;
   iface.stat            = disk_stat;
   iface.mkdir           = disk_mkdir;
   iface.opendir         = disk_opendir;
   iface.readdir         = disk_readdir;
   iface.dirent_get_name = disk_dir_name;
   iface.dirent_is_dir   = disk_is_dir;
   iface.closedir        = disk_closedir;
   iface.stat_64         = disk_stat64;
   iface.get_mtime       = disk_get_mtime;
   iface.set_mtime       = disk_set_mtime;
   info.required_interface_version = 5;
   info.iface = &iface;
   filestream_vfs_init(&info);
   path_vfs_init(&info);
   dirent_vfs_init(&info);
}

static void disk_reset(void)
{
   size_t i;
   for (i = 0; i < DISK_FILES; i++)
      disk_unlink(&disk[i]);
   disk_armed = DISK_GATE_NONE;
   disk_arm_id = disk_reached_id = 0;
   disk_hold_path[0] = disk_fault_path[0] = '\0';
   disk_fault = DISK_FAULT_NONE;
   disk_frozen = false;
   disk_fault_hits = 0;
   memset(&disk_recovery, 0, sizeof(disk_recovery));
   memset(&disk_undo, 0, sizeof(disk_undo));
   disk_mtime = 0;
#ifdef HAVE_THREADS
   disk_drain_deadline = 0;
   disk_drain_expired = false;
   disk_gate_thread = 0;
   disk_fault_writer = disk_main;
   disk_fault_left = 0;
   disk_fault_gen_num = 0;
   memset(disk_fault_gens, 0, sizeof(disk_fault_gens));
   disk_fault_retry_pending = false;
   disk_flush_count = 0;
   disk_flush_recording = false;
#endif
}

#endif
