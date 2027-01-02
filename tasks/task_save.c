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
#include <time.h>

#include <compat/strl.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <rthreads/rthreads.h>
#include <file/file_path.h>
#include <retro_dirent.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <time/rtime.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#endif

#include "../content.h"
#include "../command.h"
#include "../core.h"
#include "../core_info.h"
#include "../core_session.h"
#include "../core_session_bus.h"
#include "../file_path_special.h"
#include "../configuration.h"
#include "../audio/audio_driver.h"
#include "../gfx/video_driver.h"
#include "../msg_hash.h"
#include "../paths.h"
#include "../runloop.h"
#include "../verbosity.h"
#include "../autosave.h"
#ifdef HAVE_MENU
#include "../menu/menu_driver.h"
#endif
#include "tasks_internal.h"
#ifdef HAVE_RUNAHEAD
#include "../runahead.h"
#endif

#ifdef __EMSCRIPTEN__
/* Use huge chunks since each read/write is a possible suspend to
   JS code */
#define SAVE_STATE_CHUNK 16 * 1024 * 1024
#else
/* A low common denominator transfer quantum.  On a slow
  (speed class 6) SD card, we can write 6MB/s.  That gives us
  roughly 100KB/frame, so a single quantum is one syscall that
  fits inside one frame even on the worst storage we support.

  This is the size of one read/write call, NOT the amount of work
  a tick may do.  Tying the two together caps the save/load task
  at SAVE_STATE_CHUNK * tick_rate == ~6MB/s no matter what the
  device can actually do: measured on NVMe, one 100KB
  write costs ~62us out of a 16667us frame, so 99.6%
  of every frame's budget sits idle and a 16MB state takes
  164 ticks (2.7s at 60Hz) to write.  The tick budget below is
  what bounds a tick now; the quantum only bounds how long the
  handler can overshoot that budget, which is why it stays sized
  for the slowest device rather than the fastest. */
#define SAVE_STATE_CHUNK 100 * 1024
#endif

/* The quantum for a compressed state: whole rzip chunks. A load inflates
 * two straight into the state. A save compresses as many as the stream
 * has workers for straight from the state, side by side, so the quantum
 * takes no longer for being larger. What goes to the device is the
 * compressed size, which for a savestate is well under the uncompressed
 * quantum above. */
#ifdef __EMSCRIPTEN__
/* Already a multiple of the chunk there */
#define SAVE_STATE_RZIP_READ_CHUNK  SAVE_STATE_CHUNK
#define SAVE_STATE_RZIP_WRITE_CHUNK SAVE_STATE_CHUNK
#else
#define SAVE_STATE_RZIP_READ_CHUNK  (2 * RZIP_DEFAULT_CHUNK_SIZE)
#ifdef HAVE_COMPRESSION
#define SAVE_STATE_RZIP_WRITE_CHUNK \
   ((ssize_t)rzipstream_write_batch() * RZIP_DEFAULT_CHUNK_SIZE)
#else
#define SAVE_STATE_RZIP_WRITE_CHUNK SAVE_STATE_RZIP_READ_CHUNK
#endif
#endif

/* Wall-clock budget for one save/load tick, in microseconds.
   The handler keeps transferring SAVE_STATE_CHUNK quanta until this
   is exhausted, then yields.  ~12% of a 60Hz frame.

   Chosen as a time rather than a byte count because the quantity
   that must be bounded is the stall the user sees, and only a clock
   measures that; a byte count is a guess about device speed that is
   wrong by two orders of magnitude across the range of devices
   RetroArch runs on.

   The loop is do/while, so exactly one quantum is always
   transferred.  On a device slow enough that one quantum exceeds
   the budget the behaviour is therefore byte-for-byte what it was
   before this budget existed - there is no worst case to regress. */
#define SAVE_STATE_TICK_BUDGET_US 2000

#define RASTATE_VERSION 1
#define RASTATE_MEM_BLOCK "MEM "
#define RASTATE_CONSOLE_BLOCK "CONS"
#define RASTATE_LINK_BLOCK "LINK"
#define RASTATE_CHEEVOS_BLOCK "ACHV"
#define RASTATE_REPLAY_BLOCK "RPLY"
#define RASTATE_END_BLOCK "END "

struct save_state_buf
{
   void* data;
   size_t size;
   /* Bytes actually allocated at 'data'.  Equal to 'size' for every
    * buffer that was allocated to fit, and larger only for
    * undo_load_buf, which reuses an allocation across snapshots that
    * may differ in length.  Tracked on all of them so the field
    * cannot be read stale by whoever reuses this struct next. */
   size_t capacity;
   char path[PATH_MAX_LENGTH];
};

struct ram_save_state_buf
{
   struct save_state_buf state_buf;
   bool to_write_file;
};

struct sram_block
{
   union
   {
      void *heap;
      uint8_t bytes[16]; /* small regions such as the RTC */
   } data;
   size_t size;
   unsigned type;
   unsigned console;
};

struct sram_backup
{
   struct sram_block local[2];
   struct sram_block *blocks;
   size_t used;
};

/* Copy each region before the next core call. Unserialize can replace
 * the memory, so keep only the console and type for the return trip. */
static void content_backup_sram(struct sram_backup *backup)
{
   unsigned console;
   size_t count = 0;
   backup->blocks = backup->local;
   backup->used   = 0;
   if (!savefile_count_console(0) || !config_get_ptr()->bools.block_sram_overwrite)
      return;

   RARCH_LOG("[SRAM] %s.\n", msg_hash_to_str(MSG_BLOCKING_SRAM_OVERWRITE));
   for (console = 0; console < RUNLOOP_CONSOLES; console++)
   {
      size_t n = savefile_count_console(console);
      if (n > (size_t)-1 / sizeof(struct sram_block) - count)
         return;
      count += n;
   }
   if (count > ARRAY_SIZE(backup->local))
   {
      backup->blocks = (struct sram_block*)malloc(count * sizeof(struct sram_block));
      if (!backup->blocks)
         return;
   }
   for (console = 0; console < RUNLOOP_CONSOLES; console++)
   {
      size_t i, n = savefile_count_console(console);
      for (i = 0; i < n && backup->used < count; i++)
      {
         struct sram_block *block = &backup->blocks[backup->used];
         retro_ctx_memory_info_t mem = {0};
         mem.id = savefile_memory_type(console, i);
         core_get_memory_console(console, &mem);
         if (!mem.data || !mem.size)
            continue;
         if (mem.size <= sizeof(block->data.bytes))
            memcpy(block->data.bytes, mem.data, mem.size);
         else
         {
            if (!(block->data.heap = malloc(mem.size)))
               continue;
            memcpy(block->data.heap, mem.data, mem.size);
         }
         block->type    = mem.id;
         block->console = console;
         block->size    = mem.size;
         backup->used++;
      }
   }
}

static void content_restore_sram(struct sram_backup *backup)
{
   size_t i;
   for (i = 0; i < backup->used; i++)
   {
      struct sram_block *block = &backup->blocks[i];
      bool use_local = block->size <= sizeof(block->data.bytes);
      retro_ctx_memory_info_t mem = {0};
      mem.id = block->type;
      core_get_memory_console(block->console, &mem);
      if (mem.data)
         memcpy(mem.data, use_local ? (void*)block->data.bytes : block->data.heap,
               MIN(mem.size, block->size));
      if (!use_local)
         free(block->data.heap);
   }
   if (backup->blocks != backup->local)
      free(backup->blocks);
}

enum save_task_state_flags
{
   SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF   = (1 << 0),
   SAVE_TASK_FLAG_AUTOLOAD              = (1 << 1),
   SAVE_TASK_FLAG_AUTOSAVE              = (1 << 2),
   SAVE_TASK_FLAG_UNDO_SAVE             = (1 << 3),
   SAVE_TASK_FLAG_MUTE                  = (1 << 4),
   SAVE_TASK_FLAG_THUMBNAIL_ENABLE      = (1 << 5),
   SAVE_TASK_FLAG_HAS_VALID_FB          = (1 << 6),
   SAVE_TASK_FLAG_COMPRESS_FILES        = (1 << 7)
};

typedef struct save_task_state
{
   struct save_task_state *next;
   RFILE *file;
#ifdef HAVE_COMPRESSION
   rzipstream_t *rzip;
#endif
   void *data;
   void *undo_data;
   /* An ordinary load can take the previous load's retired storage.
    * A backup load's destination is lent by the backup it replaces
    * (spare_size bytes held, spare_capacity allocated); data takes it
    * when large enough, and one not taken goes back still holding
    * that backup */
   void *spare;
   size_t spare_size;
   size_t spare_capacity;
   size_t capacity;   /* bytes allocated at data */
   ssize_t size;
   ssize_t undo_size;
   ssize_t written;
   ssize_t bytes_read;
   int state_slot;
   uint8_t flags;
   /* Frontend rastate blocks, captured on the main thread at push for
    * the background path: SET_SAVE_STATE_IN_BACKGROUND is the core's
    * promise about its own serialize, not about the frontend's replay
    * or achievement state, so the worker serializes only the core and
    * writes these as captured. Sizes include framing and padding. */
   uint8_t *fe_replay;
   size_t fe_replay_size;
   uint8_t *fe_cheevos;
   size_t fe_cheevos_size;
   /* Captured at push on the main thread: the load handler's
    * core-readiness poll reads the frame counter through this,
    * never through the video singleton - task workers reach no
    * getter. The read stays a single benign per-tick poll of a
    * monotonic counter. */
   retro_task_callback_t done_cb; /* the caller's */
   char *path; /* owned by the task, directly after this state */
   char *kept; /* and after that: see state_keep() */
   /* The share may have a state at path that was never seen */
   bool aside;
} save_task_state_t;

typedef save_task_state_t load_task_data_t;

/* Holds the previous saved state
 * Can be restored to disk with undo_save_state(). */
static struct save_state_buf undo_save_buf;

/* Holds the data from before a load_state() operation
 * Can be restored with undo_load_state(). */
static struct save_state_buf undo_load_buf;

/* The allocation undo_load_buf handed back last time it was replaced,
 * kept rather than freed.  Retaking the undo snapshot is the hottest
 * serialize in the frontend - content_load_state_cb does it on every
 * single state load - and it is a full state-sized allocation each
 * time.  Keeping one spare and swapping the two means the pages stay
 * faulted in; see content_serialize_reusing().
 *
 * Only ever non-NULL when undo is enabled: content_save_state()
 * returns before reaching this whenever save_state_disable_undo is
 * set, which is the setting that says memory is scarce, so the spare
 * is never held against that user's wishes. */
static struct
{
   void  *data;
   size_t capacity;
} undo_load_spare;

/* Buffer that stores state instead of file.
 * This is useful for devices with slow I/O. */
static struct ram_save_state_buf ram_buf;

static bool save_state_in_background       = false;
/* See content_load_state_in_progress() for why these are counts and
 * not a task_queue_find().  State tasks are TASK_TYPE_BLOCKING, so at
 * most one is in flight; the rest of a count is held behind it. */
static unsigned load_state_tasks_pending   = 0;
static unsigned save_state_tasks_pending   = 0;
static bool save_state_disable_undo        = false;

/* State tasks the queue turned away while another state task ran,
 * held here in order and pushed as each one ahead of them finishes.
 * Dropped, Load State pressed while a save was still writing did
 * nothing at all, nor Save State during a load or an automatic save.
 * Frame thread only: every state push and every state callback runs
 * there.  Bounded: past it a request is refused, as all were before. */
#define STATE_TASKS_HELD_MAX 4
static retro_task_t *state_tasks_held[STATE_TASKS_HELD_MAX];
static unsigned      state_tasks_held_count     = 0;
/* Frame-thread ownership outlives worker completion and includes held tasks. */
static save_task_state_t *state_tasks_pending;

static void content_load_and_save_state_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *error);
/* The local file that stands in for the state at @path, on a share or a
 * drive that is not there, and with ".txt" the note of what it is for */
static bool state_kept_path(char *s, size_t len, const char *path)
{
   return fill_pathname_local_note(s, len, path_get(RARCH_PATH_CONFIG),
         "states_unsaved", path, ".state");
}

static retro_task_t *state_task_new(const char *path)
{
   char kept[PATH_MAX_LENGTH];
   save_task_state_t *state;
   size_t kept_len = 0;
   size_t len      = strlen(path);
   retro_task_t *task;

   if (len >= PATH_MAX_LENGTH)
      len = PATH_MAX_LENGTH - 1;
   if (state_kept_path(kept, sizeof(kept), path))
      kept_len = strlen(kept) + 1;
   task = task_init_with_state(sizeof(*state) + len + 1 + kept_len);
   if (!task)
      return NULL;
   state = (save_task_state_t*)task->state;
   memset(state, 0, sizeof(*state));
   state->path = (char*)(state + 1);
   memcpy(state->path, path, len);
   state->path[len] = '\0';
   if (kept_len)
   {
      state->kept = state->path + len + 1;
      memcpy(state->kept, kept, kept_len);
   }
   return task;
}

static bool task_push_save_state(const char *path, void *data, size_t len,
      bool autosave, bool first, int slot,
      retro_task_callback_t cb, void *user_data);

/* Release unused load scratch. Only a backup task can hold a live
 * undo file, which goes back unless a newer one arrived meanwhile. */
static void state_task_return_spare(save_task_state_t *state)
{
   if (!state->spare)
      return;
   if (!(state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF) || undo_save_buf.data)
      free(state->spare);
   else
   {
      undo_save_buf.data     = state->spare;
      undo_save_buf.size     = state->spare_size;
      undo_save_buf.capacity = state->spare_capacity;
   }
   state->spare = NULL;
}

