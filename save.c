/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2016-2019 - Brad Parker
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <string.h>

#include <lists/string_list.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <rthreads/rthreads.h>
#include <encodings/crc32.h>
#ifdef HAVE_THREADS
#include <features/features_cpu.h>
#include <rthreads/retro_eventcount.h>
#endif
#include <retro_atomic.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "autosave.h"
#include "content.h"
#include "core.h"
#include "core_info.h"
#include "msg_hash.h"
#include "runloop.h"
#include "save_backups.h"
#include "verbosity.h"
#include "gfx/video_driver.h"
#ifdef HAVE_CHEATS
#include "cheat_manager.h"
#include <compat/strl.h>
#endif

struct ram_type
{
   const char *path;
   int type;
};

static struct string_list *task_save_files = NULL;
/* An unsynced write may have left bytes the disk does not hold yet: a
 * synced request writes them again even when they match. */
static bool save_files_unsynced = false;
/* The last event_save_files() put an image whose copy failed in the
 * held file, or kept one only in memory */
static bool save_files_held      = false;
static bool save_files_in_memory = false;

typedef struct autosave autosave_t;

#ifdef HAVE_THREADS
/* Autosave support. */
struct autosave_st
{
   autosave_t **list;
   unsigned num;
   unsigned depth;
   /* For the autosave_init() after autosave_deinit_carry(): per slot,
    * its joined worker's last write was not its memory. */
   bool *carry;
   unsigned carry_num;
   /* That init starts from off after the load's own start: memory may
    * have changed meanwhile, so each file is written once. */
   bool every;
   bool load_started;
   bool loaded; /* The content load read the files, until their list goes */
};

struct autosave
{
   void *buffer;
   void *snapshot;
   /* Copies the main thread made for flushes, written in turn before
    * any later image; flush_owed[i] is owed once flush_buf[i] is
    * written. Slot i is the main thread's while flush[i] is 0. */
   void *flush_buf[2];
   int flush_owed[2];
   /* main_gen when flush_buf[i] and the snapshot were filled */
   int flush_gen[2];
   int snapshot_gen;
   /* The core's frame count and rate when the snapshot was filled */
   double snapshot_fps;
   unsigned snapshot_frames;
   /* Worker only: main_gen of the last image written here */
   int put_gen;
   char *path;
   /* The target and its autosave_tmp_suffix(), then the target:
    * content_write_target() */
   char *tmp_path;
   const char *target;
   /* Its file's session state; outlives the handle */
   struct save_file *file;
   /* Retired handles whose workers may not have ended yet */
   autosave_t *prev;
   sthread_t *thread;
   size_t bufsize;
   /* Main thread only: retired, when to try a replacement again */
   retro_time_t retry_time;
   /* Worker only: when it last wrote the file */
   retro_time_t last_write;
   /* What the worker sleeps on: the copy it asked for, the end of its
    * interval, or quit. */
   retro_eventcount_t ec;
   unsigned interval;
   unsigned type;
   unsigned flush_fill; /* Main thread only: the slot filled next */
   unsigned flush_take; /* Worker only: the slot written next */
   /* Only the main thread reads live SRAM. The worker requests a copy
    * and waits until autosave_check() has made it and cleared this. */
   retro_atomic_int_t snapshot_requested;
   /* AUTOSAVE_FLUSH_FULL, plus what flushes that came while both were
    * set owe after it */
   retro_atomic_int_t flush[2];
   /* Counts the main thread's own writes of the file: an image taken
    * before the last one is older than the file. */
   retro_atomic_int_t main_gen;
   /* Set by the worker from its last check of main_gen until its
    * write is done. */
   retro_atomic_int_t committing;
   /* The stat of each temporary the worker renames over the file, set
    * before the rename (autosave_file_changed()); own_seq counts them */
   retro_atomic_int_t own_stat;
   retro_atomic_int_t own_seq;
   retro_atomic_int_t quit;
   /* The worker's last store: the handle is the main thread's after it */
   retro_atomic_int_t exited;
   bool compress;
   bool ec_inited;
   /* buffer is not on disk: written at the next copy whatever it
    * holds. Set before the worker starts, then the worker's; the main
    * thread reads it only while the worker waits for a copy or has
    * ended. */
   bool unwritten;
};

static struct autosave_st autosave_state;

/* Worker only: autosave_settled()'s state */
struct autosave_settle
{
   /* The first check that saw the snapshot not on disk */
   retro_time_t since;
   /* Paid for settled writes, refilled with time */
   retro_time_t credit;
   retro_time_t credit_time;
   /* When a failed write is tried again */
   retro_time_t retry;
   unsigned since_frames;
   bool dirty;
};
#endif

enum save_file_flags
{
   SAVE_FILE_LOADED_NONBLANK    = (1 << 0),
   SAVE_FILE_BACKUP_FAILED      = (1 << 2),
   SAVE_FILE_BACKUP_NOTICED     = (1 << 3),
   SAVE_FILE_UNREADABLE_NOTICED = (1 << 4),
   SAVE_FILE_WRITE_FAILED       = (1 << 6),
   SAVE_FILE_WRITE_NOTICED      = (1 << 7),
   SAVE_FILE_RECOVERY_NOTICED   = (1 << 8),
   SAVE_FILE_FLUSH_RECOVERED    = (1 << 9),
   SAVE_FILE_FLUSH_LOST         = (1 << 10),
   SAVE_FILE_CHANGED_ELSEWHERE  = (1 << 11),
   SAVE_FILE_CHANGED_NOTICED    = (1 << 12),
   SAVE_FILE_RECOVERY_MADE      = (1 << 13),
   SAVE_FILE_WRITTEN_AFTER      = (1 << 14),
   SAVE_FILE_HELD_NOTICED       = (1 << 15),
   /* With BACKUP_FAILED: its image went to the held file */
   SAVE_FILE_BACKUP_HELD        = (1 << 16),
   /* Longer than the memory it was loaded into, not written since */
   SAVE_FILE_LARGER             = (1 << 27)
};

/* Saving off for want of a folder: main thread only */
enum save_file_rec_flags
{
   SAVE_FILE_REC_RAN            = (1 << 0), /* a frame ran */
   SAVE_FILE_REC_CRC            = (1 << 1), /* rec_crc is set */
   SAVE_FILE_REC_KEPT           = (1 << 2), /* a recovery file holds it */
   SAVE_FILE_REC_UNSYNCED       = (1 << 3)
};

/* save_file.held: the session's one recovery file while a copy fails */
enum save_file_held
{
   SAVE_FILE_HELD_NONE = 0,
   SAVE_FILE_HELD_BUSY,         /* a thread makes or replaces it */
   SAVE_FILE_HELD_MADE
};

/* One per save file, found by path, for the session. Workers read and
 * raise these; the main thread makes them, frees them and turns the
 * raised flags into notices. */
struct save_file
{
   retro_atomic_size_t loaded; /* bytes read at load */
   retro_atomic_int_t owed;    /* 1 << enum save_backup_reason */
   retro_atomic_int_t flags;   /* enum save_file_flags */
   retro_atomic_int_t stat;    /* save_file_stat(), 0 until kept */
   /* The number of this session's first before-state-load copy, never
    * pruned; 0 until made */
   retro_atomic_int_t first_bsl;
   /* enum save_backups_place of the last recovery file and outside
    * change copy, for their notices */
   retro_atomic_int_t rec_place;
   retro_atomic_int_t copy_place;
   /* enum save_file_held; held_path is named before MADE and never
    * changes after */
   retro_atomic_int_t held;
   char *held_path;
   /* Save RAM at the first frame or in the last recovery file */
   uint32_t rec_crc;
   unsigned rec_flags;          /* enum save_file_rec_flags */
   char *path;                  /* main thread */
   struct save_file *next;      /* main thread */
};

/* Every file's state, by path; each slot's, by slot */
static struct save_file *save_file_list   = NULL;
static struct save_file **save_file_slots = NULL;
static size_t save_file_slots_num         = 0;

/* While a save of the files writes: the first file whose recovery it
 * names, told once it ends, for the files after it in that folder
 * too. */
static unsigned save_files_rec_depth;
static char *save_files_rec_path;
static char *save_files_rec_dir;
static bool save_files_rec_more;
static bool save_files_rec_log;

/* Changes at every content load and unload, and as a session's console
 * brings its files. Main thread only. */
static unsigned content_savefile_lifetimes = 0;
static unsigned content_save_write_count   = 0;
static unsigned content_state_fetch_count  = 0;

/* Marks @slot's memory as having had a size this session: only then
 * does a drop to 0 bytes empty its save at close. */
static void content_mark_sized(unsigned slot,
      const retro_ctx_memory_info_t *mem_info)
{
   if (     mem_info->data && mem_info->size
         && task_save_files && slot < task_save_files->size
         && !task_save_files->elems[slot].userdata)
      task_save_files->elems[slot].userdata = malloc(1);
}

/* Where file systems usually ignore case, two spellings of a name are
 * one file; Windows takes either separator. */
#if defined(_WIN32)
static bool save_path_equal(const char *a, const char *b)
{
   if (!a || !b)
      return false;
   for (; *a && *b; a++, b++)
      if (     tolower((unsigned char)*a) != tolower((unsigned char)*b)
            && !(   (*a == '/' || *a == '\\')
                 && (*b == '/' || *b == '\\')))
         return false;
   return *a == *b;
}
#define SAVE_PATH_EQUAL(a, b) save_path_equal(a, b)
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
#define SAVE_PATH_EQUAL(a, b) string_is_equal_noncase(a, b)
#else
#define SAVE_PATH_EQUAL(a, b) string_is_equal(a, b)
#endif

/* Main thread: @path's state, made at its first use and kept until
 * path_deinit_savefile(); never moved, as workers hold it. */
static struct save_file *save_file_at(const char *path)
{
   struct save_file *f;
   if (!path)
      return NULL;
   for (f = save_file_list; f; f = f->next)
      if (SAVE_PATH_EQUAL(f->path, path))
         return f;
   if (!(f = (struct save_file*)malloc(sizeof(*f))))
      return NULL;
   if (!(f->path = strdup(path)))
   {
      free(f);
      return NULL;
   }
   retro_atomic_size_init(&f->loaded, 0);
   retro_atomic_int_init(&f->owed, 0);
   retro_atomic_int_init(&f->flags, 0);
   retro_atomic_int_init(&f->stat, 0);
   retro_atomic_int_init(&f->first_bsl, 0);
   retro_atomic_int_init(&f->rec_place, 0);
   retro_atomic_int_init(&f->copy_place, 0);
   retro_atomic_int_init(&f->held, SAVE_FILE_HELD_NONE);
   f->held_path   = NULL;
   f->rec_crc     = 0;
   f->rec_flags   = 0;
   f->next        = save_file_list;
   save_file_list = f;
   return f;
}

/* Main thread: slot @slot's file state. The list grows as a session's
 * consoles come up, and the slots with it. */
static struct save_file *save_file_get(unsigned slot)
{
   if (!task_save_files || slot >= task_save_files->size)
      return NULL;
   if (slot >= save_file_slots_num)
   {
      struct save_file **slots = (struct save_file**)realloc(
            save_file_slots, task_save_files->size * sizeof(*slots));
      if (!slots)
         return NULL;
      memset(slots + save_file_slots_num, 0,
            (task_save_files->size - save_file_slots_num) * sizeof(*slots));
      save_file_slots     = slots;
      save_file_slots_num = task_save_files->size;
   }
   if (!save_file_slots[slot])
      save_file_slots[slot] = save_file_at(
            task_save_files->elems[slot].data);
   return save_file_slots[slot];
}

static void save_file_owe(struct save_file *f,
      enum save_backup_reason reason)
{
   if (f)
      retro_atomic_fetch_or_int(&f->owed, 1 << reason);
}

