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

#ifdef HAVE_BSV_MOVIE
#include <stdint.h>
#include <stdlib.h>
#include <sys/types.h>
#include <string.h>
#include <time.h>
#include <time/rtime.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <retro_atomic.h>
#include <retro_endianness.h>
#include <string/stdstring.h>

#ifdef _WIN32
#include <direct.h>
#include <encodings/utf.h>
#include <stdio.h>
#include <wchar.h>
#else
#include <unistd.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include "../msg_hash.h"
#include "../verbosity.h"
#include "../core.h"
#include "../content.h"
#include "../runloop.h"
#include "tasks_internal.h"
#include "../input/input_driver.h"
#include "../input/bsv/bsvmovie.h"
#ifdef HAVE_NETWORKING
#include "../network/netplay/netplay.h"
#endif

#ifdef HAVE_STATESTREAM
#if DEBUG
#include "input/bsv/uint32s_index.h"
#endif

#define REPLAY_DEFAULT_COMMIT_INTERVAL 4
#define REPLAY_DEFAULT_COMMIT_THRESHOLD 2

/* Superblock and block sizes for incremental savestates. */
#define DEFAULT_SUPERBLOCK_SIZE 16  /* measured in blocks */
#define DEFAULT_BLOCK_SIZE      16384 /* measured in bytes  */

#define SMALL_STATE_THRESHOLD (1<<20) /* states < 1MB are "small" and are tuned differently */
#define SMALL_SUPERBLOCK_SIZE 16  /* measured in blocks */
#define SMALL_BLOCK_SIZE      128 /* measured in bytes  */

#endif

/* Forward declaration */
bool content_load_state_in_progress(void* data);

/* The name of the file being recorded to, hashed, or 0. Set before the
 * file is made and until it is closed. */
static retro_atomic_int_t movie_recorded_name;

/* Never 0. In any case, as content_savefile_is_live() compares: a file
 * taken for the one recorded to is left for the next sync. */
static int movie_name_hash(const char *path)
{
   uint32_t    hash = 5381;
   const char *name = path_basename_nocompression(path);
   for (; *name; name++)
      hash = hash * 33 + (uint32_t)TOLOWER((unsigned char)*name);
   return (int)(hash | 1);
}

bool movie_is_recorded_to(const char *path)
{
   int name = retro_atomic_load_acquire_int(&movie_recorded_name);
   return name && path && *path && name == movie_name_hash(path);
}

/* Private functions */

static bool bsv_movie_init_playback(bsv_movie_t *handle, const char *path)
{
   int64_t identifier;
   uint32_t state_size         = 0;
   uint32_t header[REPLAY_HEADER_LEN] = {0};
   uint64_t header_size = REPLAY_HEADER_LEN_BYTES;
   uint32_t vsn                = 0;
   /* Playback only reads the replay, so it is mapped where the platform
    * maps files: frame reads copy from the mapping instead of going
    * through stdio's buffer, and a checkpoint is decoded where the
    * mapping holds it (bsv_movie_load_checkpoint).  smb:// and nfs://
    * replays are read as before; a file whose mapping fails is read
    * through its descriptor. */
   intfstream_t *file          = intfstream_open_file(path,
         RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS);

   if (!file)
   {
      RARCH_ERR("[Replay] Could not open replay file for playback: \"%s\".\n", path);
      return false;
   }

   handle->file              = file;
   handle->playback          = true;

   intfstream_read(handle->file, header, sizeof(uint32_t) * REPLAY_HEADER_LEN);
   if (swap_if_big32(header[REPLAY_HEADER_MAGIC_INDEX]) != REPLAY_MAGIC)
   {
      RARCH_ERR("[Replay] %s : %s : magic %d vs %d \n", msg_hash_to_str(MSG_MOVIE_FILE_IS_NOT_A_VALID_REPLAY_FILE), path, swap_if_big32(header[REPLAY_HEADER_MAGIC_INDEX]), REPLAY_MAGIC);
      return false;
   }
   vsn                = swap_if_big32(header[REPLAY_HEADER_VERSION_INDEX]);
   if (vsn > REPLAY_FORMAT_VERSION)
   {
      RARCH_ERR("[Replay] %s : vsn %d vs %d\n", msg_hash_to_str(MSG_MOVIE_FILE_IS_NOT_A_VALID_REPLAY_FILE), vsn, REPLAY_FORMAT_VERSION);
      return false;
   }
   if (vsn < 2)
      header_size = REPLAY_HEADER_V0V1_LEN_BYTES;
   handle->version    = vsn;

   state_size         = swap_if_big32(header[REPLAY_HEADER_STATE_SIZE_INDEX]);
   memcpy(&identifier, header + REPLAY_HEADER_IDENTIFIER_INDEX, sizeof(identifier));
   handle->identifier = swap_if_big64(identifier);

   handle->min_file_pos = header_size + state_size;
   return bsv_movie_reset_playback(handle);
}