static bool state_task_record(retro_task_t *task)
{
   save_task_state_t *state = (save_task_state_t*)task->state;
   state->next = state_tasks_pending;
   state_tasks_pending = state;
   return true;
}

static void state_task_forget(save_task_state_t *state)
{
   save_task_state_t **link = &state_tasks_pending;
   while (*link && *link != state)
      link = &(*link)->next;
   if (*link)
      *link = state->next;
}

bool content_state_file_in_use(const char *path)
{
   const save_task_state_t *state;
   for (state = state_tasks_pending; state; state = state->next)
      if (strcmp(state->path, path) == 0)
      {
         unsigned i;
         bool required = true;
         for (i = 0; i < state_tasks_held_count; i++)
            if (     state_tasks_held[i]->state == state
                  && state_tasks_held[i]->callback == content_load_and_save_state_cb)
            {
               required = false;
               break;
            }
         if (required)
            return true;
      }
   return false;
}

/* A state task pushed whose callback has yet to run. The queue does
 * not say: one finished on its thread no longer blocks a push, while
 * the next of its chain - the save after its backup load - is only
 * pushed from its callback. */
static bool state_task_in_flight(void)
{
   return   save_state_tasks_pending + load_state_tasks_pending
          > state_tasks_held_count;
}

static void task_load_handler(retro_task_t *task);
static void state_tasks_release(void);

/* A core takes a state from its second frame on (Dolphin's CLI
 * autoload asks sooner), so a load into the core is held until then.
 * The frame loop wakes nothing as it counts frames: a task of its own
 * thread's looks once a check, and no other thread reads the count. */
static bool state_tasks_gated = false;

static void state_gate_handler(retro_task_t *task)
{
   if (video_state_get_ptr()->frame_count >= 2)
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

static void state_gate_cb(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   state_tasks_gated = false;
   state_tasks_release();
}

/* Whether @task is to stay held for the second frame, with the task
 * that looks for it in the queue. */
static bool state_task_waits_frames(retro_task_t *task)
{
   retro_task_t *gate;
   save_task_state_t *state = (save_task_state_t*)task->state;
   if (     task->handler != task_load_handler
         || (state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
         || video_state_get_ptr()->frame_count >= 2)
      return false;
   if (state_tasks_gated)
      return true;
   /* without the one that looks, the load is not kept waiting */
   if (!(gate = task_init()))
      return false;
   gate->type     = TASK_TYPE_NONE;
   gate->handler  = state_gate_handler;
   gate->callback = state_gate_cb;
   gate->flags   |= RETRO_TASK_FLG_MAIN_THREAD | RETRO_TASK_FLG_MUTE;
   if (!task_queue_push(gate))
   {
      free(gate);
      return false;
   }
   state_tasks_gated = true;
   return true;
}

/* Pushes @task, or holds it behind the state task in flight; false
 * only when the hold is full. Anything already held goes first. */
static bool state_task_push(retro_task_t *task)
{
   if (     !state_tasks_held_count
         && !state_task_in_flight()
         && !state_task_waits_frames(task)
         && task_queue_push(task))
      return state_task_record(task);
   if (state_tasks_held_count >= STATE_TASKS_HELD_MAX)
      return false;
   state_tasks_held[state_tasks_held_count++] = task;
   return state_task_record(task);
}

/* As state_task_push(), ahead of anything held: a callback chaining
 * its own next task, the save after its backup load. */
static bool state_task_push_first(retro_task_t *task)
{
   unsigned i;
   if (task_queue_push(task))
      return state_task_record(task);
   if (state_tasks_held_count >= STATE_TASKS_HELD_MAX)
      return false;
   for (i = state_tasks_held_count; i > 0; i--)
      state_tasks_held[i] = state_tasks_held[i - 1];
   state_tasks_held[0] = task;
   state_tasks_held_count++;
   return state_task_record(task);
}

/* At the end of a state task's callback: the next held one goes in. */
static void state_tasks_release(void)
{
   unsigned i;
   while (state_tasks_held_count && !state_task_in_flight())
   {
      retro_task_t *task = state_tasks_held[0];
      save_task_state_t *state = (save_task_state_t*)task->state;
      /* A preceding committed save may have pruned this optional backup. */
      bool skip_backup = task->callback == content_load_and_save_state_cb
            && !path_is_valid(state->path);
      if (!skip_backup && (state_task_waits_frames(task)
            || !task_queue_push(task)))
         return;
      for (i = 1; i < state_tasks_held_count; i++)
         state_tasks_held[i - 1] = state_tasks_held[i];
      state_tasks_held[--state_tasks_held_count] = NULL;
      if (skip_backup)
      {
         bool queued;
         state_task_forget(state);
         load_state_tasks_pending--;
         queued = task_push_save_state(state->path, state->undo_data,
               state->undo_size, state->flags & SAVE_TASK_FLAG_AUTOSAVE,
               true, state->state_slot, state->done_cb, task->user_data);
         if (!queued && state->done_cb)
            state->done_cb(NULL, state->path, task->user_data,
                  msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO));
         task_free_title(task);
         state_task_return_spare(state);
         free(task);
         if (!queued)
            continue;
      }
      return;
   }
}

/* Time tracking for automatic savestate interval */
static retro_time_t last_savestate_automatic_time = 0;

typedef struct rastate_size_info
{
   size_t total_size;
   size_t coremem_size;
#ifdef HAVE_CHEEVOS
   size_t cheevos_size;
#endif
#ifdef HAVE_BSV_MOVIE
   size_t replay_size;
#endif
   /* A session's consoles 1..consoles-1 */
   unsigned consoles;
   size_t console_size[CORE_SESSION_MAX];
#ifdef CORE_SESSION_BUS
   size_t bus_size;
#endif
} rastate_size_info_t;


/**
 * undo_load_state:
 * Revert to the state before a state was loaded.
 *
 * Returns: true if successful, false otherwise.
 **/
bool content_undo_load_state(void)
{
   bool ret                  = false;
   bool captured             = false;
   bool ramped               = false;
   void *restore_data        = NULL;
   size_t restore_size       = 0;
   size_t restore_cap        = 0;
   struct sram_backup backup;

   /* The undo buffer holds a state this core produced during this
    * session - its existence outranks (possibly stale) metadata. */
   if (   !core_info_current_supports_savestate()
       && !undo_load_buf.data)
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

   RARCH_LOG("[State] %s \"%s\", %u %s.\n",
         msg_hash_to_str(MSG_LOADING_STATE),
         undo_load_buf.path,
         (unsigned)undo_load_buf.size,
         msg_hash_to_str(MSG_BYTES));

   content_backup_sram(&backup);

   /* The state about to be restored lives in undo_load_buf, and the
    * capture below overwrites undo_load_buf - so the bytes being
    * restored must be kept out of its reach.  Detaching the
    * allocation does that for free: after the detach undo_load_buf
    * owns no buffer, so the capture serializes into the spare and
    * swaps that in, and neither one can touch the bytes being
    * restored. */
   restore_data           = undo_load_buf.data;
   restore_size           = undo_load_buf.size;
   restore_cap            = undo_load_buf.capacity;
   undo_load_buf.data     = NULL;
   undo_load_buf.size     = 0;
   undo_load_buf.capacity = 0;

   /* An undo jumps the game's state exactly as a load does. See
    * audio_driver_jump_fade_begin(). */
   ramped                 = audio_driver_jump_fade_begin();

   /* Swap the current state with the backup state. This way, we can undo
   what we're undoing */
   captured               = content_save_state("RAM", false);

   ret = content_deserialize_state(restore_data, restore_size);

   audio_driver_jump_fade_end(ramped);

   if (captured)
   {
      /* The detached allocation has no owner now.  Hand it to the
       * spare rather than freeing it, so the next capture finds a
       * buffer that is still mapped instead of asking the kernel for
       * a fresh one - the same trade the capture path makes.
       *
       * The spare is empty here: the capture swapped undo_load_buf's
       * buffer into it, and the detach above left that NULL.  The
       * free is kept so this does not become a leak if that ever
       * stops being true. */
      free(undo_load_spare.data);
      undo_load_spare.data     = restore_data;
      undo_load_spare.capacity = restore_cap;
   }
   else
   {
      /* The capture failed, so there is nothing to undo back to.  Put
       * the snapshot back where it was, which is where the
       * copy-based form left it in this case. */
      undo_load_buf.data     = restore_data;
      undo_load_buf.size     = restore_size;
      undo_load_buf.capacity = restore_cap;
   }

   content_restore_sram(&backup);

   if (!ret)
   {
      RARCH_ERR("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FAILED_TO_UNDO_LOAD_STATE),
         undo_load_buf.path);
      return false;
   }

   return true;
}

static void undo_save_state_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   save_task_state_t *state = (save_task_state_t*)task_data;
   state_task_forget(state);

   if (save_state_tasks_pending)
      save_state_tasks_pending--;

   /* The undo took the backup with it at its push; whatever
    * undo_save_buf holds now is a later save's */
   state_tasks_release();
}

bool content_finish_tmp(const char *path, bool ok)
{
   int  ret;
   char tmp_path[PATH_MAX_LENGTH];
   if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
      return filestream_finish_atomic(path, ok) == 0;
   ret = filestream_finish_atomic_temp(path, tmp_path, ok);
   if (ret == 1 && path_is_valid(path))
      filestream_delete(tmp_path);
   return ret == 0;
}

/* Only one backend is open. An ordinary load uses the rzip reader
 * even for a plain file, while an undo backup always reads raw bytes. */
static bool state_file_opened(const save_task_state_t *state)
{
#ifdef HAVE_COMPRESSION
   if (state->rzip)
      return true;
#endif
   return state->file != NULL;
}

static int state_file_close(save_task_state_t *state)
{
   int ret;
#ifdef HAVE_COMPRESSION
   if (state->rzip)
   {
      ret = rzipstream_close(state->rzip);
      state->rzip = NULL;
      return ret;
   }
#endif
   ret = filestream_close(state->file);
   state->file = NULL;
   return ret;
}

static int64_t state_file_write(save_task_state_t *state,
      const void *data, size_t len)
{
#ifdef HAVE_COMPRESSION
   if (state->rzip)
      return rzipstream_write(state->rzip, data, len);
#endif
   return filestream_write(state->file, data, len);
}

/* Reads the note of @kept: the path it is for into @s, and @aside */
static bool state_note_read(const char *kept, char *s, size_t len, bool *aside)
{
   char note[PATH_MAX_LENGTH];
   int64_t size = 0;
   void *buf    = NULL;
   char *text, *end;
   bool ret     = false;

   if (     strlcpy(note, kept, sizeof(note)) < sizeof(note) - 4
         && strlcat(note, ".txt", sizeof(note))
         && path_is_valid(kept)
         && filestream_read_file(note, &buf, &size))
   {
      text = (char*)buf;
      if (     (*text == '0' || *text == '1') && text[1] == '\n'
            && (end = strchr(text + 2, '\n')))
      {
         *end   = '\0';
         *aside = *text == '1';
         ret    = strlcpy(s, text + 2, len) < len;
      }
   }
   free(buf);
   return ret;
}

static void state_kept_delete(const char *kept)
{
   char note[PATH_MAX_LENGTH];
   /* The note first: a state without one is nobody's */
   if (     strlcpy(note, kept, sizeof(note)) < sizeof(note) - 4
         && strlcat(note, ".txt", sizeof(note))
         && path_is_valid(note))
      filestream_delete(note);
   if (path_is_valid(kept))
      filestream_delete(kept);
}

/* Whether a state that could not be written to @path may be later: it is
 * on a share, or its folder is gone, as with a drive that was pulled out.
 * Where a local one is there, its disk is full or may not be written. */
static bool state_path_is_away(const char *path)
{
   char dir[PATH_MAX_LENGTH];
   if (path_is_share(path))
      return true;
   fill_pathname_basedir(dir, path, sizeof(dir));
   return *dir && !path_is_directory(dir);
}

/* Keeps the state in @data, which could not be put where it belongs, in
 * the local file @kept until content_send_kept_states(). */
static bool state_keep(const char *kept, const char *path,
      const void *data, size_t len, bool compress, bool aside)
{
   char note[PATH_MAX_LENGTH];
   bool ret  = false;
   char *dir = NULL;
   char *text;
   size_t size;

   if (!kept || !data || !len)
      return false;
   strlcpy(note, kept, sizeof(note));
   if ((dir = find_last_slash(note)))
   {
      *dir = '\0';
      if (!path_is_directory(note) && !path_mkdir(note))
         return false;
   }
   /* Never a new state under the note of an old one, or half a state */
   state_kept_delete(kept);
   if (     strlcpy(note, kept, sizeof(note)) >= sizeof(note) - 4
         || !(text = (char*)malloc(size = strlen(path) + 4)))
      return false;
   strlcat(note, ".txt", sizeof(note));
#ifdef HAVE_COMPRESSION
   if (compress)
      ret = rzipstream_write_file(kept, data, (int64_t)len);
   else
#endif
      ret = filestream_write_file(kept, data, (int64_t)len);
   if (ret)
   {
      size = snprintf(text, size, "%d\n%s\n", aside ? 1 : 0, path);
      ret  = filestream_write_file_atomic(note, text, (int64_t)size);
   }
   free(text);
   if (ret)
      RARCH_WARN("[State] \"%s\" is kept as \"%s\" until it can be put there.\n",
            path, kept);
   else
      state_kept_delete(kept);
   return ret;
}

/* Whether the share has a later state at @path than the one in @kept */
static bool state_newer_than_kept(const char *path, const char *kept)
{
   int64_t there, here;
   return   path_get_mtime(path, &there)
         && (!path_get_mtime(kept, &here) || there > here);
}