/* @bits: 1 << enum save_backup_reason each */
static void save_file_owe_bits(struct save_file *f, int bits)
{
   if (f && bits)
      retro_atomic_fetch_or_int(&f->owed, bits);
}

/* In owed above the reasons: raised in the step that owes its copy, so
 * a payer that finds one raised finds that copy owed or made. */
#define SAVE_FILE_OWED_BLANKED_SEEN (1 << 29)
#define SAVE_FILE_OWED_CUT_SEEN     (1 << 30)
#define SAVE_FILE_OWED_REASONS      ((1 << SAVE_BACKUP_REASON_LAST) - 1)
/* A reason's mark, 1 << (reason + SAVE_FILE_OWED_PAYING), while one
 * thread makes its copy: the other leaves the file until it is made. */
#define SAVE_FILE_OWED_PAYING       16

/* Owes @reason's copy unless @seen is raised. */
static void save_file_owe_once(struct save_file *f,
      enum save_backup_reason reason, int seen)
{
   int owed;
   do
   {
      owed = retro_atomic_load_acquire_int(&f->owed);
      if (owed & seen)
         return;
   } while (!retro_atomic_cas_int(&f->owed, owed,
            owed | seen | (1 << reason)));
}

/* @path's size and mtime in one word, so either thread reads or keeps
 * it at once: never 0, and 1 when @path is missing. An unknown mtime
 * counts as 0. */
static int save_file_stat(const char *path)
{
   int64_t mtime = 0;
   int64_t size  = path_get_size(path);
   uint32_t key;
   if (size < 0)
      return 1;
   if (!path_get_mtime(path, &mtime))
      mtime = 0;
   key = ((uint32_t)size * 2654435761u ^ (uint32_t)mtime
         ^ (uint32_t)((uint64_t)mtime >> 32) * 40503u) & 0x7FFFFFFFu;
   return key > 1 ? (int)key : 2;
}

/* @written: false for what a failed write left */
static void save_file_keep(struct save_file *f, int stat, bool written)
{
   if (!f)
      return;
   retro_atomic_store_release_int(&f->stat, stat);
   if (     written
         && (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_RECOVERY_MADE))
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_WRITTEN_AFTER);
}

/* At load and after each own write: read back, not taken from the
 * clock, so coarse mtimes (FAT: 2 s) never look like a change. */
static void save_file_keep_stat(struct save_file *f, const char *path)
{
   if (f)
      save_file_keep(f, save_file_stat(path), true);
}

/* Another program wrote @path since it was loaded or last written
 * here. Not when it is gone: nothing to keep. */
static bool save_file_differs(struct save_file *f, const char *path)
{
   int stat, now;
   return   f
         && (stat = retro_atomic_load_acquire_int(&f->stat))
         && (now = save_file_stat(path)) != stat
         && now != 1;
}

/* @seq for save_backups_copy_file_at() of @f's file for @r: the session's
 * first state-load copy is kept and recorded. NULL when there is none
 * to keep nor to record. */
static unsigned *save_file_seq(struct save_file *f, unsigned r,
      unsigned *seq)
{
   if (!f)
      return NULL;
   *seq = (unsigned)retro_atomic_load_acquire_int(&f->first_bsl);
   return (*seq || r == SAVE_BACKUP_BEFORE_STATE_LOAD) ? seq : NULL;
}

/* After a copy for @r made with save_file_seq() */
static void save_file_seq_made(struct save_file *f, unsigned r,
      unsigned seq)
{
   if (f && seq && r == SAVE_BACKUP_BEFORE_STATE_LOAD)
      (void)retro_atomic_cas_int(&f->first_bsl, 0, (int)seq);
}

/* All 0x00 or all 0xFF */
static bool save_image_blank(const void *data, size_t len)
{
   size_t i;
   const unsigned char *p = (const unsigned char*)data;
   if (!len || (p[0] != 0x00 && p[0] != 0xFF))
      return false;
   for (i = 1; i < len; i++)
      if (p[i] != p[0])
         return false;
   return true;
}

/* @data, meant for @path, in the session's one recovery file while a
 * copy @path owes fails: made once (with @make), then replaced as the
 * image changes. False when that file does not hold it. */
static bool save_file_hold(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync, bool make)
{
   bool ok = false;
   int was = retro_atomic_load_acquire_int(&f->held);
   if (     !len || was == SAVE_FILE_HELD_BUSY
         || (was == SAVE_FILE_HELD_NONE && !make)
         || !retro_atomic_cas_int(&f->held, was, SAVE_FILE_HELD_BUSY))
      return false;
   /* A shorter image would cut the held one: it goes elsewhere */
   if (was == SAVE_FILE_HELD_MADE)
      ok =     path_get_size(f->held_path) <= (int64_t)len
            && (   filestream_matches_buf(f->held_path, data, len)
                || (sync
                  ? filestream_write_file_atomic_synced(f->held_path, data,
                     (int64_t)len)
                  : filestream_write_file_atomic(f->held_path, data,
                     (int64_t)len)));
   else if ((   f->held_path
             || (f->held_path = (char*)malloc(PATH_MAX_LENGTH)))
         && save_backups_recover_away(f->held_path, PATH_MAX_LENGTH, path,
            data, len, sync))
   {
      ok  = true;
      was = SAVE_FILE_HELD_MADE;
   }
   retro_atomic_store_release_int(&f->held, was);
   return ok;
}

/* @a and @b name the same file: Windows lists a folder's files with a
 * separator the made name may not have used. */
static bool save_file_same_path(const char *a, const char *b)
{
#ifdef _WIN32
   return save_path_equal(a, b);
#else
   return string_is_equal(a, b);
#endif
}

/* A flush's or close's recovery file @rec keeps its image: when it is
 * the held one (an image both held), the next hold makes another. True
 * when it was, and so already named once its notice was shown. */
static bool save_file_unhold(struct save_file *f, const char *rec)
{
   return   f
         && retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE
         && save_file_same_path(f->held_path, rec)
         && retro_atomic_cas_int(&f->held, SAVE_FILE_HELD_MADE,
            SAVE_FILE_HELD_NONE);
}

/* @path holds more than @len bytes of save, compressed or not */
static bool save_file_longer_than(const char *path, size_t len)
{
#if defined(HAVE_COMPRESSION)
   int64_t size     = -1;
   rzipstream_t *in = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
   if (in)
   {
      size = rzipstream_get_size(in);
      rzipstream_close(in);
   }
   if (size >= 0)
      return size > (int64_t)len;
#endif
   return path_get_size(path) > (int64_t)len;
}

/* The save at @path, compressed or not, starts with @data */
static bool save_file_starts(const char *path, const void *data, size_t len)
{
   char buf[1024];
   const char *mem    = (const char*)data;
#if defined(HAVE_COMPRESSION)
   rzipstream_t *file = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ);
#else
   RFILE *file        = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
#endif
   if (!file)
      return false;
   while (len)
   {
      size_t n = len < sizeof(buf) ? len : sizeof(buf);
#if defined(HAVE_COMPRESSION)
      if (rzipstream_read(file, buf, n) != (int64_t)n)
         break;
#else
      if (filestream_read(file, buf, n) != (int64_t)n)
         break;
#endif
      if (memcmp(buf, mem, n))
         break;
      mem += n;
      len -= n;
   }
#if defined(HAVE_COMPRESSION)
   rzipstream_close(file);
#else
   filestream_close(file);
#endif
   return !len;
}

/* @data, a core's memory, is still what the core was given of the longer
 * save at @path: a write would only cut the file */
static bool save_file_holds_more(struct save_file *f, const char *path,
      const void *data, size_t len)
{
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->flags) & SAVE_FILE_LARGER))
      return false;
   if (     len
         && save_file_longer_than(path, len)
         && save_file_starts(path, data, len))
      return true;
   /* What is written now is the save */
   retro_atomic_fetch_and_int(&f->flags, ~SAVE_FILE_LARGER);
   return false;
}

/* Makes the copies @f owes before @path is written over with @data.
 * False when one is owed and not made: the file must stay as it is,
 * and with @hold @data goes to save_file_hold() and the failure is
 * raised; without it, the caller tells where @data went or raises it.
 * Without @copy (a write inside a frame) nothing is copied. @changed is
 * cleared when the file was gone by its changed-elsewhere copy. */
static bool save_file_pay(struct save_file *f, const char *path,
      const void *data, size_t len, bool copy, bool sync, bool hold,
      bool *changed)
{
   unsigned r;
   int owed;
   if (!f)
      return true;
   if (     save_image_blank(data, len)
         && (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_LOADED_NONBLANK))
      save_file_owe_once(f, SAVE_BACKUP_BLANKED,
            SAVE_FILE_OWED_BLANKED_SEEN);
   /* Shorter than the save as loaded: an old core's partial load, a
    * shrink or an erase. */
   if (len < (size_t)retro_atomic_load_acquire_size(&f->loaded))
      save_file_owe_once(f, SAVE_BACKUP_CUT, SAVE_FILE_OWED_CUT_SEEN);
   if (!(owed = retro_atomic_load_acquire_int(&f->owed)
            & SAVE_FILE_OWED_REASONS))
      return true;
   if (!copy)
      return false;
   for (r = 0; r < SAVE_BACKUP_REASON_LAST; r++)
   {
      int now;
      unsigned seq = 0;
      int mark     = 1 << (r + SAVE_FILE_OWED_PAYING);
      enum save_backups_place place = SAVE_BACKUPS_PLACE_COPIES;
      enum save_backup_result res;
      if (!(owed & (1 << r)))
         continue;
      /* Claimed once, so no copy is made of a file already written */
      for (;;)
      {
         now = retro_atomic_load_acquire_int(&f->owed);
         if (     !(now & (1 << r)) || (now & mark)
               || retro_atomic_cas_int(&f->owed, now, now | mark))
            break;
      }
      if (now & mark)
         return false;
      if (!(now & (1 << r)))
         continue;
      res = save_backups_copy_file_at(path, (enum save_backup_reason)r,
            sync, save_file_seq(f, r, &seq), &place);
      if (res == SAVE_BACKUP_FAILED)
      {
         retro_atomic_fetch_and_int(&f->owed, ~mark);
         if (!hold)
         {
            RARCH_WARN("[SRAM] Couldn't back up \"%s\" (%s) before "
                  "writing it.\n", path,
                  save_backups_reason_name((enum save_backup_reason)r));
            return false;
         }
         /* Held before the notice is raised, so it names the file */
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED
               | (save_file_hold(f, path, data, len, sync, true)
                  ? SAVE_FILE_BACKUP_HELD : 0));
         return false;
      }
      /* Once per reason a load, a state load or an outside change,
       * so a worker may log it. */
      if (res == SAVE_BACKUP_MADE)
      {
         save_file_seq_made(f, r, seq);
         RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
               path, save_backups_reason_name((enum save_backup_reason)r));
      }
      if (r == SAVE_BACKUP_CHANGED_ELSEWHERE)
      {
         if (res == SAVE_BACKUP_NO_FILE)
            *changed = false;
         else
            retro_atomic_store_release_int(&f->copy_place, (int)place);
      }
      retro_atomic_fetch_and_int(&f->owed, ~(mark | (1 << r)));
   }
   return true;
}

/* On screen with the file's name, and @dir for a second %s; with
 * @log, also in the log with its path (never from autosave_check()). */