/* A cloud sync may still have the previous recording mapped. Give
 * the new recording its own file instead of truncating the old one. */
static intfstream_t *bsv_record_open(const char *path)
{
   unsigned mode = RETRO_VFS_FILE_ACCESS_WRITE | RETRO_VFS_FILE_ACCESS_READ;
#if defined(_WIN32) && !defined(_XBOX) && !defined(LEGACY_WIN32) && !defined(__WINRT__)
   /* DeleteFile can leave the name pending until all readers close.
    * _wrename never overwrites an unrelated sibling. */
   if (!strstr(path, "://") && filestream_exists(path))
   {
      static const wchar_t suffix[] = L".previous0";
      intfstream_t *file = NULL;
      wchar_t *old_path = utf8_to_utf16_string_alloc(path);
      size_t len = old_path ? wcslen(old_path) : 0;
      wchar_t *aside = (wchar_t*)malloc(len * sizeof(*aside) + sizeof(suffix));
      if (old_path && aside)
      {
         unsigned i;
         memcpy(aside, old_path, len * sizeof(*aside));
         memcpy(aside + len, suffix, sizeof(suffix));
         for (i = 0; i < 10; i++)
         {
            aside[len + ARRAY_SIZE(suffix) - 2] = (wchar_t)(L'0' + i);
            if (_wrename(old_path, aside) == 0)
            {
               file = intfstream_open_file(path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
               if (file)
                  _wremove(aside);
               else
                  _wrename(aside, old_path);
               break;
            }
         }
      }
      free(aside);
      free(old_path);
      return file;
   }
#endif
   filestream_delete(path);
   return intfstream_open_file(path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

static bool bsv_movie_init_record(
      bsv_movie_t *handle, const char *path)
{
   size_t info_size;
   int64_t t                    = (int64_t)time(NULL);
   int64_t time_lil             = swap_if_big64(t);
   uint32_t state_size          = 0;
   uint32_t header[REPLAY_HEADER_LEN]  = {0};
   intfstream_t *file           = NULL;
   settings_t *settings         = config_get_ptr();
#ifdef HAVE_STATESTREAM
   bool is_small                = false;
   uint32_t superblock_size;
   uint32_t block_size;
#endif

#ifdef HAVE_NETWORKING
   if (!netplay_bsv_movie_init(handle))
      return false;
#endif
   file = bsv_record_open(path);

   if (!file)
   {
      RARCH_ERR("[Replay] Could not open replay file for recording: \"%s\".\n", path);
      return false;
   }

   handle->file             = file;
   handle->version          = REPLAY_FORMAT_VERSION;
#ifdef HAVE_STATESTREAM
   handle->commit_interval  = REPLAY_DEFAULT_COMMIT_INTERVAL;
   handle->commit_threshold = REPLAY_DEFAULT_COMMIT_THRESHOLD;
#endif
   handle->checkpoint_compression = REPLAY_CHECKPOINT2_COMPRESSION_NONE;
   if (settings->bools.savestate_file_compression)
#ifdef HAVE_RZSTD
      handle->checkpoint_compression = REPLAY_CHECKPOINT2_COMPRESSION_ZSTD;
#elif defined(HAVE_ZLIB)
      handle->checkpoint_compression = REPLAY_CHECKPOINT2_COMPRESSION_ZLIB;
#else
      {}
#endif

   header[REPLAY_HEADER_MAGIC_INDEX] = swap_if_big32(REPLAY_MAGIC);
   header[REPLAY_HEADER_VERSION_INDEX] = swap_if_big32(handle->version);
   /* Left at zero.  This field has only ever been written, never read:
    * nothing checks a replay's stored CRC against the content it is
    * being played back against, here or anywhere else.  Filling it in
    * meant calling content_get_crc, which for a core using
    * need_fullpath reads the entire disc image from disk - a full read
    * to populate a header field no code consults.
    *
    * If replay playback is ever taught to verify its content, this is
    * where the value goes back, and it should be taken from whatever
    * the frontend already has rather than forcing a read. */
   header[REPLAY_HEADER_CRC_INDEX] = 0;

   info_size                = core_serialize_size();
   state_size               = (unsigned)info_size;
#ifdef HAVE_STATESTREAM
   is_small                 = info_size < SMALL_STATE_THRESHOLD;
   superblock_size          = is_small ? SMALL_SUPERBLOCK_SIZE : DEFAULT_SUPERBLOCK_SIZE;
   block_size               = is_small ? SMALL_BLOCK_SIZE : DEFAULT_BLOCK_SIZE;
#endif
   header[REPLAY_HEADER_STATE_SIZE_INDEX]      = 0; /* Will fill this in later */
   header[REPLAY_HEADER_FRAME_COUNT_INDEX]     = 0;
#ifdef HAVE_STATESTREAM
   header[REPLAY_HEADER_BLOCK_SIZE_INDEX]      = swap_if_big32(block_size);
   header[REPLAY_HEADER_SUPERBLOCK_SIZE_INDEX] = swap_if_big32(superblock_size);
   header[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX] = swap_if_big32(
        (((uint32_t)handle->commit_interval) << 24)
      | ((uint32_t)handle->commit_threshold << 16)
      | (((uint32_t)handle->checkpoint_compression) << 8));
#else
   header[REPLAY_HEADER_BLOCK_SIZE_INDEX]      = 0;
   header[REPLAY_HEADER_SUPERBLOCK_SIZE_INDEX] = 0;
   header[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX] = 0;
#endif
   handle->identifier       = t;
   memcpy(header + REPLAY_HEADER_IDENTIFIER_INDEX, &time_lil, sizeof(time_lil));
   intfstream_write(handle->file, header, REPLAY_HEADER_LEN_BYTES);

#ifdef HAVE_STATESTREAM
   handle->superblocks      = uint32s_index_new(superblock_size, handle->commit_interval, handle->commit_threshold);
   handle->blocks           = uint32s_index_new(block_size/4, handle->commit_interval, handle->commit_threshold);
   if (!handle->superblocks || !handle->blocks)
      return false;
#endif
   /* Netplay writes its first confirmed state instead. */
   if (state_size && !BSV_MOVIE_IS_NETPLAY(handle))
      return bsv_movie_reset_recording(handle);
   
   handle->min_file_pos = sizeof(header);

   return true;
}

void bsv_movie_free(bsv_movie_t *handle)
{
#ifdef HAVE_STATESTREAM
   unsigned i;
#endif
   intfstream_close(handle->file);
   free(handle->file);

   free(handle->frame_pos);

#ifdef HAVE_STATESTREAM
   if (handle->enc_checkpoints || handle->dec_checkpoints)
      RARCH_DBG("[STATESTREAM] %u checkpoints encoded: %u blocks (%u reused,"
            " %u skipped after %u compares, %u hashed), %u superblocks"
            " (%u reused), %u KB in, %u KB out; %u decoded.\n",
            handle->enc_checkpoints, handle->enc_blocks,
            handle->enc_reused_blocks, handle->enc_skipped_blocks,
            handle->enc_memcmps, handle->enc_hashes,
            handle->enc_superblocks, handle->enc_reused_superblocks,
            (unsigned)(handle->enc_bytes_in / 1024),
            (unsigned)(handle->enc_bytes_out / 1024),
            handle->dec_checkpoints);
   for (i = 0; i < 2; i++)
   {
      if (!handle->mem_stream[i])
         continue;
      intfstream_close(handle->mem_stream[i]);
      free(handle->mem_stream[i]);
   }
   uint32s_index_free(handle->superblocks);
   uint32s_index_free(handle->blocks);
   free(handle->superblock_seq);
#endif
   if (handle->last_save)
      free(handle->last_save);
   if (handle->cur_save)
      free(handle->cur_save);
   free(handle->ckpt_scratch[0]);
   free(handle->ckpt_scratch[1]);
   free(handle->ckpt_scratch[2]);

   free(handle);
}

static bsv_movie_t *bsv_movie_init_internal(const char *path, enum rarch_movie_type type)
{
   size_t *frame_pos   = NULL;
   bsv_movie_t *handle = (bsv_movie_t*)calloc(1, sizeof(*handle));

   if (!handle)
      return NULL;

   /* Just pick something really large
    * ~1 million frames rewind should do the trick. */
   if (!(frame_pos = (size_t*)calloc((1 << 20), sizeof(size_t))))
      goto error;

   handle->frame_pos       = frame_pos;
   handle->frame_mask      = (1 << 20) - 1;
   handle->write_end       = UINT64_MAX;

   if (type == RARCH_MOVIE_PLAYBACK)
   {
      if (!bsv_movie_init_playback(handle, path))
         goto error;
   }
   else if (!bsv_movie_init_record(handle, path))
      goto error;

   handle->frame_pos[0]    = handle->min_file_pos;

   return handle;

error:
   /* The playback init path reads the first checkpoint and the first
    * frame's events before the handle is installed.  On a short read
    * those readers set BSV_FLAG_MOVIE_END on the global input state,
    * but the handle is freed here and never enqueued, so the PLAYBACK
    * flag is never set alongside it.  Left behind, MOVIE_END makes the
    * run loop issue CMD_EVENT_PAUSE after every frame while
    * movie_stop() has no PLAYBACK/RECORDING flag to clear it through:
    * a permanent pause that survives Close Content and only ends with
    * a process restart (#19622).  A handle that failed to initialise
    * must not leave any flag behind. */
   input_state_get_ptr()->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_END;
   if (handle)
   {
      bool begun = handle->file && type == RARCH_MOVIE_RECORD;
      bsv_movie_free(handle);
      /* The start of one, with no frame to play */
      if (begun)
         filestream_delete(path);
   }
   return NULL;
}

static bool bsv_movie_start_record(input_driver_state_t * input_st, char *path)
{
   size_t _len;
   char msg[128];
   bsv_movie_t *state              = NULL;
   const char *_msg                = NULL;

   /* this should trigger a start recording task which on failure or
      success prints a message and on success sets the
      input_st->bsv_movie_state_handle. */
   retro_atomic_store_release_int(&movie_recorded_name, movie_name_hash(path));
   if (!(state = bsv_movie_init_internal(path, RARCH_MOVIE_RECORD)))
   {
      const char *_msg = msg_hash_to_str(MSG_FAILED_TO_START_MOVIE_RECORD);
      retro_atomic_store_release_int(&movie_recorded_name, 0);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      RARCH_ERR("[Replay] %s\n", _msg);
      return false;
   }

   bsv_movie_enqueue(input_st, state, BSV_FLAG_MOVIE_RECORDING);
   _msg  = msg_hash_to_str(MSG_STARTING_MOVIE_RECORD_TO);
   _len  = strlcpy(msg, _msg, sizeof(msg));
   _len += snprintf(msg + _len, sizeof(msg) - _len, " \"%s\".", path);
   runloop_msg_queue_push(msg, _len, 2, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   RARCH_LOG("[Replay] %s \"%s\".\n", _msg, path);

   return true;
}

static bool bsv_movie_start_playback(input_driver_state_t *input_st, char *path)
{
   bsv_movie_t *state                       = NULL;
   const char *_msg                         = NULL;
   /* This should trigger a start playback task which on failure or
      success prints a message and on success sets the
      input_st->bsv_movie_state_handle. */
   if (!(state = bsv_movie_init_internal(path, RARCH_MOVIE_PLAYBACK)))
   {
      /* This runs from the task callback, after CMD_EVENT_PLAY_REPLAY
       * has already returned success, so the command's own failure
       * message never fires for an unreadable file.  Tell the user
       * here, as the record path does. */
      _msg = msg_hash_to_str(MSG_FAILED_TO_LOAD_MOVIE_FILE);
      runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
            MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
      RARCH_ERR("[Replay] %s: \"%s\".\n", _msg, path);
      return false;
   }

   bsv_movie_enqueue(input_st, state, BSV_FLAG_MOVIE_PLAYBACK);
   _msg = msg_hash_to_str(MSG_STARTING_MOVIE_PLAYBACK);

   runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   RARCH_LOG("[Replay] %s\n", _msg);

   return true;
}


/* Task infrastructure (also private) */

/* Future: replace stop functions with tasks that do the same. then
   later we can replace the start_record/start_playback flags and
   remove the entirety of input_driver_st bsv_state, which is only
   needed due to mixing sync and async during initialization. */
typedef struct
{
   struct bsv_state bsv;
   retro_task_callback_t cb; /* the caller's */
} moviectl_task_state_t;

/* True from the push of a playback-start task until its main-thread
 * callback has installed the replay handle.
 *
 * A flag rather than a task_queue_find() for the same reason the
 * state-load equivalent is one: the unthreaded gather lifts every
 * running task off the queue before invoking any handler, so a
 * finder can report "nothing in flight" while the task is sitting in
 * that pass, and the threaded gather has a narrower version of the
 * same window between a worker finishing and its callback running.
 * The flag transitions strictly on the main thread. */
static bool movie_playback_start_pending = false;

bool movie_playback_start_in_progress(void *data)
{
   return movie_playback_start_pending;
}

static void task_moviectl_playback_handler(retro_task_t *task)
{
   uint8_t flg;
   /* trivial handler */
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   flg = task_get_flags(task);
   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   task_set_data(task, task->state);
   task->state = NULL;
}

static void moviectl_start_playback_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
  moviectl_task_state_t *state   = (moviectl_task_state_t *)task_data;
  input_driver_state_t *input_st = input_state_get_ptr();
  int64_t id                     = 0;
  char id_str[24];
  movie_playback_start_pending   = false;
  input_st->bsv_movie_state      = state->bsv;
  if (   bsv_movie_start_playback(input_st, state->bsv.movie_start_path)
      && input_st->bsv_movie_state_next_handle)
     id = input_st->bsv_movie_state_next_handle->identifier;
  snprintf(id_str, sizeof(id_str), "%lld", (long long)id);
  if (state->cb)
     state->cb(task, id_str, user_data, error ? error
           : id ? NULL : msg_hash_to_str(MSG_FAILED_TO_LOAD_MOVIE_FILE));
}

static void task_moviectl_record_handler(retro_task_t *task)
{
   uint8_t flg;
   /* Hang on until the state is loaded */
   if (content_load_state_in_progress(NULL))
      return;

   /* trivial handler */
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   flg = task_get_flags(task);
   if (!task_get_error(task) && ((flg & RETRO_TASK_FLG_CANCELLED) > 0))
      task_set_error(task, strdup("Task canceled"));

   task_set_data(task, task->state);
   task->state = NULL;
}

static void moviectl_start_record_cb(retro_task_t *task,
      void *task_data,
      void *user_data, const char *error)
{
  moviectl_task_state_t *state   = (moviectl_task_state_t *)task_data;
  input_driver_state_t *input_st = input_state_get_ptr();
  bool started;
  input_st->bsv_movie_state      = state->bsv;
  started = bsv_movie_start_record(input_st, state->bsv.movie_start_path);
  if (state->cb)
     state->cb(task, state->bsv.movie_start_path, user_data, error ? error
           : started ? NULL : msg_hash_to_str(MSG_FAILED_TO_START_MOVIE_RECORD));
}

/* Public functions */

/* In the future this should probably be a deferred task as well */
bool movie_stop_playback(input_driver_state_t *input_st)
{
   const char *_msg = NULL;
   /* Checks if movie is being played back. */
   if (!(input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK))
      return false;
#ifdef HAVE_STATESTREAM
#if DEBUG
   RARCH_DBG("[Replay] superblock histogram\n");
   uint32s_index_print_count_data(input_st->bsv_movie_state_handle->superblocks);
   RARCH_DBG("[Replay] block histogram\n");
   uint32s_index_print_count_data(input_st->bsv_movie_state_handle->blocks);
#endif
#endif
   _msg = msg_hash_to_str(MSG_MOVIE_PLAYBACK_ENDED);
   runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, false, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_INFO);
   RARCH_LOG("[Replay] %s\n", _msg);

   bsv_movie_deinit_full(input_st);

   input_st->bsv_movie_state.flags &= ~(
         BSV_FLAG_MOVIE_END
         | BSV_FLAG_MOVIE_PLAYBACK);
   return true;
}
/* in the future this should probably be a deferred task as well */
bool movie_stop_record(input_driver_state_t *input_st)
{
   bsv_movie_t *movie = input_st->bsv_movie_state_handle;
   uint32_t frame_count;
   int written;
   const char *_msg;
   /* The record task installs the handle as next_handle; the run loop
    * promotes it on the next frame (bsv_movie_dequeue_next).  Halted
    * before a frame has run - from the menu with the core paused, say
    * - it is still pending, and stopping through the promoted handle
    * alone returned false with the RECORDING flag and the pending
    * handle both left in place: the session was stuck "recording" and
    * every later Record/Play Replay refused.  A pending recording is
    * a recording of zero frames; finish it like any other. */
   if (!movie)
      movie = input_st->bsv_movie_state_next_handle;
   if (!movie)
      return false;
   if (movie->netplay_error)
      RARCH_WARN("[Replay] Netplay recording stopped: %s.\n", movie->netplay_error);
   if ((written = bsv_movie_finish_writes(movie)) < 0)
      RARCH_ERR("[Replay] Could not write the recording.\n");
   else if (!written)
      RARCH_ERR("[Replay] Could not write all of the recording, it ends at frame %u.\n",
            (unsigned)movie->frame_counter);
   /* One that could not be written is told from one that was stopped, and
    * from one of which nothing is kept */
   _msg = msg_hash_to_str(
           (written < 0) ? MSG_FAILED_TO_START_MOVIE_RECORD
         : !written ? MSG_RECORDING_STOPPED_BY_ERROR
         : MSG_MOVIE_RECORD_STOPPED);
   runloop_msg_queue_push(_msg, strlen(_msg), 2, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT, (written > 0)
         ? MESSAGE_QUEUE_CATEGORY_INFO : MESSAGE_QUEUE_CATEGORY_ERROR);
   RARCH_LOG("[Replay] %s\n", _msg);
#ifdef HAVE_STATESTREAM
#if DEBUG
   RARCH_DBG("[Replay] superblock histogram\n");
   uint32s_index_print_count_data(movie->superblocks);
   RARCH_DBG("[Replay] block histogram\n");
   uint32s_index_print_count_data(movie->blocks);
#endif
#endif
   if (movie->frame_counter > UINT32_MAX)
      RARCH_ERR("[Replay] Frame counter too big to fit in 32 bits\n");
   frame_count = swap_if_big32((uint32_t)movie->frame_counter);
   intfstream_seek(movie->file, REPLAY_HEADER_FRAME_COUNT_INDEX*sizeof(uint32_t), SEEK_SET);
   intfstream_write(movie->file, &frame_count, sizeof(uint32_t));
   bsv_movie_deinit_full(input_st);
   /* No frame to play */
   if (written < 0)
      filestream_delete(input_st->bsv_movie_state.movie_start_path);
   retro_atomic_store_release_int(&movie_recorded_name, 0);
   input_st->bsv_movie_state.flags &= ~(
         BSV_FLAG_MOVIE_END
         | BSV_FLAG_MOVIE_RECORDING);
   return true;

}

bool movie_stop(input_driver_state_t *input_st)
{
   task_notify_fire(&input_st->bsv_movie_op, NULL, "The replay stopped.");
   if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK)
      return movie_stop_playback(input_st);
   else if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING)
      return movie_stop_record(input_st);
   /* No movie is active, so nothing above cleared the flags.  Drop a
    * stray MOVIE_END here too: the run loop pauses every frame while
    * it is set, and this is also what Close Content calls, so it must
    * not carry the flag into the next content. */
   input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_END;
   if (input_st->bsv_movie_state_handle)
      RARCH_ERR("[Replay] Didn't really stop movie!\n");
   return true;
}

