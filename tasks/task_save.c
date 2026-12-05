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
#include <lists/dir_list.h>
#include <lists/string_list.h>
#include <streams/interface_stream.h>
#include <streams/file_stream.h>
#include <streams/rzip_stream.h>
#include <rthreads/rthreads.h>
#include <file/file_path.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#include <time/rtime.h>
#include <vfs/vfs_implementation.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#ifdef HAVE_CHEEVOS
#include "../cheevos/cheevos.h"
#endif

#include "../content.h"
#include "../core.h"
#include "../core_info.h"
#include "../core_session.h"
#include "../core_session_bus.h"
#include "../file_path_special.h"
#include "../configuration.h"
#include "../audio/audio_driver.h"
#include "../gfx/video_driver.h"
#include "../msg_hash.h"
#include "../runloop.h"
#include "../save_backups.h"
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
  intfstream_write costs ~62us out of a 16667us frame, so 99.6%
  of every frame's budget sits idle and a 16MB state takes
  164 ticks (2.7s at 60Hz) to write.  The tick budget below is
  what bounds a tick now; the quantum only bounds how long the
  handler can overshoot that budget, which is why it stays sized
  for the slowest device rather than the fastest. */
#define SAVE_STATE_CHUNK 100 * 1024
#endif

/* The quantum for a compressed save: two whole rzip chunks, so each
 * write is compressed straight from the state, the two chunks across
 * the worker pool, instead of being copied into the stream's buffer
 * and compressed one chunk at a time. What it writes to the device is
 * the compressed size, which for a savestate is well under the
 * uncompressed quantum above. */
#ifdef __EMSCRIPTEN__
/* Already a multiple of the chunk there */
#define SAVE_STATE_RZIP_CHUNK SAVE_STATE_CHUNK
#else
#define SAVE_STATE_RZIP_CHUNK (2 * RZIP_DEFAULT_CHUNK_SIZE)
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
   void *data;
   size_t size;
   unsigned type;
};

/* Keep private bytes across unserialize, which may replace core memory. */
static struct sram_block *content_backup_sram(size_t *num_blocks)
{
   struct sram_block *blocks;
   unsigned console;
   size_t count = 0, used = 0;
   if (!config_get_ptr()->bools.block_sram_overwrite)
      return NULL;
   for (console = 0; console < RUNLOOP_CONSOLES; console++)
      count += savefile_count_console(console);
   if (!count)
      return NULL;

   RARCH_LOG("[SRAM] %s.\n", msg_hash_to_str(MSG_BLOCKING_SRAM_OVERWRITE));
   if (!(blocks = (struct sram_block*)calloc(count, sizeof(*blocks))))
      return NULL;
   for (console = 0; console < RUNLOOP_CONSOLES; console++)
   {
      size_t i, n = savefile_count_console(console);
      for (i = 0; i < n; i++)
      {
         retro_ctx_memory_info_t mem = {0};
         mem.id = savefile_memory_type(console, i);
         core_get_memory(&mem);
         if (mem.data && mem.size && (blocks[used].data = malloc(mem.size)))
         {
            memcpy(blocks[used].data, mem.data, mem.size);
            blocks[used].type    = mem.id;
            blocks[used].size    = mem.size;
            used++;
         }
      }
   }
   *num_blocks = used;
   return blocks;
}

static void content_restore_sram(struct sram_block *blocks, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
   {
      retro_ctx_memory_info_t mem = {0};
      mem.id = blocks[i].type;
      core_get_memory(&mem);
      if (mem.data)
         memcpy(mem.data, blocks[i].data, MIN(mem.size, blocks[i].size));
      free(blocks[i].data);
   }
   free(blocks);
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
   SAVE_TASK_FLAG_COMPRESS_FILES        = (1 << 7),
   /* Over a .auto the session does not own: kept aside before the
    * new one lands */
   SAVE_TASK_FLAG_AUTO_ASIDE            = (1 << 8)
};

typedef struct save_task_state
{
   struct save_task_state *next;
   intfstream_t *file;
   void *data;
   void *undo_data;
   /* A backup load's destination lent by the backup it replaces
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
   /* The .auto's held name, SAVE_TASK_FLAG_AUTO_ASIDE */
   unsigned held;
   uint16_t flags;
   /* Frontend rastate blocks, captured on the main thread at push for
    * the background path: SET_SAVE_STATE_IN_BACKGROUND is the core's
    * promise about its own serialize, not about the frontend's replay
    * or achievement state, so the worker serializes only the core and
    * writes these as captured. */
   void  *fe_replay;
   size_t fe_replay_size;
   void  *fe_cheevos;
   size_t fe_cheevos_size;
   /* Captured at push on the main thread: the load handler's
    * core-readiness poll reads the frame counter through this,
    * never through the video singleton - task workers reach no
    * getter. The read stays a single benign per-tick poll of a
    * monotonic counter. */
   retro_task_callback_t done_cb; /* the caller's */
   char path[PATH_MAX_LENGTH];
} save_task_state_t;

typedef save_task_state_t load_task_data_t;

/* Holds the previous saved state
 * Can be restored to disk with undo_save_state(). */
static struct save_state_buf undo_save_buf;
/* The last state saved to disk: Undo Save reverts only that one */
static char undo_save_last_path[PATH_MAX_LENGTH];

/* Holds the data from before a load_state() operation
 * Can be restored with undo_load_state(). */
static struct save_state_buf undo_load_buf;
/* undo_load_buf was taken by a load of the .auto */
static bool undo_load_auto = false;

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
/* A close or interval Auto save's failure was shown this session */
static bool auto_state_failure_shown       = false;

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
static retro_task_t *state_task_new(void)
{
   retro_task_t *task = task_init_with_state(sizeof(save_task_state_t));
   if (task)
      memset(task->state, 0, sizeof(save_task_state_t));
   return task;
}

static bool task_push_save_state(const char *path, void *data, size_t len,
      bool autosave, bool first, int slot,
      retro_task_callback_t cb, void *user_data);

/* A lent backup allocation the load did not take is still that
 * backup: it goes back, unless a later one has arrived meanwhile. */