static void save_file_notice_in(enum msg_hash_enums msg, const char *path,
      const char *dir, bool log)
{
   char s[256];
   unsigned waiting = runloop_state_get_ptr()->notices.count;
   bool lost = msg == MSG_SAVE_WRITE_FAILED;
   int _len = snprintf(s, sizeof(s), msg_hash_to_str(msg),
         path_basename_nocompression(path), dir);
   if (_len < 0)
      return;
   if ((size_t)_len >= sizeof(s))
      _len = (int)sizeof(s) - 1;
   /* Wipes no notice that waits, unless a full queue would drop a lost
    * save's. The flush over an empty queue is for the Qt companion,
    * whose status bar drops a message without one. */
   runloop_msg_queue_push(s, (size_t)_len, lost ? 2 : 1, 180,
         !waiting || (lost && waiting == RUNLOOP_NOTICE_CAPACITY), NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
   if (log)
   {
      size_t len = 2 * PATH_MAX_LENGTH + sizeof(s);
      char *full = (char*)malloc(len);
      if (full)
      {
         snprintf(full, len, msg_hash_to_str(msg), path, dir);
         RARCH_WARN("[SRAM] %s\n", full);
         free(full);
      }
   }
}

static void save_file_notice(enum msg_hash_enums msg, const char *path,
      bool log)
{
   save_file_notice_in(msg, path, "", log);
}

/* The folder at @place (enum save_backups_place) @path's file is in,
 * in @dir when it fits; @own as in save_backups_place_dir(). No full
 * path: just the folder's name. */
static const char *save_file_place_dir(char *dir, const char *path,
      int place, bool own)
{
   if (dir && save_backups_place_dir(dir, PATH_MAX_LENGTH, path,
            (enum save_backups_place)place, own))
      return dir;
   return place == SAVE_BACKUPS_PLACE_COPIES
      ? SAVE_BACKUPS_DIR : SAVE_BACKUPS_RECOVERY_DIR;
}

/* Names the folder at @place its file is in */
static void save_file_place_notice(enum msg_hash_enums msg,
      const char *path, int place, bool own, bool log)
{
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   save_file_notice_in(msg, path,
         save_file_place_dir(dir, path, place, own), log);
   free(dir);
}

static void save_files_rec_begin(void)
{
   save_files_rec_depth++;
}

static void save_files_rec_end(void)
{
   if (!save_files_rec_depth || --save_files_rec_depth)
      return;
   if (save_files_rec_path)
      save_file_notice_in(save_files_rec_more
            ? MSG_SAVES_WRITE_RECOVERED : MSG_SAVE_WRITE_RECOVERED,
            save_files_rec_path, save_files_rec_dir, save_files_rec_log);
   free(save_files_rec_path);
   free(save_files_rec_dir);
   save_files_rec_path = NULL;
   save_files_rec_dir  = NULL;
   save_files_rec_more = false;
   save_files_rec_log  = false;
}

/* MSG_SAVE_WRITE_RECOVERED for @path, its recovery at @place: in a save
 * of the files, one notice for the files it names in one folder. */
static void save_file_rec_notice(const char *path, int place, bool log)
{
   char *dir = save_files_rec_depth ? (char*)malloc(PATH_MAX_LENGTH) : NULL;
   if (dir)
   {
      const char *in = save_file_place_dir(dir, path, place, false);
      if (!save_files_rec_path)
      {
         if (in != dir)
            strlcpy(dir, in, PATH_MAX_LENGTH);
         if ((save_files_rec_path = strdup(path)))
         {
            save_files_rec_dir = dir;
            save_files_rec_log = log;
            return;
         }
      }
      else if (     string_is_equal(in, save_files_rec_dir)
               && !string_is_equal(path, save_files_rec_path))
      {
         save_files_rec_more = true;
         free(dir);
         return;
      }
      free(dir);
   }
   save_file_place_notice(MSG_SAVE_WRITE_RECOVERED, path, place, false,
         log);
}

/* A copy that failed: with @held (the image went to the held file)
 * the file's folder once a session, unless a flush's image replaced it
 * and that flush's notice names it; else, once a session, that it
 * stays in memory. */
static void save_file_backup_notice(struct save_file *f, const char *path,
      bool held, bool log)
{
   if (held)
   {
      if (     retro_atomic_load_acquire_int(&f->held) == SAVE_FILE_HELD_MADE
            && !(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_HELD_NOTICED)
               & SAVE_FILE_HELD_NOTICED))
         save_file_rec_notice(path,
               (int)save_backups_place_of(f->held_path), log);
   }
   else if (!(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_NOTICED)
            & SAVE_FILE_BACKUP_NOTICED))
      save_file_notice(MSG_SAVE_BACKUP_FAILED, path, log);
}

#ifdef HAVE_THREADS
/* Set in a slot of autosave.flush while its flush waits or is being
 * written; the bits below KEPT are owed once it is written. */
#define AUTOSAVE_FLUSH_FULL (1 << 30)
/* The worker is writing the slot: its image is no longer replaced. */
#define AUTOSAVE_FLUSH_OUT  (1 << 29)
/* Memory that stays as it is: a newer flush may replace the image
 * before the worker takes it, and a failed write is left to the next
 * check, not recovered. */
#define AUTOSAVE_FLUSH_KEPT (1 << 28)
/* The main thread made the image's copies before writing the file
 * itself: the image is dropped unless already being written, and the
 * worker owes nothing for it. */
#define AUTOSAVE_FLUSH_PAID (1 << 27)
#define AUTOSAVE_FLUSH_BITS \
   (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_OUT | AUTOSAVE_FLUSH_KEPT \
    | AUTOSAVE_FLUSH_PAID)

/* A save that changes at every check is written at most this often. */
#ifndef AUTOSAVE_BUSY_USEC
#define AUTOSAVE_BUSY_USEC 60000000
#endif

/* Save RAM this small, with an interval this short, is checked every
 * AUTOSAVE_SETTLE_USEC and written once a game's save ends: see
 * autosave_settled(). */
#define AUTOSAVE_SETTLE_SIZE     (1 << 20)
#define AUTOSAVE_SETTLE_INTERVAL 10
#define AUTOSAVE_SETTLE_USEC     2000000
/* Frames for a core whose rate is missing or out of range */
#define AUTOSAVE_SETTLE_FRAMES   120
#define AUTOSAVE_SETTLE_FPS_MAX  1000.0
#define AUTOSAVE_SETTLE_BURST    3

static bool autosave_quitting(autosave_t *save)
{
   return retro_atomic_load_acquire_int(&save->quit) != 0;
}

static bool autosave_flush_waiting(autosave_t *save)
{
   return ((retro_atomic_load_acquire_int(&save->flush[0])
         | retro_atomic_load_acquire_int(&save->flush[1]))
         & AUTOSAVE_FLUSH_FULL) != 0;
}

/* Writes @image through the worker's own temporary, or in place where
 * the file can't be renamed (filestream_atomic_in_place()). False when
 * opening, writing, syncing or renaming failed: the file keeps its old
 * contents, unless written in place. */
static bool autosave_write(autosave_t *save, const void *image)
{
   int ret;
   intfstream_t *file = NULL;
   bool written       = false;
   bool in_place      = filestream_atomic_in_place(save->path);
   const char *out    = in_place ? save->path : save->tmp_path;

   if (save->compress)
      file = intfstream_open_rzip_file(out, RETRO_VFS_FILE_ACCESS_WRITE);
   else
      file = intfstream_open_file(out,
            RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);

   if (file)
   {
      written = intfstream_write(file, image,
            save->bufsize) == (int64_t)save->bufsize;
      if (intfstream_flush(file) != 0)
         written = false;
      if (intfstream_close(file) != 0)
         written = false;
      free(file);
   }

   if (in_place)
      return written;
   /* A rename keeps the size and mtime on every backend that has one */
   if (written)
   {
      retro_atomic_fetch_add_seq_cst_int(&save->own_seq, 1);
      retro_atomic_store_release_int(&save->own_stat,
            save_file_stat(save->tmp_path));
   }
   ret = filestream_finish_atomic_suffix(save->target,
         autosave_tmp_suffix(save->target), written, true);
   if (ret == 1)
      filestream_delete(save->tmp_path);
   return ret == 0;
}

/* A flush's image that could not be written: no later check has it. The
 * main thread shows the flag; a worker neither logs nor notifies. A
 * failed copy is told only when the image is lost. */
static void autosave_recover(autosave_t *save, const void *image,
      bool copy_failed)
{
   char *rec  = NULL;
   bool made  = false;
   bool named = false;
   if (     save->bufsize
         && (rec = (char*)malloc(PATH_MAX_LENGTH)))
      made = save_backups_recover(rec, PATH_MAX_LENGTH, save->path, image,
            save->bufsize, true) != 0;
   if (made && save->file)
   {
      named =  save_file_unhold(save->file, rec)
            && (retro_atomic_load_acquire_int(&save->file->flags)
               & SAVE_FILE_HELD_NOTICED);
      retro_atomic_store_release_int(&save->file->rec_place,
            (int)save_backups_place_of(rec));
   }
   free(rec);
   if (save->file)
      retro_atomic_fetch_or_int(&save->file->flags, made
            ? (named ? 0 : SAVE_FILE_FLUSH_RECOVERED)
              | SAVE_FILE_RECOVERY_MADE
            : SAVE_FILE_FLUSH_LOST
              | (copy_failed ? SAVE_FILE_BACKUP_FAILED : 0));
}

/* Worker, its write over: keeps the stat autosave_write() took of its
 * temporary, or, once the main thread began a write since @gen, its
 * main_gen at the commit's start, reads back what is there. In place
 * it is read back too, failed or not: what a failed write left is no
 * other program's. None when the main thread wrote: it kept its own. */
static void autosave_keep_stat(autosave_t *save, int seq, int gen,
      bool written)
{
   if (retro_atomic_load_acquire_int(&save->own_seq) == seq)
   {
      if (filestream_atomic_in_place(save->path))
         save_file_keep(save->file, save_file_stat(save->path), written);
   }
   else if (!written)
      return;
   else if (retro_atomic_load_seq_cst_int(&save->main_gen) == gen)
      save_file_keep(save->file,
            retro_atomic_load_acquire_int(&save->own_stat), true);
   else
      save_file_keep_stat(save->file, save->path);
}

/* Writes @image, taken at main_gen @gen, unless it is the last one
 * written, making the copies the file owes first. On failure the last
 * written image stays as it was and unwritten stays set, so the next
 * check writes; a @flush image the main thread has not backed up goes
 * to a recovery file. Any other image older than the main thread's
 * last write of the file is dropped, and so is a @flush image the main
 * thread backed up for that write. Memory erased to 0 bytes empties a
 * save, but makes none. */
static void autosave_put(autosave_t *save, const void *image, int gen,
      bool flush)
{
   bool changed;
   bool paid;
   if (     save->unwritten && !save->bufsize
         && !path_is_valid(save->path))
   {
      save->unwritten = false;
      return;
   }
   /* The main thread wrote the file since: buffer is not what it holds. */
   if (retro_atomic_load_acquire_int(&save->main_gen) != save->put_gen)
      save->unwritten = true;
   if (!save->unwritten && !memcmp(save->buffer, image, save->bufsize))
      return;
   save->unwritten = true;
   if (save_file_holds_more(save->file, save->path, image, save->bufsize))
   {
      save->put_gen   = gen;
      memcpy(save->buffer, image, save->bufsize);
      save->unwritten = false;
      return;
   }
   changed         = save_file_differs(save->file, save->path);
   /* After the stat: the main thread's own write may be the change. */
   if (retro_atomic_load_acquire_int(&save->main_gen) != gen)
   {
      if (!flush)
         return;
      changed = false;
   }
   if (changed)
      save_file_owe(save->file, SAVE_BACKUP_CHANGED_ELSEWHERE);
   if ((paid = save_file_pay(save->file, save->path, image, save->bufsize,
            true, true, !flush, &changed)))
   {
      bool dropped;
      bool written = false;
      int own_seq, own_gen;
      /* Told once its copy is made */
      if (changed)
         retro_atomic_fetch_or_int(&save->file->flags,
               SAVE_FILE_CHANGED_ELSEWHERE);
      /* Against autosave_main_write(): it sees this write under way,
       * or this sees its count. A flush's slot is flush_take's. */
      retro_atomic_fetch_add_seq_cst_int(&save->committing, 1);
      own_seq = retro_atomic_load_acquire_int(&save->own_seq);
      own_gen = retro_atomic_load_seq_cst_int(&save->main_gen);
      dropped = flush
         ? (retro_atomic_load_seq_cst_int(&save->flush[save->flush_take])
            & AUTOSAVE_FLUSH_PAID) != 0
         : retro_atomic_load_seq_cst_int(&save->main_gen) != gen;
      if (!dropped)
         written = autosave_write(save, image);
      /* Before the commit ends: see autosave_file_changed() */
      if (!dropped)
         autosave_keep_stat(save, own_seq, own_gen, written);
      retro_atomic_store_release_int(&save->committing, 0);
      if (dropped)
         return;
      if (written)
      {
         memcpy(save->buffer, image, save->bufsize);
         save->unwritten  = false;
         save->put_gen    = gen;
         save->last_write = cpu_features_get_time_usec();
         return;
      }
      if (!flush && save->file)
         retro_atomic_fetch_or_int(&save->file->flags,
               SAVE_FILE_WRITE_FAILED);
   }
   if (!flush)
      return;
   if (!(retro_atomic_load_acquire_int(
               &save->flush[save->flush_take]) & AUTOSAVE_FLUSH_PAID))
      autosave_recover(save, image, !paid);
   else if (!paid && save->file)
      retro_atomic_fetch_or_int(&save->file->flags, SAVE_FILE_BACKUP_FAILED);
}