bool content_state_is_kept(const char *path, bool *aside)
{
   char *of;
   char *kept;
   bool mark = false;
   bool ret;
   if (!(of = (char*)malloc(2 * PATH_MAX_LENGTH)))
      return false;
   kept = of + PATH_MAX_LENGTH;
   if ((ret =  state_kept_path(kept, PATH_MAX_LENGTH, path)
            && state_note_read(kept, of, PATH_MAX_LENGTH, &mark)
            && string_is_equal(of, path)))
      *aside = mark;
   free(of);
   return ret;
}

/* Gives the state in @kept to its share, at @path. The slot it gets when
 * that is taken is in @slot, else -1. */
static enum kept_result state_send_kept(const char *kept, const char *path,
      const char *name, bool aside, bool show_hidden_files,
      unsigned savestate_max_keep, int *slot)
{
   char to[PATH_MAX_LENGTH];
   int64_t len = 0;
   void *buf   = NULL;
   int there   = path_presence(path);
   enum kept_result ret = KEPT_NO_ANSWER;

   *slot       = -1;
   if (there < 0)
      return ret;
   strlcpy(to, path, sizeof(to));
   if (there && (aside || state_newer_than_kept(path, kept)))
   {
      /* The next slot after the last */
      unsigned tries;
      unsigned last = command_event_last_state_slot(name,
            show_hidden_files, savestate_max_keep, 0);
      if (last >= INT_MAX - 1000)
         return KEPT_LEFT;
      *slot         = (int)last;
      for (tries = 0; there && tries < 1000; tries++)
      {
         ++*slot;
         if (     !runloop_savestate_name_slot_path(to, sizeof(to), name, *slot)
               || (there = path_presence(to)) < 0)
            return ret;
      }
      if (there)
         return KEPT_LEFT;
   }

   if (     filestream_read_file(kept, &buf, &len)
         && filestream_write_file_atomic(to, buf, len))
   {
      RARCH_LOG("[State] The state kept for \"%s\" is now \"%s\".\n",
            path, to);
      /* A picture of the state before it */
      if (there && strlcat(to, FILE_PATH_PNG_EXTENSION, sizeof(to)) < sizeof(to)
            && path_is_valid(to))
         filestream_delete(to);
      state_kept_delete(kept);
      ret = KEPT_SENT;
   }
   free(buf);
   return ret;
}

enum kept_result content_send_kept_state(const char *kept,
      bool show_hidden_files, unsigned savestate_max_keep)
{
   char path[PATH_MAX_LENGTH];
   int slot;
   char *name           = NULL;
   char *at, *ext       = NULL;
   bool aside           = false;
   enum kept_result ret = KEPT_LEFT;

   if (!state_note_read(kept, path, sizeof(path), &aside) || !path_is_share(path))
      return ret;
   /* The name its slots are numbered after */
   for (at = path; (at = strstr(at, FILE_PATH_STATE_EXTENSION)); at++)
      ext = at;
   if (ext && (name = strdup(path)))
   {
      name[ext - path + STRLEN_CONST(FILE_PATH_STATE_EXTENSION)] = '\0';
      ret = state_send_kept(kept, path, name, aside, show_hidden_files,
            savestate_max_keep, &slot);
   }
   free(name);
   return ret;
}