bool movie_start_playback(input_driver_state_t *input_st, char *path)
{
   return movie_start_playback_notify(input_st, path, NULL, NULL);
}

bool movie_start_playback_notify(input_driver_state_t *input_st, char *path,
      retro_task_callback_t cb, void *user_data)
{
  retro_task_t *task;
  moviectl_task_state_t *state;

  if (filestream_exists(path) && (task = task_init_with_state(sizeof(*state))))
  {
     state = (moviectl_task_state_t*)task->state;
     state->bsv                    = input_st->bsv_movie_state;
     state->cb                     = cb;
     strlcpy(state->bsv.movie_start_path, path, sizeof(state->bsv.movie_start_path));
     task->type                    = TASK_TYPE_NONE;
     task->handler                 = task_moviectl_playback_handler;
     task->callback                = moviectl_start_playback_cb;
     task->user_data               = user_data;
     task->title                   = strdup(msg_hash_to_str(MSG_STARTING_MOVIE_PLAYBACK));

     movie_playback_start_pending  = true;

     if (task_queue_push(task))
        return true;

     /* Refused: no callback will run for this task. */
     movie_playback_start_pending  = false;
     task_free_title(task);
     free(task);
  }

   return false;
}

bool movie_start_record(input_driver_state_t *input_st, char*path)
{
   return movie_start_record_notify(input_st, path, NULL, NULL);
}

bool movie_start_record_notify(input_driver_state_t *input_st, char *path,
      retro_task_callback_t cb, void *user_data)
{
   const char *_msg              = msg_hash_to_str(MSG_STARTING_MOVIE_RECORD_TO);
   retro_task_t *task = task_init_with_state(sizeof(moviectl_task_state_t));

   if (task)
   {
      moviectl_task_state_t *state = (moviectl_task_state_t*)task->state;
      char msg[128];
      state->bsv                 = input_st->bsv_movie_state;
      state->cb                  = cb;
      strlcpy(state->bsv.movie_start_path, path, sizeof(state->bsv.movie_start_path));

      snprintf(msg, sizeof(msg), "%s \"%s\".", _msg, path);

      task->type                 = TASK_TYPE_NONE;
      task->handler              = task_moviectl_record_handler;
      /* It waits for a state load to retire, which happens on the main
       * thread, so it looks from there, once per check. */
      task->flags               |= RETRO_TASK_FLG_MAIN_THREAD;
      task->callback             = moviectl_start_record_cb;
      task->user_data            = user_data;

      task->title                = strdup(msg);

      if (task_queue_push(task))
         return true;
      task_free_title(task);
      free(task);
   }

   return false;
}
#endif