/* Writes the next waiting flush, then owes what came with it. False
 * when none was waiting. */
static bool autosave_take_flush(autosave_t *save)
{
   int w, late;
   unsigned slot = save->flush_take;
   do
   {
      w = retro_atomic_load_acquire_int(&save->flush[slot]);
      if (!(w & AUTOSAVE_FLUSH_FULL))
         return false;
   } while (!retro_atomic_cas_int(&save->flush[slot], w,
            w | AUTOSAVE_FLUSH_OUT));
   /* Backed up already: the main thread writes the file itself. */
   if (!(w & AUTOSAVE_FLUSH_PAID))
      autosave_put(save, save->flush_buf[slot], save->flush_gen[slot],
            !(w & AUTOSAVE_FLUSH_KEPT));
   /* Owed before the slot empties: a main write that finds it empty
    * makes them from the file. */
   if (!(retro_atomic_load_acquire_int(&save->flush[slot])
         & AUTOSAVE_FLUSH_PAID))
      save_file_owe_bits(save->file, save->flush_owed[slot]);
   late = retro_atomic_exchange_int(&save->flush[slot], 0);
   save_file_owe_bits(save->file, late & ~AUTOSAVE_FLUSH_BITS);
   save->flush_take = !slot;
   return true;
}

/* Something for the worker: its copy, a flush, or quit. */
static bool autosave_woken(autosave_t *save)
{
   return   autosave_quitting(save)
         || !retro_atomic_load_acquire_int(&save->snapshot_requested)
         || autosave_flush_waiting(save);
}

/* AUTOSAVE_SETTLE_USEC of the core's own frames at @fps */
static unsigned autosave_settle_frames(double fps)
{
   if (!(fps >= 1.0 && fps <= AUTOSAVE_SETTLE_FPS_MAX))
      return AUTOSAVE_SETTLE_FRAMES;
   return (unsigned)(fps * (AUTOSAVE_SETTLE_USEC / 1000000) + 0.5);
}

/* Whether the snapshot, @changed since the previous check, is written
 * now. One not on disk is written at a check that sees it unchanged
 * once the core has run autosave_settle_frames() since it was first
 * seen, paid from credit (one write per 3 intervals, bursts of
 * AUTOSAVE_SETTLE_BURST), or @busy after it was first seen; a write
 * that failed an interval after it. */
static bool autosave_settled(autosave_t *save, struct autosave_settle *st,
      bool changed, retro_time_t now, retro_time_t busy)
{
   retro_time_t cost = (retro_time_t)save->interval * 3000000;
   if (     !save->unwritten
         && retro_atomic_load_acquire_int(&save->main_gen) == save->put_gen
         && !memcmp(save->buffer, save->snapshot, save->bufsize))
   {
      st->dirty = false;
      return false;
   }
   if (!st->dirty)
   {
      st->dirty        = true;
      st->since        = now;
      st->since_frames = save->snapshot_frames;
   }
   if (save->unwritten)
      return now >= st->retry;
   if (now - st->since >= busy)
      return true;
   if (     changed
         || save->snapshot_frames - st->since_frames
            < autosave_settle_frames(save->snapshot_fps))
      return false;
   st->credit     += now - st->credit_time;
   st->credit_time = now;
   if (st->credit > AUTOSAVE_SETTLE_BURST * cost)
      st->credit  = AUTOSAVE_SETTLE_BURST * cost;
   if (st->credit < cost)
      return false;
   st->credit     -= cost;
   return true;
}

static void autosave_thread(void *data)
{
   autosave_t *save  = (autosave_t*)data;
   /* Cadence: the previous check's copy, as a CRC */
   uint32_t prev_crc = encoding_crc32(0,
         (const uint8_t*)save->buffer, save->bufsize);
   bool prev_changed = false;
   retro_time_t busy = (retro_time_t)save->interval * 1000000;
   retro_time_t rest = busy;
   struct autosave_settle st;
   bool settle       =    save->bufsize <= AUTOSAVE_SETTLE_SIZE
                       && save->interval
                       && save->interval <= AUTOSAVE_SETTLE_INTERVAL;
   if (busy < AUTOSAVE_BUSY_USEC)
      busy = AUTOSAVE_BUSY_USEC;
   if (settle)
      rest = AUTOSAVE_SETTLE_USEC;
   st.since          = 0;
   st.credit         = (retro_time_t)save->interval * 3000000
      * AUTOSAVE_SETTLE_BURST;
   st.credit_time    = cpu_features_get_time_usec();
   st.retry          = 0;
   st.since_frames   = 0;
   st.dirty          = false;

   while (!autosave_quitting(save))
   {
      /* Ask for a copy and wait until the main thread has made it. */
      retro_atomic_store_release_int(&save->snapshot_requested, 1);
      for (;;)
      {
         int key;
         if (autosave_woken(save))
            break;
         key = retro_eventcount_prepare_wait(&save->ec);
         if (autosave_woken(save))
         {
            retro_eventcount_cancel_wait(&save->ec);
            break;
         }
         retro_eventcount_commit_wait(&save->ec, key);
      }

      /* A flush goes first. Any copy already made is older or no newer
       * than what the next one holds: ask again. */
      if (autosave_take_flush(save))
         continue;
      if (autosave_quitting(save))
         break;
      /* Woken by a flush the main thread took back to replace. */
      if (retro_atomic_load_acquire_int(&save->snapshot_requested))
         continue;

      /* The snapshot remains ours until the next request. Settling,
       * as autosave_settled() says; otherwise written at the first
       * check after a quiet one, once it settles, or once per busy
       * period while it keeps changing; one not yet on disk (a failed
       * or dropped write) at once. */
      {
         uint32_t crc     = encoding_crc32(0,
               (const uint8_t*)save->snapshot, save->bufsize);
         bool changed     = crc != prev_crc;
         retro_time_t now = cpu_features_get_time_usec();
         bool due         = settle
            ? autosave_settled(save, &st, changed, now, busy)
            :    save->unwritten || !changed || !prev_changed
              || now - save->last_write >= busy;
         if (due)
         {
            autosave_put(save, save->snapshot, save->snapshot_gen, false);
            if (!save->unwritten)
               st.dirty = false;
            st.retry     = now + (retro_time_t)save->interval * 1000000;
         }
         prev_crc     = crc;
         prev_changed = changed;
      }
      /* The main thread wrote since the copy: a newer one, not a rest */
      if (retro_atomic_load_acquire_int(&save->main_gen) != save->snapshot_gen)
      {
         st.retry = 0;
         continue;
      }

      /* Rest an interval; a flush or quit ends it early. */
      if (save->interval)
      {
         int key = retro_eventcount_prepare_wait(&save->ec);
         if (autosave_quitting(save) || autosave_flush_waiting(save))
            retro_eventcount_cancel_wait(&save->ec);
         else
            retro_eventcount_commit_wait_timeout(&save->ec, key, rest);
         autosave_take_flush(save);
      }
   }

   /* Handed over before the quit: no later check has these. */
   while (autosave_take_flush(save))
      ;

   retro_atomic_store_release_int(&save->exited, 1);
}

/**
 * autosave_new:
 * @path            : path to autosave file
 * @data            : pointer to buffer
 * @len             : size of @data buffer
 * @interval        : interval at which saves should be performed.
 * @type            : the RETRO_MEMORY_* id @data was read from
 * @unwritten       : @data is not on disk yet
 * @file            : its file's session state, or NULL
 *
 * Create and initialize autosave object. Logs nothing: it is also
 * called from autosave_check().
 *
 * @return Pointer to new autosave_t object if successful, otherwise
 * NULL.
 **/
static autosave_t *autosave_new(const char *path,
      const void *data, size_t len,
      unsigned interval, bool compress, unsigned type, bool unwritten,
      struct save_file *file)
{
   size_t      path_len, suffix_len;
   const char *suffix;
   void       *buf               = NULL;
   char       *target            = NULL;
   const char *to                = path;
   autosave_t *handle            = (autosave_t*)malloc(sizeof(*handle));
   if (!handle)
      return NULL;

   handle->compress              = compress;
   handle->ec_inited             = false;
   retro_atomic_int_init(&handle->quit, 0);
   retro_atomic_int_init(&handle->exited, 0);
   retro_atomic_int_init(&handle->snapshot_requested, 0);
   retro_atomic_int_init(&handle->flush[0], 0);
   retro_atomic_int_init(&handle->flush[1], 0);
   retro_atomic_int_init(&handle->main_gen, 0);
   retro_atomic_int_init(&handle->committing, 0);
   retro_atomic_int_init(&handle->own_stat, 0);
   retro_atomic_int_init(&handle->own_seq, 0);
   handle->flush_owed[0]         = 0;
   handle->flush_owed[1]         = 0;
   handle->flush_gen[0]          = 0;
   handle->flush_gen[1]          = 0;
   handle->snapshot_gen          = 0;
   handle->snapshot_fps          = 0.0;
   handle->snapshot_frames       = 0;
   handle->put_gen               = 0;
   handle->last_write            = cpu_features_get_time_usec();
   handle->flush_fill            = 0;
   handle->flush_take            = 0;
   handle->bufsize               = len;
   handle->interval              = interval;
   handle->type                  = type;
   handle->unwritten             = unwritten;
   handle->file                  = file;
   handle->retry_time            = 0;
   handle->buffer                = NULL;
   handle->snapshot              = NULL;
   handle->flush_buf[0]          = NULL;
   handle->flush_buf[1]          = NULL;
   handle->prev                  = NULL;
   handle->thread                = NULL;

   /* Own the path string rather than borrowing it. The caller's
    * path comes from task_save_files->elems[i].data, freed by
    * path_deinit_savefile() during the deinit chain. The worker
    * thread reads handle->path via intfstream_open_*(). Owning
    * the string keeps the lifetime contract local to
    * autosave_new/autosave_free rather than depending on top-
    * level deinit ordering at every call site. */
   if (!(handle->path = strdup(path)))
   {
      free(handle);
      return NULL;
   }