static void state_task_return_spare(save_task_state_t *state)
{
   if (!state->spare)
      return;
   if (undo_save_buf.data)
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
         /* Nothing backs up what this save replaces */
         undo_save_buf.path[0] = '\0';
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


/* A user's state load is about to change save RAM: the save files are
 * written as they are now, and the next write over each save RAM file
 * backs it up first. A load that puts save RAM back (@srm false) leaves
 * it alone and does this for the save items only. With @back, the
 * images of the items event_save_items_back_put() puts back are taken
 * here. A replay's first load does this too; run-ahead, rewind, netplay,
 * ROLLBACK_STATE and a replay's other loads (its checkpoints, as it plays
 * on or seeks) skip it. */
static void content_flush_saves_before_load(bool srm, bool back)
{
   settings_t *settings = config_get_ptr();
#if defined(HAVE_COMPRESSION)
   unsigned compression = settings->uints.save_file_compression;
#else
   unsigned compression = RETRO_SAVE_COMPRESSION_OFF;
#endif
   bool used            =
      (runloop_state_get_ptr()->flags & RUNLOOP_FLAG_USE_SRAM) != 0;
   if (back)
      event_save_items_back_begin(settings->bools.block_sram_overwrite);
   if (srm)
      event_flush_save_files(used, compression,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   else
      event_flush_save_items(used, compression,
            1 << SAVE_BACKUP_BEFORE_STATE_LOAD);
   if (back)
      event_save_items_back_take();
}

void content_flush_saves_before_replay_load(void)
{
   content_flush_saves_before_load(true, false);
}

static bool content_is_auto_state(const char *path)
{
   bool ret = false;
   char *s  = (char*)malloc(PATH_MAX_LENGTH);
   if (s && runloop_get_savestate_path(s, PATH_MAX_LENGTH, -1))
      ret = string_is_equal(path, s);
   free(s);
   return ret;
}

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
   bool auto_undone          = undo_load_auto;
   size_t num_blocks         = 0;
   void *restore_data        = NULL;
   size_t restore_size       = 0;
   size_t restore_cap        = 0;
   struct sram_block *blocks = NULL;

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

   blocks = content_backup_sram(&num_blocks);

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

   if (restore_data)
      content_flush_saves_before_load(
            !config_get_ptr()->bools.block_sram_overwrite, true);

   /* An undo jumps the game's state exactly as a load does. See
    * audio_driver_jump_fade_begin(). */
   ramped                 = audio_driver_jump_fade_begin();

   /* Swap the current state with the backup state. This way, we can undo
   what we're undoing */
   captured               = content_save_state("RAM", false);

   ret = content_deserialize_state(restore_data, restore_size);
   event_save_items_back_put(ret);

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

   content_restore_sram(blocks, num_blocks);

   /* Backed out of the .auto: an automatic save keeps it again */
   if (auto_undone)
      runloop_state_get_ptr()->auto_state_owned = false;

   if (!ret)
   {
      RARCH_ERR("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FAILED_TO_UNDO_LOAD_STATE),
         undo_load_buf.path);
      return false;
   }

   return true;
}

/* The synchronous writers' temporaries: a state task in flight writes
 * "<path>.tmp", and the two never share one. */
#define AUTO_STATE_TMP_SUFFIX ".auto.tmp"
#define RAM_STATE_TMP_SUFFIX  ".ram.tmp"

static bool content_state_tmp_name(char *s, size_t len, const char *path,
      const char *suffix)
{
   size_t _len = strlcpy(s, path, len);
   return _len < len && strlcpy(s + _len, suffix, len - _len) < len - _len;
}

void content_sweep_state_temps(const char *state_path, int64_t before)
{
   size_t i, base_len;
   const char *base;
   struct dir_listing *list = NULL;
   char *s;

   if (     string_is_empty(state_path)
         || content_save_state_in_progress(NULL)
         || !(s = (char*)malloc(PATH_MAX_LENGTH)))
      return;
   fill_pathname_basedir(s, state_path, PATH_MAX_LENGTH);
   list     = dir_paths_new(s, "tmp", false, true, false, false);
   base     = path_basename_nocompression(state_path);
   base_len = strlen(base);
   for (i = 0; list && i < list->size; i++)
   {
      const char *path = list->entries[i].name;
      const char *name = path_basename_nocompression(path);
      const char *rest;
      size_t _len      = strlen(path);
      size_t strip     = STRLEN_CONST(".tmp");
      int64_t mtime    = 0;
      if (strncmp(name, base, base_len))
         continue;
      if (string_ends_with(path, RAM_STATE_TMP_SUFFIX))
         strip = STRLEN_CONST(RAM_STATE_TMP_SUFFIX);
      else if (string_ends_with(path, ".auto" AUTO_STATE_TMP_SUFFIX))
         strip = STRLEN_CONST(AUTO_STATE_TMP_SUFFIX);
      /* A thumbnail's, a task's or a direct shot's */
      else if (string_ends_with(path, ".png.direct.tmp"))
         strip = STRLEN_CONST(".png.direct.tmp");
      else if (string_ends_with(path, ".png.tmp"))
         strip = STRLEN_CONST(".png.tmp");
      if (     strlen(name) < base_len + strip
            || _len - strip >= PATH_MAX_LENGTH)
         continue;
      memcpy(s, path, _len - strip);
      s[_len - strip] = '\0';
      /* Slot 0's, a numbered slot's or the .auto */
      rest = s + (name - path) + base_len;
      if (string_is_equal(rest, ".auto"))
         rest += STRLEN_CONST(".auto");
      while (*rest >= '0' && *rest <= '9')
         rest++;
      if (     !*rest
            && path_is_valid(s)
            && path_get_mtime(path, &mtime)
            && mtime < before)
         filestream_delete(path);
   }
   dir_listing_free(list);
   free(s);
}

/* Opens "<path><*suffix>" into @s to write. One that cannot be opened
 * takes "<path>.tmp", unless a state task is in flight; *suffix says
 * which. */
static intfstream_t *content_open_state_tmp(char *s, size_t len,
      const char *path, const char **suffix, bool compress, unsigned hint)
{
   intfstream_t *file = NULL;
   if (content_state_tmp_name(s, len, path, *suffix))
   {
#if defined(HAVE_COMPRESSION)
      if (compress)
         file = intfstream_open_rzip_file(s, RETRO_VFS_FILE_ACCESS_WRITE);
      else
#endif
         file = intfstream_open_file(s, RETRO_VFS_FILE_ACCESS_WRITE, hint);
   }
   if (     !file
         && !string_is_equal(*suffix, ".tmp")
         && !content_save_state_in_progress(NULL))
   {
      *suffix = ".tmp";
      return content_open_state_tmp(s, len, path, suffix, compress, hint);
   }
   return file;
}

#ifdef HAVE_SCREENSHOTS
/* A state of another moment than the slot's thumbnail: a picture of
 * an older state is never left beside it. @shots: nor one still being
 * taken for the slot. */
static void content_drop_thumbnail(const char *path, bool shots)
{
   char png[PATH_MAX_LENGTH];
   if (content_state_tmp_name(png, sizeof(png), path, ".png"))
   {
      if (shots)
         take_screenshot_cancel(png);
      if (!filestream_delete(png))
         runloop_savestate_files_changed();
   }
}
#endif

/* As content_finish_tmp(), for "<path><suffix>". @synced: its writer
 * synced it, and the rename is synced too. */
static bool content_finish_state_tmp(const char *path, const char *tmp_path,
      const char *suffix, bool ok, bool synced)
{
   int ret = synced
      ? filestream_finish_atomic_rename_synced(path, suffix, ok)
      : filestream_finish_atomic_suffix(path, suffix, ok, false);
   if (ret == 1 && path_is_valid(path))
      filestream_delete(tmp_path);
   return ret == 0;
}

static void undo_save_state_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
   save_task_state_t *state = (save_task_state_t*)task_data;
   state_task_forget(state);

   if (save_state_tasks_pending)
      save_state_tasks_pending--;
   content_save_written();

   /* The .auto the save replaced is back, over any automatic save
    * since the push: not the session's */
   if (content_is_auto_state(state->path))
      runloop_state_get_ptr()->auto_state_owned = false;

#ifdef HAVE_SCREENSHOTS
   if (!error && config_get_ptr()->bools.savestate_thumbnail_enable)
      content_drop_thumbnail(state->path, true);
#endif

   /* A failed undo gives the backup back, as a lent spare is, unless
    * a later save has made another */
   if (state->data)
   {
      if (error && !undo_save_buf.data)
      {
         undo_save_buf.data     = state->data;
         undo_save_buf.size     = state->size;
         undo_save_buf.capacity = state->capacity;
         strlcpy(undo_save_buf.path, state->path,
               sizeof(undo_save_buf.path));
      }
      else
         free(state->data);
   }
   state_tasks_release();
}