void content_send_kept_states(const char *name_savestate)
{
   char *path, *kept;
   struct RDIR *dir = NULL;
   size_t dir_len   = 0;
   size_t name_len  = name_savestate ? strlen(name_savestate) : 0;

   if (     !name_len
         || !(path = (char*)malloc(2 * PATH_MAX_LENGTH)))
      return;
   kept = path + PATH_MAX_LENGTH;
   if (state_kept_path(kept, PATH_MAX_LENGTH, name_savestate))
   {
      dir_len = path_basedir(kept);
      if (path_is_directory(kept))
         dir  = retro_opendir(kept);
   }
   while (dir && retro_readdir(dir))
   {
      const char *at   = retro_dirent_get_name(dir);
      size_t _len      = strlen(at);
      bool aside       = false;
      /* the notes */
      if (     _len <= STRLEN_CONST(".txt")
            || !string_ends_with(at, ".txt")
            || _len >= PATH_MAX_LENGTH - dir_len)
         continue;
      memcpy(kept + dir_len, at, _len);
      kept[dir_len + _len - STRLEN_CONST(".txt")] = '\0';
      /* This game's: its name, and a slot or ".auto" */
      if (     !state_note_read(kept, path, PATH_MAX_LENGTH, &aside)
            || strncmp(path, name_savestate, name_len))
         continue;
      at = path + name_len;
      if (string_is_equal(at, ".auto"))
         at = "";
      while (*at >= '0' && *at <= '9')
         at++;
      if (!*at)
      {
         int slot;
         settings_t *settings = config_get_ptr();
         if (state_send_kept(kept, path, name_savestate, aside,
                  settings->bools.show_hidden_files,
                  settings->uints.savestate_max_keep, &slot) != KEPT_SENT)
            break;
         if (slot >= 0)
         {
            char msg[128];
            size_t n = snprintf(msg, sizeof(msg),
                  msg_hash_to_str(MSG_SAVED_STATE_TO_SLOT), slot);
            if (n >= sizeof(msg))
               n     = sizeof(msg) - 1;
            runloop_msg_queue_push(msg, n, 2, 360, false, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
         }
      }
   }
   if (dir)
      retro_closedir(dir);
   free(path);
}

/**
 * task_save_handler_finished:
 * @task : the task to finish
 * @state : the state associated with this task
 *
 * Close the save state file and finish the task.
 **/
static void task_save_handler_finished(retro_task_t *task,
      save_task_state_t *state)
{
   uint8_t flg;
   bool failed = task_get_error(task) != NULL;

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   /* NULL when the handler failed before the file was opened
    * (serialize failure, or the open itself). */
   if (state_file_opened(state))
   {
      /* rzip writes its last chunk at close, and a buffered write
       * reports a full disk there, so a failed close is a failed save
       * and the temporary file must not replace the old state. */
      if (     state_file_close(state) != 0
            && !task_get_error(task))
         task_set_error(task, strdup(
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
   }

   flg = task_get_flags(task);

   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   /* The state was written to "<path>.tmp", so a crash, cancel or
    * short write leaves the existing file intact. Move it into place
    * on success, discard it otherwise. */
   {
      char tmp_path[PATH_MAX_LENGTH];

      if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), state->path))
      {
         /* Nothing was written: the open refused the same path. */
         if (!task_get_error(task))
            task_set_error(task, strdup(
                  msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
      }
      /* On the disk first, where that holds up no frame: some file
       * systems write the name ahead of what is in the file */
      else if (!content_finish_tmp(state->path, !task_get_error(task)
                  && (task_is_on_main_thread() || path_sync(tmp_path)))
            && !task_get_error(task))
         task_set_error(task, strdup(
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
   }

   /* What failed before this has been logged */
   if (task_get_error(task) && !failed)
      RARCH_ERR("[State] Save task FAILED to put \"%s\" in place: %s.\n",
            state->path, task_get_error(task));

   if (state->kept)
   {
      if (!task_get_error(task))
         state_kept_delete(state->kept);
      else if (  !(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
               && !(state->flags & SAVE_TASK_FLAG_UNDO_SAVE)
               && state_path_is_away(state->path)
               && state_keep(state->kept, state->path, state->data,
                  (size_t)state->size,
                  (state->flags & SAVE_TASK_FLAG_COMPRESS_FILES) != 0,
                  state->aside))
      {
         task_free_error(task);
         task_set_error(task, strdup(msg_hash_to_str(
                     path_is_share(state->path)
                     ? MSG_STATE_KEPT : MSG_STATE_KEPT_DRIVE_AWAY)));
      }
   }

   /* The file is in place, or the old one still is: either way the
    * dates read before this are read again */
   runloop_savestate_files_changed();

   /* An undo's data was moved out of undo_save_buf at its push, so
    * every save owns what it writes */
   if (state->data)
   {
      free(state->data);
      state->data = NULL;
   }
   free(state->fe_replay);
   free(state->fe_cheevos);
   state->fe_replay  = NULL;
   state->fe_cheevos = NULL;

   /* The task owns this state through its completion callback. */
   task_set_data(task, state);
}

/* Align to 8-byte boundary */
#define CONTENT_ALIGN_SIZE(size) ((((size) + 7) & ~7))

/* Zero only the alignment padding bytes after a block's data payload.
 * When a block's unaligned size is not a multiple of 8, there are up to
 * 7 padding bytes that would otherwise contain uninitialized data,
 * causing nondeterministic compressed state file sizes. */
#define CONTENT_ZERO_PADDING(output, unaligned_size)              \
   do {                                                           \
      size_t _pad = CONTENT_ALIGN_SIZE(unaligned_size)            \
                  - (unaligned_size);                              \
      if (_pad > 0)                                               \
         memset((output) + (unaligned_size), 0, _pad);            \
   } while (0)

#ifdef CORE_SESSION_BUS
/* A session's link alive: no call into the bus without one */
static bool content_rastate_has_bus(unsigned consoles)
{
   return    consoles > 1
          && (runloop_state_get_ptr()->consoles_wrapped
             & RUNLOOP_CONSOLES_LINK);
}
#endif

static size_t content_get_rastate_size(rastate_size_info_t* size, bool rewind)
{
   unsigned k;
   size_t info_size = core_serialize_size();
   if (!info_size)
      return 0;
   size->coremem_size = info_size;
   /* 8-byte identifier, 8-byte block header, content, 8-byte terminator */
   size->total_size   = 8 + 8 + CONTENT_ALIGN_SIZE(info_size) + 8;
   size->consoles     = core_session_pending();
   for (k = 1; k < size->consoles; k++)
   {
      if (!(size->console_size[k] = core_session_serialize_size(k)))
         return 0;
      /* 8-byte block header, 8-byte console index, content */
      size->total_size += 8 + CONTENT_ALIGN_SIZE(8 + size->console_size[k]);
   }
#ifdef CORE_SESSION_BUS
   size->bus_size = content_rastate_has_bus(size->consoles)
      ? core_session_bus_state_size(rewind) : 0;
   if (size->bus_size)
      size->total_size += 8 + CONTENT_ALIGN_SIZE(size->bus_size);
#endif
#ifdef HAVE_CHEEVOS
   /* 8-byte block header + content */
   if ((size->cheevos_size = rcheevos_get_serialize_size()) > 0)
      size->total_size += 8 + CONTENT_ALIGN_SIZE(size->cheevos_size);
#endif
#ifdef HAVE_BSV_MOVIE
   /* 8-byte block header + content */
   if (!rewind)
   {
      size->replay_size = replay_get_serialize_size(input_state_get_ptr());
      if (size->replay_size > 0)
         size->total_size += 8 + CONTENT_ALIGN_SIZE(size->replay_size);
   }
   else
      size->replay_size = 0;
#endif
   return size->total_size;
}

size_t content_get_serialized_size(void)
{
   rastate_size_info_t size;
   return content_get_rastate_size(&size, false);
}

size_t content_get_serialized_size_rewind(void)
{
   rastate_size_info_t size;
   return content_get_rastate_size(&size, true);
}

static void content_write_block_header(unsigned char* output, const char* header, size_t len)
{
   memcpy(output, header, 4);
   output[4] = ((len) & 0xFF);
   output[5] = ((len >> 8) & 0xFF);
   output[6] = ((len >> 16) & 0xFF);
   output[7] = ((len >> 24) & 0xFF);
}

/* @wrap: the core's state is in its place already. @context: what a rewind
 * state was saved in, kept in the version byte's high half, which no state
 * outside the rewind buffer has. */
static bool content_write_serialized_state_blocks(void* buffer,
                                           rastate_size_info_t* size,
                                           bool rewind, bool wrap,
                                           int context)
{
   unsigned k;
   retro_ctx_serialize_info_t serial_info;
   unsigned char* output = (unsigned char*)buffer;

   /* 8-byte identifier "RASTATE1" where 1 is the version */
   memcpy(output, "RASTATE", 7);
   output[7] = RASTATE_VERSION;
   if (rewind)
      output[7] |= (unsigned char)(context << 4);
   output   += 8;
  /* Replay block---this has to come before the mem block since its
     contents may prevent the state from loading (e.g., if it's
     incompatible with the current recording). */
#ifdef HAVE_BSV_MOVIE
    {
       input_driver_state_t *input_st = input_state_get_ptr();
#ifdef HAVE_REWIND
       bool frame_is_reversed         = state_manager_frame_is_reversed();
#else
       bool frame_is_reversed         = false;
#endif
       if (    !rewind
             && size->replay_size
             && input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_PLAYBACK)
             && !frame_is_reversed)
       {
          content_write_block_header(output,
             RASTATE_REPLAY_BLOCK, size->replay_size);
          if (replay_get_serialized_data(input_st, output + 8))
          {
            CONTENT_ZERO_PADDING(output + 8, size->replay_size);
            output += CONTENT_ALIGN_SIZE(size->replay_size) + 8;
          }
       }
    }
#endif

   /* important - write the unaligned size - some cores fail if they aren't passed the exact right size. */
   content_write_block_header(output, RASTATE_MEM_BLOCK, size->coremem_size);
   output += 8;

   /* important - pass the unaligned size to the core. some fail if it isn't exactly what they're expecting. */
   serial_info.size = size->coremem_size;
   serial_info.data = (void*)output;
   if (!wrap && !core_serialize(&serial_info))
      return false;

   CONTENT_ZERO_PADDING(output, size->coremem_size);
   output += CONTENT_ALIGN_SIZE(size->coremem_size);

   for (k = 1; k < size->consoles; k++)
   {
      size_t _len = 8 + size->console_size[k];
      content_write_block_header(output, RASTATE_CONSOLE_BLOCK, _len);
      /* A 32-bit index padded to 8, so the state is aligned as MEM's */
      memset(output + 8, 0, 8);
      output[8] = (unsigned char)k;
      if (!core_session_serialize(k, output + 16, size->console_size[k]))
         return false;
      CONTENT_ZERO_PADDING(output + 8, _len);
      output += 8 + CONTENT_ALIGN_SIZE(_len);
   }

#ifdef CORE_SESSION_BUS
   if (size->bus_size)
   {
      content_write_block_header(output, RASTATE_LINK_BLOCK, size->bus_size);
      if (!core_session_bus_state_save(output + 8, size->bus_size))
         return false;
      CONTENT_ZERO_PADDING(output + 8, size->bus_size);
      output += 8 + CONTENT_ALIGN_SIZE(size->bus_size);
   }
#endif

#ifdef HAVE_CHEEVOS
   if (size->cheevos_size)
   {
      content_write_block_header(output,
            RASTATE_CHEEVOS_BLOCK, size->cheevos_size);
      if (rcheevos_get_serialized_data(output + 8))
      {
         CONTENT_ZERO_PADDING(output + 8, size->cheevos_size);
         output += CONTENT_ALIGN_SIZE(size->cheevos_size) + 8;
      }
   }
#endif

   content_write_block_header(output, RASTATE_END_BLOCK, 0);

   return true;
}

/* A background save has up to three spans. The replay, when present,
 * carries the file and MEM headers, leaving the core a naturally
 * aligned destination. The last span always carries END. Only the core
 * is queried on the worker, including its current serialization size. */
static bool content_serialize_background(save_task_state_t *state)
{
   retro_ctx_serialize_info_t info;
   size_t len = core_serialize_size();
   size_t limit = (size_t)-1 >> 1;
   size_t middle;
   uint8_t *out;
   uint8_t *header;
   if (!len || len > UINT32_MAX || len > limit - 31)
      return false;
   middle = CONTENT_ALIGN_SIZE(len) + (state->fe_replay ? 0 : 16)
         + (state->fe_cheevos ? 0 : 8);
   if (state->fe_replay_size > limit - middle
         || state->fe_cheevos_size > limit - middle - state->fe_replay_size)
      return false;
   if (!(out = (uint8_t*)malloc(middle)))
      return false;
   state->data = out;
   if (state->fe_replay)
      header = state->fe_replay + state->fe_replay_size - 8;
   else
   {
      memcpy(out, "RASTATE", 7);
      out[7] = RASTATE_VERSION;
      header = out + 8;
      out += 16;
   }
   content_write_block_header(header, RASTATE_MEM_BLOCK, len);
   info.size = len;
   info.data = out;
   if (!core_serialize(&info))
      return false;
   CONTENT_ZERO_PADDING(out, len);
   if (!state->fe_cheevos)
      content_write_block_header(out + CONTENT_ALIGN_SIZE(len), RASTATE_END_BLOCK, 0);
   state->size = (ssize_t)(state->fe_replay_size + middle + state->fe_cheevos_size);
   return true;
}

/* Split only the quanta crossing a span boundary. Keeping the same
 * logical write size preserves the tick budget and rzip chunk alignment. */
static bool content_write_save_quantum(save_task_state_t *state, size_t len)
{
   size_t pos = (size_t)state->written;
   size_t end = (size_t)state->size - state->fe_cheevos_size;
   size_t n;
   if (pos < state->fe_replay_size)
   {
      n = MIN(len, state->fe_replay_size - pos);
      if (state_file_write(state, state->fe_replay + pos, n) != (int64_t)n)
         return false;
      pos += n;
      len -= n;
   }
   if (len && pos < end)
   {
      n = MIN(len, end - pos);
      if (state_file_write(state,
               (uint8_t*)state->data + (pos - state->fe_replay_size), n) != (int64_t)n)
         return false;
      pos += n;
      len -= n;
   }
   return !len || state_file_write(state,
         state->fe_cheevos + (pos - end), len) == (int64_t)len;
}

/* The main thread's writer, for a save and for rewind's state alike.
 *
 * Behind the menu the core has no input, in a state it writes as in
 * its frame: a core that runs on to a point it can be saved at reads
 * its pads from retro_serialize, and what is down then is the menu's -
 * the press that picked Save State, or whatever is held while rewind
 * takes its state of a core the menu does not pause. */
static bool content_write_serialized_state(void* buffer,
                                           rastate_size_info_t* size,
                                           bool rewind)
{
   int context      = rewind ? core_savestate_context(false) : 0;
#ifdef HAVE_MENU
   bool ret;

   if (     !(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         || input_driver_libretro_input_blocked())
      return content_write_serialized_state_blocks(buffer, size, rewind,
            false, context);

   input_driver_block_libretro_input(true);
   ret              = content_write_serialized_state_blocks(buffer, size,
         rewind, false, context);
   input_driver_block_libretro_input(false);
   return ret;
#else
   return content_write_serialized_state_blocks(buffer, size, rewind,
         false, context);
#endif
}

bool content_serialize_state_rewind(void* buffer, size_t buffer_size)
{
   rastate_size_info_t size;
   size_t _len = content_get_rastate_size(&size, true);
   if (_len == 0)
      return false;
   if (_len > buffer_size)
   {
#ifdef DEBUG
      static size_t last_reported_len = 0;
      if (_len != last_reported_len)
      {
         last_reported_len = _len;
         RARCH_WARN("[Rewind] State size exceeds frame size (%zu > %zu).\n", _len, buffer_size);
      }
#endif
      return false;
   }
   return content_write_serialized_state(buffer, &size, true);
}

bool content_wrap_state_rewind(void *buffer, size_t buffer_size,
      size_t core_size, int context)
{
   rastate_size_info_t size;
   size_t _len = content_get_rastate_size(&size, true);
   if (     !_len || _len > buffer_size
         || size.coremem_size != core_size
         || size.consoles > 1)
      return false;
   return content_write_serialized_state_blocks(buffer, &size, true,
         true, context);
}

const void *content_rewind_state_core(const void *state, size_t len,
      size_t *core_size)
{
   /* A rewind state carries no replay block: the identifier, then the
    * core's block */
   const unsigned char *p = (const unsigned char*)state;
   size_t block_size;
   if (     !p || len < CONTENT_REWIND_CORE_OFFSET
         || memcmp(p, "RASTATE", 7)
         || memcmp(p + 8, RASTATE_MEM_BLOCK, 4))
      return NULL;
   block_size = (size_t)(  ((uint32_t)p[15] << 24)
                         | ((uint32_t)p[14] << 16)
                         | ((uint32_t)p[13] <<  8)
                         |  (uint32_t)p[12]);
   if (block_size > len - CONTENT_REWIND_CORE_OFFSET)
      return NULL;
   *core_size = block_size;
   return p + CONTENT_REWIND_CORE_OFFSET;
}

static void *content_get_serialized_data(size_t *serial_size)
{
   size_t _len;
   void* data;
   rastate_size_info_t size;
   if ((_len = content_get_rastate_size(&size, false)) == 0)
      return NULL;

   /* Alignment padding bytes are zeroed selectively by
    * CONTENT_ZERO_PADDING() in content_write_serialized_state(),
    * so a full calloc() zero-fill is no longer needed here. */
   if (!(data = malloc(_len)))
      return NULL;

   if (!content_write_serialized_state(data, &size, false))
   {
      free(data);
      return NULL;
   }

   *serial_size = size.total_size;
   return data;
}

/**
 * content_serialize_reusing:
 * @buf : in/out, the caller's retained buffer.  May point to NULL.
 * @cap : in/out, bytes currently allocated at *buf.
 *
 * Serializes the current state into a buffer the caller keeps across
 * calls, allocating only when what is there is too small.
 *
 * Worth the extra bookkeeping because a state-sized allocation is
 * served by mmap rather than out of the heap's free lists, so free()
 * hands the pages straight back to the kernel and the next serialize
 * faults every one of them in again on first touch.  That fault
 * traffic is not a rounding error next to the copy it exists to hold:
 * measured against a 16 MiB state, a fresh malloc plus the copy costs
 * 5.08ms where the copy into a retained buffer costs 1.88ms, so 63%
 * of a serialize is spent obtaining memory rather than filling it.
 * A 4 MiB state measures 72%.
 *
 * @return the number of bytes serialized, or 0 on failure.  On
 * failure *buf and *cap remain valid (possibly reallocated), so the
 * caller can retry into them; the contents are undefined.
 **/
static size_t content_serialize_reusing(void **buf, size_t *cap)
{
   size_t _len;
   rastate_size_info_t size;

   if ((_len = content_get_rastate_size(&size, false)) == 0)
      return 0;

   if (*cap < _len)
   {
      void *grown;

      /* free()+malloc() rather than realloc(): every byte is about to
       * be overwritten, and realloc would copy the old contents into
       * the new allocation first. */
      free(*buf);
      if (!(grown = malloc(_len)))
      {
         *buf = NULL;
         *cap = 0;
         return 0;
      }
      *buf = grown;
      *cap = _len;
   }

   /* Alignment padding is zeroed selectively by CONTENT_ZERO_PADDING()
    * in content_write_serialized_state(), so a reused buffer needs no
    * scrub: every byte the reader can reach is written by the write
    * below, exactly as in the freshly-malloc'd case. */
   if (!content_write_serialized_state(*buf, &size, false))
      return 0;

   return size.total_size;
}

/**
 * task_save_handler:
 * @task : the task being worked on
 *
 * Write a chunk of data to the save state file.
 **/
static void task_save_handler(retro_task_t *task)
{
   uint8_t flg;
   ssize_t remaining;
   bool write_ok;
   save_task_state_t *state = (save_task_state_t*)task->state;

   /* Serialize before opening, not after.  Opening first meant a
    * failed serialize had already created (and truncated) the target,
    * so the slot was left holding a zero-byte file. */
   if (!state->data && !content_serialize_background(state))
   {
      RARCH_ERR("[State] Save task could not serialize core state "
            "for slot %d, path \"%s\".\n",
            state->state_slot, state->path);
      task_set_error(task, strdup(
            msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
      task_save_handler_finished(task, state);
      return;
   }

   if (!state_file_opened(state))
   {
      char tmp_path[PATH_MAX_LENGTH];

      /* Write to "<path>.tmp"; task_save_handler_finished moves it
       * into place on success or deletes it on failure or cancel.
       * A path too long to take the suffix is refused rather than
       * written in place. */
      if (     filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), state->path)
            /* Not over one that may be there after all */
            && (!state->aside || path_presence(state->path) == 0))
      {
#ifdef HAVE_COMPRESSION
         if (state->flags & SAVE_TASK_FLAG_COMPRESS_FILES)
            state->rzip = rzipstream_open(tmp_path, RETRO_VFS_FILE_ACCESS_WRITE);
         else
#endif
            state->file = filestream_open(tmp_path, RETRO_VFS_FILE_ACCESS_WRITE,
                  RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      }

      if (!state_file_opened(state))
      {
         /* This must fail the task, not bare-return: a task neither
          * errored nor finished is re-entered on the next tick and
          * retries the open forever - and because save tasks are
          * TASK_TYPE_BLOCKING, that one task wedges every other
          * blocking task for the rest of the session.  An open that
          * failed once (read-only medium, bad path, no space) is not
          * going to succeed on retry; fail it. */
         RARCH_ERR("[State] Save task could not open \"%s\" for writing "
               "(slot %d).\n",
               state->path, state->state_slot);
         task_set_error(task, strdup(
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
         task_save_handler_finished(task, state);
         return;
      }
   }

   /* Transfer quanta until the tick budget is spent.  do/while, so a
    * device slow enough that one quantum exceeds the budget behaves
    * exactly as it did when a tick was hardcoded to one quantum. */
   {
      ssize_t quantum       = (state->flags & SAVE_TASK_FLAG_COMPRESS_FILES)
         ? SAVE_STATE_RZIP_WRITE_CHUNK : SAVE_STATE_CHUNK;
      retro_time_t deadline = cpu_features_get_time_usec()
         + SAVE_STATE_TICK_BUDGET_US;
      do
      {
         remaining = MIN(state->size - state->written, quantum);
         write_ok = content_write_save_quantum(state, (size_t)remaining);
         if (!write_ok)
            break;
         state->written += remaining;
      } while (   state->written < state->size
               && cpu_features_get_time_usec() < deadline);
   }

   task_set_progress(task, (state->written / (float)state->size) * 100);

   flg = task_get_flags(task);

   if (((flg & RETRO_TASK_FLG_CANCELLED) > 0) || !write_ok)
   {
      char msg[128];

      if (state->flags & SAVE_TASK_FLAG_UNDO_SAVE)
      {
         const char *failed_undo_str = msg_hash_to_str(
               MSG_FAILED_TO_UNDO_SAVE_STATE);
         RARCH_ERR("[State] %s \"%s\".\n", failed_undo_str,
               state->path);
         snprintf(msg, sizeof(msg), "%s \"RAM\".", failed_undo_str);
      }
      else
      {
         size_t _len = strlcpy(msg,
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
               sizeof(msg) - 2);
         msg[  _len] = ' ';
         msg[++_len] = '\0';
         strlcpy(msg + _len, state->path, sizeof(msg) - _len);
      }

      task_set_error(task, strdup(msg));
      RARCH_ERR("[State] Save task FAILED for slot %d, path \"%s\" "
            "(wrote %d of %d bytes%s).\n",
            state->state_slot, state->path,
            (int)state->written, (int)state->size,
            ((flg & RETRO_TASK_FLG_CANCELLED) > 0) ? ", cancelled" : "");
      task_save_handler_finished(task, state);
   }
   else if (state->written == state->size)
   {
      char       *msg      = NULL;

      RARCH_LOG("[State] Save task wrote slot %d, path \"%s\" "
            "(%d bytes).\n",
            state->state_slot, state->path, (int)state->size);

      task_free_title(task);

      if (state->flags & SAVE_TASK_FLAG_UNDO_SAVE)
         msg = strdup(msg_hash_to_str(MSG_RESTORED_OLD_SAVE_STATE));
      else if (state->state_slot < 0)
         msg = strdup(msg_hash_to_str(MSG_SAVED_STATE_TO_SLOT_AUTO));
      else
      {
         char new_msg[128];
         snprintf(new_msg, sizeof(new_msg),
               msg_hash_to_str(MSG_SAVED_STATE_TO_SLOT),
               state->state_slot);
         msg = strdup(new_msg);
      }

      if (!((flg & RETRO_TASK_FLG_MUTE) > 0) && msg)
      {
         task_set_title(task, msg);
         msg = NULL;
      }

      task_save_handler_finished(task, state);

      if (msg)
         free(msg);
   }
}

/**
 * task_push_undo_save_state:
 * @path : file path of the save state
 * @data : the save state data to write
 * @size : the total size of the save state
 *
 * Create a new task to undo the last save of the content state.
 **/
static bool task_push_undo_save_state(const char *path, void *data, size_t len)
{
   retro_task_t *task = state_task_new(path);

   if (task)
   {
      save_task_state_t *state = (save_task_state_t*)task->state;
      settings_t *settings  = config_get_ptr();

      state->data           = data;
      state->size           = len;
      state->flags         |= SAVE_TASK_FLAG_UNDO_SAVE;
      state->state_slot     = settings->ints.state_slot;
      if (video_driver_cached_frame_is_hw_render())
         state->flags      |= SAVE_TASK_FLAG_HAS_VALID_FB;
      /* The data is the file the save replaced, byte for byte -
       * compressed or not, as it was: written back as it is */
      if (!settings->bools.notification_show_save_state)
         state->flags      |= SAVE_TASK_FLAG_MUTE;

      task->type            = TASK_TYPE_BLOCKING;
      task->handler         = task_save_handler;
      task->callback        = undo_save_state_cb;
      task->title           = strdup(msg_hash_to_str(MSG_UNDOING_SAVE_STATE));

      if (state->flags & SAVE_TASK_FLAG_MUTE)
         task->flags       |=  RETRO_TASK_FLG_MUTE;
      else
         task->flags       &= ~RETRO_TASK_FLG_MUTE;

      if (state_task_push(task))
      {
         save_state_tasks_pending++;
         return true;
      }

      /* The hold is full: this one never runs; @data goes back to
       * the caller */
      task_free_title(task);
      free(task);
   }

   return false;
}

/**
 * undo_save_state:
 * Reverts the last save operation
 *
 * Returns: true if successful, false otherwise.
 **/
bool content_undo_save_state(void)
{
   if (core_info_current_supports_savestate())
   {
      /* The backup moves into the task: a backup load finishing
       * before it runs replaces undo_save_buf without touching what
       * the task writes, and the backup is one use only */
      void *data = undo_save_buf.data;
      if (!data || !undo_save_buf.size)
         return false;
      undo_save_buf.data     = NULL;
      if (task_push_undo_save_state(undo_save_buf.path, data,
               undo_save_buf.size))
      {
         undo_save_buf.size     = 0;
         undo_save_buf.capacity = 0;
         return true;
      }
      /* Turned away: the backup is still the one to undo with */
      undo_save_buf.data = data;
      return false;
   }
   RARCH_LOG("[State] %s\n",
         msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
   return false;
}

/**
 * task_load_handler_finished:
 * @task : the task to finish
 * @state : the state associated with this task
 *
 * Close the loaded state file and finish the task.
 **/
static void task_load_handler_finished(retro_task_t *task,
      save_task_state_t *state)
{
   uint8_t flg;

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   if (state_file_opened(state))
      state_file_close(state);

   flg = task_get_flags(task);

   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   /* The callback borrows the task's state and takes the read buffer. */
   task_set_data(task, state);
}

static uint32_t content_read_le32(const unsigned char *p)
{
   return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[1] <<  8) |  (uint32_t)p[0];
}

/* Whether @s is of a file that a power loss has emptied, or left zeros
 * in the place of its contents, all or the end of them. A core may well
 * take those, and the game is gone. */
static bool state_is_ruined(const unsigned char *s, size_t len)
{
   size_t at = 8;
   if (len < 8 || memcmp(s, "RASTATE", 7) != 0)
   {
      /* only a core's data, which can be anything else */
      for (at = 0; at < len; at++)
         if (s[at])
            return false;
      return true;
   }
   while (at + 8 <= len && memcmp(s + at, RASTATE_END_BLOCK, 4) != 0)
   {
      size_t size = content_read_le32(s + at + 4);
      if (!s[at] && !s[at + 1] && !s[at + 2] && !s[at + 3])
         return true;
      at += 8;
      /* the walk that loads it refuses this */
      if (size > len - at)
         break;
      at += MIN(CONTENT_ALIGN_SIZE(size), len - at);
   }
   return false;
}

/**
 * task_load_handler:
 * @task : the task being worked on
 *
 * Load a chunk of data from the save state file.
 **/
static void task_load_handler(retro_task_t *task)
{
   uint8_t flg;
   ssize_t remaining, bytes_read;
   save_task_state_t *state = (save_task_state_t*)task->state;

   if (!state_file_opened(state))
   {
      int64_t size;
      size_t capacity;
      const char *path = state->path;
      /* The last one saved may still be on its way to the share */
      if (     state->kept
            && !(state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
            && path_is_valid(state->kept)
            && !state_newer_than_kept(path, state->kept))
      {
         char of[PATH_MAX_LENGTH];
         bool aside = false;
         if (     state_note_read(state->kept, of, sizeof(of), &aside)
               && string_is_equal(of, path))
         {
            RARCH_LOG("[State] \"%s\" is loaded from \"%s\".\n",
                  path, state->kept);
            path         = state->kept;
            state->aside = aside;
         }
      }
#ifdef HAVE_COMPRESSION
      if (!(state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF))
      {
         if (!(state->rzip = rzipstream_open(path, RETRO_VFS_FILE_ACCESS_READ)))
            goto not_found;
         size = rzipstream_get_size(state->rzip);
      }
      else
#endif
      {
         if (!(state->file = filestream_open(path,
                     RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
            goto not_found;
         size = filestream_get_size(state->file);
      }
      if (size < 0 || (uint64_t)size > ((size_t)-1 >> 1))
         goto end;

      state->size = (ssize_t)size;
      capacity = (size_t)size + 1;
      if (state->spare && state->spare_capacity >= capacity)
      {
         state->data           = state->spare;
         state->capacity       = state->spare_capacity;
         state->spare          = NULL;
         state->spare_capacity = 0;
      }
      else
      {
         /* A smaller backup still has to go back to the frame thread.
          * Ordinary scratch has no live bytes to preserve. */
         if (state->spare && !(state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF))
         {
            free(state->spare);
            state->spare = NULL;
         }
         if (!(state->data = malloc(capacity)))
            goto end;
         state->capacity = capacity;
      }
   }

#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
#endif

   /* Same budgeted-quanta scheme as the save handler; see the comment
    * on SAVE_STATE_TICK_BUDGET_US. */
   {
      ssize_t quantum = SAVE_STATE_CHUNK;
      retro_time_t deadline = cpu_features_get_time_usec()
         + SAVE_STATE_TICK_BUDGET_US;
#ifdef HAVE_COMPRESSION
      if (state->rzip && rzipstream_is_compressed(state->rzip))
         quantum = SAVE_STATE_RZIP_READ_CHUNK;
#endif
      do
      {
         uint8_t *dst = (uint8_t*)state->data + state->bytes_read;
         remaining = MIN(state->size - state->bytes_read, quantum);
#ifdef HAVE_COMPRESSION
         if (state->rzip)
            bytes_read = rzipstream_read(state->rzip, dst, remaining);
         else
#endif
            bytes_read = filestream_read(state->file, dst, remaining);
         if (bytes_read != remaining)
            break;
         state->bytes_read += bytes_read;
      } while (   state->bytes_read < state->size
               && cpu_features_get_time_usec() < deadline);
   }

   if (state->size > 0)
      task_set_progress(task, (state->bytes_read / (float)state->size) * 100);

   flg = task_get_flags(task);

   if (((flg & RETRO_TASK_FLG_CANCELLED) > 0) || bytes_read != remaining)
   {
      if (state->flags & SAVE_TASK_FLAG_AUTOLOAD)
      {
         char msg[128];
         snprintf(msg, sizeof(msg),
               msg_hash_to_str(MSG_AUTOLOADING_SAVESTATE_FAILED),
               path_basename(state->path));
         task_set_error(task, strdup(msg));
      }
      else
         task_set_error(task, strdup(msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE)));

      free(state->data);
      state->data = NULL;
      task_load_handler_finished(task, state);
      return;
   }

   if (     state->bytes_read == state->size
         && !(state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
         && state_is_ruined((const unsigned char*)state->data,
               (size_t)state->size))
   {
      char msg[NAME_MAX_LENGTH + 128];
      snprintf(msg, sizeof(msg), "%s \"%s\"",
            msg_hash_to_str(MSG_STATE_DAMAGED), path_basename(state->path));
      RARCH_ERR("[State] %s\n", msg);
      task_set_error(task, strdup(msg));
      free(state->data);
      state->data = NULL;
      task_load_handler_finished(task, state);
      return;
   }

   if (state->bytes_read == state->size)
   {
      task_free_title(task);

      if (!((flg & RETRO_TASK_FLG_MUTE) > 0))
      {
         char msg[128];

         if (state->flags & SAVE_TASK_FLAG_AUTOLOAD)
            snprintf(msg, sizeof(msg),
                  msg_hash_to_str(MSG_AUTOLOADING_SAVESTATE_SUCCEEDED),
                  path_basename(state->path));
         else
         {
            if (state->state_slot < 0)
               strlcpy(msg,
                     msg_hash_to_str(MSG_LOADED_STATE_FROM_SLOT_AUTO),
                     sizeof(msg));
            else
               snprintf(msg, sizeof(msg),
                     msg_hash_to_str(MSG_LOADED_STATE_FROM_SLOT),
                     state->state_slot);
         }

         task_set_title(task, strdup(msg));
      }

      task_load_handler_finished(task, state);
   }

   return;

not_found:
   {
      char msg[128];
      snprintf(msg, sizeof(msg), "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE),
            path_basename(state->path));
      task_set_error(task, strdup(msg));
   }

end:
   task_load_handler_finished(task, state);
}

/* Console 0's block and one block for each console 1..consoles-1, at
 * its console's size, before any console's state is touched. With bus,
 * at most one LINK block, handed back; with bus NULL, LINK blocks are
 * skipped. */
static bool content_rastate_consoles_check(const unsigned char *input,
      const unsigned char *stop, unsigned consoles,
      const unsigned char **bus, size_t *bus_len)
{
   unsigned seen   = 0;
   unsigned blocks = 0;
   bool mem        = false;

   while (input + 8 <= stop)
   {
      size_t block_size           = content_read_le32(input + 4);
      const unsigned char *marker = input;
      size_t avail;
      size_t advance;

      input += 8;
      if (memcmp(marker, RASTATE_END_BLOCK, 4) == 0)
         break;
      avail = (size_t)(stop - input);
      if (block_size > avail)
         return false;
      if (memcmp(marker, RASTATE_CONSOLE_BLOCK, 4) == 0)
      {
         uint32_t k;
         size_t _len;
         if (block_size < 8)
            return false;
         k = content_read_le32(input);
         if (     !k
               || k >= consoles
               || (seen & (1u << k))
               || !(_len = core_session_serialize_size(k))
               || block_size - 8 != _len)
            return false;
         seen |= 1u << k;
         blocks++;
      }
      else if (memcmp(marker, RASTATE_MEM_BLOCK, 4) == 0)
         mem = true;
      else if (bus && memcmp(marker, RASTATE_LINK_BLOCK, 4) == 0)
      {
         if (*bus)
            return false;
         *bus     = input;
         *bus_len = block_size;
      }
      if ((advance = CONTENT_ALIGN_SIZE(block_size)) > avail)
         advance = avail;
      input += advance;
   }
   return mem && blocks == consoles - 1;
}

static bool content_load_rastate1(unsigned char* input, size_t len)
{
   unsigned char *stop = input + len;
   unsigned consoles   = core_session_pending();
   bool seen_core      = false;
   const unsigned char *bus = NULL;
   size_t bus_len           = 0;
   bool has_bus             = false;
#ifdef HAVE_CHEEVOS
   bool seen_cheevos   = false;
#endif
#ifdef HAVE_BSV_MOVIE
   bool seen_replay = false;
#endif

   /* The identifier itself must be present before anything is read
    * past it. */
   if (len < 8)
      return false;

   input += 8;

#ifdef CORE_SESSION_BUS
   has_bus = content_rastate_has_bus(consoles);
#endif
   if (consoles && !content_rastate_consoles_check(input, stop, consoles,
            has_bus ? &bus : NULL, &bus_len))
   {
      RARCH_ERR("[State] The state does not hold this session's consoles.\n");
      return false;
   }
#ifdef CORE_SESSION_BUS
   /* saved with no link: by a build without one, or a session without */
   if (has_bus && !bus)
   {
      RARCH_ERR("[State] The state holds no link bus.\n");
      return false;
   }
   /* after every check, before any core */
   if (bus && !core_session_bus_state_load(bus, bus_len))
   {
      RARCH_ERR("[State] The state's link bus was refused.\n");
      return false;
   }
#endif

   /* input + 8 <= stop, not input < stop.  The old bound let the loop
    * body run with as little as one byte remaining and then read the
    * block length out of input[4..7] - up to six bytes past the end of
    * the buffer.  ASan reports it for any state file truncated to
    * 9..15 bytes, which is not a theoretical shape: savestates get
    * shared, synced and copied off failing media, and a short read in
    * the load handler produces exactly this buffer. */
   while (input + 8 <= stop)
   {
      /* Assembled through uint32_t, not int.  input[7] is an unsigned
       * char, which promotes to int, and int << 24 is undefined for
       * any top byte >= 0x80 - that is every block length at or above
       * 2 GB, which is exactly the range a corrupt or hostile length
       * lands in.  UBSan reports it; a compiler is entitled to do
       * worse than report it, and the value it produces is the one
       * the bound check below is asked to trust. */
      size_t     block_size = (size_t)(  ((uint32_t)input[7] << 24)
                                       | ((uint32_t)input[6] << 16)
                                       | ((uint32_t)input[5] <<  8)
                                       |  (uint32_t)input[4]);
      unsigned char *marker = input;
      size_t          avail;
      size_t        advance;

      input += 8;

      /* Terminator carries no payload; check it before the extent
       * test so a well-formed END block is not rejected. */
      if (memcmp(marker, RASTATE_END_BLOCK, 4) == 0)
         break;

      /* Nothing below may consume more than the buffer holds.  This
       * is what stops a corrupt or hostile 32-bit length from being
       * handed to core_unserialize / rcheevos_set_serialized_data /
       * replay_set_serialized_data as the size of a buffer that is
       * not that large - the block contents are attacker-controlled
       * in any file that arrived from outside. */
      avail = (size_t)(stop - input);
      if (block_size > avail)
      {
         RARCH_ERR("[State] Block \"%.4s\" declares %u bytes with %u "
               "left in the state; refusing.\n",
               (const char*)marker, (unsigned)block_size,
               (unsigned)avail);
         return false;
      }

      /* Padding is written for every block but the last one may sit
       * flush against the end of the buffer, so clamp rather than
       * reject.  Computed after the bound check above: block_size is
       * a 32-bit quantity and CONTENT_ALIGN_SIZE would overflow a
       * 32-bit size_t near UINT32_MAX. */
      if ((advance = CONTENT_ALIGN_SIZE(block_size)) > avail)
         advance = avail;

      if (memcmp(marker, RASTATE_MEM_BLOCK, 4) == 0)
      {
         retro_ctx_serialize_info_t serial_info;
         serial_info.data_const = (void*)input;
         serial_info.size       = block_size;
#ifdef HAVE_BSV_MOVIE
         {
            input_driver_state_t *input_st = input_state_get_ptr();
#ifdef HAVE_REWIND
            bool frame_is_reversed         = state_manager_frame_is_reversed();
#else
            bool frame_is_reversed         = false;
#endif
            if (BSV_MOVIE_IS_RECORDING() && !seen_replay && !frame_is_reversed)
            {
               /* TODO OSD message */
               RARCH_ERR("[Replay] Can't load state without replay data during recording.\n");
               return false;
            }
            if (BSV_MOVIE_IS_PLAYBACK_ON() && !seen_replay && !frame_is_reversed)
            {
               /* TODO OSD message */
               RARCH_WARN("[Replay] Loading state without replay data during replay will cancel replay.\n");
               movie_stop(input_st);
            }
         }
#endif
         if (!core_unserialize(&serial_info))
            return false;

         seen_core = true;
      }
      else if (consoles && memcmp(marker, RASTATE_CONSOLE_BLOCK, 4) == 0)
      {
         if (!core_session_unserialize(content_read_le32(input),
                  input + 8, block_size - 8))
            return false;
      }
#ifdef HAVE_CHEEVOS
      else if (memcmp(marker, RASTATE_CHEEVOS_BLOCK, 4) == 0)
      {
         if (rcheevos_set_serialized_data(input, block_size))
            seen_cheevos = true;
      }
#endif
#ifdef HAVE_BSV_MOVIE
      else if (memcmp(marker, RASTATE_REPLAY_BLOCK, 4) == 0)
      {
#ifdef HAVE_REWIND
         bool frame_is_reversed         = state_manager_frame_is_reversed();
#else
         bool frame_is_reversed         = false;
#endif
         if (frame_is_reversed || replay_set_serialized_data(input_state_get_ptr(), (void*)input,
               block_size))
            seen_replay = true;
         else
            return false;
      }
#endif

      input += advance;
   }

   if (!seen_core)
   {
      RARCH_LOG("[State] No core.\n");
      return false;
   }

#ifdef HAVE_CHEEVOS
   if (!seen_cheevos)
      rcheevos_set_serialized_data(NULL, 0);
#endif
#ifdef HAVE_BSV_MOVIE
   {
#ifdef HAVE_REWIND
      bool frame_is_reversed = state_manager_frame_is_reversed();
#else
      bool frame_is_reversed = false;
#endif
      if (!seen_replay && !frame_is_reversed)
         replay_set_serialized_data(input_state_get_ptr(), NULL, 0);
   }
#endif

   return true;
}

bool content_deserialize_state(const void *s, size_t len)
{
   /* Both branches below read the first 8 bytes: the memcmp reads 7
    * and the version switch reads input[7].  Neither was guarded, so
    * a state file shorter than the identifier overread here before
    * the block walker was ever reached. */
   if (!s || len < 8)
      return false;

   if (memcmp(s, "RASTATE", 7) != 0)
   {
      /* old format is just core data, load it directly */
      retro_ctx_serialize_info_t serial_info;
      if (core_session_pending())
         return false;
      serial_info.data_const = s;
      serial_info.size       = len;
      if (!core_unserialize(&serial_info))
         return false;
#ifdef HAVE_CHEEVOS
      rcheevos_set_serialized_data(NULL, 0);
#endif
#ifdef HAVE_BSV_MOVIE
      {
#ifdef HAVE_REWIND
         bool frame_is_reversed = state_manager_frame_is_reversed();
#else
         bool frame_is_reversed = false;
#endif
         if (!frame_is_reversed)
            replay_set_serialized_data(input_state_get_ptr(), NULL, 0);
      }
#endif
   }
   else
   {
      unsigned char* input = (unsigned char*)s;
      switch (input[7]) /* version */
      {
         case 1:
            if (content_load_rastate1(input, len))
               break;
            /* fall-through intentional */
         default:
            return false;
      }
   }
   return true;
}

bool content_deserialize_state_rewind(const void *state, size_t len)
{
   unsigned char *input = (unsigned char*)state;
   bool ret;
   if (     !input || len < 8
         || memcmp(input, "RASTATE", 7)
         || (input[7] & 0x0f) != RASTATE_VERSION)
      return false;
   core_savestate_context_force(input[7] >> 4);
   ret = content_load_rastate1(input, len);
   core_savestate_context_force(-1);
   return ret;
}

/* The player loaded or wrote the auto state: a later one may take its
 * place. */
static void auto_state_seen(const char *path)
{
   if (string_ends_with(path, ".auto"))
      runloop_state_get_ptr()->auto_state_unread = false;
}

/**
 * content_load_state_cb:
 * @path      : path that state will be loaded from.
 * Load a state from disk to memory.
 *
 **/
static void content_load_state_apply(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   bool ret;
   load_task_data_t *load_data = (load_task_data_t*)task_data;
   ssize_t _len;
   void *buf;
   struct sram_backup backup;

   /* The state is applied below; the load is no longer pending
    * whichever way this callback exits. */
   if (load_state_tasks_pending)
      load_state_tasks_pending--;
   state_task_forget(load_data);
   state_task_return_spare(load_data);

   _len = load_data->size;
   buf  = load_data->data;

#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      goto error;
#endif

   RARCH_LOG("[State] %s \"%s\", %u %s.\n",
         msg_hash_to_str(MSG_LOADING_STATE),
         load_data->path,
         (unsigned)_len,
         msg_hash_to_str(MSG_BYTES));

   if (_len < 0 || !buf)
      goto error;

   /* This means we're backing up the file in memory,
    * so content_undo_save_state()
    * can restore it */
   if (load_data->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
   {
      /* If we were previously backing up a file, let go of it first */
      if (undo_save_buf.data)
         free(undo_save_buf.data);

      undo_save_buf.data     = buf;
      undo_save_buf.size     = _len;
      undo_save_buf.capacity = load_data->capacity;
      strlcpy(undo_save_buf.path, load_data->path, sizeof(undo_save_buf.path));

      if (load_data->done_cb)
         load_data->done_cb(task, load_data->path, user_data, NULL);
      return;
   }

   content_backup_sram(&backup);

   /* A state load is a discontinuity in the game's own audio, and the work
    * below blocks this thread long enough for the device to run dry. End the
    * stream on the pause tail first and bring it back on the resume ramp, so
    * both land in silence. See audio_driver_jump_fade_begin(). */
   {
      bool ramped = audio_driver_jump_fade_begin();

      /* Backup the current state so we can undo this load */
      content_save_state("RAM", false);

      ret = content_deserialize_state(buf, _len);

      audio_driver_jump_fade_end(ramped);
   }

   content_restore_sram(&backup);

   if (!ret)
      goto error;

   if (!load_data->aside)
      auto_state_seen(load_data->path);
   if (load_data->done_cb)
      load_data->done_cb(task, load_data->path, user_data, NULL);
   /* The caller can change the held queue in done_cb. Only hand off
    * after it returns, before the next task is published to a worker. */
   if (state_tasks_held_count && state_tasks_held[0]->handler == task_load_handler)
   {
      save_task_state_t *next = (save_task_state_t*)state_tasks_held[0]->state;
      if (!(next->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF) && !next->spare)
      {
         next->spare          = buf;
         next->spare_capacity = load_data->capacity;
         load_data->data      = NULL;
         return;
      }
   }
   free(buf);

   return;

error:
   /* A state on a share may be sound: the read may have broken off */
   if (error && (load_data->flags & SAVE_TASK_FLAG_AUTOLOAD))
      runloop_state_get_ptr()->auto_state_unread =
            path_is_share(load_data->path);
   RARCH_ERR("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE),
         load_data->path);
   if (load_data->done_cb)
   {
      char msg[PATH_MAX_LENGTH + 64];
      snprintf(msg, sizeof(msg), "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE), load_data->path);
      load_data->done_cb(task, load_data->path, user_data,
            error ? error : msg);
   }
   /* A file that was read has its task say it was loaded; the state in
    * it was not taken */
   if (!error && !(load_data->flags & SAVE_TASK_FLAG_MUTE))
   {
      const char *_msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE);
      runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
   }
   if (buf)
      free(buf);
}

static void content_load_state_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   content_load_state_apply(task, task_data, user_data, error);
   state_tasks_release();
}

/**
 * save_state_cb:
 *
 * Called after the save state is done. Takes a screenshot if needed.
 **/
static void save_state_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   save_task_state_t *state   = (save_task_state_t*)task_data;
   state_task_forget(state);

   /* Out of the core whichever way this callback exits. */
   if (save_state_tasks_pending)
      save_state_tasks_pending--;
   if (!error)
      auto_state_seen(state->path);
   if (state->done_cb)
      state->done_cb(task, state->path, user_data, error);
#ifdef HAVE_SCREENSHOTS
   /* The state a failed save left in place keeps its own thumbnail */
   if (!error && (state->flags & SAVE_TASK_FLAG_THUMBNAIL_ENABLE))
      take_screenshot(config_get_ptr()->paths.directory_screenshot,
            state->path, true,
            state->flags & SAVE_TASK_FLAG_HAS_VALID_FB, false, true);
#endif

   state_tasks_release();
}

#if defined(HAVE_BSV_MOVIE) || defined(HAVE_CHEEVOS)
/* The frontend's rastate blocks, captured where they belong: the main
 * thread, when the background save is pushed. The worker then
 * serializes only the core - which is what the core's
 * SET_SAVE_STATE_IN_BACKGROUND request vouches for. */
static void content_capture_frontend_blocks(save_task_state_t *state)
{
#ifdef HAVE_BSV_MOVIE
   {
      input_driver_state_t *input_st = input_state_get_ptr();
#ifdef HAVE_REWIND
      bool frame_is_reversed = state_manager_frame_is_reversed();
#else
      bool frame_is_reversed = false;
#endif
      if (   (input_st->bsv_movie_state.flags
               & (BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_PLAYBACK))
          && !frame_is_reversed)
      {
         size_t _len = replay_get_serialize_size(input_st);
         if (_len && _len <= ((size_t)-1 >> 1) - 31 && _len <= UINT32_MAX)
         {
            size_t span = CONTENT_ALIGN_SIZE(_len) + 24;
            uint8_t *p = (uint8_t*)malloc(span);
            if (p && replay_get_serialized_data(input_st, p + 16))
            {
               memcpy(p, "RASTATE", 7);
               p[7] = RASTATE_VERSION;
               content_write_block_header(p + 8, RASTATE_REPLAY_BLOCK, _len);
               CONTENT_ZERO_PADDING(p + 16, _len);
               state->fe_replay = p;
               state->fe_replay_size = span;
            }
            else
               free(p);
         }
      }
   }
#endif
#ifdef HAVE_CHEEVOS
   {
      size_t _len = rcheevos_get_serialize_size();
      if (_len && _len <= ((size_t)-1 >> 1) - 23 && _len <= UINT32_MAX)
      {
         size_t span = CONTENT_ALIGN_SIZE(_len) + 16;
         uint8_t *p = (uint8_t*)malloc(span);
         if (p && rcheevos_get_serialized_data(p + 8))
         {
            content_write_block_header(p, RASTATE_CHEEVOS_BLOCK, _len);
            CONTENT_ZERO_PADDING(p + 8, _len);
            content_write_block_header(p + span - 8, RASTATE_END_BLOCK, 0);
            state->fe_cheevos = p;
            state->fe_cheevos_size = span;
         }
         else
            free(p);
      }
   }
#endif
}
#endif

/**
 * task_push_save_state:
 * @path : file path of the save state
 * @data : the save state data to write
 * @size : the total size of the save state
 *
 * Create a new task to save the content state.
 **/
static bool task_push_save_state(const char *path, void *data, size_t len,
      bool autosave, bool first, int slot,
      retro_task_callback_t cb, void *user_data)
{
   settings_t     *settings        = config_get_ptr();
   retro_task_t *task = state_task_new(path);
   save_task_state_t *state;

   if (!task)
   {
      free(data);
      return false;
   }
   state = (save_task_state_t*)task->state;

   state->data                   = data;
   state->size                   = len;
#if defined(HAVE_BSV_MOVIE) || defined(HAVE_CHEEVOS)
   /* A background save arrives without data: the worker serializes
    * the core, and the frontend's blocks are captured here, on the
    * main thread. */
   if (!data)
      content_capture_frontend_blocks(state);
#endif
   /* Don't show OSD messages if we are auto-saving */
   if (autosave)
      state->flags              |= (  SAVE_TASK_FLAG_AUTOSAVE
                                    | SAVE_TASK_FLAG_MUTE);
   if (settings->bools.savestate_thumbnail_enable)
   {
      /* Delay OSD messages and widgets for a few frames
       * to prevent GPU screenshots from having notifications */
      runloop_state_t *runloop_st = runloop_state_get_ptr();
      runloop_st->msg_queue_delay = 12;
      state->flags               |= SAVE_TASK_FLAG_THUMBNAIL_ENABLE;
   }
   state->state_slot             = slot;
   state->aside                  = runloop_state_get_ptr()->state_slot_unsure
         && slot >= 0;
   runloop_state_get_ptr()->state_slot_unsure = false;
   if (video_driver_cached_frame_is_hw_render())
      state->flags              |= SAVE_TASK_FLAG_HAS_VALID_FB;
#if defined(HAVE_COMPRESSION)
   if (settings->bools.savestate_file_compression)
      state->flags              |= SAVE_TASK_FLAG_COMPRESS_FILES;
#endif
   if (!settings->bools.notification_show_save_state)
      state->flags              |= SAVE_TASK_FLAG_MUTE;

   task->type                    = TASK_TYPE_BLOCKING;
   task->handler                 = task_save_handler;
   task->callback                = save_state_cb;
   task->user_data               = user_data;
   state->done_cb                = cb;
   task->title                   = strdup(msg_hash_to_str(MSG_SAVING_STATE));

   if (state->flags & SAVE_TASK_FLAG_MUTE)
      task->flags               |=  RETRO_TASK_FLG_MUTE;
   else
      task->flags               &= ~RETRO_TASK_FLG_MUTE;

   if (first ? state_task_push_first(task) : state_task_push(task))
   {
      save_state_tasks_pending++;
      return true;
   }

   free(data);
   free(state->fe_replay);
   free(state->fe_cheevos);
   task_free_title(task);
   free(task);
   return false;
}

/**
 * content_load_and_save_state_cb:
 * @path      : path that state will be loaded from.
 * Load then save a state.
 *
 **/
static void content_load_and_save_state_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   load_task_data_t *load_data = (load_task_data_t*)task_data;
   char                  *path;
   void                  *data;
   size_t                 size;
   int                    slot;
   bool               autosave;
   retro_task_callback_t done_cb;

   path     = load_data->path;
   data     = load_data->undo_data;
   size     = load_data->undo_size;
   slot     = load_data->state_slot;
   autosave = (load_data->flags & SAVE_TASK_FLAG_AUTOSAVE) ? true : false;
   /* the caller asked about the save, not this backup load */
   done_cb  = load_data->done_cb;
   load_data->done_cb = NULL;

   content_load_state_apply(task, task_data, user_data, error);

   /* The save this backup load was for goes ahead of anything held: a
    * Load State held behind it loads what it writes. */
   if (     !task_push_save_state(path, data, size, autosave, true, slot,
               done_cb, user_data)
         && done_cb)
   {
      char msg[PATH_MAX_LENGTH + 64];
      snprintf(msg, sizeof(msg), "%s \"%s\".",
            msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO), path);
      done_cb(NULL, path, user_data, msg);
   }

   state_tasks_release();
}

/**
 * task_push_load_and_save_state:
 * @path : file path of the save state
 * @data : the save state data to write
 * @size : the total size of the save state
 * @load_to_backup_buffer : If true, the state will be loaded into undo_save_buf.
 *
 * Create a new task to load current state first into a backup buffer (for undo)
 * and then save the content state.
 **/
static bool task_push_load_and_save_state(const char *path, void *data,
      size_t len, bool load_to_backup_buffer, bool autosave,
      retro_task_callback_t cb, void *user_data)
{
   retro_task_t      *task        = NULL;
   settings_t        *settings    = config_get_ptr();
   save_task_state_t *state;

   if (!(task = state_task_new(path)))
      goto error;
   state = (save_task_state_t*)task->state;

   if (load_to_backup_buffer)
      state->flags             |= SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF;
   state->undo_size             = len;
   state->undo_data             = data;
   /* Don't show OSD messages if we are auto-saving */
   if (autosave)
      state->flags             |= ( SAVE_TASK_FLAG_AUTOSAVE
                                  | SAVE_TASK_FLAG_MUTE);
   if (load_to_backup_buffer)
      state->flags             |= SAVE_TASK_FLAG_MUTE;
   state->state_slot            = settings->ints.state_slot;
   if (video_driver_cached_frame_is_hw_render())
      state->flags             |= SAVE_TASK_FLAG_HAS_VALID_FB;
#if defined(HAVE_COMPRESSION)
   if (settings->bools.savestate_file_compression)
      state->flags             |= SAVE_TASK_FLAG_COMPRESS_FILES;
#endif
   if (!settings->bools.notification_show_save_state)
      state->flags             |= SAVE_TASK_FLAG_MUTE;

   task->type                   = TASK_TYPE_BLOCKING;
   task->handler                = task_load_handler;
   task->callback               = content_load_and_save_state_cb;
   task->user_data              = user_data;
   state->done_cb               = cb;
   task->title                  = strdup(msg_hash_to_str(MSG_LOADING_STATE));

   if (state->flags & SAVE_TASK_FLAG_MUTE)
      task->flags              |=  RETRO_TASK_FLG_MUTE;
   else
      task->flags              &= ~RETRO_TASK_FLG_MUTE;

   /* The backup this one replaces lends its allocation: the read
    * lands there instead of in a fresh state-sized buffer, and the
    * two are never held at once */
   if (load_to_backup_buffer && undo_save_buf.data)
   {
      state->spare_size      = undo_save_buf.size;
      state->spare           = undo_save_buf.data;
      state->spare_capacity  = undo_save_buf.capacity;
      undo_save_buf.data     = NULL;
      undo_save_buf.size     = 0;
      undo_save_buf.capacity = 0;
   }

   if (state_task_push(task))
   {
      load_state_tasks_pending++;
      return true;
   }

   /* Turned away: the backup is still the one to undo with */
   state_task_return_spare(state);

error:
   /* No callback will run for a request that was not accepted. */
   if (data)
      free(data);
   if (task)
   {
      if (task->title)
         task_free_title(task);
      free(task);
   }
   return false;
}

/**
 * content_auto_save_state:
 * @path      : path of saved state that shall be written to.
 * Save a state from memory to disk. This is used for automatic saving right
 * before a core unload/deinit or content closing. The save is a blocking
 * operation (does not use the task queue).
 *
 * Returns: true if successful, false otherwise.
 **/
static bool content_auto_save_state_to(const char *path, bool sync)
{
   size_t _len;
   bool written;
   bool aside           = false;
   bool compress        = false;
#if defined(HAVE_COMPRESSION) || defined(HAVE_SCREENSHOTS)
   settings_t *settings = config_get_ptr();
#endif
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   void *serial_data    = NULL;
   char tmp_path[PATH_MAX_LENGTH];

   if (core_session_pending())
      return false;

   if (!core_info_current_supports_savestate())
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

#ifdef HAVE_COMPRESSION
   compress = settings->bools.savestate_file_compression;
#endif

   if (runloop_st->auto_state_unread)
   {
      if (path_presence(path) != 0)
      {
         RARCH_WARN("[State] \"%s\" was not read, and is left as it is.\n",
               path);
         aside = true;
         if (!path_is_share(path))
            return false;
      }
      else
         runloop_st->auto_state_unread = false;
   }

   /* sized as it is written: the core is asked for its size once */
   serial_data = content_get_serialized_data(&_len);
   if (!serial_data)
      return false;

   /* Write to "<path>.tmp" and move it into place, so a crash or power
    * loss mid-save leaves the previous state intact. */
   if (aside || !filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
      written = false;
#ifdef HAVE_COMPRESSION
   else if (compress)
   {
      rzipstream_t *file = rzipstream_open(tmp_path, RETRO_VFS_FILE_ACCESS_WRITE);
      if ((written = file != NULL))
      {
         written = rzipstream_write(file, serial_data, _len) == (int64_t)_len;
         if (rzipstream_close(file) != 0)
            written = false;
         if (!written)
            filestream_delete(tmp_path);
      }
   }
#endif
   else
      written = filestream_write_file_staged(tmp_path, serial_data, _len);

   if (written)
      written = content_finish_tmp(path, !sync || path_sync(tmp_path));
   if (state_kept_path(tmp_path, sizeof(tmp_path), path))
   {
      if (written)
         state_kept_delete(tmp_path);
      else if (state_path_is_away(path))
         state_keep(tmp_path, path, serial_data, _len, compress, aside);
   }
   free(serial_data);

   if (!written)
      return false;

#ifdef HAVE_SCREENSHOTS
   if (settings->bools.savestate_thumbnail_enable)
   {
      const char *dir_screenshot = settings->paths.directory_screenshot;
      bool validfb = video_driver_cached_frame_is_hw_render();

      take_screenshot(dir_screenshot, path, true, validfb, false, false);
   }
#endif
   return true;
}

bool content_auto_save_state(const char *path)
{
   return content_auto_save_state_to(path, true);
}

/**
 * content_save_state:
 * @path      : path of saved state that shall be written to.
 * @save_to_disk: If false, saves the state onto undo_load_buf.
 * @autosave: If the save is triggered automatically (ie. at core unload).
 * Save a state from memory to disk.
 *
 * Returns: true if successful, false otherwise.
 **/
bool content_save_state(const char *path, bool save_to_disk)
{
   return content_save_state_notify(path, save_to_disk, NULL, NULL);
}

bool content_save_state_notify(const char *path, bool save_to_disk,
      retro_task_callback_t cb, void *user_data)
{
   size_t _len;
   void *data  = NULL;

   if (!save_to_disk && save_state_disable_undo)
      return false;

   if (!core_info_current_supports_savestate())
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

   /* The undo snapshot is retaken on every state load, so this is the
    * hottest serialize the frontend does, and it is the one where the
    * destination can be kept between calls: nothing outside this
    * function owns undo_load_buf's allocation.  Split out ahead of
    * the disk path, which cannot reuse anything - it hands its buffer
    * to a task that takes ownership of it. */
   if (!save_to_disk)
   {
      if (!(_len = content_serialize_reusing(&undo_load_spare.data,
                  &undo_load_spare.capacity)))
      {
         RARCH_ERR("[State] %s \"%s\".\n",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
               path);
         return false;
      }

      RARCH_LOG("[State] %s \"%s\", %u %s.\n",
            msg_hash_to_str(MSG_SAVING_STATE),
            path,
            (unsigned)_len,
            msg_hash_to_str(MSG_BYTES));

      /* Swap rather than free-and-assign.  The outgoing snapshot's
       * allocation becomes the next spare - still mapped, still
       * faulted in - and the freshly filled spare becomes the
       * snapshot.  Nothing is freed and nothing is copied.
       *
       * Swapping is also what keeps the old failure semantics exact:
       * the serialize above wrote into the spare, not into the live
       * snapshot, so a serialize that failed left the previous
       * snapshot intact and undoable, which is what the
       * fresh-allocation form did. */
      {
         void  *outgoing     = undo_load_buf.data;
         size_t outgoing_cap = undo_load_buf.capacity;

         undo_load_buf.data     = undo_load_spare.data;
         undo_load_buf.capacity = undo_load_spare.capacity;
         undo_load_spare.data     = outgoing;
         undo_load_spare.capacity = outgoing_cap;
      }

      undo_load_buf.size = _len;
      strlcpy(undo_load_buf.path, path, sizeof(undo_load_buf.path));
      return true;
   }

   /* Managed serialization uses the core thread's context and lifetime.
    * Capture ordinary slot states there too; only file I/O is deferred. */
   if (!save_state_in_background
         || core_session_pending()
#ifdef HAVE_RUNAHEAD
         || serialization_lifetime_active()
#endif
      )
   {
      if (!(data = content_get_serialized_data(&_len)))
      {
         RARCH_ERR("[State] %s \"%s\".\n",
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
               path);
         return false;
      }

      RARCH_LOG("[State] %s \"%s\", %u %s.\n",
            msg_hash_to_str(MSG_SAVING_STATE),
            path,
            (unsigned)_len,
            msg_hash_to_str(MSG_BYTES));
   }
   /* The worker sizes the state it writes; a core with none is turned
    * away here. The paths above size theirs as they write it, and the
    * core is asked for its size once on each. */
   else if (!(_len = core_serialize_size()))
      return false;

   if (!save_state_disable_undo && path_is_valid(path))
   {
      /* Before overwriting the savestate file, load it into a buffer
      to allow undo_save_state() to work */
      /* TODO/FIXME - Use msg_hash_to_str here */
      RARCH_LOG("[State] %s...\n",
            msg_hash_to_str(MSG_FILE_ALREADY_EXISTS_SAVING_TO_BACKUP_BUFFER));
      return task_push_load_and_save_state(path, data, _len, true, false,
            cb, user_data);
   }
   return task_push_save_state(path, data, _len, false, false,
         config_get_ptr()->ints.state_slot, cb, user_data);
}

/**
 * content_ram_state_pending:
 * Check a RAM state write to disk.
 *
 * @return true if need to write, false otherwise.
 **/
bool content_ram_state_pending(void)
{
   return ram_buf.to_write_file;
}

/* True from the moment a save state task is pushed until its
 * main-thread callback has run: the task is inside the core until
 * then.  A flag, not a finder, for the reason given at
 * content_load_state_in_progress() below - the close asks from
 * inside a task handler, where a finder cannot see the save. */
bool content_save_state_in_progress(void* data)
{
   (void)data;
   return save_state_tasks_pending != 0;
}

/* Blocks until the state task is through.  For the exit, startup and
 * init-failure paths only; CI keeps it out of menu/ and tasks/. */
void content_wait_for_save_state_task(void)
{
   task_queue_wait(content_save_state_in_progress, NULL);
}


/* Returns true if a load state task is in progress.
 *
 * Declared with the other file statics above.
 *
 * True from the moment a load task is pushed until its main-thread
 * callback has applied the state.
 *
 * Deliberately NOT derived from task_queue_find().  The unthreaded
 * gather lifts EVERY running task off the queue into a local list
 * before invoking any handler, so for the whole of that pass the
 * queue looks empty to a finder - including to a finder called from
 * inside another task's handler, which is exactly how this is used.
 * A sibling load task is invisible there, so a finder answers "no
 * load in progress" while the load is sitting a few entries away in
 * the same pass, waiting its turn.  The threaded gather has a
 * narrower version of the same window between a worker finishing and
 * its callback running.
 *
 * The flag transitions strictly on the main thread (push, then
 * callback), so neither window exists. */
bool content_load_state_in_progress(void* data)
{
   return load_state_tasks_pending != 0;
}

/* As content_wait_for_save_state_task(), for a load. */
void content_wait_for_load_state_task(void)
{
   task_queue_wait(content_load_state_in_progress, NULL);
}

/**
 * content_load_state:
 * @path                  : path that state will be loaded from.
 * @load_to_backup_buffer : If true, state will be loaded into undo_save_buf.
 * Load a state from disk to memory.
 *
 * @return true if successful, false otherwise.
 **/
bool content_load_state(const char *path,
      bool load_to_backup_buffer, bool autoload)
{
   return content_load_state_notify(path, load_to_backup_buffer, autoload,
         NULL, NULL);
}

bool content_load_state_notify(const char *path,
      bool load_to_backup_buffer, bool autoload,
      retro_task_callback_t cb, void *user_data)
{
   retro_task_t       *task        = NULL;
   save_task_state_t *state        = NULL;
   settings_t *settings            = config_get_ptr();

   /* Loading is gated by the artifact, not by save-capability: a state
    * file the user produced outranks (possibly stale) core metadata, and
    * a core may be able to restore in situations where it cannot
    * currently serialize - e.g. from a game's own main menu, where
    * retro_serialize_size() is legitimately 0 but retro_unserialize()
    * performs a full restore. retro_unserialize() is the final arbiter
    * and fails gracefully. */
   if (   !core_info_current_supports_savestate()
       && !load_to_backup_buffer
       && !path_is_valid(path))
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      goto error;
   }

   if (!(task = state_task_new(path)))
      goto error;
   state = (save_task_state_t*)task->state;

   if (load_to_backup_buffer)
      state->flags             |= SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF;
   if (autoload)
      state->flags             |= SAVE_TASK_FLAG_AUTOLOAD;
   state->state_slot            = settings->ints.state_slot;
   if (video_driver_cached_frame_is_hw_render())
      state->flags             |= SAVE_TASK_FLAG_HAS_VALID_FB;
#if defined(HAVE_COMPRESSION)
   if (settings->bools.savestate_file_compression)
      state->flags             |= SAVE_TASK_FLAG_COMPRESS_FILES;
#endif
   if (!settings->bools.notification_show_save_state)
      state->flags             |= SAVE_TASK_FLAG_MUTE;

   task->type                   = TASK_TYPE_BLOCKING;
   task->handler                = task_load_handler;
   task->callback               = content_load_state_cb;
   task->user_data              = user_data;
   state->done_cb               = cb;
   task->title                  = strdup(msg_hash_to_str(MSG_LOADING_STATE));

   if (state->flags & SAVE_TASK_FLAG_MUTE)
      task->flags               |=  RETRO_TASK_FLG_MUTE;
   else
      task->flags               &= ~RETRO_TASK_FLG_MUTE;

   /* Held behind a state task in flight rather than dropped: Load State
    * pressed while a save was still writing did nothing. */
   if (state_task_push(task))
      load_state_tasks_pending++;
   else
   {
      /* The hold is full. No callback will run for this task, so the
       * load is not pending - counted, it would hold a content close
       * and a movie recording waiting on a load that never comes - and
       * nothing else frees what it holds. */
      task_free_title(task);
      free(task);
      return false;
   }

   return true;

error:
   if (task)
      free(task);

   return false;
}

/* Anything still held when the content goes: the waits ahead of a
 * close run them, so this is only what a reset met without one. The
 * caller of each is told it did not happen. */
static void state_tasks_discard_held(void)
{
   while (state_tasks_held_count)
   {
      retro_task_t      *task  = state_tasks_held[--state_tasks_held_count];
      save_task_state_t *state = (save_task_state_t*)task->state;
      bool is_load             =    task->callback == content_load_state_cb
                                 || task->callback == content_load_and_save_state_cb;
      state_tasks_held[state_tasks_held_count] = NULL;
      if (is_load)
      {
         if (load_state_tasks_pending)
            load_state_tasks_pending--;
      }
      else if (save_state_tasks_pending)
         save_state_tasks_pending--;
      if (state)
      {
         state_task_forget(state);
         if (state->done_cb)
            state->done_cb(NULL, state->path, task->user_data,
                  msg_hash_to_str(is_load
                     ? MSG_FAILED_TO_LOAD_STATE
                     : MSG_FAILED_TO_SAVE_STATE_TO));
         free(state->data);
         state_task_return_spare(state);
         free(state->undo_data);
         free(state->fe_replay);
         free(state->fe_cheevos);
      }
      task_free_title(task);
      free(task);
   }
}

void content_reset_savestate_backups(void)
{
   state_tasks_discard_held();
   state_tasks_gated = false;

   if (undo_save_buf.data)
   {
      free(undo_save_buf.data);
      undo_save_buf.data = NULL;
   }

   undo_save_buf.path[0]  = '\0';
   undo_save_buf.size     = 0;
   undo_save_buf.capacity = 0;

   if (undo_load_buf.data)
   {
      free(undo_load_buf.data);
      undo_load_buf.data = NULL;
   }

   undo_load_buf.path[0]  = '\0';
   undo_load_buf.size     = 0;
   undo_load_buf.capacity = 0;

   /* The spare is an allocation nobody else knows about, so this is
    * the only place it can be released.  Resetting the backups is
    * exactly the point at which holding a state-sized buffer for a
    * snapshot that no longer exists stops being worth it. */
   if (undo_load_spare.data)
   {
      free(undo_load_spare.data);
      undo_load_spare.data = NULL;
   }

   undo_load_spare.capacity = 0;

   if (ram_buf.state_buf.data)
   {
      free(ram_buf.state_buf.data);
      ram_buf.state_buf.data     = NULL;
      ram_buf.state_buf.capacity = 0;
   }

   ram_buf.state_buf.path[0]  = '\0';
   ram_buf.state_buf.size     = 0;
   ram_buf.state_buf.capacity = 0;
   ram_buf.to_write_file      = false;
}

bool content_undo_load_buf_is_empty(void)
{
   return undo_load_buf.data == NULL || undo_load_buf.size == 0;
}

bool content_undo_save_buf_is_empty(void)
{
   return undo_save_buf.data == NULL || undo_save_buf.size == 0;
}

bool content_undo_save_disabled(void)
{
   return save_state_disable_undo;
}

/**
 * content_load_state_from_ram:
 * Load a state from RAM.
 *
 * @return true if successful, false otherwise.
 **/
bool content_load_state_from_ram(void)
{
   bool ret                  = false;
   bool ramped               = false;
   struct sram_backup backup;

   if (!core_info_current_supports_savestate())
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

   if (!ram_buf.state_buf.data)
      return false;

   RARCH_LOG("[State] %s, %u %s.\n",
         msg_hash_to_str(MSG_LOADING_STATE),
         (unsigned)ram_buf.state_buf.size,
         msg_hash_to_str(MSG_BYTES));

   content_backup_sram(&backup);

   /* Same discontinuity as a load from disk, so the same bracket. See
    * audio_driver_jump_fade_begin(). */
   ramped = audio_driver_jump_fade_begin();

   /* Backup the current state so we can undo this load */
   content_save_state("RAM", false);

   ret = content_deserialize_state(ram_buf.state_buf.data, ram_buf.state_buf.size);

   audio_driver_jump_fade_end(ramped);

   content_restore_sram(&backup);

   if (!ret)
   {
      RARCH_ERR("[State] %s.\n",
         msg_hash_to_str(MSG_FAILED_TO_LOAD_SRAM));
      return false;
   }

   return true;
}

/**
 * content_save_state_from_ram:
 * Save a state to RAM.
 *
 * @return true if successful, false otherwise.
 **/
bool content_save_state_to_ram(void)
{
   size_t _len;
   void *data  = NULL;

   if (!core_info_current_supports_savestate())
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

   if (save_state_disable_undo)
   {
      /* Undo off means lack of memory: the state is written over the
       * one held, in its allocation where that is large enough, and a
       * state that could not be written leaves none. */
      if (!(_len = content_serialize_reusing(&ram_buf.state_buf.data,
                  &ram_buf.state_buf.capacity)))
      {
         free(ram_buf.state_buf.data);
         ram_buf.state_buf.data     = NULL;
         ram_buf.state_buf.capacity = 0;
      }
   }
   else if ((data = content_get_serialized_data(&_len)))
   {
      /* The state held stays until the new one is written */
      free(ram_buf.state_buf.data);
      ram_buf.state_buf.data     = data;
      ram_buf.state_buf.capacity = _len;
   }
   else
      _len = 0;

   if (!_len)
   {
      RARCH_ERR("[State] %s.\n",
            msg_hash_to_str(MSG_FAILED_TO_SAVE_SRAM));
      return false;
   }

   RARCH_LOG("[State] %s, %u %s.\n",
         msg_hash_to_str(MSG_SAVING_STATE),
         (unsigned)_len,
         msg_hash_to_str(MSG_BYTES));

   ram_buf.state_buf.size     = _len;
   ram_buf.to_write_file      = true;

   return true;
}

/**
 * content_ram_state_to_file:
 * @path             : path of RAM state that shall be written to.
 *
 * Save a RAM state from memory to disk.
 *
 * @return true if successful, false otherwise.
 **/
bool content_ram_state_to_file(const char *path)
{
   if (     path
         && ram_buf.state_buf.data
         && ram_buf.to_write_file)
   {
      /* Write via a temporary file, so a crash or power loss mid-save
       * leaves the previous file intact instead of a truncated one. */
      char tmp_path[PATH_MAX_LENGTH];
      bool written = false;
      if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), path))
         return false;
#if defined(HAVE_COMPRESSION)
      if (config_get_ptr()->bools.save_file_compression)
         written = rzipstream_write_file(tmp_path,
               ram_buf.state_buf.data, ram_buf.state_buf.size);
      else
#endif
         written = filestream_write_file_staged(tmp_path,
               ram_buf.state_buf.data, ram_buf.state_buf.size);

      if (content_finish_tmp(path, written && path_sync(tmp_path)))
      {
         ram_buf.to_write_file = false;
         return true;
      }
   }

   return false;
}

void set_save_state_in_background(bool state)
{
   save_state_in_background = state;
}

void set_save_state_disable_undo(bool disable)
{
   save_state_disable_undo = disable;
}

bool content_save_state_automatic(retro_time_t now_us)
{
   char savestate_path[PATH_MAX_LENGTH];
   settings_t *settings = config_get_ptr();
   unsigned savestate_automatic_interval =
      settings->uints.savestate_automatic_interval;

   /* Return early if automatic savestate is disabled,
      safety checks already happen in content_auto_save_state() */
   if (savestate_automatic_interval == 0)
      return false;

   /* Check how long since last autosavestate, against the clock the
    * frame already read - no time() call of its own per frame. */
   if ((now_us - last_savestate_automatic_time)
         < (retro_time_t)savestate_automatic_interval * 1000000)
      return false;
   
   /* Generate the savestate path */
   if (!runloop_get_savestate_path(savestate_path, 
                                          sizeof(savestate_path), -1))
   {
      RARCH_WARN("[State] %s\n",
            msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO));
      return false;
   }
   
   /* A save to the auto slot still being written has the temporary file
    * this one would write: the next frame asks again */
   if (content_state_file_in_use(savestate_path))
      return false;

   /* Trigger the savestate */
   RARCH_LOG("[State] %s (automatic) to \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_STATE),
         savestate_path);
   
   /* Update the last savestate time, rinse/repeat */
   last_savestate_automatic_time = now_us;
   
   /* Mid-game, on the main thread: not held up for the disk */
   return content_auto_save_state_to(savestate_path, false);
}