   if (     (target = (char*)malloc(PATH_MAX_LENGTH))
         && content_write_target(target, PATH_MAX_LENGTH, path))
      to = target;
   path_len                      = strlen(to);
   suffix                        = autosave_tmp_suffix(to);
   suffix_len                    = strlen(suffix) + 1;
   /* One block, freed as tmp_path */
   if (!(handle->tmp_path = (char*)malloc(2 * path_len + suffix_len + 1)))
   {
      free(target);
      free(handle->path);
      free(handle);
      return NULL;
   }
   memcpy(handle->tmp_path, to, path_len);
   memcpy(handle->tmp_path + path_len, suffix, suffix_len);
   handle->target = handle->tmp_path + path_len + suffix_len;
   memcpy(handle->tmp_path + path_len + suffix_len, to, path_len + 1);
   free(target);

   /* At least a byte: malloc(0) may return NULL. */
   if (!(buf = malloc(len ? len : 1)))
   {
      free(handle->tmp_path);
      free(handle->path);
      free(handle);
      return NULL;
   }

   handle->buffer                = buf;

   memcpy(handle->buffer, data, handle->bufsize);

   handle->snapshot              = malloc(len ? len : 1);
   handle->flush_buf[0]          = malloc(len ? len : 1);
   handle->flush_buf[1]          = malloc(len ? len : 1);
   if (handle->snapshot && handle->flush_buf[0] && handle->flush_buf[1])
      handle->ec_inited          = retro_eventcount_init(&handle->ec);

   if (     !handle->snapshot || !handle->flush_buf[0]
         || !handle->flush_buf[1] || !handle->ec_inited)
   {
      free(handle->snapshot);
      free(handle->flush_buf[0]);
      free(handle->flush_buf[1]);
      if (handle->ec_inited)
         retro_eventcount_free(&handle->ec);
      free(handle->tmp_path);
      free(handle->path);
      free(handle->buffer);
      free(handle);
      return NULL;
   }

   handle->thread                = sthread_create(autosave_thread, handle);

   if (!handle->thread)
   {
      free(handle->snapshot);
      free(handle->flush_buf[0]);
      free(handle->flush_buf[1]);
      retro_eventcount_free(&handle->ec);
      free(handle->tmp_path);
      free(handle->path);
      free(handle->buffer);
      free(handle);
      return NULL;
   }

   return handle;
}

/* The notices for what the worker raised: autosave's once per session,
 * a flush's each time, and with @log in the log too. */
static void save_file_check_notices(struct save_file *f, const char *path,
      bool log)
{
   int flags;
   const int raised = SAVE_FILE_BACKUP_FAILED | SAVE_FILE_BACKUP_HELD
      | SAVE_FILE_WRITE_FAILED
      | SAVE_FILE_FLUSH_RECOVERED | SAVE_FILE_FLUSH_LOST
      | SAVE_FILE_CHANGED_ELSEWHERE;
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->flags) & raised))
      return;
   flags = retro_atomic_fetch_and_int(&f->flags, ~raised);
   if (flags & SAVE_FILE_BACKUP_FAILED)
      save_file_backup_notice(f, path,
            (flags & SAVE_FILE_BACKUP_HELD) != 0, false);
   if (     (flags & SAVE_FILE_WRITE_FAILED)
         && !(flags & SAVE_FILE_WRITE_NOTICED))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_WRITE_NOTICED);
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, false);
   }
   if (     (flags & SAVE_FILE_CHANGED_ELSEWHERE)
         && !(flags & SAVE_FILE_CHANGED_NOTICED))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_CHANGED_NOTICED);
      save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, path,
            retro_atomic_load_acquire_int(&f->copy_place), true, false);
   }
   if (flags & SAVE_FILE_FLUSH_RECOVERED)
      save_file_place_notice(MSG_SAVE_WRITE_RECOVERED, path,
            retro_atomic_load_acquire_int(&f->rec_place), false, log);
   if (flags & SAVE_FILE_FLUSH_LOST)
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, log);
}

/**
 * autosave_free:
 * @handle          : pointer to autosave object
 * @log             : its last flush's failure is logged as well as shown;
 *                    not from autosave_check()
 *
 * @carry           : if not NULL, whether its last write was not memory
 *
 * Frees autosave object and all associated resources.
 **/
static void autosave_free(autosave_t *handle, bool log, bool *carry)
{
   retro_atomic_store_release_int(&handle->quit, 1);
   retro_eventcount_notify(&handle->ec);
   sthread_join(handle->thread);

   /* No check runs after the worker's last flush. */
   save_file_check_notices(handle->file, handle->path, log);

   if (carry)
   {
      retro_ctx_memory_info_t mem_info;
      mem_info.id = handle->type;
      core_get_memory(&mem_info);
      *carry =  handle->unwritten
             || !mem_info.data || mem_info.size != handle->bufsize
             || memcmp(handle->buffer, mem_info.data, handle->bufsize);
   }

   free(handle->snapshot);
   free(handle->flush_buf[0]);
   free(handle->flush_buf[1]);
   retro_eventcount_free(&handle->ec);

   if (handle->buffer)
      free(handle->buffer);
   handle->buffer = NULL;

   if (handle->path)
      free(handle->path);
   handle->path = NULL;
   free(handle->tmp_path);

   free(handle);
}

/* A handle and the retired ones it replaced, at the end of the session:
 * its notices may never be seen, so they are logged. @carry as for
 * autosave_free() of @handle. */
static void autosave_free_chain(autosave_t *handle, bool *carry)
{
   while (handle)
   {
      autosave_t *prev = handle->prev;
      autosave_free(handle, true, carry);
      handle = prev;
      carry  = NULL;
   }
}

/* Frees the retired handles behind @handle whose workers have ended.
 * A join after the worker's last store waits for no more than its
 * return. */
static void autosave_reap(autosave_t *handle)
{
   autosave_t **link = &handle->prev;
   while (*link)
   {
      autosave_t *old = *link;
      if (retro_atomic_load_acquire_int(&old->exited))
      {
         *link     = old->prev;
         old->prev = NULL;
         autosave_free(old, false, NULL);
      }
      else
         link = &old->prev;
   }
}

/* A new handle for slot @i over memory of a new size or place; the
 * retired one stays reachable from it until its worker has ended. */
static void autosave_replace(unsigned i,
      const retro_ctx_memory_info_t *mem_info)
{
   autosave_t *old    = autosave_state.list[i];
   /* The old worker waits for a copy or has ended: what it had not
    * written goes to the new one.  A new size is a change too: some
    * cores report only the extent in use. */
   bool    unwritten  = old->unwritten
      || old->bufsize != mem_info->size
      || memcmp(old->buffer, mem_info->data, old->bufsize) != 0;
   autosave_t *handle = autosave_new(old->path, mem_info->data,
         mem_info->size, old->interval, old->compress, old->type,
         unwritten, old->file);
   if (handle)
   {
      handle->prev           = old;
      autosave_state.list[i] = handle;
   }
   else
      old->retry_time = runloop_state_get_ptr()->iter_time
         + (retro_time_t)old->interval * 1000000;
}

static void autosave_carry_drop(void)
{
   free(autosave_state.carry);
   autosave_state.carry     = NULL;
   autosave_state.carry_num = 0;
   autosave_state.every     = false;
}

bool autosave_init(bool compress_files, unsigned autosave_interval)
{
   unsigned i;
   autosave_t **list          = NULL;

   if (     autosave_interval < 1
         || !task_save_files
         || runloop_state_get_ptr()->save_load_hold
         || !(list = (autosave_t**)
            calloc(task_save_files->size, sizeof(*autosave_state.list))))
   {
      autosave_carry_drop();
      return false;
   }

   autosave_state.list = list;
   autosave_state.num  = (unsigned)task_save_files->size;

   for (i = 0; i < task_save_files->size; i++)
   {
      retro_ctx_memory_info_t mem_info;
      autosave_t *auto_st = NULL;
      const char *path    = task_save_files->elems[i].data;
      unsigned    type    = task_save_files->elems[i].attr.i;

      mem_info.id         = type;

      core_get_memory(&mem_info);
      content_mark_sized(i, &mem_info);

      if (mem_info.size == 0)
         continue;

      if (!(auto_st = autosave_new(path,
            mem_info.data,
            mem_info.size,
            autosave_interval,
            compress_files,
            type,
               autosave_state.every
            || (i < autosave_state.carry_num && autosave_state.carry[i]),
            save_file_get(i))))
      {
         RARCH_WARN("[SRAM] %s\n", msg_hash_to_str(MSG_AUTOSAVE_FAILED));
         continue;
      }

      autosave_state.list[i] = auto_st;
   }

   autosave_carry_drop();
   return true;
}

static void autosave_deinit_slots(bool *carry)
{
   unsigned i;

   for (i = 0; i < autosave_state.num; i++)
   {
      autosave_t *handle = autosave_state.list[i];
      if (handle)
         autosave_free_chain(handle, carry ? &carry[i] : NULL);
      autosave_state.list[i] = NULL;
   }

   free(autosave_state.list);

   autosave_state.list     = NULL;
   autosave_state.num      = 0;
}

void autosave_deinit(void)
{
   autosave_deinit_slots(NULL);
   autosave_carry_drop();
}

void autosave_deinit_carry(void)
{
   bool *carry = NULL;
   bool off    = !autosave_state.list;
   bool after  = autosave_state.load_started;
   autosave_carry_drop();
   if (!off)
      carry = (bool*)calloc(autosave_state.num, sizeof(*carry));
   autosave_state.carry_num    = carry ? autosave_state.num : 0;
   autosave_deinit_slots(carry);
   autosave_state.carry        = carry;
   autosave_state.every        = after && !carry;
   autosave_state.load_started = true;
}

void autosave_lock(void)
{
   autosave_state.depth++;
}

void autosave_check(void)
{
   unsigned i;

   if (autosave_state.depth)
      return;

   for (i = 0; i < autosave_state.num; i++)
   {
      retro_ctx_memory_info_t mem_info;
      autosave_t *handle = autosave_state.list[i];
      if (!handle)
         continue;
      save_file_check_notices(handle->file, handle->path, false);
      if (handle->prev)
         autosave_reap(handle);
      mem_info.id        = handle->type;
      /* Retired: replaced once the core reports its memory again. */
      if (autosave_quitting(handle))
      {
         if (     handle->retry_time
               && runloop_state_get_ptr()->iter_time < handle->retry_time)
            continue;
         core_get_memory(&mem_info);
         content_mark_sized(i, &mem_info);
         if (mem_info.data)
            autosave_replace(i, &mem_info);
         continue;
      }
      /* The worker asked and is waiting: the snapshot is ours to fill
       * until the flag clears. */
      if (!retro_atomic_load_acquire_int(&handle->snapshot_requested))
         continue;
      /* A core may move or resize its memory at any time. */
      core_get_memory(&mem_info);
      content_mark_sized(i, &mem_info);
      if (!mem_info.data || mem_info.size != handle->bufsize)
      {
         /* Retired only while its worker is idle. */
         if (autosave_flush_waiting(handle))
            continue;
         /* Its worker is idle, waiting for this copy: it ends without
          * writing again and is joined once it has. */
         retro_atomic_store_release_int(&handle->quit, 1);
         retro_eventcount_notify(&handle->ec);
         if (mem_info.data)
            autosave_replace(i, &mem_info);
         continue;
      }
      memcpy(handle->snapshot, mem_info.data, handle->bufsize);
      handle->snapshot_gen = retro_atomic_load_relaxed_int(&handle->main_gen);
      handle->snapshot_frames = runloop_state_get_ptr()->core_frames;
      handle->snapshot_fps    = video_state_get_ptr()->av_info.timing.fps;
      retro_atomic_store_release_int(&handle->snapshot_requested, 0);
      retro_eventcount_notify(&handle->ec);
   }
}

void autosave_unlock(void)
{
   if (autosave_state.depth && !--autosave_state.depth)
      autosave_check();
}

static void autosave_fill(autosave_t *handle, unsigned slot,
      const void *data, int owed, bool kept)
{
   memcpy(handle->flush_buf[slot], data, handle->bufsize);
   handle->flush_owed[slot] = owed;
   handle->flush_gen[slot]  = retro_atomic_load_relaxed_int(
         &handle->main_gen);
   retro_atomic_store_release_int(&handle->flush[slot],
         kept ? AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
              : AUTOSAVE_FLUSH_FULL);
}