bool content_finish_tmp(const char *path, bool ok, bool sync)
{
   int  ret;
   char tmp_path[PATH_MAX_LENGTH];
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

size_t content_write_target(char *s, size_t len, const char *path)
{
   const char *url = strstr(path, "://");
   size_t _len     = strlcpy(s, path, len);
   if (_len >= len)
      return 0;
   /* A share's or Android storage's, which Windows resolves as a
    * relative path; not a drive's "C://" */
   if (     url && url - path > 1
         && strcspn(path, "/\\") == (size_t)(url - path) + 1)
      return _len;
   /* A resolved name cut to fit names another file: the path as given */
   if (     path_resolve_realpath(s, len, true)
         && (_len = strlen(s)) + 1 >= len)
      _len = strlcpy(s, path, len);
   return _len;
}

/* A slot's write target. The .auto is moved aside by name, so a link
 * there is replaced as it is. */
static const char *content_state_write_target(char *s, const char *path)
{
   if (     s
         && !content_is_auto_state(path)
         && content_write_target(s, PATH_MAX_LENGTH, path))
      return s;
   return path;
}

static bool content_auto_state_move_aside(const char *path, unsigned *held,
      char *moved, size_t len, bool sync);
static void content_auto_state_put_back(const char *path, unsigned n,
      const char *moved);

/* fsync of the file at @path */
static bool content_sync_file(const char *path)
{
   RFILE *file = filestream_open_for_sync(path);
   bool ok     = file && filestream_sync(file) == 0;
   if (file && filestream_close(file) != 0)
      ok = false;
   return ok;
}

/* Whole and closed: as the automatic saves, the .auto the session does
 * not own is kept first, or not saved over. A synced save syncs before
 * the move, so only its rename is left before the new one lands. False
 * with the task's error set. */
static bool content_save_state_aside(retro_task_t *task,
      save_task_state_t *state, const char *tmp_path, char *moved,
      bool sync)
{
   char msg[128];
   /* No room to record a move: one could not be put back */
   if (!moved || (sync && !content_sync_file(tmp_path)))
   {
      task_set_error(task, strdup(
            msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
      return false;
   }
   if (content_auto_state_move_aside(state->path, &state->held, moved,
            PATH_MAX_LENGTH, sync))
      return true;
   snprintf(msg, sizeof(msg), "%s \"%s\".",
         msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO),
         path_basename(state->path));
   task_set_error(task, strdup(msg));
   /* Said in place of the "saved" title */
   if (!(task_get_flags(task) & RETRO_TASK_FLG_MUTE))
   {
      task_free_title(task);
      task_set_title(task, strdup(msg));
   }
   return false;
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

   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);

   /* NULL when the handler failed before the file was opened
    * (serialize failure, or the open itself). */
   if (state->file)
   {
      /* rzip writes its last chunk at close, and a buffered write
       * reports a full disk there, so a failed close is a failed save
       * and the temporary file must not replace the old state. */
      if (     intfstream_close(state->file) != 0
            && !task_get_error(task))
         task_set_error(task, strdup(
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
      free(state->file);
      state->file = NULL;
   }

   flg = task_get_flags(task);

   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   /* The state was written to "<path>.tmp", so a crash, cancel or
    * short write leaves the existing file intact. Move it into place
    * on success, discard it otherwise. */
   {
      char tmp_path[PATH_MAX_LENGTH];
      char *target     = (char*)malloc(PATH_MAX_LENGTH);
      const char *to   = content_state_write_target(target, state->path);

      if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path), to))
      {
         /* Nothing was written: the open refused the same path. */
         if (!task_get_error(task))
            task_set_error(task, strdup(
                  msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
      }
      else
      {
         bool landed;
         bool ok     = !task_get_error(task);
         /* Off the frame loop only on the threaded queue. */
         bool sync   = task_queue_is_threaded();
         char *moved = NULL;
         if (     ok && (state->flags & SAVE_TASK_FLAG_AUTO_ASIDE)
               && path_is_valid(state->path))
         {
            moved = (char*)calloc(1, PATH_MAX_LENGTH);
            ok    = content_save_state_aside(task, state, tmp_path, moved,
                  sync);
         }
         /* A synced aside synced the temporary */
         landed = (moved && sync)
            ? content_finish_state_tmp(state->path, tmp_path, ".tmp", ok,
                  true)
            : content_finish_tmp(to, ok, sync);
         if (!landed && ok)
         {
            task_set_error(task, strdup(
                  msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
            ok = false;
         }
         /* Not landed: the old one back in its slot, the new one gone */
         if (!ok && (state->held || (moved && *moved)))
         {
            content_auto_state_put_back(state->path, state->held, moved);
            state->held = 0;
            if (path_is_valid(state->path))
               filestream_delete(tmp_path);
         }
         free(moved);
      }
      free(target);
   }

   /* The file is in place, or the old one still is: either way the
    * dates read before this are read again */
   runloop_savestate_files_changed();

   /* An undo's data was moved out of undo_save_buf at its push, so
    * every save owns what it writes. A failed undo keeps it for its
    * callback, on the main thread, to give back. */
   if (     state->data
         && !(   (state->flags & SAVE_TASK_FLAG_UNDO_SAVE)
              && task_get_error(task)))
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

/* Frontend blocks pre-captured on the main thread; NULL means read
 * them live, which is only the main thread's to do. */
typedef struct rastate_captured
{
   const void *replay;
   size_t      replay_size;
   const void *cheevos;
   size_t      cheevos_size;
} rastate_captured_t;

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

/* The worker's sizing: the core live - its serialize is what the
 * core's background request vouches for - and the frontend's blocks
 * from the capture, with no live frontend read on this path at all. */
static size_t content_get_rastate_size_captured(rastate_size_info_t* size,
      const rastate_captured_t *captured)
{
   size_t info_size = core_serialize_size();
   if (!info_size)
      return 0;
   size->coremem_size = info_size;
   size->total_size   = 8 + 8 + CONTENT_ALIGN_SIZE(info_size) + 8;
#ifdef HAVE_CHEEVOS
   size->cheevos_size = captured->cheevos_size;
   if (size->cheevos_size > 0)
      size->total_size += 8 + CONTENT_ALIGN_SIZE(size->cheevos_size);
#endif
#ifdef HAVE_BSV_MOVIE
   size->replay_size = captured->replay_size;
   if (size->replay_size > 0)
      size->total_size += 8 + CONTENT_ALIGN_SIZE(size->replay_size);
#endif
   (void)captured;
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

static bool content_write_serialized_state_blocks(void* buffer,
                                           rastate_size_info_t* size,
                                           bool rewind)
{
   unsigned k;
   retro_ctx_serialize_info_t serial_info;
   unsigned char* output = (unsigned char*)buffer;

   /* 8-byte identifier "RASTATE1" where 1 is the version */
   memcpy(output, "RASTATE", 7);
   output[7] = RASTATE_VERSION;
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
   if (!core_serialize(&serial_info))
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

/* The worker's writer: the frontend blocks come from the push-time
 * capture and the core serializes live. No live frontend read exists
 * on this path - the split is what the thread audit holds. */
static bool content_write_serialized_state_captured(void* buffer,
      rastate_size_info_t* size, const rastate_captured_t *captured)
{
   retro_ctx_serialize_info_t serial_info;
   unsigned char* output = (unsigned char*)buffer;

   memcpy(output, "RASTATE", 7);
   output[7] = RASTATE_VERSION;
   output   += 8;

#ifdef HAVE_BSV_MOVIE
   if (captured->replay && size->replay_size > 0)
   {
      content_write_block_header(output,
            RASTATE_REPLAY_BLOCK, size->replay_size);
      memcpy(output + 8, captured->replay, size->replay_size);
      CONTENT_ZERO_PADDING(output + 8, size->replay_size);
      output += CONTENT_ALIGN_SIZE(size->replay_size) + 8;
   }
#endif

   content_write_block_header(output, RASTATE_MEM_BLOCK, size->coremem_size);
   output += 8;
   serial_info.size = size->coremem_size;
   serial_info.data = (void*)output;
   if (!core_serialize(&serial_info))
      return false;
   CONTENT_ZERO_PADDING(output, size->coremem_size);
   output += CONTENT_ALIGN_SIZE(size->coremem_size);

#ifdef HAVE_CHEEVOS
   if (captured->cheevos && size->cheevos_size > 0)
   {
      content_write_block_header(output,
            RASTATE_CHEEVOS_BLOCK, size->cheevos_size);
      memcpy(output + 8, captured->cheevos, size->cheevos_size);
      CONTENT_ZERO_PADDING(output + 8, size->cheevos_size);
      output += CONTENT_ALIGN_SIZE(size->cheevos_size) + 8;
   }
#endif

   content_write_block_header(output, RASTATE_END_BLOCK, 0);
   return true;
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
#ifdef HAVE_MENU
   input_driver_state_t *input_st = input_state_get_ptr();
   bool ret;

   if (     !(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE)
         || (input_st->flags & INP_FLAG_BLOCK_LIBRETRO_INPUT))
      return content_write_serialized_state_blocks(buffer, size, rewind);

   input_st->flags |=  INP_FLAG_BLOCK_LIBRETRO_INPUT;
   ret              = content_write_serialized_state_blocks(buffer, size,
         rewind);
   input_st->flags &= ~INP_FLAG_BLOCK_LIBRETRO_INPUT;
   return ret;
#else
   return content_write_serialized_state_blocks(buffer, size, rewind);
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

const void *content_rewind_state_core(const void *state, size_t len,
      size_t *core_size)
{
   /* A rewind state carries no replay block: the identifier, then the
    * core's block */
   const unsigned char *p = (const unsigned char*)state;
   size_t block_size;
   if (     !p || len < 16
         || memcmp(p, "RASTATE", 7)
         || memcmp(p + 8, RASTATE_MEM_BLOCK, 4))
      return NULL;
   block_size = (size_t)(  ((uint32_t)p[15] << 24)
                         | ((uint32_t)p[14] << 16)
                         | ((uint32_t)p[13] <<  8)
                         |  (uint32_t)p[12]);
   if (block_size > len - 16)
      return NULL;
   *core_size = block_size;
   return p + 16;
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
   int written              = 0;
   save_task_state_t *state = (save_task_state_t*)task->state;

   /* Serialize before opening, not after.  Opening first meant a
    * failed serialize had already created (and truncated) the target,
    * so the slot was left holding a zero-byte file. */
   if (!state->data)
   {
      size_t _len = 0;
      rastate_size_info_t size;
      rastate_captured_t captured;
      captured.replay       = state->fe_replay;
      captured.replay_size  = state->fe_replay_size;
      captured.cheevos      = state->fe_cheevos;
      captured.cheevos_size = state->fe_cheevos_size;
      state->size = 0;
      if ((_len = content_get_rastate_size_captured(&size, &captured)) > 0)
      {
         if ((state->data = malloc(_len)))
         {
            if (!content_write_serialized_state_captured(state->data,
                     &size, &captured))
            {
               free(state->data);
               state->data = NULL;
            }
            else
               /* size is filled exactly when the sizing call above
                * succeeded; the other arms leave it at its initial
                * zero rather than reading it. */
               state->size = (ssize_t)size.total_size;
         }
      }

      /* A failed serialize must be failed here: with data NULL and
       * size 0, every test below reads as success - remaining is 0,
       * so written == remaining and written == size - and the
       * handler reports a COMPLETED save of a zero-byte file, giving
       * the user a 'state saved' notification and an empty slot. */
      if (!state->data || state->size <= 0)
      {
         RARCH_ERR("[State] Save task could not serialize core state "
               "for slot %d, path \"%s\".\n",
               state->state_slot, state->path);
         task_set_error(task, strdup(
               msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO)));
         task_save_handler_finished(task, state);
         return;
      }
   }

   if (!state->file)
   {
      char tmp_path[PATH_MAX_LENGTH];
      char *target = (char*)malloc(PATH_MAX_LENGTH);

      /* Write to "<path>.tmp"; task_save_handler_finished moves it
       * into place on success or deletes it on failure or cancel.
       * A path too long to take the suffix is refused rather than
       * written in place. */
      if (!filestream_atomic_temp_name(tmp_path, sizeof(tmp_path),
               content_state_write_target(target, state->path)))
         state->file   = NULL;
      else if (state->flags & SAVE_TASK_FLAG_COMPRESS_FILES)
         state->file   = intfstream_open_rzip_file(
               tmp_path, RETRO_VFS_FILE_ACCESS_WRITE);
      else
         state->file   = intfstream_open_file(
               tmp_path, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      free(target);

      if (!state->file)
      {
         /* This must fail the task, not bare-return: a task neither
          * errored nor finished is re-entered on the next tick and
          * retries the open forever - and because save tasks are
          * TASK_TYPE_BLOCKING, that one task wedges every other
          * blocking task for the rest of the session.  An open that
          * failed once (read-only medium, bad path, no space) is not
          * going to succeed on retry; fail it. */
         RARCH_ERR("[State] Save task could not open \"%s\" for writing "
               "(slot %d). The auto-index slot was already advanced, so "
               "this leaves an advanced slot with no save file.\n",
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
      retro_time_t deadline = cpu_features_get_time_usec()
         + SAVE_STATE_TICK_BUDGET_US;
      do
      {
         remaining = MIN(state->size - state->written,
               (state->flags & SAVE_TASK_FLAG_COMPRESS_FILES)
               ? SAVE_STATE_RZIP_CHUNK : SAVE_STATE_CHUNK);
         written   = (int)intfstream_write(state->file,
               (uint8_t*)state->data + state->written, remaining);
         if (written != remaining)
            break;
         state->written += written;
      } while (   state->written < state->size
               && cpu_features_get_time_usec() < deadline);
   }

   task_set_progress(task, (state->written / (float)state->size) * 100);

   flg = task_get_flags(task);

   if (((flg & RETRO_TASK_FLG_CANCELLED) > 0) || written != remaining)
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

      RARCH_LOG("[State] Save task COMPLETED for slot %d, path \"%s\" "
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
 * @capacity : bytes allocated at @data
 *
 * Create a new task to undo the last save of the content state.
 **/
static bool task_push_undo_save_state(const char *path, void *data, size_t len,
      size_t capacity)
{
   retro_task_t *task = state_task_new();

   if (task)
   {
      save_task_state_t *state = (save_task_state_t*)task->state;
      settings_t *settings  = config_get_ptr();

      strlcpy(state->path, path, sizeof(state->path));
      state->data           = data;
      state->size           = len;
      state->capacity       = capacity;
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
         /* Not left to the callback: an automatic save could land
          * between the write and it */
         if (content_is_auto_state(path))
            runloop_state_get_ptr()->auto_state_owned = false;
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
   /* Not while a backup read or an undo is pending: the backup is
    * lent or moved to it */
   if (content_undo_save_buf_in_use())
      return false;
   if (content_undo_save_buf_is_empty())
      return false;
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
               undo_save_buf.size, undo_save_buf.capacity))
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

   if (state->file)
   {
      intfstream_close(state->file);
      free(state->file);
      state->file = NULL;
   }

   flg = task_get_flags(task);

   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   /* The callback borrows the task's state and takes the read buffer. */
   task_set_data(task, state);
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

   if (!state->file)
   {
#if defined(HAVE_COMPRESSION)
      /* The backup a save takes for undo is the file as it is, and an
       * undo puts it back as it was: nothing to inflate now, nor to
       * deflate again then */
      if (state->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
         state->file = intfstream_open_file(state->path,
               RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
      /* Otherwise always use RZIP interface when reading state
       * files - this will automatically handle uncompressed
       * data */
      else
         state->file = intfstream_open_rzip_file(state->path,
               RETRO_VFS_FILE_ACCESS_READ);
      if (!state->file)
         goto not_found;
#else
      if (!(state->file = intfstream_open_file(state->path,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         goto not_found;
#endif

      if ((state->size = intfstream_get_size(state->file)) < 0)
         goto end;

      /* A backup reads into the allocation of the one it replaces
       * when that is large enough */
      if (     state->spare
            && state->spare_capacity >= (size_t)state->size + 1)
      {
         state->data           = state->spare;
         state->capacity       = state->spare_capacity;
         state->spare          = NULL;
         state->spare_capacity = 0;
      }
      else if ((state->data = malloc(state->size + 1)))
         state->capacity = (size_t)state->size + 1;
      else
         goto end;
   }

#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      task_set_flags(task, RETRO_TASK_FLG_CANCELLED, true);
#endif

   /* Same budgeted-quanta scheme as the save handler; see the comment
    * on SAVE_STATE_TICK_BUDGET_US. */
   {
      retro_time_t deadline = cpu_features_get_time_usec()
         + SAVE_STATE_TICK_BUDGET_US;
      do
      {
         /* A compressed file in whole chunks, inflated straight
          * into the state; what is read from the device is the
          * compressed size */
         remaining  = MIN(state->size - state->bytes_read,
               intfstream_is_compressed(state->file)
               ? SAVE_STATE_RZIP_CHUNK : SAVE_STATE_CHUNK);
         bytes_read = intfstream_read(state->file,
               (uint8_t*)state->data + state->bytes_read, remaining);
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

static uint32_t content_read_le32(const unsigned char *p)
{
   return ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[1] <<  8) |  (uint32_t)p[0];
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
   size_t num_blocks         = 0;
   void *buf;
   struct sram_block *blocks   = NULL;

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

   content_flush_saves_before_load(
         !config_get_ptr()->bools.block_sram_overwrite, true);

   blocks = content_backup_sram(&num_blocks);

   /* A state load is a discontinuity in the game's own audio, and the work
    * below blocks this thread long enough for the device to run dry. End the
    * stream on the pause tail first and bring it back on the resume ramp, so
    * both land in silence. See audio_driver_jump_fade_begin(). */
   {
      bool ramped = audio_driver_jump_fade_begin();

      /* Backup the current state so we can undo this load */
      if (content_save_state("RAM", false))
         undo_load_auto = content_is_auto_state(load_data->path);

      ret = content_deserialize_state(buf, _len);
      event_save_items_back_put(ret);

      audio_driver_jump_fade_end(ramped);
   }

   content_restore_sram(blocks, num_blocks);

   if (!ret)
      goto error;

   if (load_data->done_cb)
      load_data->done_cb(task, load_data->path, user_data, NULL);
   free(buf);

   return;

error:
   RARCH_ERR("[State] %s \"%s\".\n",
         msg_hash_to_str(MSG_FAILED_TO_LOAD_STATE),
         load_data->path);
   /* The save goes ahead without a backup: what the buffer holds is
    * older. */
   if (load_data->flags & SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF)
      undo_save_buf.path[0] = '\0';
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
   content_save_written();
   /* As content_auto_state_set_aside(): the .auto is the session's */
   if ((state->flags & SAVE_TASK_FLAG_AUTO_ASIDE) && !error)
   {
      runloop_state_get_ptr()->auto_state_owned = true;
      runloop_state_get_ptr()->auto_state_kept  = true;
      if (state->held)
         content_auto_state_keep(state->path);
   }
   if (state->done_cb)
      state->done_cb(task, state->path, user_data, error);
#ifdef HAVE_SCREENSHOTS
   /* Only a written state gets its thumbnail; a shot that fails later
    * drops it itself */
   if (     !error && (state->flags & SAVE_TASK_FLAG_THUMBNAIL_ENABLE)
         && !take_screenshot(config_get_ptr()->paths.directory_screenshot,
               state->path, true,
               state->flags & SAVE_TASK_FLAG_HAS_VALID_FB, false, true))
      content_drop_thumbnail(state->path, false);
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
         if (_len > 0 && (state->fe_replay = malloc(_len)))
         {
            if (replay_get_serialized_data(input_st, state->fe_replay))
               state->fe_replay_size = _len;
            else
            {
               free(state->fe_replay);
               state->fe_replay = NULL;
            }
         }
      }
   }
#endif
#ifdef HAVE_CHEEVOS
   {
      size_t _len = rcheevos_get_serialize_size();
      if (_len > 0 && (state->fe_cheevos = malloc(_len)))
      {
         if (rcheevos_get_serialized_data(state->fe_cheevos))
            state->fe_cheevos_size = _len;
         else
         {
            free(state->fe_cheevos);
            state->fe_cheevos = NULL;
         }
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
   retro_task_t *task = state_task_new();
   save_task_state_t *state;

   if (!task)
   {
      free(data);
      return false;
   }
   state = (save_task_state_t*)task->state;

   strlcpy(state->path, path, sizeof(state->path));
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
   if (video_driver_cached_frame_is_hw_render())
      state->flags              |= SAVE_TASK_FLAG_HAS_VALID_FB;
#if defined(HAVE_COMPRESSION)
   if (settings->bools.savestate_file_compression)
      state->flags              |= SAVE_TASK_FLAG_COMPRESS_FILES;
#endif
   if (!settings->bools.notification_show_save_state)
      state->flags              |= SAVE_TASK_FLAG_MUTE;
   if (     !runloop_state_get_ptr()->auto_state_owned
         && content_is_auto_state(path))
      state->flags              |= SAVE_TASK_FLAG_AUTO_ASIDE;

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

   if (!(task = state_task_new()))
      goto error;
   state = (save_task_state_t*)task->state;

   strlcpy(state->path, path, sizeof(state->path));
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

/* A not-loaded .auto that cannot move into its backups (another drive,
 * SAF) is held beside itself under a held name, on its own volume, and
 * a task copies it there a piece at a time: the copy is synced and the
 * held one deleted off the frame loop, or on the unthreaded queue the
 * copy lands unsynced and a later load deletes the held one. */
enum auto_state_keep_step
{
   AUTO_STATE_KEEP_NEXT = 0,
   AUTO_STATE_KEEP_COMPARE,
   AUTO_STATE_KEEP_COPY
};

typedef struct
{
   int64_t size;       /* the held one's */
   int64_t copy_size;  /* the candidate's */
   uint64_t matched;
   RFILE *in;
   RFILE *out;    /* the copy's temp, or a copy compared */
   uint8_t *buf;  /* SAVE_STATE_CHUNK */
   char *core;
   struct string_list *copies; /* to compare with, newest first */
   size_t next;   /* in copies */
   size_t piece_pos;
   size_t piece_len;
   unsigned n;    /* the held name in hand */
   enum auto_state_keep_step step;
   bool failed;
   char path[PATH_MAX_LENGTH];
   char dir[PATH_MAX_LENGTH];
   char held[PATH_MAX_LENGTH];
   char made[PATH_MAX_LENGTH];
   char compared[PATH_MAX_LENGTH];
   char recovery[2][PATH_MAX_LENGTH]; /* where no name fits in dir */
} auto_state_keep_t;

/* How old an unsynced copy is before it is taken to be on the disk */
#define AUTO_STATE_KEEP_SETTLED_SEC 60

/* One keep task at a time, so copy names and temp deletes never race;
 * the paths owed wait here, each with its block as userdata. Main
 * thread: push and callback only. */
static unsigned            auto_state_keep_tasks = 0;
static struct string_list *auto_state_keep_owed  = NULL;
static size_t              auto_state_keep_next  = 0;

static void auto_state_keep_close(auto_state_keep_t *keep)
{
   if (keep->in)
      filestream_close(keep->in);
   keep->in = NULL;
   if (keep->out)
   {
      filestream_close(keep->out);
      if (keep->step == AUTO_STATE_KEEP_COPY)
         filestream_finish_atomic(keep->made, false);
   }
   keep->out  = NULL;
   keep->step = AUTO_STATE_KEEP_NEXT;
}

/* Opens the next held name and lists the copies to compare it with.
 * False when none is left. */
static bool auto_state_keep_begin(auto_state_keep_t *keep)
{
   /* Where the set-aside went: off the main thread, it lists them */
   if (!keep->n)
      save_backups_recovery_pick(keep->dir, sizeof(keep->dir),
            keep->recovery[0], keep->recovery[1], keep->path, keep->core,
            SAVE_BACKUP_NOT_LOADED);
   while (++keep->n <= SAVE_BACKUPS_HELD_MAX)
      if (     save_backups_held_name(keep->held, sizeof(keep->held),
                  keep->path, keep->n)
            && path_is_valid(keep->held))
         break;
   if (keep->n > SAVE_BACKUPS_HELD_MAX)
      return false;

   string_list_free(keep->copies);
   keep->next = 0;
   if (     !(keep->copies = save_backups_delete_temps(keep->dir, keep->path,
               keep->core, SAVE_BACKUP_NOT_LOADED))
         || !(keep->in = filestream_open(keep->held,
               RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
   {
      keep->failed = true;
      return true;
   }
   keep->size      = filestream_get_size(keep->in);
   keep->matched   = 0;
   keep->piece_pos = 0;
   keep->piece_len = 0;
   keep->step      = AUTO_STATE_KEEP_COMPARE;
   return true;
}

/* Opens the next copy of the held one's size to compare, or else its
 * own copy's temp, named only now so that temp holds the name. */
static bool auto_state_keep_open(auto_state_keep_t *keep)
{
   int claim = -1;
   while (keep->next < keep->copies->size)
   {
      const char *copy = keep->copies->elems[keep->next++].data;
      if (keep->size >= 0)
      {
         int64_t size = path_get_size(copy);
         if (size > 0 && size != keep->size)
            continue;
      }
      if (!(keep->out = filestream_open(copy, RETRO_VFS_FILE_ACCESS_READ,
                RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
         continue;
      keep->copy_size = filestream_get_size(keep->out);
      if (keep->size < 0 || keep->copy_size < 0 || keep->copy_size == keep->size)
      {
         strlcpy(keep->compared, copy, sizeof(keep->compared));
         return true;
      }
      filestream_close(keep->out);
      keep->out = NULL;
   }
   if (     save_backups_name_copy(keep->made, sizeof(keep->made), keep->dir,
               keep->path, keep->core, SAVE_BACKUP_NOT_LOADED, &claim)
            == SAVE_BACKUP_MADE
         && (keep->out = filestream_open_atomic(keep->made)))
   {
      save_backups_unclaim(claim);
      keep->step = AUTO_STATE_KEEP_COPY;
      return true;
   }
   save_backups_unclaim(claim);
   return false;
}

/* The copy is written: in place, and the held one deleted once synced */
static void auto_state_keep_land(auto_state_keep_t *keep, bool ok)
{
   int ret;
   bool sync = task_queue_is_threaded();
   if (filestream_close(keep->in) != 0)
      ok = false;
   keep->in = NULL;
   if (filestream_close(keep->out) != 0)
      ok = false;
   keep->out  = NULL;
   keep->step = AUTO_STATE_KEEP_NEXT;
   ret        = sync
      ? filestream_finish_atomic_synced(keep->made, ok)
      : filestream_finish_atomic(keep->made, ok);
   /* Written but not renamed into place */
   if (     ret == 1
         && filestream_atomic_temp_name(keep->compared,
            sizeof(keep->compared), keep->made))
      filestream_delete(keep->compared);
   if (ret != 0)
   {
      keep->failed = true;
      return;
   }
   save_backups_retain_made(keep->dir, keep->path, keep->core,
         SAVE_BACKUP_NOT_LOADED, keep->made, NULL);
   if (sync)
      filestream_delete(keep->held);
}

/* A copy holds the held one: it goes once that copy is on the disk. An
 * unthreaded session's copy may not be synced, so here it is, or past
 * AUTO_STATE_KEEP_SETTLED_SEC it is taken to be. */
static void auto_state_keep_settle(auto_state_keep_t *keep)
{
   int64_t mtime;
   bool on_disk   = false;
   int in_closed  = filestream_close(keep->in);
   int out_closed = filestream_close(keep->out);
   keep->in   = NULL;
   keep->out  = NULL;
   keep->step = AUTO_STATE_KEEP_NEXT;
   if (in_closed != 0 || out_closed != 0)
   {
      keep->failed = true;
      return;
   }
   if (task_queue_is_threaded())
   {
      RFILE *file = filestream_open_for_sync(keep->compared);
      on_disk = file && filestream_sync(file) == 0;
      if (file && filestream_close(file) != 0)
         on_disk = false;
      /* Its name too, as a synced write's rename */
      if (on_disk)
         retro_vfs_dir_sync_impl(keep->dir);
      else
         keep->failed = true;
   }
   else
      on_disk =    path_get_mtime(keep->compared, &mtime)
                && (int64_t)time(NULL) - mtime > AUTO_STATE_KEEP_SETTLED_SEC;
   if (on_disk)
      filestream_delete(keep->held);
}

static int64_t auto_state_keep_read(RFILE *file, void *buf, size_t len,
      int64_t size, uint64_t offset)
{
   int64_t got = filestream_read(file, buf, len);
   if (got < 0 || (uint64_t)got > len)
      return -1;
   /* An unavailable size sets the flag before the first read. These
    * fresh streams report read errors in the read result. */
   if (size >= 0 && (filestream_error(file)
            || offset > (uint64_t)size
            || (uint64_t)got > (uint64_t)size - offset
            || (!got && offset != (uint64_t)size)))
      return -1;
   return got;
}

/* One piece of the copy or the compare; false when this held one is
 * done. */
static bool auto_state_keep_piece(auto_state_keep_t *keep)
{
   int64_t got, other;
   size_t left;
   uint8_t *cmp = keep->buf + SAVE_STATE_CHUNK / 2;
   if (keep->step == AUTO_STATE_KEEP_COPY)
   {
      if (     (got = auto_state_keep_read(keep->in, keep->buf,
                   SAVE_STATE_CHUNK, keep->size, keep->matched)) > 0
             && filestream_write(keep->out, keep->buf, got) == got)
      {
         keep->matched += (uint64_t)got;
         return true;
      }
      auto_state_keep_land(keep, got == 0);
      return false;
   }
   if (!keep->out)
   {
      if (auto_state_keep_open(keep))
         return true;
      auto_state_keep_close(keep);
      keep->failed = true;
      return false;
   }
   if (keep->piece_pos == keep->piece_len)
   {
      got = auto_state_keep_read(keep->in, keep->buf, SAVE_STATE_CHUNK / 2,
            keep->size, keep->matched);
      if (got < 0)
         goto error;
      keep->piece_pos = 0;
      keep->piece_len = (size_t)got;
   }
   left  = keep->piece_len - keep->piece_pos;
   other = auto_state_keep_read(keep->out, cmp, left ? left : 1,
         keep->copy_size, keep->matched);
   if (other < 0)
      goto error;
   if (!left && !other)
   {
      auto_state_keep_settle(keep);
      return false;
   }
   if (left && other > 0
         && !memcmp(keep->buf + keep->piece_pos, cmp, (size_t)other))
   {
      keep->piece_pos += (size_t)other;
      keep->matched   += (uint64_t)other;
      return true;
   }
   /* Not the same: the next copy, or one of its own */
   filestream_close(keep->out);
   keep->out = NULL;
   if (filestream_seek(keep->in, 0, RETRO_VFS_SEEK_POSITION_START) == 0)
   {
      keep->matched = 0;
      keep->piece_pos = 0;
      keep->piece_len = 0;
      return true;
   }
error:
   auto_state_keep_close(keep);
   keep->failed = true;
   return false;
}

static void task_auto_state_keep_handler(retro_task_t *task)
{
   retro_time_t deadline;
   auto_state_keep_t *keep = (auto_state_keep_t*)task->state;

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
   {
      auto_state_keep_close(keep);
      keep->n = SAVE_BACKUPS_HELD_MAX;
   }
   if (keep->step == AUTO_STATE_KEEP_NEXT)
   {
      if (!auto_state_keep_begin(keep))
      {
         task_set_data(task, keep);
         task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      }
      return;
   }
   deadline = cpu_features_get_time_usec() + SAVE_STATE_TICK_BUDGET_US;
   while (     auto_state_keep_piece(keep)
         && cpu_features_get_time_usec() < deadline);
}

static bool auto_state_keep_push(auto_state_keep_t *keep);

static void task_auto_state_keep_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *error)
{
   auto_state_keep_t *keep = (auto_state_keep_t*)task_data;
   if (keep->failed)
      RARCH_ERR("[State] Could not copy the unloaded \"%s\" to the "
            "backups: kept beside it for the next load.\n", keep->path);
   string_list_free(keep->copies);
   free(keep->buf);
   free(keep);
   auto_state_keep_tasks--;
   /* At exit: the rest wait for their next load */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      auto_state_keep_next = auto_state_keep_owed
         ? auto_state_keep_owed->size : 0;
   while (     auto_state_keep_owed
         && auto_state_keep_next < auto_state_keep_owed->size
         && !auto_state_keep_tasks)
   {
      struct string_list_elem *elem =
         &auto_state_keep_owed->elems[auto_state_keep_next++];
      keep           = (auto_state_keep_t*)elem->userdata;
      elem->userdata = NULL;
      if (!auto_state_keep_push(keep))
      {
         RARCH_ERR("[State] Could not start copying the unloaded \"%s\" "
               "to the backups: kept beside it for the next load.\n",
               keep->path);
         free(keep);
      }
   }
   if (     auto_state_keep_owed
         && auto_state_keep_next >= auto_state_keep_owed->size)
   {
      string_list_free(auto_state_keep_owed);
      auto_state_keep_owed = NULL;
      auto_state_keep_next = 0;
   }
}

/* The piece buffer only once pushed: owed blocks are freed as a
 * string_list's userdata. */
static bool auto_state_keep_push(auto_state_keep_t *keep)
{
   retro_task_t *task;
   if (!(keep->buf = (uint8_t*)malloc(SAVE_STATE_CHUNK)))
      return false;
   if (!(task = task_init()))
   {
      free(keep->buf);
      keep->buf = NULL;
      return false;
   }
   task->type     = TASK_TYPE_NONE;
   task->state    = keep;
   task->handler  = task_auto_state_keep_handler;
   task->callback = task_auto_state_keep_cb;
   task->flags   |= RETRO_TASK_FLG_MUTE;
   if (!task_queue_push(task))
   {
      free(task);
      free(keep->buf);
      keep->buf = NULL;
      return false;
   }
   auto_state_keep_tasks++;
   return true;
}

void content_auto_state_keep(const char *path)
{
   union string_list_elem_attr attr;
   const char *core        = runloop_state_get_ptr()->system.info.library_name;
   size_t core_len         = core ? strlen(core) : 0;
   auto_state_keep_t *keep = (auto_state_keep_t*)calloc(1,
         sizeof(*keep) + core_len + 1);

   if (!keep)
      return;
   /* The core field and folder as set for this content: the roots may
    * change before the task runs */
   keep->core = (char*)(keep + 1);
   if (core_len)
      memcpy(keep->core, core, core_len);
   strlcpy(keep->path, path, sizeof(keep->path));
   attr.i = 0;
   save_backups_recovery_folder(keep->recovery[0],
         sizeof(keep->recovery[0]), path, false);
   save_backups_recovery_folder(keep->recovery[1],
         sizeof(keep->recovery[1]), path, true);
   if (save_backups_dir(keep->dir, sizeof(keep->dir), path))
   {
      if (!auto_state_keep_tasks)
      {
         if (auto_state_keep_push(keep))
            return;
      }
      else if (   (  auto_state_keep_owed
                  || (auto_state_keep_owed = string_list_new()))
               && string_list_append(auto_state_keep_owed, path, attr))
      {
         auto_state_keep_owed->elems[
            auto_state_keep_owed->size - 1].userdata = keep;
         return;
      }
   }
   RARCH_ERR("[State] Could not start copying the unloaded \"%s\" to the "
         "backups: kept beside it for the next load.\n", path);
   free(keep);
}

void content_auto_state_sweep(const char *path)
{
   if (save_backups_held(path))
      content_auto_state_keep(path);
}

/* Moves @path to its first free held name, as @held. */
static bool content_auto_state_hold(const char *path, unsigned *held)
{
   unsigned n;
   bool ok = false;
   char *s = (char*)malloc(PATH_MAX_LENGTH);
   for (n = 1; s && n <= SAVE_BACKUPS_HELD_MAX; n++)
   {
      if (!save_backups_held_name(s, PATH_MAX_LENGTH, path, n))
         break;
      if (path_is_valid(s))
         continue;
      if ((ok = filestream_rename(path, s) == 0))
         *held = n;
      break;
   }
   free(s);
   return ok;
}

/* The new state could not take @path's place: what the move took goes
 * back, the copy @moved or held name @n. Files only, for any thread. */
static void content_auto_state_put_back(const char *path, unsigned n,
      const char *moved)
{
   char *s;
   if (moved && *moved)
   {
      if (filestream_rename(moved, path) != 0)
         RARCH_ERR("[State] Could not put the unloaded \"%s\" back: kept "
               "in the backups.\n", path);
      return;
   }
   s = (char*)malloc(PATH_MAX_LENGTH);
   if (     !s
         || !save_backups_held_name(s, PATH_MAX_LENGTH, path, n)
         || filestream_rename(s, path) != 0)
      RARCH_ERR("[State] Could not put the unloaded \"%s\" back: kept "
            "beside it, copied to the backups at the next load.\n", path);
   free(s);
}

static void content_auto_state_unhold(const char *path, unsigned n,
      const char *moved)
{
   content_auto_state_put_back(path, n, moved);
   runloop_state_get_ptr()->auto_state_owned = false;
}

/* content_auto_state_move_aside() into @dir, of PATH_MAX_LENGTH and
 * as much again after it. */
static enum save_backup_result content_auto_state_move_into(char *dir,
      const char *path, unsigned *held, char *moved, size_t len, bool sync)
{
   /* A rename, else held for a task, else an unsynced copy the new
    * state's rename replaces: no synced copy inside the frame. */
   enum save_backup_result result = save_backups_move_begin(dir, path,
         NULL, SAVE_BACKUP_NOT_LOADED, dir + PATH_MAX_LENGTH,
         PATH_MAX_LENGTH, NULL, NULL, NULL);
   if (result == SAVE_BACKUP_MADE)
   {
      if (len)
         strlcpy(moved, dir + PATH_MAX_LENGTH, len);
      if (sync)
         retro_vfs_dir_sync_impl(dir);
   }
   else if (     result == SAVE_BACKUP_COPY_OWED
         && content_auto_state_hold(path, held))
      result = SAVE_BACKUP_MADE;
   else
      result = save_backups_copy_to(dir, path, NULL,
            SAVE_BACKUP_NOT_LOADED, NULL, 0, sync);
   return result;
}

/* Moves @path to the backups, or where no name fits there to its
 * recovery folder, its copy's name into @moved; across drives holds it
 * beside itself, as @held, until a task copies it there. @sync: a move
 * or copy into the backups is on the disk before the slot's folder is.
 * Files only, for any thread. */
static bool content_auto_state_move_aside(const char *path, unsigned *held,
      char *moved, size_t len, bool sync)
{
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   char *dir = (char*)malloc(2 * PATH_MAX_LENGTH);
   if (len)
      moved[0] = '\0';
   if (dir && save_backups_dir(dir, PATH_MAX_LENGTH, path))
      result = content_auto_state_move_into(dir, path, held, moved, len,
            sync);
   if (     result != SAVE_BACKUP_MADE && dir
         && save_backups_recovery_dir(dir, PATH_MAX_LENGTH, path, NULL,
            SAVE_BACKUP_NOT_LOADED))
      result = content_auto_state_move_into(dir, path, held, moved, len,
            sync);
   free(dir);
   if (result != SAVE_BACKUP_MADE)
   {
      RARCH_ERR("[State] Could not keep the unloaded \"%s\": not "
            "saving over it.\n", path);
      return false;
   }
   return true;
}

/* Copies @path to the backups, or where no name fits there to its
 * recovery folder. Files only, for any thread. */
static bool content_auto_state_copy_aside(const char *path, bool sync)
{
   enum save_backup_result result = SAVE_BACKUP_FAILED;
   char *dir = (char*)malloc(PATH_MAX_LENGTH);
   if (dir && save_backups_dir(dir, PATH_MAX_LENGTH, path))
      result = save_backups_copy_to(dir, path, NULL,
            SAVE_BACKUP_PREVIOUS_SESSION, NULL, 0, sync);
   if (     result == SAVE_BACKUP_FAILED && dir
         && save_backups_recovery_dir(dir, PATH_MAX_LENGTH, path, NULL,
            SAVE_BACKUP_PREVIOUS_SESSION))
      result = save_backups_copy_to(dir, path, NULL,
            SAVE_BACKUP_PREVIOUS_SESSION, NULL, 0, sync);
   free(dir);
   return result != SAVE_BACKUP_FAILED;
}

/* @path holds @data: size first, then bytes. */
static bool content_auto_state_same(const char *path, const void *data,
      size_t len)
{
#if defined(HAVE_COMPRESSION)
   return rzipstream_matches_buf(path, data, len);
#else
   return filestream_matches_buf(path, data, len);
#endif
}

/* With auto load on, an .auto that is not the session's (its load was
 * skipped or failed, or an undo let go of it) goes to the backups before
 * the first write over it: held as @held, or moved as @moved. @data is
 * the state about to be written. */
static bool content_auto_state_set_aside(const char *path, const void *data,
      size_t data_len, unsigned *held, char *moved, size_t len, bool sync)
{
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings        = config_get_ptr();

   if (     !runloop_st->auto_state_owned
         && (   runloop_st->auto_state_wanted
             || settings->bools.savestate_auto_load)
         && path_is_valid(path)
         && !content_auto_state_move_aside(path, held, moved, len, sync))
      return false;
   runloop_st->auto_state_owned = true;
   /* A load the core reported and ignored leaves the old one only on
    * disk: a copy before the session's first automatic save over it,
    * unless it holds that state */
   if (     !runloop_st->auto_state_kept
         && !content_auto_state_same(path, data, data_len)
         && !content_auto_state_copy_aside(path, sync))
   {
      RARCH_ERR("[State] Could not keep \"%s\": not saving over it.\n",
            path);
      return false;
   }
   runloop_st->auto_state_kept  = true;
   return true;
}

/* A close or interval Auto save not written, the old .auto kept: at a
 * close @data, the new one, goes to a recovery file. Shown once a
 * session, and at each close. */
static void content_auto_state_failed(const char *path, const void *data,
      size_t len, bool closing)
{
   char msg[256];
   unsigned waiting = runloop_state_get_ptr()->notices.count;
   char *rec = NULL;
   bool made = false;
   if (     closing
         && (rec = (char*)malloc(PATH_MAX_LENGTH))
         && save_backups_recover(rec, PATH_MAX_LENGTH, path, data, len,
               true))
   {
      enum save_backups_place place = save_backups_place_of(rec);
      made = true;
      RARCH_WARN("[State] Unsaved progress: \"%s\".\n", rec);
      /* No full path: just the folder's name */
      if (!save_backups_place_dir(rec, PATH_MAX_LENGTH, path, place,
               false))
         strlcpy(rec, place == SAVE_BACKUPS_PLACE_COPIES
               ? SAVE_BACKUPS_DIR : SAVE_BACKUPS_RECOVERY_DIR,
               PATH_MAX_LENGTH);
   }
   if (auto_state_failure_shown && !closing)
   {
      free(rec);
      return;
   }
   auto_state_failure_shown = true;
   snprintf(msg, sizeof(msg), msg_hash_to_str(made
            ? MSG_STATE_WRITE_RECOVERED : MSG_SAVE_WRITE_FAILED),
         path_basename(path), made ? rec : "");
   free(rec);
   /* As save_file_notice_in() */
   runloop_msg_queue_push(msg, strlen(msg), made ? 1 : 2, 180,
         !waiting || (!made && waiting == RUNLOOP_NOTICE_CAPACITY), NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
}

/* The close's Auto save (@closing: synced) or the interval's. A
 * blocking write, not a task. */
static bool content_auto_state_write(const char *path, bool closing)
{
   size_t _len;
   int _close_ret;
   unsigned held        = 0;
   settings_t *settings = config_get_ptr();
   void *serial_data    = NULL;
   intfstream_t *file   = NULL;
   char *moved          = NULL;
   const char *suffix   = AUTO_STATE_TMP_SUFFIX;
   char tmp_path[PATH_MAX_LENGTH];

   if (core_session_pending())
      return false;

   if (     !runloop_state_get_ptr()->auto_state_bypass
         && !core_info_current_supports_savestate())
   {
      RARCH_LOG("[State] %s\n",
            msg_hash_to_str(MSG_CORE_DOES_NOT_SUPPORT_SAVESTATES));
      return false;
   }

   /* sized as it is written: the core is asked for its size once */
   serial_data = content_get_serialized_data(&_len);
   if (!serial_data)
      return false;

   /* Write to "<path>.auto.tmp" and move it into place, so a crash or
    * power loss mid-save leaves the previous state intact. */
   if (!(file = content_open_state_tmp(tmp_path, sizeof(tmp_path), path,
         &suffix,
#if defined(HAVE_COMPRESSION)
         settings->bools.savestate_file_compression,
#else
         false,
#endif
         RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
      goto failed;

   if (_len != (size_t)intfstream_write(file, serial_data, _len))
   {
      intfstream_close(file);
      free(file);
      filestream_delete(tmp_path);
      goto failed;
   }

   /* A failed close (rzip's last chunk, a full disk) is a failed save. */
   _close_ret = intfstream_close(file);
   free(file);

   /* No room to record a move: one could not be put back. At a close
    * the new one is synced before the old one moves, as Save State. */
   moved = (char*)calloc(1, PATH_MAX_LENGTH);
   if (     _close_ret == 0
         && (   !moved
             || (closing && !content_sync_file(tmp_path))
             || !content_auto_state_set_aside(path, serial_data, _len,
               &held, moved, PATH_MAX_LENGTH, closing)))
      _close_ret = -1;
   /* Kept for a recovery file at a close only */
   if (!closing)
   {
      free(serial_data);
      serial_data = NULL;
   }
   if (!content_finish_state_tmp(path, tmp_path, suffix, _close_ret == 0,
            closing))
   {
      /* The old one back in its slot, the new one gone */
      if (held || (moved && *moved))
      {
         content_auto_state_unhold(path, held, moved);
         if (path_is_valid(path))
            filestream_delete(tmp_path);
      }
      free(moved);
      goto failed;
   }
   free(moved);
   free(serial_data);
   if (held)
      content_auto_state_keep(path);
   content_save_written();
   runloop_savestate_files_changed();

#ifdef HAVE_SCREENSHOTS
   if (settings->bools.savestate_thumbnail_enable)
   {
      const char *dir_screenshot = settings->paths.directory_screenshot;
      bool validfb = video_driver_cached_frame_is_hw_render();

      if (!take_screenshot(dir_screenshot, path, true, validfb, false,
               false))
         content_drop_thumbnail(path, false);
   }
#endif
   return true;

failed:
   content_auto_state_failed(path, serial_data, _len, closing);
   free(serial_data);
   runloop_savestate_files_changed();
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
bool content_auto_save_state(const char *path)
{
   return content_auto_state_write(path, true);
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
      undo_load_auto     = false;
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

   strlcpy(undo_save_last_path, path, sizeof(undo_save_last_path));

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
   /* Nothing backs up the file this replaces: the buffer is older */
   undo_save_buf.path[0] = '\0';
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

   if (!(task = state_task_new()))
      goto error;
   state = (save_task_state_t*)task->state;

   strlcpy(state->path, path, sizeof(state->path));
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
   {
      load_state_tasks_pending++;
   }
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
   undo_load_auto         = false;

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
   auto_state_failure_shown   = false;
}

bool content_undo_load_buf_is_empty(void)
{
   return undo_load_buf.data == NULL || undo_load_buf.size == 0;
}

bool content_undo_save_buf_is_empty(void)
{
   return undo_save_buf.data == NULL || undo_save_buf.size == 0
      || !string_is_equal(undo_save_buf.path, undo_save_last_path);
}

bool content_undo_save_buf_in_use(void)
{
   const save_task_state_t *state;
   for (state = state_tasks_pending; state; state = state->next)
      if (state->flags & (SAVE_TASK_FLAG_LOAD_TO_BACKUP_BUFF
               | SAVE_TASK_FLAG_UNDO_SAVE))
         return true;
   return false;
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
   size_t num_blocks         = 0;
   struct sram_block *blocks = NULL;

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

   content_flush_saves_before_load(
         !config_get_ptr()->bools.block_sram_overwrite, true);

   blocks = content_backup_sram(&num_blocks);

   /* Same discontinuity as a load from disk, so the same bracket. See
    * audio_driver_jump_fade_begin(). */
   ramped = audio_driver_jump_fade_begin();

   /* Backup the current state so we can undo this load */
   content_save_state("RAM", false);

   ret = content_deserialize_state(ram_buf.state_buf.data, ram_buf.state_buf.size);
   event_save_items_back_put(ret);

   audio_driver_jump_fade_end(ramped);

   content_restore_sram(blocks, num_blocks);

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

void content_ram_state_recover(const char *path)
{
   content_auto_state_failed(path, ram_buf.state_buf.data,
         ram_buf.state_buf.size, true);
   ram_buf.to_write_file = false;
}

/**
 * content_ram_state_to_file:
 * @path             : path of RAM state that shall be written to.
 * @sync             : synced, as at a close.
 *
 * Save a RAM state from memory to disk.
 *
 * @return true if successful, false otherwise.
 **/
bool content_ram_state_to_file(const char *path, bool sync)
{
   if (     path
         && ram_buf.state_buf.data
         && ram_buf.to_write_file)
   {
      /* Write via a temporary file, so a crash or power loss mid-save
       * leaves the previous file intact instead of a truncated one. */
      bool written       = false;
      unsigned held      = 0;
      char *moved        = NULL;
      /* As Save State: an .auto the session does not own is kept first */
      bool aside         = !runloop_state_get_ptr()->auto_state_owned
         && content_is_auto_state(path);
      const char *suffix = RAM_STATE_TMP_SUFFIX;
      char tmp_path[PATH_MAX_LENGTH];
      intfstream_t *file = content_open_state_tmp(tmp_path,
            sizeof(tmp_path), path, &suffix,
#if defined(HAVE_COMPRESSION)
            config_get_ptr()->uints.save_file_compression
               != SAVE_FILE_COMPRESSION_OFF,
#else
            false,
#endif
            RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK);
      if (file)
      {
         written = intfstream_write(file, ram_buf.state_buf.data,
               ram_buf.state_buf.size) == (int64_t)ram_buf.state_buf.size;
         if (intfstream_close(file) != 0)
            written = false;
         free(file);
         if (written && sync && !content_sync_file(tmp_path))
            written = false;
         /* No room to record a move: one could not be put back */
         if (     written && aside && path_is_valid(path)
               && (   !(moved = (char*)calloc(1, PATH_MAX_LENGTH))
                   || !content_auto_state_move_aside(path, &held, moved,
                     PATH_MAX_LENGTH, sync)))
            written = false;
         if (!content_finish_state_tmp(path, tmp_path, suffix, written,
                  sync))
         {
            /* The old one back in its slot, the new one gone */
            if (held || (moved && *moved))
            {
               content_auto_state_put_back(path, held, moved);
               if (path_is_valid(path))
                  filestream_delete(tmp_path);
            }
            written = false;
         }
         free(moved);
         runloop_savestate_files_changed();
      }

      if (written)
      {
         if (aside)
         {
            runloop_state_get_ptr()->auto_state_owned = true;
            runloop_state_get_ptr()->auto_state_kept  = true;
            if (held)
               content_auto_state_keep(path);
         }
         goto success;
      }
   }

   return false;

success:
   ram_buf.to_write_file = false;
   content_save_written();
#ifdef HAVE_SCREENSHOTS
   if (config_get_ptr()->bools.savestate_thumbnail_enable)
      content_drop_thumbnail(path, true);
#endif
   return true;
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
   runloop_state_t *runloop_st = runloop_state_get_ptr();
   settings_t *settings = config_get_ptr();
   unsigned savestate_automatic_interval =
      settings->uints.savestate_automatic_interval;

   /* Return early if automatic savestate is disabled,
      safety checks already happen in content_auto_save_state() */
   if (savestate_automatic_interval == 0)
      return false;

   /* Held: the session loaded no state to save over */
   if (runloop_state_get_ptr()->save_load_hold)
      return false;

   /* The interval counts from the auto-load, run or skipped */
   if (     !runloop_st->auto_state_save_ready
         || !runloop_st->auto_state_interval_started)
   {
      runloop_st->auto_state_interval_started = true;
      last_savestate_automatic_time           = now_us;
      return false;
   }

   /* Check how long since last autosavestate, against the clock the
    * frame already read - no time() call of its own per frame. */
   if ((now_us - last_savestate_automatic_time)
         < (retro_time_t)savestate_automatic_interval * 1000000)
      return false;

   /* A state save still writing may land after this one and replace
    * it, and a load may hold the .auto open: the next frame tries
    * again */
   if (     content_save_state_in_progress(NULL)
         || content_load_state_in_progress(NULL))
      return false;
   
   /* Generate the savestate path */
   if (!runloop_get_savestate_path(savestate_path, 
                                          sizeof(savestate_path), -1))
   {
      RARCH_WARN("[State] %s\n",
            msg_hash_to_str(MSG_FAILED_TO_SAVE_STATE_TO));
      return false;
   }
   
   /* Nor while a save to this slot is written: the next frame asks
    * again */
   if (content_state_file_in_use(savestate_path))
      return false;

   /* Trigger the savestate */
   RARCH_LOG("[State] %s (automatic) to \"%s\".\n",
         msg_hash_to_str(MSG_SAVING_STATE),
         savestate_path);
   
   /* Update the last savestate time, rinse/repeat */
   last_savestate_automatic_time = now_us;
   
   return content_auto_state_write(savestate_path, false);
}