/* Hands @data to the worker of @handle to write after any flush out
 * and before any later image, then @owed. A @kept image is of memory
 * that stays as it is. Either replaces a kept or backed up image the
 * worker has not taken from the slot filled last. With both slots out
 * otherwise, only @owed is added, to the one filled last; a kept image
 * is left out, as the worker asks for a copy once they are written.
 * Copies; never waits. */
static void autosave_flush(autosave_t *handle, const void *data, int owed,
      bool kept)
{
   unsigned fill = handle->flush_fill;
   for (;;)
   {
      int w = retro_atomic_load_acquire_int(&handle->flush[!fill]);
      if (     (w & (AUTOSAVE_FLUSH_KEPT | AUTOSAVE_FLUSH_PAID))
            && !(w & AUTOSAVE_FLUSH_OUT) && (w & AUTOSAVE_FLUSH_FULL))
      {
         /* Fails only when the worker has just taken it. */
         if (!retro_atomic_cas_int(&handle->flush[!fill], w, 0))
            continue;
         autosave_fill(handle, !fill, data,
               owed | ((w & AUTOSAVE_FLUSH_PAID)
                  ? 0 : handle->flush_owed[!fill])
               | (w & ~AUTOSAVE_FLUSH_BITS), kept);
         break;
      }
      if (!(retro_atomic_load_acquire_int(&handle->flush[fill])
            & AUTOSAVE_FLUSH_FULL))
      {
         autosave_fill(handle, fill, data, owed, kept);
         handle->flush_fill = !fill;
         break;
      }
      if (kept)
         break;
      /* Fails only when the worker has just finished it, and it finished
       * the other first: the next turn fills. */
      if (     (w & AUTOSAVE_FLUSH_FULL)
            && retro_atomic_cas_int(&handle->flush[!fill], w, w | owed))
         break;
   }
   retro_eventcount_notify(&handle->ec);
}

/* Main thread, before it writes slot @i itself: an image the worker
 * took before this is older than the file and is not written over it.
 * The handle when one may still land after this write, else NULL. */
static autosave_t *autosave_main_write(unsigned i)
{
   autosave_t *handle;
   if (     i >= autosave_state.num
         || !(handle = autosave_state.list[i])
         || autosave_quitting(handle))
      return NULL;
   retro_atomic_fetch_add_seq_cst_int(&handle->main_gen, 1);
   /* Under way, or a state load's image, which is never dropped */
   if (     retro_atomic_load_seq_cst_int(&handle->committing)
         || ((retro_atomic_load_acquire_int(&handle->flush[0])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT))
            == AUTOSAVE_FLUSH_FULL)
         || ((retro_atomic_load_acquire_int(&handle->flush[1])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT))
            == AUTOSAVE_FLUSH_FULL))
      return handle;
   return NULL;
}

/* Main thread, before it writes the file of @handle itself: a state
 * load's image still in a slot is backed up from the image, oldest
 * first, as the worker would once it had written it. The slot is then
 * marked. False when a copy failed: the file, which may hold that
 * image with its copy not yet owed, must stay as it is. */
static bool autosave_main_pay(autosave_t *handle, bool sync)
{
   unsigned n;
   for (n = 0; n < 2; n++)
   {
      unsigned r;
      unsigned slot = n ? !handle->flush_fill : handle->flush_fill;
      int w         = retro_atomic_load_acquire_int(&handle->flush[slot]);
      int owed      = handle->flush_owed[slot] | (w & ~AUTOSAVE_FLUSH_BITS);
      if ((w & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
            | AUTOSAVE_FLUSH_PAID)) != AUTOSAVE_FLUSH_FULL)
         continue;
      for (r = 0; r < SAVE_BACKUP_REASON_LAST; r++)
      {
         unsigned seq = 0;
         enum save_backup_result res;
         if (!(owed & (1 << r)))
            continue;
         res = save_backups_copy_image(handle->path,
               (enum save_backup_reason)r, handle->flush_buf[slot],
               handle->bufsize, sync, save_file_seq(handle->file, r, &seq));
         if (res == SAVE_BACKUP_FAILED)
            break;
         if (res == SAVE_BACKUP_MADE)
         {
            save_file_seq_made(handle->file, r, seq);
            RARCH_LOG("[SRAM] Backed up \"%s\" (%s) before writing it.\n",
                  handle->path,
                  save_backups_reason_name((enum save_backup_reason)r));
         }
      }
      if (r < SAVE_BACKUP_REASON_LAST)
         return false;
      /* Retried when the worker takes the image; ends when it has
       * written it and owed the copies, which the file write makes. */
      while (     (w & AUTOSAVE_FLUSH_FULL)
            && !retro_atomic_cas_int(&handle->flush[slot], w,
                  (w & AUTOSAVE_FLUSH_BITS) | AUTOSAVE_FLUSH_PAID))
         w = retro_atomic_load_acquire_int(&handle->flush[slot]);
   }
   return true;
}

/* Main thread, after autosave_main_pay() and before its own write of
 * @handle's file: an image the worker is writing, or a state load's
 * image not paid, can land over that write. One whose write begins
 * later is dropped: it sees main_gen or PAID. */
static bool autosave_may_land(autosave_t *handle)
{
   unsigned i;
   /* The pay's CAS is only acq_rel: against autosave_put()'s count,
    * then its read of PAID */
   retro_atomic_thread_fence_seq_cst();
   if (retro_atomic_load_seq_cst_int(&handle->committing))
      return true;
   for (i = 0; i < 2; i++)
      if ((retro_atomic_load_acquire_int(&handle->flush[i])
            & (AUTOSAVE_FLUSH_FULL | AUTOSAVE_FLUSH_KEPT
               | AUTOSAVE_FLUSH_PAID)) == AUTOSAVE_FLUSH_FULL)
         return true;
   return false;
}

/* The file holds @data now: the worker writes it again
 * after what may land later. */
static void autosave_main_written(autosave_t *handle, const void *data,
      size_t len)
{
   if (handle && len == handle->bufsize)
      autosave_flush(handle, data, 0, true);
}

/* Slot @i's live worker, or NULL; its memory in @mem_info. */
static autosave_t *autosave_flushable(unsigned i,
      retro_ctx_memory_info_t *mem_info)
{
   autosave_t *handle;
   if (     i >= autosave_state.num
         || !(handle = autosave_state.list[i])
         || autosave_quitting(handle))
      return NULL;
   mem_info->id = handle->type;
   core_get_memory(mem_info);
   if (!mem_info->data || mem_info->size != handle->bufsize)
      return NULL;
   return handle;
}

/* Main thread: save_file_differs() for @path, less the own writes of
 * its workers, @list and those before it. One renamed in has the stat
 * its worker set before the rename; one in place has its stat only
 * after, so none counts while one writes or since one kept its stat.
 * Nor while a worker sets one: it may be hiding the last. */
static bool autosave_file_changed(autosave_t *list, struct save_file *f,
      const char *path)
{
   int stat, now;
   unsigned seq       = 0;
   bool in_place      = filestream_atomic_in_place(path);
   autosave_t *handle;
   for (handle = list; handle; handle = handle->prev)
      seq += (unsigned)retro_atomic_load_seq_cst_int(&handle->own_seq);
   if (     !f
         || !(stat = retro_atomic_load_acquire_int(&f->stat))
         || (now = save_file_stat(path)) == stat
         || now == 1)
      return false;
   for (handle = list; handle; handle = handle->prev)
   {
      if (     retro_atomic_load_seq_cst_int(&handle->own_stat) == now
            || (in_place
               && retro_atomic_load_seq_cst_int(&handle->committing)))
         return false;
      seq -= (unsigned)retro_atomic_load_seq_cst_int(&handle->own_seq);
   }
   return   !seq
         && !(in_place && retro_atomic_load_acquire_int(&f->stat) != stat);
}

#endif

static bool content_get_memory(retro_ctx_memory_info_t *mem_info,
      struct ram_type *ram, unsigned slot)
{
   ram->type     = task_save_files->elems[slot].attr.i;
   ram->path     = task_save_files->elems[slot].data;
   mem_info->id  = ram->type;

   core_get_memory(mem_info);
   content_mark_sized(slot, mem_info);

   if (!mem_info->data || mem_info->size == 0)
      return false;

   return true;
}

/**
 * content_load_ram_file:
 * @slot             : index into task_save_files
 *
 * Load a RAM state from disk to memory.
 */
static bool content_load_ram_file(unsigned slot)
{
   int64_t rc;
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   void *buf           = NULL;
   bool success        = false;
   bool have_memory    = content_get_memory(&mem_info, &ram, slot);
   struct save_file *f = save_file_get(slot);

   /* On first run of content, SRAM file will
    * not exist. This is a common enough occurrence
    * that we should check before attempting to
    * invoke the relevant read_file() function */
   if (    (!ram.path || !*ram.path)
       || !path_is_valid(ram.path))
      return false;

   /* Not read now, so copied before anything writes over it. */
   if (!have_memory)
   {
      const char *core = runloop_state_get_ptr()->system.info.library_name;
      save_file_owe(f, SAVE_BACKUP_NOT_LOADED);
      RARCH_LOG("[SRAM] %s reported no memory for \"%s\" at load; "
            "left unread.\n", core ? core : "", ram.path);
      return false;
   }

#if defined(HAVE_COMPRESSION)
   /* Always use RZIP interface when reading SRAM
    * files - this will automatically handle uncompressed
    * data */
   if (!rzipstream_read_file(ram.path, &buf, &rc))
#else
   if (!filestream_read_file(ram.path, &buf, &rc))
#endif
   {
      /* rzip reads no header from an empty file */
      if (!path_get_size(ram.path))
         rc = 0;
      else
      {
         save_file_owe(f, SAVE_BACKUP_UNREADABLE);
         if (     f
               && !(retro_atomic_fetch_or_int(&f->flags,
                     SAVE_FILE_UNREADABLE_NOTICED)
                  & SAVE_FILE_UNREADABLE_NOTICED))
         {
            save_file_notice(MSG_SAVE_FILE_UNREADABLE, ram.path, true);
         }
         return false;
      }
   }

   if (rc > 0)
   {
      if (f)
         retro_atomic_store_release_size(&f->loaded, (size_t)rc);
      if (rc > (ssize_t)mem_info.size)
      {
         if (f)
            retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_LARGER);
         RARCH_WARN("[SRAM] SRAM is larger than implementation expects, "
               "doing partial load (truncating %u %s %s %u).\n",
               (unsigned)rc,
               msg_hash_to_str(MSG_BYTES),
               msg_hash_to_str(MSG_TO),
               (unsigned)mem_info.size);
         rc = mem_info.size;
      }
      memcpy(mem_info.data, buf, (size_t)rc);
      success = true;
      if (f && !save_image_blank(buf, (size_t)rc))
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_LOADED_NONBLANK);
   }
   else
   {
      /* What a write killed part-way leaves: loaded as if missing */
      save_file_notice(MSG_SAVE_FILE_EMPTY, ram.path, true);
   }

   if (buf)
      free(buf);

   return success;
}

/* The image a close or flush write could not put in @path goes to a
 * recovery file, uncompressed; either way the user is told. An erase
 * leaves nothing to recover. False when it is lost. */
static bool save_file_recover(struct save_file *f, const char *path,
      const void *data, size_t len, bool sync)
{
   bool made  = false;
   bool named = false;
   char *rec  = NULL;
   if (     len
         && (rec = (char*)malloc(PATH_MAX_LENGTH))
         && save_backups_recover(rec, PATH_MAX_LENGTH, path, data, len,
               sync))
   {
      if (f)
      {
         named =  save_file_unhold(f, rec)
               && (retro_atomic_load_acquire_int(&f->flags)
                  & SAVE_FILE_HELD_NOTICED);
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECOVERY_MADE);
      }
      if (!named)
         save_file_rec_notice(path, save_backups_place_of(rec), true);
      RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
      made = true;
   }
   else
      save_file_notice(MSG_SAVE_WRITE_FAILED, path, true);
   free(rec);
   return made;
}

/* Unsaved progress from an earlier session newer than the save, once a
 * session. */
static void save_file_check_recovery_at(struct save_file *f,
      const char *path)
{
   char *rec;
   int64_t mtime       = INT64_MIN;
   if (     !f
         || string_is_empty(path)
         || (retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_RECOVERY_NOTICED)
         || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   /* An empty save is as old as a missing one */
   if (!path_get_mtime(path, &mtime) || !path_get_size(path))
      mtime = INT64_MIN;
   if (save_backups_find_recovery(rec, PATH_MAX_LENGTH, path, mtime))
   {
      retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_RECOVERY_NOTICED);
      save_file_place_notice(MSG_SAVE_RECOVERY_NEWER, path,
            save_backups_place_of(rec), false, true);
      RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
   }
   free(rec);
}

static void save_file_check_recovery(unsigned slot)
{
   save_file_check_recovery_at(save_file_get(slot),
         task_save_files->elems[slot].data);
}

/* A recovery file this session made stays newer than the save the
 * session wrote after it (SAVE_FILE_WRITTEN_AFTER): the next load
 * announces it. */
static void save_file_keep_recovery_at(struct save_file *f,
      const char *path)
{
   char *rec;
   int64_t saved       = 0;
   int64_t made        = 0;
   if (     !f
         || !(retro_atomic_load_acquire_int(&f->flags)
            & SAVE_FILE_WRITTEN_AFTER)
         || !path_get_mtime(path, &saved)
         || !(rec = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   /* 2 s, not 1: FAT keeps whole 2 s, and older vfat reads back the
    * time asked for until the inode is dropped. */
   if (     save_backups_find_recovery(rec, PATH_MAX_LENGTH, path, INT64_MIN)
         && path_get_mtime(rec, &made)
         && made <= saved)
      path_set_mtime(rec, saved + 2);
   free(rec);
}

static void save_file_keep_recovery(unsigned slot)
{
   save_file_keep_recovery_at(save_file_get(slot),
         task_save_files->elems[slot].data);
}

/**
 * content_save_image:
 * @type             : @path's memory type, for the log
 * @live             : @path's live worker, told of a write, or NULL
 * @paid             : false: a state load's image could not be backed
 *                     up, so the file stays as it is
 * @worker           : takes the write while it makes a copy the write
 *                     owes, or NULL
 * @own              : @path's workers, whose writes are no outside change
 *
 * Saves @data as @path's image; the rest as content_save_ram_file().
 */
static bool content_save_image(struct save_file *f, const char *path,
      unsigned type, const void *data, size_t len, bool compress,
      bool sync, bool rewrite, bool copy, bool flush, bool kept,
      autosave_t *live, bool paid, autosave_t *worker, autosave_t *own)
{
   bool changed;

   /* Quick check: if the file already exists and matches
    * current memory contents, skip the write entirely.
    * This is the common case when autosave has been running. */
   if (   path && *path
       &&  path_is_valid(path))
   {
      /* Compared in place rather than slurped, in both lanes.  The
       * old path allocated a second copy of the whole save file
       * purely to memcmp it and free it, and checked the size only
       * after the read had already happened - so a save that had
       * changed size, the one case where the answer is knowable for
       * free, still paid a full-size allocation and a full-file read
       * (a full decompress, in the compressed lane).  Cores with
       * megabytes of save RAM paid that on every save, against a
       * memory budget that on the handheld targets is the scarce
       * resource.
       *
       * Size first, then compare without owning a copy, stopping at
       * the first differing byte - which is the case that goes on to
       * write. */
#if defined(HAVE_COMPRESSION)
      /* rzip refuses a 0-byte file. */
      if (     save_file_holds_more(f, path, data, len)
            || (!rewrite && !len && !path_get_size(path))
            || (!rewrite && rzipstream_matches_buf(path, data,
               len)))
#else
      if (     save_file_holds_more(f, path, data, len)
            || (!rewrite && filestream_matches_buf(path, data,
               len)))
#endif
      {
         RARCH_LOG("[SRAM] %s \"%s\" (unchanged, skipping write).\n",
               msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
               path);
#ifdef HAVE_THREADS
         autosave_main_written(live, data, len);
#endif
         return true;
      }
   }

#ifdef HAVE_THREADS
   changed = autosave_file_changed(own, f, path);
#else
   changed = save_file_differs(f, path);
#endif
   if (changed)
      save_file_owe(f, SAVE_BACKUP_CHANGED_ELSEWHERE);
   if (     !paid
         || !save_file_pay(f, path, data, len,
               copy, sync, kept || (!sync && !flush), &changed))
   {
#ifdef HAVE_THREADS
      /* The worker is making a copy this write owes: it writes this
       * memory after it. */
      if (     paid && copy && f && worker
            && (retro_atomic_load_acquire_int(&f->owed)
               & (SAVE_FILE_OWED_REASONS << SAVE_FILE_OWED_PAYING)))
      {
         autosave_flush(worker, data, 0, false);
         content_save_written();
         return true;
      }
#endif
      if (rewrite)
         save_files_unsynced = true;
      if (!copy)
      {
         RARCH_LOG("[SRAM] \"%s\" is written once it is backed up.\n",
               path);
         return false;
      }
      /* The image stays in memory and in the session's recovery file */
      if (kept || (!sync && !flush))
      {
         if (f)
         {
            bool held = (retro_atomic_fetch_and_int(&f->flags,
                     ~(SAVE_FILE_BACKUP_FAILED | SAVE_FILE_BACKUP_HELD))
                  & SAVE_FILE_BACKUP_HELD) != 0;
            save_file_backup_notice(f, path, held, true);
            if (held)
               save_files_held = true;
            else
               save_files_in_memory = true;
         }
         return false;
      }
      if (!len)
         RARCH_WARN("[SRAM] \"%s\" not emptied: it could not be "
               "backed up.\n", path);
      /* At a close: into the session's recovery file, named already */
      if (     !flush && f
            && save_file_hold(f, path, data, len, sync, false))
      {
         RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", f->held_path);
         return false;
      }
      if (     !save_file_recover(f, path, data, len, sync)
            && f)
         retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_BACKUP_FAILED);
      return false;
   }

   if (     changed
         && !(retro_atomic_fetch_or_int(&f->flags, SAVE_FILE_CHANGED_NOTICED)
            & SAVE_FILE_CHANGED_NOTICED))
      save_file_place_notice(MSG_SAVE_CHANGED_ELSEWHERE, path,
            retro_atomic_load_acquire_int(&f->copy_place), true, true);

   if (!sync)
      save_files_unsynced = true;

   RARCH_LOG("[SRAM] %s #%u %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_RAM_TYPE),
         RUNLOOP_MEMORY_TYPE(type),
         msg_hash_to_str(MSG_TO),
         path);

   /* Write via a temporary file, so a crash or power loss mid-save
    * leaves the previous save intact instead of a truncated one; in
    * place where there is no rename (filestream_atomic_in_place()). */
   {
      bool written;
      char *target   = (char*)malloc(PATH_MAX_LENGTH);
      const char *to = target
         && content_write_target(target, PATH_MAX_LENGTH, path)
         ? target : path;
#if defined(HAVE_COMPRESSION)
      if (compress)
      {
         char tmp_path[PATH_MAX_LENGTH];
         if (filestream_atomic_in_place(path))
            written = rzipstream_write_file(path, data, len);
         else
            written =    filestream_atomic_temp_name(tmp_path,
                           sizeof(tmp_path), to)
                      && content_finish_tmp(to, rzipstream_write_file(
                           tmp_path, data, len), sync);
      }
      else
#endif
         written = sync
            ? filestream_write_file_atomic_synced(
                  to, data, len)
            : filestream_write_file_atomic(
                  to, data, len);
      free(target);
      if (!written)
         goto fail;
   }

   save_file_keep_stat(f, path);
   content_save_written();
#ifdef HAVE_THREADS
   autosave_main_written(live, data, len);
#endif
   RARCH_LOG("[SRAM] %s \"%s\".\n",
         msg_hash_to_str(MSG_SAVED_SUCCESSFULLY_TO),
         path);

   return true;

fail:
   /* What a write in place left is no other program's */
   if (filestream_atomic_in_place(path))
      save_file_keep(f, save_file_stat(path), false);
   if (rewrite)
      save_files_unsynced = true;
   RARCH_ERR("[SRAM] %s.\n",
         msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM));
   if (kept)
   {
      if (     f
            && !(retro_atomic_fetch_or_int(&f->flags,
                  SAVE_FILE_WRITE_NOTICED)
               & SAVE_FILE_WRITE_NOTICED))
         save_file_notice(MSG_SAVE_WRITE_FAILED, path, true);
      return false;
   }
   save_file_recover(f, path, data, len, sync);
   return false;
}

/**
 * content_save_ram_file:
 * @slot             : index into task_save_files
 * @compress         : whether to use rzip compression
 * @sync             : wait for the disk before replacing
 * @rewrite          : write even if the file matches memory
 * @copy             : the safety copies the file owes may be made here
 * @flush            : a state load replaces the image next: one that
 *                     cannot be written goes to a recovery file
 * @kept             : the image stays in memory: a failed write is
 *                     shown once a session
 *
 * Save a RAM state from memory to disk.
 * Skips the write if the on-disk content already
 * matches memory (common when autosave has been active).
 */
static bool content_save_ram_file(unsigned slot, bool compress, bool sync,
      bool rewrite, bool copy, bool flush, bool kept)
{
   struct ram_type ram;
   retro_ctx_memory_info_t mem_info;
   struct save_file *f;
   autosave_t *handle = NULL;
   autosave_t *worker = NULL;
   autosave_t *own    = NULL;
   bool paid          = true;
#ifdef HAVE_THREADS
   bool landing       = false;
   retro_ctx_memory_info_t worker_mem;
#endif

   /* Memory that had a size this session and reports 0 bytes, its
    * pointer kept, was erased: its save is emptied. */
   if (     !content_get_memory(&mem_info, &ram, slot)
         && (     !mem_info.data
               || !task_save_files->elems[slot].userdata
               || !path_is_valid(ram.path)))
      return false;
   f = save_file_get(slot);
#ifdef HAVE_THREADS
   /* Written in place (no rename): while its worker lives only the
    * worker writes it, this image after its own and recovered if that
    * fails. */
   if (filestream_atomic_in_place(ram.path))
   {
      retro_ctx_memory_info_t live;
      if ((handle = autosave_flushable(slot, &live)))
      {
         autosave_flush(handle, live.data, 0, false);
         content_save_written();
         return true;
      }
      /* A worker of the old size still writing: the next check retires
       * it, and its replacement writes this memory at once. A state
       * load's image, which that memory won't hold, is recovered. */
      if (autosave_main_write(slot))
      {
         if (flush)
            save_file_recover(f, ram.path, mem_info.data, mem_info.size,
                  sync);
         return !flush;
      }
   }
   else if ((handle = autosave_main_write(slot)) && copy)
      paid = autosave_main_pay(handle, sync);
   landing = handle && autosave_may_land(handle);
   worker  = autosave_flushable(slot, &worker_mem);
   if (slot < autosave_state.num)
      own = autosave_state.list[slot];
#endif

   if (!content_save_image(f, ram.path, ram.type, mem_info.data,
         mem_info.size, compress, sync, rewrite, copy, flush, kept, handle,
         paid, worker, own))
      return false;
#ifdef HAVE_THREADS
   /* An older image may still land over this one, which a worker of
    * another size can't be handed */
   if (     landing && !kept && (flush || sync)
         && mem_info.size && mem_info.size != handle->bufsize)
      save_file_recover(f, ram.path, mem_info.data, mem_info.size, sync);
#endif
   return true;
}

bool event_save_files(bool is_sram_used, bool compress_files, bool sync,
      bool copy, const char *path_cheat_database,
      const char *path_cheat_user)
{
   unsigned i;
   bool ret     = true;
   bool rewrite = sync && save_files_unsynced;
   save_files_held      = false;
   save_files_in_memory = false;
#ifdef HAVE_CHEATS
   cheat_manager_save_game_specific_cheats(path_cheat_database,
         path_cheat_user);
#endif
   if (     !task_save_files
         || !is_sram_used
         || runloop_state_get_ptr()->save_load_hold)
      return false;
   if (sync)
      save_files_unsynced = false;
   save_files_rec_begin();
   for (i = 0; i < task_save_files->size; i++)
      if (!content_save_ram_file(i, compress_files, sync, rewrite, copy,
               false, false))
         ret = false;
   save_files_rec_end();
   if (sync)
      for (i = 0; i < task_save_files->size; i++)
         save_file_keep_recovery(i);
   return ret;
}

static void save_files_flush(bool is_sram_used, bool compress_files,
      int owed, bool kept)
{
   unsigned i;
   if (     !task_save_files
         || !is_sram_used
         || runloop_state_get_ptr()->save_load_hold)
      return;
   save_files_rec_begin();
   for (i = 0; i < task_save_files->size; i++)
   {
      /* a session's state puts back every console's */
      int bits = RUNLOOP_MEMORY_TYPE(task_save_files->elems[i].attr.i)
            == RETRO_MEMORY_SAVE_RAM ? owed : 0;
#ifdef HAVE_THREADS
      retro_ctx_memory_info_t mem_info;
      autosave_t *handle = autosave_flushable(i, &mem_info);
#endif
      if (bits)
         RARCH_LOG("[SRAM] \"%s\" is backed up before its next write.\n",
               task_save_files->elems[i].data);
#ifdef HAVE_THREADS
      if (handle)
      {
         autosave_flush(handle, mem_info.data, bits, kept);
         content_save_written();
         continue;
      }
#endif
      /* No worker: written here, owed copies made first; synced when
       * the game stops (menu, pause), not for a state load. */
      content_save_ram_file(i, compress_files, kept, false, true, !kept,
            kept);
      save_file_owe_bits(save_file_get(i), bits);
   }
   save_files_rec_end();
}

void event_flush_save_files(bool is_sram_used, bool compress_files,
      int owed)
{
   save_files_flush(is_sram_used, compress_files, owed, false);
}

void event_flush_kept_save_files(bool is_sram_used, bool compress_files)
{
   save_files_flush(is_sram_used, compress_files, 0, true);
}

void event_seed_recovered_save_files(void)
{
   unsigned i;
   if (!task_save_files)
      return;
   for (i = 0; i < task_save_files->size; i++)
   {
      struct ram_type ram;
      retro_ctx_memory_info_t mem_info;
      struct save_file *f = save_file_get(i);
      if (!f)
         continue;
      f->rec_flags = SAVE_FILE_REC_RAN;
      /* A core that reports its memory later has nothing to compare
       * with: any it reports is kept. */
      if (content_get_memory(&mem_info, &ram, i))
      {
         f->rec_crc    = encoding_crc32(0, (const uint8_t*)mem_info.data,
               mem_info.size);
         f->rec_flags |= SAVE_FILE_REC_CRC;
      }
   }
}

void event_recover_save_files(bool sync)
{
   unsigned i;
   if (!task_save_files || runloop_state_get_ptr()->save_load_hold)
      return;
   for (i = 0; i < task_save_files->size; i++)
   {
      struct ram_type ram;
      retro_ctx_memory_info_t mem_info;
      char *rec;
      uint32_t crc;
      struct save_file *f = save_file_get(i);
      /* Before the first frame nothing has run */
      if (     !f || !(f->rec_flags & SAVE_FILE_REC_RAN)
            || !content_get_memory(&mem_info, &ram, i))
         continue;
      crc = encoding_crc32(0, (const uint8_t*)mem_info.data, mem_info.size);
      if (     (f->rec_flags & SAVE_FILE_REC_CRC) && crc == f->rec_crc
            && (!sync || !(f->rec_flags & SAVE_FILE_REC_UNSYNCED)))
         continue;
      if (!(rec = (char*)malloc(PATH_MAX_LENGTH)))
         continue;
      if (save_backups_recover_away(rec, PATH_MAX_LENGTH,
               task_save_files->elems[i].data, mem_info.data, mem_info.size,
               sync))
      {
         if (!(f->rec_flags & SAVE_FILE_REC_CRC) || crc != f->rec_crc)
            RARCH_WARN("[SRAM] Unsaved progress: \"%s\"\n", rec);
         f->rec_crc    = crc;
         f->rec_flags |= SAVE_FILE_REC_CRC | SAVE_FILE_REC_KEPT;
         if (sync)
            f->rec_flags &= ~SAVE_FILE_REC_UNSYNCED;
         else
            f->rec_flags |= SAVE_FILE_REC_UNSYNCED;
      }
      else
         f->rec_flags &= ~SAVE_FILE_REC_KEPT;
      free(rec);
   }
}

bool event_save_files_recovered(void)
{
   struct save_file *f;
   for (f = save_file_list; f; f = f->next)
      if (f->rec_flags & SAVE_FILE_REC_KEPT)
         return true;
   return false;
}

bool event_save_files_held(void)
{
   return save_files_held;
}

bool event_save_files_in_memory(void)
{
   return save_files_in_memory;
}

/* Slot @i's file at a load: true when it was read into its memory */
static bool content_load_slot(unsigned i, bool is_sram_load_disabled)
{
   bool ret            = false;
   const char *path    = task_save_files->elems[i].data;
   struct save_file *f = save_file_get(i);

   save_file_keep_stat(f, path);
   if (is_sram_load_disabled)
   {
      /* Not loaded on request: copied before anything writes over it. */
      if (path_is_valid(path))
         save_file_owe(f, SAVE_BACKUP_NOT_LOADED);
   }
   else
      ret = content_load_ram_file(i);
   save_file_check_recovery(i);
   return ret;
}

bool event_load_save_files(bool is_sram_load_disabled)
{
   unsigned i;
   bool ret = false;

#ifdef HAVE_THREADS
   /* The next autosave start is the load's own, not a LOAD_FILES' */
   if (!autosave_state.loaded)
      autosave_state.load_started = false;
   autosave_state.loaded = true;
#endif
   if (!task_save_files)
      return false;

   /* Report a successful load operation if
    * any type of RAM file is found and
    * processed correctly */
   for (i = 0; i < task_save_files->size; i++)
      ret |= content_load_slot(i, is_sram_load_disabled);

   return ret && !is_sram_load_disabled;
}

/**
 * content_savefile_is_live:
 * @path             : absolute path to a file on disk
 *
 * Answers whether a loaded core owns @path. Ownership runs from the
 * point the save file list is built for the content up to the point
 * the deinit chain has written save RAM back out and torn the list
 * down again, and it is the window in which core memory rather than
 * the file on disk holds the authoritative copy.
 *
 * Anything that would replace or remove such a file needs to ask:
 * whatever it puts on disk is overwritten from core memory when the
 * content closes.
 *
 * The comparison ignores case on every platform. A false positive
 * costs nothing beyond leaving a file alone for one more round, while
 * a false negative is the data loss this exists to prevent.
 *
 * The session's auto state (<state name>.auto) is owned in the same
 * window: the auto save at unload writes over it.
 *
 * Returns: true if a loaded core owns @path.
 **/
bool content_savefile_is_live(const char *path)
{
   size_t i, _len;
   const char *state;

   /* Held (save_load_hold): nothing was loaded, nothing writes them. */
   if (     !task_save_files
         || string_is_empty(path)
         || runloop_state_get_ptr()->save_load_hold)
      return false;

   for (i = 0; i < task_save_files->size; i++)
      if (string_is_equal_noncase(task_save_files->elems[i].data, path))
         return true;

   state = runloop_state_get_ptr()->name.savestate;
   _len  = strlen(state);
   return   _len
         && string_starts_with_case_insensitive(path, state)
         && string_is_equal_noncase(path + _len, ".auto");
}

void path_init_savefile_rtc(const char *savefile_path)
{
   union string_list_elem_attr attr;
   char savefile_name_rtc[PATH_MAX_LENGTH];

   attr.i = RETRO_MEMORY_SAVE_RAM;
   string_list_append(task_save_files, savefile_path, attr);

   /* Infer .rtc save path from save RAM path. */
   attr.i = RETRO_MEMORY_RTC;
   fill_pathname(savefile_name_rtc,
         savefile_path, ".rtc",
         sizeof(savefile_name_rtc));
   string_list_append(task_save_files, savefile_name_rtc, attr);
}

void path_deinit_savefile(void)
{
   runloop_state_get_ptr()->savefile_consoles = false;
#ifdef HAVE_THREADS
   autosave_state.loaded = false;
#endif
   if (task_save_files)
      string_list_free(task_save_files);
   task_save_files = NULL;
   while (save_file_list)
   {
      struct save_file *next = save_file_list->next;
      free(save_file_list->held_path);
      free(save_file_list->path);
      free(save_file_list);
      save_file_list = next;
   }
   free(save_file_slots);
   save_file_slots     = NULL;
   save_file_slots_num = 0;
   content_savefile_lifetimes++;
}

void path_init_savefile_new(void)
{
   task_save_files = string_list_new();
   content_savefile_lifetimes++;
}

unsigned content_savefile_lifetime(void)
{
   return content_savefile_lifetimes;
}

void content_save_written(void)
{
   content_save_write_count++;
}

unsigned content_save_writes(void)
{
   return content_save_write_count;
}

void content_state_fetched(void)
{
   content_state_fetch_count++;
   runloop_savestate_files_changed();
}

unsigned content_state_fetches(void)
{
   return content_state_fetch_count;
}

void savefile_add(const char *path, unsigned type)
{
   union string_list_elem_attr attr;
   attr.i = type;
   if (task_save_files)
      string_list_append(task_save_files, path, attr);
}

size_t savefile_count_console(unsigned console)
{
   size_t i;
   size_t n = 0;
   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
         n++;
   return n;
}

unsigned savefile_memory_type(unsigned console, size_t index)
{
   size_t i;
   for (i = 0; i < task_save_files->size; i++)
      if (     RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console
            && !index--)
         break;
   return (unsigned)task_save_files->elems[i].attr.i;
}

void path_init_savefile_rtc_console(unsigned console,
      const char *savefile_path)
{
   size_t i;

   if (!task_save_files)
      return;

   i = task_save_files->size;
   path_init_savefile_rtc(savefile_path);
   for (; i < task_save_files->size; i++)
      task_save_files->elems[i].attr.i = RUNLOOP_CONSOLE_MEMORY(console,
            task_save_files->elems[i].attr.i);
   runloop_state_get_ptr()->savefile_consoles = true;
   content_savefile_lifetimes++;
}

bool event_load_save_files_console(unsigned console,
      bool is_sram_load_disabled)
{
   unsigned i;
   bool ret = false;

   /* event_load_save_files() loads them once nothing holds the saves */
   if (runloop_state_get_ptr()->save_load_hold & SAVE_LOAD_HOLD_PENDING)
      return false;

   for (i = 0; task_save_files && i < task_save_files->size; i++)
      if (RUNLOOP_MEMORY_CONSOLE(task_save_files->elems[i].attr.i) == console)
         ret |= content_load_slot(i, is_sram_load_disabled);

   return ret;
}

