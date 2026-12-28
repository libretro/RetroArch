/**
 *  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU General Public License as published by the Free
 *  Software Foundation, either version 3 of the License, or (at your option)
 *  any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT
 *  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 *  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 *  more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with RetroArch. If not, see <http://www.gnu.org/licenses/>.
 **/

#include "bsvmovie.h"
#include <retro_endianness.h>
#include <stdint.h>
#include "../input_driver.h"
#include "../../retroarch.h"
#include "../../state_manager.h"
#include "../../tasks/task_content.h"
#include "../../libretro-db/rmsgpack.h"
#include "../../verbosity.h"
#ifdef HAVE_STATESTREAM
#include "uint32s_index.h"
#endif
#include <libretro.h>
#include <streams/interface_stream.h>
#ifdef HAVE_CHEEVOS
#include "../../cheevos/cheevos.h"
#endif

#ifdef HAVE_ZLIB
#include <zlib.h>
#endif

#include <encodings/rzstd.h>

#define BSV_IFRAME_START_TOKEN 0x00
/* after START:
   frame counter uint
   state size (uncompressed) uint
   new block and new superblock data (see below)
   superblock seq (see below)
 */
#define BSV_IFRAME_NEW_BLOCK_TOKEN 0x01
/* after NEW_BLOCK:
   index uint
   binary
 */
#define BSV_IFRAME_NEW_SUPERBLOCK_TOKEN 0x02
/* after NEW_SUPERBLOCK:
   index uint
   array of uints
*/
#define BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN 0x03
/* after SUPERBLOCK_SEQ:
   array of uints
   */

/* Later, tokens for pframes */

/* Forward declarations */
void bsv_movie_free(bsv_movie_t*);

#ifdef HAVE_STATESTREAM
int64_t bsv_movie_write_deduped_state(bsv_movie_t *movie, uint8_t *state, size_t state_size, uint8_t *output, size_t output_capacity);
bool bsv_movie_read_deduped_state(bsv_movie_t *movie, uint8_t *encoded, size_t encoded_size);
#endif

/* Skip @n bytes the file says follow.  @n is unsigned and comes from
 * the file: refuse anything past the end of the stream, which also
 * stops a value of 2^63 or more turning into a backwards seek. */
static bool bsv_movie_skip_forward(intfstream_t *file, uint64_t n)
{
   int64_t pos  = intfstream_tell(file);
   int64_t size = intfstream_get_size(file);
   if (pos < 0 || size < pos || n > (uint64_t)(size - pos))
      return false;
   return intfstream_seek(file, (int64_t)n, SEEK_CUR) >= 0;
}

static void bsv_movie_scan_to(bsv_movie_t *movie, int64_t pos)
{
   if (!movie || movie->version == 0)
     return; /* Old movies don't store enough information to fixup the frame counters. */
   while (intfstream_tell(movie->file) < pos
         && bsv_movie_read_next_events(movie, REPLAY_CPBEHAVIOR_UPDATE, false))
   {
      movie->frame_counter += 1;
      movie->frame_pos[movie->frame_counter & movie->frame_mask] = intfstream_tell(movie->file);
   }
}

static bool bsv_movie_seek_to_pos_impl(bsv_movie_t *movie, int64_t pos)
{
   /* TODO/FIXME:
      1. fix under "no previous replay" while recording
      2. fix under "some previous replay" while recording
    */
   int64_t movie_pos;
   if (!movie || movie->version == 0)
      return false;
   movie_pos = intfstream_tell(movie->file);
   if (pos == movie_pos)
      return true;
   /* assume file is at a frame boundary and frame is at a checkpoint boundary. */
   if (pos < movie_pos)
      /* TODO: this could be made more efficient with backrefs if we
         had a way to scan backwards; we wouldn't need to reset to go
         backwards. */
      /* It seems strange, but we want `reset_playback` here and not
         `reset_recording`, even if the movie is in record mode. This
         is because we don't want to re-serialize the initial state or
         whatever and act "as if" we just started recording. */
      bsv_movie_reset_playback(movie);
   if (pos != movie_pos)
      bsv_movie_scan_to(movie, pos);
   return bsv_movie_read_next_events(movie, REPLAY_CPBEHAVIOR_DESERIALIZE, false);
}

static bool bsv_movie_peek_frame_info(bsv_movie_t *movie, uint8_t *token, uint64_t *len)
{
   uint8_t keycount;
   uint16_t event_count;
   uint8_t tok;
   int64_t pos;
   bool ret = false;
   if (!movie || movie->version == 0)
      return false;
   pos = intfstream_tell(movie->file);
   if (movie->version > 1 &&
         intfstream_seek(movie->file, sizeof(uint32_t), SEEK_CUR) < 0)
      goto end;
   if (intfstream_read(movie->file, &keycount, 1) != 1)
      goto end;
   if (!bsv_movie_skip_forward(movie->file, sizeof(bsv_key_data_t)*keycount))
      goto end;
   if (intfstream_read(movie->file, &event_count, 2) != 2)
      goto end;
   event_count = swap_if_big16(event_count);
   if (!bsv_movie_skip_forward(movie->file, sizeof(bsv_input_data_t)*event_count))
      goto end;
   if (intfstream_read(movie->file, &tok, 1) != 1)
      goto end;
   if (len)
   {
      if (tok == REPLAY_TOKEN_CHECKPOINT_FRAME)
      {
         uint64_t state_length;
         if (intfstream_read(movie->file, &(state_length), sizeof(uint64_t)) != sizeof(uint64_t))
            goto end;
         state_length = swap_if_big64(state_length);
         if (!bsv_movie_skip_forward(movie->file, state_length))
            goto end;
      }
      else if (tok == REPLAY_TOKEN_CHECKPOINT2_FRAME)
      {
         uint32_t state_length;
         /* Skip compression, encoding, uncompressed unencoded size, uncompressed encoded size */
         if (intfstream_seek(movie->file, 2+2*sizeof(uint32_t), SEEK_CUR) < 0)
            goto end;
         /* Read compressed encoded size */
         if (intfstream_read(movie->file, &(state_length), sizeof(uint32_t)) != sizeof(uint32_t))
            goto end;
         state_length = swap_if_big32(state_length);
         /* Seek past the state data */
         if (!bsv_movie_skip_forward(movie->file, state_length))
            goto end;
      }
      /* We are already at the end of the frame */
      else if (tok == REPLAY_TOKEN_REGULAR_FRAME) { }
      else
      {
         RARCH_LOG("[Replay] Unrecognized frame token type %c\n", tok);
         goto end;
      }
   }
   ret = true;
 end:
   if (ret)
   {
      if (token)
         *token = tok;
      if (len)
         *len = intfstream_tell(movie->file) - pos;
   }
   if (intfstream_seek(movie->file, pos, SEEK_SET) < 0)
      return false;
   return ret;
}

static bool bsv_movie_skip_to_next_checkpoint_impl(bsv_movie_t *movie)
{
   uint8_t tok;
   uint64_t frame_len;
   int64_t cp_pos = -1, initial_pos;
   if (!movie || movie->version == 0)
      return false;
   initial_pos = intfstream_tell(movie->file);
   /* scan forward until peek shows a checkpoint or checkpoint2 */
   while (cp_pos < 0 && bsv_movie_peek_frame_info(movie, &tok, &frame_len))
   {
      if (     tok == REPLAY_TOKEN_CHECKPOINT_FRAME
            || tok == REPLAY_TOKEN_CHECKPOINT2_FRAME)
         cp_pos = intfstream_tell(movie->file);
      else
         intfstream_seek(movie->file, frame_len, SEEK_CUR);
   }
   /* With none ahead the replay stays where it is */
   intfstream_seek(movie->file, initial_pos, SEEK_SET);
   return cp_pos >= 0 && bsv_movie_seek_to_pos_impl(movie, cp_pos);
}

static bool movie_find_checkpoint_before(bsv_movie_t *movie, int64_t frame,
      bool consider_paused, int64_t *cp_pos_out, int64_t *cp_frame_out)
{
   uint8_t tok;
   uint64_t frame_len;
   bool paused = !!(runloop_get_flags() & RUNLOOP_FLAG_PAUSED) || consider_paused;
   /* Skip to prev would prefer to go back at least 30 frames
      if rewinding when not paused, but won't skip over more
      than one checkpoint while going backwards. */
   const int64_t prev_skip_min_distance    = 30;
   int64_t target_frame = frame, cur_frame = 0;
   int64_t initial_pos, cp_pos = -1, cp_frame = -1;
   int64_t maybe_last_frame = -1, maybe_last_pos = -1;
   if (!movie || movie->version == 0)
      return false;
   initial_pos = intfstream_tell(movie->file);
   /* Find the right checkpoint to jump to.
      In the future, backrefs could be used to make this faster */
   intfstream_seek(movie->file, movie->min_file_pos, SEEK_SET);
   while (cur_frame < target_frame && bsv_movie_peek_frame_info(movie, &tok, &frame_len))
   {
      if (tok == REPLAY_TOKEN_INVALID)
         break;
      if (tok == REPLAY_TOKEN_CHECKPOINT_FRAME || tok == REPLAY_TOKEN_CHECKPOINT2_FRAME)
      {
         if (target_frame - cur_frame >= prev_skip_min_distance || paused)
         {
            cp_pos   = intfstream_tell(movie->file);
            cp_frame = cur_frame;
         }
         else
         {
            if (maybe_last_pos > 0)
            {
               cp_pos   = maybe_last_pos;
               cp_frame = maybe_last_frame;
            }
            maybe_last_pos   = intfstream_tell(movie->file);
            maybe_last_frame = cur_frame;
         }
      }
      cur_frame += 1;
      intfstream_seek(movie->file, frame_len, SEEK_CUR);
   }
   if (cp_pos_out)
      *cp_pos_out = cp_pos;
   if (cp_frame_out)
      *cp_frame_out = cp_frame;
   intfstream_seek(movie->file, initial_pos, SEEK_SET);
   /* Found or not; cp_frame is -1 when there is no checkpoint and 0
    * for one on the first frame. */
   return cp_frame >= 0;
}


/* cur_save with room for @need bytes. Grown, it is replaced rather
 * than copied, and then holds no state. */
static bool bsv_movie_cur_save_fit(bsv_movie_t *handle, size_t need)
{
   if (handle->cur_save && handle->cur_save_cap >= need)
      return true;
   free(handle->cur_save);
   handle->cur_save       = (uint8_t*)malloc(need ? need : 1);
   handle->cur_save_cap   = handle->cur_save ? need : 0;
   handle->cur_save_size  = 0;
   handle->cur_save_valid = false;
   return handle->cur_save != NULL;
}

/* Whether the stream lends the @size bytes at its position, and moves
 * past them; it is left there when it does not. */
static bool bsv_movie_view(intfstream_t *file, uint64_t size,
      const uint8_t **lent)
{
   int64_t got = intfstream_view(file, size, lent);
   if (got == (int64_t)size && *lent)
      return true;
   if (got > 0)
      intfstream_seek(file, -got, SEEK_CUR);
   *lent = NULL;
   return false;
}

/* The raw state of @size bytes at the stream position is the one the
 * core takes next. Where the stream lends it, its place is noted and
 * the core is given it from there (bsv_movie_checkpoint_to_core), with
 * no copy in cur_save; otherwise the caller reads it. */
static bool bsv_movie_lend_checkpoint(bsv_movie_t *handle, uint64_t size)
{
   const uint8_t *lent = NULL;
   int64_t pos         = intfstream_tell(handle->file);
   if (     pos < 0
         || (uint64_t)(size_t)size != size
         || !bsv_movie_view(handle->file, size, &lent))
      return false;
   handle->ckpt_lent_pos  = pos;
   handle->ckpt_lent_size = (size_t)size;
   handle->ckpt_lent      = true;
   return true;
}

/* Hands the core the checkpoint that is ready. A lent one is viewed
 * again where it lies: lent bytes last only until the next call on the
 * stream, so nothing is asked of it until the core has them. */
static bool bsv_movie_checkpoint_to_core(bsv_movie_t *handle)
{
   retro_ctx_serialize_info_t serial_info;
   serial_info.data_const = handle->cur_save;
   serial_info.size       = handle->cur_save_size;
   if (handle->ckpt_lent)
   {
      bool ret;
      const uint8_t *lent = NULL;
      size_t size         = handle->ckpt_lent_size;
      int64_t pos         = intfstream_tell(handle->file);
      handle->ckpt_lent   = false;
      if (     pos < 0
            || intfstream_seek(handle->file, handle->ckpt_lent_pos,
               SEEK_SET) < 0)
         return false;
      serial_info.size = size;
      if (bsv_movie_view(handle->file, size, &lent))
      {
         serial_info.data_const = lent;
         ret = core_unserialize(&serial_info);
      }
      else
      {
         handle->cur_save_valid = false;
         ret =    bsv_movie_cur_save_fit(handle, size)
               && intfstream_read(handle->file, handle->cur_save, size)
                  == (int64_t)size;
         if (ret)
         {
            handle->cur_save_size  = size;
            serial_info.data_const = handle->cur_save;
            ret = core_unserialize(&serial_info);
         }
      }
      intfstream_seek(handle->file, pos, SEEK_SET);
      return ret;
   }
   return core_unserialize(&serial_info);
}

static bool bsv_movie_skip_to_prev_checkpoint_impl(bsv_movie_t *movie)
{
   int64_t cp_pos;
   if (!movie || movie->version == 0)
      return false;
   if (!movie_find_checkpoint_before(movie, movie->frame_counter, false, &cp_pos, NULL))
      return false;
   return bsv_movie_seek_to_pos_impl(movie, cp_pos);
}

bool bsv_movie_reset_playback(bsv_movie_t *handle)
{
   uint32_t vsn;
   uint32_t state_size = 0;
   uint32_t header[REPLAY_HEADER_LEN] = {0};
   if (!handle)
      return false;
   vsn = handle->version;
   intfstream_rewind(handle->file);
   if (intfstream_read(handle->file, header, REPLAY_HEADER_LEN_BYTES) < REPLAY_HEADER_LEN_BYTES)
      return false;
   handle->frame_counter   = 0;
   handle->cur_save_valid  = false;
   handle->last_save_valid = false;

   state_size = swap_if_big32(header[REPLAY_HEADER_STATE_SIZE_INDEX]);
   if (state_size && vsn <= 1)
   {
      retro_ctx_serialize_info_t serial_info;
      const uint8_t *lent = NULL;
      size_t info_size    = core_serialize_size();

      /* The header used to be six ints long */
      intfstream_seek(handle->file, REPLAY_HEADER_V0V1_LEN_BYTES, SEEK_SET);

      /* The core takes the initial state from where the stream lends
       * it; one that is not lent is read into the checkpoint buffer,
       * kept from one restart to the next. */
      if (!bsv_movie_view(handle->file, state_size, &lent))
      {
         if (!bsv_movie_cur_save_fit(handle, state_size))
            return false;
         if (intfstream_read(handle->file, handle->cur_save, state_size) != state_size)
         {
            RARCH_ERR("[Replay] %s\n", msg_hash_to_str(MSG_COULD_NOT_READ_STATE_FROM_MOVIE));
            return false;
         }
         handle->cur_save_size = state_size;
         lent                  = handle->cur_save;
      }
      /* For cores like dosbox, the reported size is not always
         correct. So we just give a warning if they don't match up. */
      serial_info.data_const = lent;
      serial_info.size       = state_size;
      core_unserialize(&serial_info);
      if (info_size != state_size)
         RARCH_WARN("[Replay] %s\n",
               msg_hash_to_str(MSG_MOVIE_FORMAT_DIFFERENT_SERIALIZER_VERSION));
   }
   else if (vsn >= 2)
   {
      uint8_t scheme[2];
#ifdef HAVE_STATESTREAM
      uint32_t commit_settings = swap_if_big32(header[REPLAY_HEADER_CHECKPOINT_CONFIG_INDEX]);
      uint32_t superblock_size = swap_if_big32(header[REPLAY_HEADER_SUPERBLOCK_SIZE_INDEX]);
      uint32_t block_size      = swap_if_big32(header[REPLAY_HEADER_BLOCK_SIZE_INDEX]);
      handle->commit_interval  = commit_settings >> 24;
      handle->commit_threshold = (commit_settings >> 16) & 0x000000FF;
      handle->checkpoint_compression = (commit_settings >> 8) & 0x000000FF;
      if (handle->superblocks)
         uint32s_index_free(handle->superblocks);
      if (handle->blocks)
         uint32s_index_free(handle->blocks);
      handle->superblocks = NULL;
      handle->blocks      = NULL;
      /* A recorder built without statestream writes both sizes as 0:
       * its checkpoints are RAW and it has no block layout, so no index
       * is built.  Otherwise both sizes come from the file.  The
       * recorder writes 16 blocks of 128 or 16384 bytes; refuse a size
       * the index cannot hold rather than allocating whatever the
       * header asks for. */
      if (block_size || superblock_size)
      {
         if (     block_size < 4 || block_size % 4 != 0
               || block_size > REPLAY_MAX_BLOCK_SIZE
               || superblock_size == 0
               || superblock_size > REPLAY_MAX_SUPERBLOCK_SIZE)
         {
            RARCH_ERR("[Replay] Bad block sizes in header: %u, %u\n",
                  (unsigned)block_size, (unsigned)superblock_size);
            return false;
         }
         handle->superblocks = uint32s_index_new(superblock_size,handle->commit_interval,handle->commit_threshold);
         handle->blocks = uint32s_index_new(block_size/4,handle->commit_interval,handle->commit_threshold);
         if (!handle->superblocks || !handle->blocks)
            return false;
      }
#endif
      /* the compression and the encoding */
      if (intfstream_read(handle->file, scheme, sizeof(scheme))
            != (int64_t)sizeof(scheme))
         return false;
      if (!bsv_movie_load_checkpoint(handle, scheme[0], scheme[1],
               REPLAY_CPBEHAVIOR_DESERIALIZE))
         return false;
   }
   /* A recording halted before its first frame is a header and a
    * checkpoint with no frame after it.  That is what the recorder
    * writes, so it is a valid replay of zero frames, not a short
    * read: leave the checkpoint pending (the first frame restores it
    * and then hits the end of the file, which ends playback the way
    * every replay ends) instead of failing here with MOVIE_END raised
    * for a handle that will never be installed. */
   if (intfstream_tell(handle->file) >= intfstream_get_size(handle->file))
      return true;
   return bsv_movie_read_next_events(handle, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
}

static int64_t bsv_movie_write_checkpoint_from_state(bsv_movie_t *handle,
      uint8_t compression, uint8_t encoding, unsigned lead,
      uint8_t **state, size_t *size);

static bool bsv_movie_reset_recording_internal(bsv_movie_t *handle,
      uint8_t **state, size_t *size)
{
   int64_t checkpoint_size;
   uint32_t state_size_;
   uint8_t compression   = handle->checkpoint_compression;
#if HAVE_STATESTREAM
   uint8_t encoding      = REPLAY_CHECKPOINT2_ENCODING_STATESTREAM;
   /* If recording, we simply reset
    * the starting point. Nice and easy. */
   if (handle->superblocks)
      uint32s_index_clear(handle->superblocks);
   if (handle->blocks)
      uint32s_index_clear(handle->blocks);
#else
   uint8_t encoding       = REPLAY_CHECKPOINT2_ENCODING_RAW;
#endif
   handle->cur_save_valid  = false;
   handle->last_save_valid = false;
   /* Whatever the file held past here, the next frame cuts it off */
   handle->write_end      = UINT64_MAX;

   intfstream_seek(handle->file, REPLAY_HEADER_LEN_BYTES, SEEK_SET);
   handle->frame_counter = 0;
   /* the compression and encoding bytes go with the sizes */
   checkpoint_size = bsv_movie_write_checkpoint_from_state(handle,
         compression, encoding, 2, state, size);
   if (checkpoint_size < 0)
   {
      if (!state)
         RARCH_ERR("[Replay] Failed to write the initial checkpoint\n");
      return false;
   }
   handle->min_file_pos = intfstream_tell(handle->file);
   /* The header's state size is the 32-bit field the reader takes:
    * the compression and encoding bytes plus the checkpoint. */
   state_size_ = swap_if_big32((uint32_t)(2 + checkpoint_size));
   intfstream_seek(handle->file,
         REPLAY_HEADER_STATE_SIZE_INDEX * sizeof(uint32_t), SEEK_SET);
   intfstream_write(handle->file, &state_size_, sizeof(uint32_t));
   intfstream_seek(handle->file, handle->min_file_pos, SEEK_SET);
   return true;
}

bool bsv_movie_reset_recording(bsv_movie_t *handle)
{
   return bsv_movie_reset_recording_internal(handle, NULL, NULL);
}

bool bsv_movie_reset_recording_from_state(bsv_movie_t *handle,
      uint8_t **state, size_t *size)
{
   if (!state || !*state || !size || !*size ||
         !bsv_movie_reset_recording_internal(handle, state, size))
      return false;
   handle->frame_pos[0] = handle->min_file_pos;
   return intfstream_truncate(handle->file, handle->min_file_pos) == 0;
}

void bsv_movie_enqueue(input_driver_state_t *input_st,
      bsv_movie_t * state, enum bsv_flags flags)
{
   if (input_st->bsv_movie_state_next_handle)
      bsv_movie_free(input_st->bsv_movie_state_next_handle);
   input_st->bsv_movie_state_next_handle    = state;
   input_st->bsv_movie_state.flags          = flags;
}

void bsv_movie_deinit(input_driver_state_t *input_st)
{
   if (input_st->bsv_movie_state_handle)
      bsv_movie_free(input_st->bsv_movie_state_handle);
   input_st->bsv_movie_state_handle = NULL;
}

void bsv_movie_deinit_full(input_driver_state_t *input_st)
{
   bsv_movie_deinit(input_st);
   if (input_st->bsv_movie_state_next_handle)
      bsv_movie_free(input_st->bsv_movie_state_next_handle);
   input_st->bsv_movie_state_next_handle = NULL;
}

void bsv_movie_frame_rewind(input_driver_state_t *input_st)
{
   bsv_movie_t          *handle   = input_st->bsv_movie_state_handle;
   bool recording = (input_st->bsv_movie_state.flags
         & BSV_FLAG_MOVIE_RECORDING) ? true : false;

   if (!handle)
      return;

   handle->did_rewind      = true;
   handle->cur_save_valid  = false;
   handle->last_save_valid = false;
   if (((handle->frame_counter & handle->frame_mask) <= 1)
         && (handle->frame_pos[0] == handle->min_file_pos))
   {
      /* If we're at the beginning... */
      RARCH_LOG("[REPLAY] rewound to beginning\n");
      handle->frame_counter = 0;
      intfstream_seek(handle->file, (int64_t)handle->min_file_pos, SEEK_SET);
      /* clear incremental checkpoint table data.  We do this both on recording and playback for simplicity. */
#ifdef HAVE_STATESTREAM
      if (handle->superblocks)
         uint32s_index_remove_after(handle->superblocks, 0);
      if (handle->blocks)
         uint32s_index_remove_after(handle->blocks, 0);
#endif
      if (recording)
         intfstream_truncate(handle->file, handle->min_file_pos);
      else
         bsv_movie_read_next_events(handle, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
   }
   else
   {
      /* First time rewind is performed, the old frame is simply replayed.
       * However, playing back that frame caused us to read data, and push
       * data to the ring buffer.
       *
       * Successively rewinding frames, we need to rewind past the read data,
       * plus another. */
      uint8_t delta = handle->first_rewind ? 1 : 2;
      if (handle->frame_counter >= delta)
         handle->frame_counter -= delta;
      else
         handle->frame_counter = 0;
#ifdef HAVE_STATESTREAM
      if (handle->superblocks)
         uint32s_index_remove_after(handle->superblocks, handle->frame_counter);
      if (handle->blocks)
         uint32s_index_remove_after(handle->blocks, handle->frame_counter);
#endif
      intfstream_seek(handle->file, (int64_t)handle->frame_pos[handle->frame_counter & handle->frame_mask], SEEK_SET);
      if (recording)
         intfstream_truncate(handle->file, intfstream_tell(handle->file));
      else
         bsv_movie_read_next_events(handle, REPLAY_CPBEHAVIOR_DESERIALIZE, true);
   }

   if (intfstream_tell(handle->file) <= (int64_t)handle->min_file_pos)
   {
      RARCH_LOG("[Replay] rewound past beginning\n");
      /* We rewound past the beginning. */
      if (handle->playback)
         bsv_movie_reset_playback(handle);
      else
      {
         if (!bsv_movie_reset_recording(handle))
            input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_END;
         intfstream_truncate(handle->file, intfstream_tell(handle->file));
      }
   }
}

void bsv_movie_push_key_event(bsv_movie_t *movie,
      uint8_t down, uint16_t mod, uint32_t code, uint32_t character)
{
   bsv_key_data_t *data;
   /* A frame's events are staged in fixed arrays; drop what does not
    * fit rather than write past them. */
   if (movie->key_event_count >= ARRAY_SIZE(movie->key_events))
      return;
   data            = &movie->key_events[movie->key_event_count++];
   data->down      = down;
   data->_padding  = 0;
   data->mod       = swap_if_big16(mod);
   data->code      = swap_if_big32(code);
   data->character = swap_if_big32(character);
}

void bsv_movie_push_input_event(bsv_movie_t *movie,
     uint8_t port, uint8_t dev, uint8_t idx, uint16_t id, int16_t val)
{
   bsv_input_data_t *data;
   if (movie->input_event_count >= ARRAY_SIZE(movie->input_events))
      return;
   data           = &movie->input_events[movie->input_event_count++];
   data->port     = port;
   data->device   = dev;
   data->idx      = idx;
   data->_padding = 0;
   data->id       = swap_if_big16(id);
   data->value    = swap_if_big16(val);
}

bool bsv_movie_handle_read_input_event(bsv_movie_t *movie,
     uint8_t port, uint8_t dev, uint8_t idx, uint16_t id, int16_t* val)
{
   int i;
   /* Events hold their id little-endian: convert the query once
    * rather than every event it is compared against. */
   uint16_t id_le = swap_if_big16(id);
   /* if movie is old, just read two bytes and hope for the best */
   if (movie->version == 0)
   {
      int64_t read = intfstream_read(movie->file, val, 2);
      *val         = swap_if_big16(*val);
      return (read == 2);
   }
   for (i = 0; i < movie->input_event_count; i++)
   {
      const bsv_input_data_t *evt = &movie->input_events[i];
      /* id first: it is what differs most between a frame's events */
      if (   (evt->id     == id_le)
          && (evt->port   == port)
          && (evt->device == dev)
          && (evt->idx    == idx))
      {
         *val = swap_if_big16(evt->value);
         return true;
      }
   }
   return false;
}

/* A checkpoint's scratch buffer @i of at least @need bytes, kept for
 * the next one. A replay records or plays back a checkpoint every few
 * seconds, and a fresh state-sized allocation each time - zeroed, for
 * the compressors' calloc - is a stall in the middle of the game. Its
 * contents are not kept: grown, it is replaced rather than copied. */
static uint8_t *bsv_movie_scratch(bsv_movie_t *handle, unsigned i,
      size_t need)
{
   if (need > handle->ckpt_scratch_cap[i])
   {
      free(handle->ckpt_scratch[i]);
      handle->ckpt_scratch_cap[i] = 0;
      if (!(handle->ckpt_scratch[i] = (uint8_t*)malloc(need)))
         return NULL;
      handle->ckpt_scratch_cap[i] = need;
   }
   return handle->ckpt_scratch[i];
}

/* Never ends playback itself: on any failure it returns false and
 * the caller decides.  Playback ends a movie that fails here; a seek
 * plays on. */
bool bsv_movie_load_checkpoint(bsv_movie_t *handle, uint8_t compression,
      uint8_t encoding,replay_checkpoint_behavior checkpoint_behavior)
{
   uint32_t compressed_encoded_size, encoded_size, size;
   uint32_t sizes[3];
   uint8_t *compressed_data = NULL, *encoded_data = NULL;
   const uint8_t *compressed_lent = NULL;
   bool ret = true;
   /* The state size, the encoded size and the compressed size */
   if (intfstream_read(handle->file, sizes, sizeof(sizes))
         != (int64_t)sizeof(sizes))
   {
      RARCH_ERR("[Replay] Replay truncated before the checkpoint's sizes\n");
      ret = false;
      goto exit;
   }
   size         = swap_if_big32(sizes[0]);
   encoded_size = swap_if_big32(sizes[1]);
   compressed_encoded_size = swap_if_big32(sizes[2]);
   /* The three sizes come from the file.  Uncompressed data is read
    * straight into its decode buffer, and a raw state is copied into
    * cur_save, which holds 'size' bytes, so both must match what the
    * writer produces. */
   if (     (compression == REPLAY_CHECKPOINT2_COMPRESSION_NONE
         && compressed_encoded_size != encoded_size)
         || (encoding == REPLAY_CHECKPOINT2_ENCODING_RAW
         && encoded_size != size))
   {
      RARCH_ERR("[Replay] Checkpoint sizes do not agree\n");
      ret = false;
      goto exit;
   }
   /* An update still decodes a statestream checkpoint: later ones name
    * the blocks it adds, so the indexes must keep in step with the
    * file.  A raw checkpoint adds none, and is skipped. */
   if (       checkpoint_behavior == REPLAY_CPBEHAVIOR_SKIP
         || ((checkpoint_behavior == REPLAY_CPBEHAVIOR_UPDATE)
         &&    encoding == REPLAY_CHECKPOINT2_ENCODING_RAW))
   {
      /* A skip that would run past the end is a cut-short
       * checkpoint, as a short read is below. */
      if (!bsv_movie_skip_forward(handle->file, compressed_encoded_size))
      {
         RARCH_ERR("[Replay] Truncated checkpoint\n");
         ret = false;
      }
      goto exit;
   }

   handle->ckpt_lent = false;
   if (     compression == REPLAY_CHECKPOINT2_COMPRESSION_NONE
         && encoding == REPLAY_CHECKPOINT2_ENCODING_RAW
         && checkpoint_behavior == REPLAY_CPBEHAVIOR_DESERIALIZE
         && bsv_movie_lend_checkpoint(handle, size))
   {
      /* The core takes the state from the stream: cur_save is left as
       * it was, and so is cur_save_valid. */
      handle->checkpoint_ready = true;
      goto exit;
   }

   if (!bsv_movie_cur_save_fit(handle, size))
   {
      RARCH_ERR("[Replay] Out of memory for checkpoint\n");
      ret = false;
      goto exit;
   }
   /* Bytes past the state cur_save held are not that state's, and a
    * raw state replaces all of them */
   if (     size > handle->cur_save_size
         || encoding == REPLAY_CHECKPOINT2_ENCODING_RAW)
      handle->cur_save_valid = false;
   handle->cur_save_size = size;
   if (  compression == REPLAY_CHECKPOINT2_COMPRESSION_NONE
         && encoding == REPLAY_CHECKPOINT2_ENCODING_RAW)
      compressed_data = handle->cur_save;
   else if (compressed_encoded_size)
   {
      /* Data that is decompressed or decoded from is only read: where
       * the stream holds all of it (a mapped file, a memory stream,
       * a read-ahead window) it is lent in place, not copied first.
       * Nothing below calls on the stream before it is decoded. */
      bsv_movie_view(handle->file, compressed_encoded_size,
            &compressed_lent);
   }
   if (compressed_lent)
      compressed_data = (uint8_t*)compressed_lent;
   else
   {
      if (!compressed_data && !(compressed_data = bsv_movie_scratch(
                  handle, 1,
                  compressed_encoded_size ? compressed_encoded_size : 1)))
      {
         RARCH_ERR("[Replay] Out of memory for checkpoint\n");
         ret = false;
         goto exit;
      }
      if (intfstream_read(handle->file, compressed_data,
          compressed_encoded_size) != (int64_t)compressed_encoded_size)
      {
         RARCH_ERR("[Replay] Truncated checkpoint\n");
         ret = false;
         goto exit;
      }
   }
   switch (compression)
   {
      case REPLAY_CHECKPOINT2_COMPRESSION_NONE:
         encoded_data = compressed_data;
         break;
#ifdef HAVE_ZLIB
      case REPLAY_CHECKPOINT2_COMPRESSION_ZLIB:
         {
            uLongf uncompressed_size_zlib = encoded_size;
            /* A raw state decodes straight into cur_save */
            encoded_data = (encoding == REPLAY_CHECKPOINT2_ENCODING_RAW)
                  ? handle->cur_save
                  : bsv_movie_scratch(handle, 0, encoded_size ? encoded_size : 1);
            /* Decoded short of its header's size, the rest of the
             * state would be whatever the buffer held */
            if (!encoded_data || uncompress(encoded_data, &uncompressed_size_zlib,
                compressed_data, compressed_encoded_size) != Z_OK
                || uncompressed_size_zlib != encoded_size)
            {
               ret = false;
               goto exit;
            }
            break;
         }
#endif
#ifdef HAVE_RZSTD
      case REPLAY_CHECKPOINT2_COMPRESSION_ZSTD:
         {
            size_t uncompressed_size_big;
            /* A raw state decodes straight into cur_save */
            encoded_data = (encoding == REPLAY_CHECKPOINT2_ENCODING_RAW)
                  ? handle->cur_save
                  : bsv_movie_scratch(handle, 0, encoded_size ? encoded_size : 1);
            if (!encoded_data || rzstd_decode(encoded_data, encoded_size,
                     compressed_data, compressed_encoded_size,
                     &uncompressed_size_big) != RZSTD_PROCESS_END
                  || uncompressed_size_big != encoded_size)
               {
                  ret = false;
                  goto exit;
               }
            break;
         }
#endif
      default:
         RARCH_WARN("[Replay] Unrecognized compression scheme %d\n", compression);
         ret = false;
         goto exit;
   }
   switch (encoding)
   {
      case REPLAY_CHECKPOINT2_ENCODING_RAW:
         /* Read or decompressed straight into cur_save */
         if (encoded_data != handle->cur_save)
         {
            ret = false;
            goto exit;
         }
         break;
#ifdef HAVE_STATESTREAM
      case REPLAY_CHECKPOINT2_ENCODING_STATESTREAM:
         /* A version-1 header builds no indexes, but a CHECKPOINT2
          * frame may still name this encoding. */
         if (     !handle->blocks || !handle->superblocks
               || !bsv_movie_read_deduped_state(handle, encoded_data, encoded_size))
         {
            RARCH_ERR("[STATESTREAM] Couldn't load incremental checkpoint");
            ret = false;
            goto exit;
         }
         break;
#endif
      default:
         RARCH_WARN("[Replay] Unrecognized encoding scheme %d\n", encoding);
         ret = false;
         goto exit;
   }
   /* cur_save now holds this checkpoint's state.  last_save_size stays:
    * it describes last_save, which loading does not touch and the
    * recorder later swaps back in. */
   if (checkpoint_behavior != REPLAY_CPBEHAVIOR_DESERIALIZE)
      goto exit;
   handle->checkpoint_ready = true;
 exit:
   /* Nothing here is freed: cur_save and the scratch buffers are the
    * handle's, and bytes lent by the stream are the stream's, read
    * only.  A checkpoint that failed part way may have been decoding
    * into cur_save: it no longer holds a state. */
   if (!ret)
      handle->cur_save_valid = false;
   return ret;
}

/* With @state, the caller's buffer of *@size bytes holds the state and
 * is taken as the checkpoint's own rather than copied: the caller is
 * handed back the buffer it replaces, NULL or its own to free.
 *
 * @lead is what goes before the three sizes in the same write: 0
 * nothing, 2 the compression and encoding bytes, 3 the CHECKPOINT2
 * token and those two.  Nothing is written for a checkpoint that
 * fails before its sizes are known.  The return counts neither. */
static int64_t bsv_movie_write_checkpoint_from_state(bsv_movie_t *handle,
      uint8_t compression, uint8_t encoding, unsigned lead,
      uint8_t **state, size_t *size)
{
   uint8_t *swap;
   size_t size_swap;
   int64_t ret = -1;
   uint8_t head[3 + 3 * sizeof(uint32_t)];
   size_t head_len = 0;
   uint32_t encoded_size = 0, compressed_encoded_size, size_ = 0;
   uint8_t *encoded_data = NULL, *compressed_encoded_data = NULL;
   retro_ctx_serialize_info_t serial_info;
   /* cur_save takes the new state: it matches the superblock sequence
    * only once the statestream encoder has written it out */
   handle->cur_save_valid = false;
   if (state && *state)
   {
      uint8_t *lent    = *state;
      size_t lent_size = *size;
      *state                = handle->cur_save;
      *size                 = handle->cur_save ? handle->cur_save_cap : 0;
      handle->cur_save      = lent;
      handle->cur_save_cap  = lent_size;
      handle->cur_save_size = lent_size;
      serial_info.data      = lent;
      serial_info.size      = lent_size;
   }
   else
   {
      serial_info.size = core_serialize_size();
      if (!bsv_movie_cur_save_fit(handle, serial_info.size))
         goto exit;
      serial_info.data = handle->cur_save;
      if (!core_serialize(&serial_info))
         goto exit;
      handle->cur_save_size = serial_info.size;
   }
   switch (encoding)
   {
      case REPLAY_CHECKPOINT2_ENCODING_RAW:
         /* If serial_info.size > uint32 max, we have bigger problems on our hands */
         encoded_size = (uint32_t)serial_info.size;
         encoded_data = (uint8_t*)serial_info.data;
         break;
#ifdef HAVE_STATESTREAM
      case REPLAY_CHECKPOINT2_ENCODING_STATESTREAM:
         /* encoded size estimate or actual encoded state size should not exceed uint32 max */
         {
            int64_t deduped_size;
            encoded_size = (uint32_t)(serial_info.size + serial_info.size / 2);
            if (!(encoded_data = bsv_movie_scratch(handle, 0,
                        encoded_size ? encoded_size : 1)))
            {
               ret = -1;
               goto exit;
            }
            deduped_size = bsv_movie_write_deduped_state(handle,
                  (uint8_t*)serial_info.data, serial_info.size,
                  encoded_data, encoded_size);
            if (deduped_size < 0)
            {
               ret = -1;
               goto exit;
            }
            encoded_size = (uint32_t)deduped_size;
         }
         break;
#endif
      default:
         RARCH_ERR("[Replay] Unrecognized encoding scheme %d\n", encoding);
         ret = -1;
         goto exit;
   }
   switch (compression)
   {
      case REPLAY_CHECKPOINT2_COMPRESSION_NONE:
         compressed_encoded_size = encoded_size;
         compressed_encoded_data = encoded_data;
         break;
#ifdef HAVE_ZLIB
      case REPLAY_CHECKPOINT2_COMPRESSION_ZLIB:
      {
         uLongf zlib_compressed_encoded_size = compressBound(encoded_size);
         if (!(compressed_encoded_data = bsv_movie_scratch(handle, 1,
                     zlib_compressed_encoded_size)))
         {
            ret = -1;
            goto exit;
         }
         if (compress2(compressed_encoded_data, &zlib_compressed_encoded_size, encoded_data, encoded_size, 6) != Z_OK)
         {
            ret = -1;
            goto exit;
         }
         compressed_encoded_size = (uint32_t)zlib_compressed_encoded_size;
         break;
      }
#endif
#ifdef HAVE_RZSTD
      case REPLAY_CHECKPOINT2_COMPRESSION_ZSTD:
      {
         size_t compressed_encoded_size_zstd = rzstd_compress_bound(encoded_size);
         if (!(compressed_encoded_data = bsv_movie_scratch(handle, 1,
                     compressed_encoded_size_zstd)))
         {
            ret = -1;
            goto exit;
         }
         if (rzstd_encode(compressed_encoded_data, compressed_encoded_size_zstd,
                  encoded_data, encoded_size, 3,
                  &compressed_encoded_size_zstd) != RZSTD_PROCESS_END)
         {
            ret = -1;
            goto exit;
         }
         /* Have to cast after checking the error flags, not before */
         compressed_encoded_size = (uint32_t)compressed_encoded_size_zstd;
         break;
      }
#endif
      default:
         RARCH_WARN("[Replay] Unrecognized compression scheme %d\n", compression);
         ret = -1;
         goto exit;
   }
   if (lead == 3)
      head[head_len++] = REPLAY_TOKEN_CHECKPOINT2_FRAME;
   if (lead >= 2)
   {
      head[head_len++] = compression;
      head[head_len++] = encoding;
   }
   /* uncompressed unencoded, uncompressed encoded, compressed encoded */
   size_ = swap_if_big32((uint32_t)serial_info.size);
   memcpy(head + head_len, &size_, sizeof(uint32_t));
   head_len += sizeof(uint32_t);
   size_ = swap_if_big32(encoded_size);
   memcpy(head + head_len, &size_, sizeof(uint32_t));
   head_len += sizeof(uint32_t);
   size_ = swap_if_big32(compressed_encoded_size);
   memcpy(head + head_len, &size_, sizeof(uint32_t));
   head_len += sizeof(uint32_t);
   if (intfstream_write(handle->file, head, head_len) < (int64_t)head_len)
   {
      ret = -1;
      goto exit;
   }
   /* data */
   if (intfstream_write(handle->file, compressed_encoded_data, compressed_encoded_size) < compressed_encoded_size)
   {
      ret = -1;
      goto exit;
   }
   ret = 3 * sizeof(uint32_t) + compressed_encoded_size;
exit:
   size_swap              = handle->cur_save_size;
   handle->cur_save_size  = handle->last_save_size;
   handle->last_save_size = size_swap;
   size_swap              = handle->cur_save_cap;
   handle->cur_save_cap   = handle->last_save_cap;
   handle->last_save_cap  = size_swap;
   swap                   = handle->cur_save;
   handle->cur_save       = handle->last_save;
   handle->last_save      = swap;
   /* The state just written is last_save now, which the next
    * checkpoint is compared against */
   handle->last_save_valid = handle->cur_save_valid;
   handle->cur_save_valid  = false;
   return ret;
}

int64_t bsv_movie_write_checkpoint(bsv_movie_t *handle,
      uint8_t compression, uint8_t encoding)
{
   return bsv_movie_write_checkpoint_from_state(handle,
         compression, encoding, 0, NULL, NULL);
}

bool bsv_movie_read_next_events(bsv_movie_t *handle,
      replay_checkpoint_behavior checkpoint_behavior, bool end_movie)
{
   uint8_t key_event_count;
   if (handle->checkpoint_ready)
   {
      handle->checkpoint_ready = false;
      if (!bsv_movie_checkpoint_to_core(handle))
      {
         RARCH_ERR("[Replay] Failed to deserialize checkpoint\n");
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
   }
   /* Skip over backref */
   if (handle->version > 1)
      intfstream_seek(handle->file, sizeof(uint32_t), SEEK_CUR);
   /* A count is the handle's only once its events are: the input calls
    * walk as many, and a seek that fails here leaves the movie playing */
   handle->key_event_count   = 0;
   handle->input_event_count = 0;
   /* Start by reading key event */
   if (intfstream_read(handle->file, &key_event_count, 1) == 1)
   {
      size_t len;
      /* key_events is a fixed-size bsv_key_data_t[128] (input_driver.h
       * line ~259); key_event_count is uint8_t and read straight from
       * the .bsv file with no inherent bound (max 255).  Pre-this-patch
       * a malformed replay file could supply 129..255 here and the
       * intfstream_read into &handle->key_events[i] would OOB-write up
       * to (255-128)*12 = 1524 bytes past the end of the array, into
       * adjacent fields of bsv_movie_t (input_event_count,
       * input_events[]) and beyond.  Reject as malformed -- a
       * legitimate writer cannot produce more than 128 key events per
       * frame because it shares the same backing array. */
      if (key_event_count > ARRAY_SIZE(handle->key_events))
      {
         RARCH_ERR("[Replay] key_event_count %u exceeds storage capacity %u; rejecting malformed replay\n",
               (unsigned)key_event_count,
               (unsigned)ARRAY_SIZE(handle->key_events));
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
      /* The array has the file's layout: read the events straight in */
      len = key_event_count * sizeof(bsv_key_data_t);
      if (     len
            && intfstream_read(handle->file, handle->key_events, len)
               != (int64_t)len)
      {
         /* Unnatural EOF */
         RARCH_ERR("[Replay] Keyboard replay ran out of keyboard inputs too early\n");
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
      handle->key_event_count = key_event_count;
   }
   else
   {
      RARCH_LOG("[Replay] EOF after buttons\n");
      /* Natural(?) EOF */
      if (end_movie)
         bsv_movie_set_end();
      return false;
   }
   if (handle->version > 0)
   {
      uint16_t input_event_count;
      if (intfstream_read(handle->file, &input_event_count, 2) == 2)
      {
         size_t len;
         input_event_count = swap_if_big16(input_event_count);
         /* Same shape as the key_event_count check above: input_events
          * is bsv_input_data_t[512] (input_driver.h line ~260) but
          * input_event_count is uint16_t read straight from the .bsv
          * (max 65535).  Pre-this-patch a malformed replay file with
          * a count of 65535 would have driven the loop below into
          * (65535-512)*8 = 520184 bytes of OOB heap-write past
          * input_events[], corrupting the rest of the bsv_movie_t
          * struct (rewind state, statestream pointers, save buffers)
          * and far beyond.  bsv_movie_t is heap-allocated via calloc
          * in tasks/task_movie.c::bsv_movie_init_internal so this is
          * a heap-buffer-overflow with attacker-chosen 8-byte values
          * at attacker-chosen offsets up to ~500KB. */
         if (input_event_count > ARRAY_SIZE(handle->input_events))
         {
            RARCH_ERR("[Replay] input_event_count %u exceeds storage capacity %u; rejecting malformed replay\n",
                  (unsigned)input_event_count,
                  (unsigned)ARRAY_SIZE(handle->input_events));
            if (end_movie)
               bsv_movie_set_end();
            return false;
         }
         len = input_event_count * sizeof(bsv_input_data_t);
         if (     len
               && intfstream_read(handle->file, handle->input_events, len)
                  != (int64_t)len)
         {
            /* Unnatural EOF */
            RARCH_ERR("[Replay] Input replay ran out of inputs too early\n");
            if (end_movie)
               bsv_movie_set_end();
            return false;
         }
         handle->input_event_count = input_event_count;
      }
      else
      {
         RARCH_LOG("[Replay] EOF after inputs\n");
         /* Natural(?) EOF */
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
   }

   {
      uint8_t next_frame_type=REPLAY_TOKEN_INVALID;
      if (intfstream_read(handle->file, (uint8_t *)(&next_frame_type),
               sizeof(uint8_t)) != sizeof(uint8_t))
      {
         /* Unnatural EOF */
         RARCH_ERR("[Replay] Replay ran out of frames\n");
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
      else if (next_frame_type == REPLAY_TOKEN_CHECKPOINT_FRAME)
      {
         uint64_t size;
         if (intfstream_read(handle->file, &(size), sizeof(uint64_t)) != sizeof(uint64_t))
         {
            RARCH_ERR("[Replay] Replay ran out of frames\n");
            if (end_movie)
               bsv_movie_set_end();
            return false;
         }
         size = swap_if_big64(size);
         if (checkpoint_behavior != REPLAY_CPBEHAVIOR_DESERIALIZE)
         {
            if (!bsv_movie_skip_forward(handle->file, size))
            {
               RARCH_ERR("[Replay] Replay checkpoint truncated\n");
               if (end_movie)
                  bsv_movie_set_end();
               return false;
            }
         }
         else
         {
            handle->ckpt_lent = false;
            if (!bsv_movie_lend_checkpoint(handle, size))
            {
               /* The size is the file's; it may not fit a size_t, or
                * memory. */
               if (     (uint64_t)(size_t)size != size
                     || !bsv_movie_cur_save_fit(handle, (size_t)size))
               {
                  RARCH_ERR("[Replay] Failed to allocate checkpoint\n");
                  if (end_movie)
                     bsv_movie_set_end();
                  return false;
               }
               handle->cur_save_valid = false;
               if (intfstream_read(handle->file, handle->cur_save, size) != (int64_t)size)
               {
                  RARCH_ERR("[Replay] Replay checkpoint truncated\n");
                  if (end_movie)
                     bsv_movie_set_end();
                  free(handle->cur_save);
                  handle->cur_save      = NULL;
                  handle->cur_save_cap  = 0;
                  handle->cur_save_size = 0;
                  return false;
               }
               handle->cur_save_size = size;
            }
            handle->checkpoint_ready = true;
         }
      }
      else if (next_frame_type == REPLAY_TOKEN_CHECKPOINT2_FRAME)
      {
         /* the compression and the encoding */
         uint8_t scheme[2];
         if (intfstream_read(handle->file, scheme, sizeof(scheme))
               != (int64_t)sizeof(scheme))
         {
            /* Unexpected EOF */
            RARCH_ERR("[Replay] Replay checkpoint truncated.\n");
            if (end_movie)
               bsv_movie_set_end();
            return false;
         }
         if (!bsv_movie_load_checkpoint(handle, scheme[0], scheme[1],
                  checkpoint_behavior))
         {
            /* A statestream decode that failed has left the indexes
             * out of step with the file; every later checkpoint would
             * decode against them wrongly. */
            RARCH_ERR("[Replay] Failed to load movie checkpoint\n");
            if (end_movie)
               bsv_movie_set_end();
            return false;
         }
      }
      else if (next_frame_type != REPLAY_TOKEN_REGULAR_FRAME)
      {
         RARCH_ERR("[Replay] Invalid replay token 0x%x\n", next_frame_type);
         if (end_movie)
            bsv_movie_set_end();
         return false;
      }
   }
   return true;
}

void bsv_movie_dequeue_next(input_driver_state_t *input_st)
{
   if (input_st->bsv_movie_state_next_handle)
   {
      if (input_st->bsv_movie_state_handle)
         bsv_movie_deinit(input_st);
      input_st->bsv_movie_state_handle = input_st->bsv_movie_state_next_handle;
      input_st->bsv_movie_state_next_handle = NULL;
   }
}

/* A recording stages a frame's events where a read leaves them: those
 * read back from its own file are not the next frame's. */
static void bsv_movie_drop_read_events(bsv_movie_t *movie)
{
   if (movie->playback)
      return;
   movie->key_event_count   = 0;
   movie->input_event_count = 0;
}

void bsv_movie_scan_from_start(bsv_movie_t *movie, int32_t len)
{
   if (!movie || movie->version == 0)
     return; /* Old movies don't store enough information to fixup the frame counters. */
   intfstream_seek(movie->file, movie->min_file_pos, SEEK_SET);
   movie->frame_counter  = 0;
   movie->frame_pos[0]    = intfstream_tell(movie->file);
   movie->cur_save_valid  = false;
   movie->last_save_valid = false;
   bsv_movie_scan_to(movie, len);
   bsv_movie_drop_read_events(movie);
}

/* What does not fit is told by the write that flushes it, frames after
 * it was put: none after that are to follow it (write_failed). */
static void bsv_movie_put(bsv_movie_t *handle, const void *data, size_t len)
{
   if (intfstream_write(handle->file, data, len) != (int64_t)len)
      handle->write_failed = true;
}

int bsv_movie_finish_writes(bsv_movie_t *handle)
{
   int64_t end;
   /* The one a write failed in is not whole, wherever it left off */
   uint64_t frames = handle->frame_counter
      - (handle->write_failed && handle->frame_counter);
   if (intfstream_flush(handle->file) != 0)
      handle->write_failed = true;
   if (!handle->write_failed)
      return 1;
   /* Cut back to the last frame the file has all of */
   intfstream_seek(handle->file, 0, SEEK_END);
   if ((end = intfstream_tell(handle->file)) <= (int64_t)handle->min_file_pos)
      return -1;
   {
      size_t left = handle->frame_mask;
      while (frames && left-- && (int64_t)handle->frame_pos[
               frames & handle->frame_mask] > end)
         frames--;
      if (     !frames
            || (int64_t)handle->frame_pos[frames & handle->frame_mask] > end)
         return -1;
      handle->frame_counter = frames;
      intfstream_truncate(handle->file,
            handle->frame_pos[frames & handle->frame_mask]);
   }
   return 0;
}

static void bsv_movie_next_frame_internal(input_driver_state_t *input_st,
      unsigned checkpoint_interval, bool checkpoint_deserialize,
      bool external_state, uint8_t **state, size_t *size)
{
   /* If bsv_movie_state_next_handle is not NULL, deinit and set
      bsv_movie_state_handle to bsv_movie_state_next_handle and clear
      next_handle */
   bsv_movie_t         *handle    = input_st->bsv_movie_state_handle;

   if (!handle)
      return;
#ifdef HAVE_REWIND
   if (state_manager_frame_is_reversed())
   {
      handle->checkpoint_ready = false;
      return;
   }
#endif

   handle->frame_counter += 1;
   handle->first_rewind   = !handle->did_rewind;
   handle->did_rewind     = false;

   if (!handle->playback && !(input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_SEEKING))
   {
      uint16_t evt_count     = swap_if_big16(handle->input_event_count);
      size_t last_pos        = handle->frame_pos[(MAX(handle->frame_counter,2)-2) & handle->frame_mask];
      size_t cur_pos         = intfstream_tell(handle->file);
      uint32_t back_distance = swap_if_big32((uint32_t)(cur_pos-last_pos));
      /* writes the last frame out */
      if (intfstream_seek(handle->file, 0, SEEK_CUR) < 0)
         handle->write_failed = true;
      /* write backref */
      bsv_movie_put(handle, &back_distance, sizeof(uint32_t));
      /* write key events, frame is over */
      bsv_movie_put(handle, &(handle->key_event_count), 1);
      if (handle->key_event_count)
         bsv_movie_put(handle, handle->key_events,
               handle->key_event_count * sizeof(bsv_key_data_t));
      /* Zero out key events when playing back or recording */
      handle->key_event_count = 0;
      /* write input events, frame is over */
      bsv_movie_put(handle, &evt_count, 2);
      if (handle->input_event_count)
         bsv_movie_put(handle, handle->input_events,
               handle->input_event_count * sizeof(bsv_input_data_t));
      /* Zero out input events when playing back or recording */
      handle->input_event_count = 0;

      /* Maybe record checkpoint */
      if (external_state ? (state && *state) :
            ((input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_FORCE_CHECKPOINT)
            || ((checkpoint_interval != 0)
            && (handle->frame_counter > 0)
            && (handle->frame_counter % (checkpoint_interval*60) == 0))))
      {
         uint8_t compression = handle->checkpoint_compression;
         bool forced         = !external_state && (input_st->bsv_movie_state.flags
               & BSV_FLAG_MOVIE_FORCE_CHECKPOINT) != 0;
#if HAVE_STATESTREAM
         uint8_t encoding    = REPLAY_CHECKPOINT2_ENCODING_STATESTREAM;
#else
         uint8_t encoding    = REPLAY_CHECKPOINT2_ENCODING_RAW;
#endif
         if (!external_state)
            input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_FORCE_CHECKPOINT;
         /* "next frame is a checkpoint", its compression and encoding
          * schemes, and its sizes, in one write */
         if (bsv_movie_write_checkpoint_from_state(handle,
                  compression, encoding, 3, state, size) < 0)
         {
            if (!external_state)
               RARCH_ERR("[Replay] failed to write checkpoint, exiting record\n");
            handle->write_failed = true;
            input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_END;
            if (forced)
               task_notify_fire(&input_st->bsv_movie_op, NULL, "Failed to write the checkpoint.");
         }
         else if (forced)
            task_notify_fire(&input_st->bsv_movie_op, NULL, NULL);
      }
      else
      {
         uint8_t frame_tok = REPLAY_TOKEN_REGULAR_FRAME;
         /* write "next frame is not a checkpoint" */
         bsv_movie_put(handle, &frame_tok, sizeof(uint8_t));
      }
      /* What was recorded past this frame is cut off: only when the
         write position is short of where the file reaches, after a
         rewind, a seek or a state load. To support seeking forwards
         during a paused replay, we would need to *not* truncate here
         if we are in the "just paused, running a frame to get the
         updated image, then will pause again" state. */
      {
         int64_t pos = intfstream_tell(handle->file);
         if (pos >= 0)
         {
            if ((uint64_t)pos < handle->write_end)
               intfstream_truncate(handle->file, (uint64_t)pos);
            handle->write_end = (uint64_t)pos;
         }
      }
      if (handle->write_failed)
         input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_END;
   }
   else /* either playback or seeking while recording */
   {
      bsv_movie_read_next_events(handle, checkpoint_deserialize ? REPLAY_CPBEHAVIOR_DESERIALIZE : REPLAY_CPBEHAVIOR_UPDATE, true);
      bsv_movie_drop_read_events(handle);
      /* clear seeking flag since we did read one frame */
      input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_SEEKING;
   }
   handle->frame_pos[handle->frame_counter & handle->frame_mask] = intfstream_tell(handle->file);

   if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_SEEK_TO_FRAME)
   {
      if (bsv_movie_seek_to_pos_impl(handle, input_st->bsv_movie_state.seek_target_pos))
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_FRAME);
         runloop_msg_queue_push(_msg, strlen(_msg), 10, 15, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
         input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_SEEKING;
         task_notify_fire(&input_st->bsv_movie_op, NULL, NULL);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_FRAME_FAILED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         task_notify_fire(&input_st->bsv_movie_op, NULL, _msg);
      }
      input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_SEEK_TO_FRAME;
   }
   else if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_PREV_CHECKPOINT)
   {
      if (bsv_movie_skip_to_prev_checkpoint_impl(handle))
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_PREV_CHECKPOINT);
         runloop_msg_queue_push(_msg, strlen(_msg), 10, 15, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
         input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_SEEKING;
         task_notify_fire(&input_st->bsv_movie_op, NULL, NULL);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_PREV_CHECKPOINT_FAILED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         task_notify_fire(&input_st->bsv_movie_op, NULL, _msg);
      }
      input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_PREV_CHECKPOINT;
   }
   else if (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_NEXT_CHECKPOINT)
   {
      if (bsv_movie_skip_to_next_checkpoint_impl(handle))
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_NEXT_CHECKPOINT);
         runloop_msg_queue_push(_msg, strlen(_msg), 10, 15, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_SUCCESS);
         input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_SEEKING;
         task_notify_fire(&input_st->bsv_movie_op, NULL, NULL);
      }
      else
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_SEEK_TO_NEXT_CHECKPOINT_FAILED);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         task_notify_fire(&input_st->bsv_movie_op, NULL, _msg);
      }
      input_st->bsv_movie_state.flags &= ~BSV_FLAG_MOVIE_NEXT_CHECKPOINT;
   }
}

void bsv_movie_next_frame(input_driver_state_t *input_st,
      unsigned checkpoint_interval, bool checkpoint_deserialize)
{
   bsv_movie_next_frame_internal(input_st, checkpoint_interval,
         checkpoint_deserialize, false, NULL, NULL);
}

void bsv_movie_next_frame_from_state(input_driver_state_t *input_st,
      uint8_t **state, size_t *size)
{
   bsv_movie_next_frame_internal(input_st, 0, false, true, state, size);
}

/* How much of the replay goes into a savestate, or -1: the block's
 * length is a signed 32-bit word. */
static int64_t replay_serialized_len(input_driver_state_t *input_st)
{
   int64_t len = intfstream_tell(input_st->bsv_movie_state_handle->file);
   return (len >= 0 && len <= INT32_MAX - (int64_t)sizeof(int32_t)) ? len : -1;
}

size_t replay_get_serialize_size(input_driver_state_t *input_st)
{
   /* A netplay movie lags the core by its unconfirmed frames. */
   if (     input_st->bsv_movie_state_handle
         && BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
      return 0;
   if (input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_PLAYBACK))
   {
      int64_t len = replay_serialized_len(input_st);
      return len < 0 ? 0 : sizeof(int32_t) + (size_t)len;
   }
   return 0;
}

bool replay_get_serialized_data(input_driver_state_t *input_st, void* buffer)
{
   bsv_movie_t *handle            = input_st->bsv_movie_state_handle;

   if (handle && BSV_MOVIE_IS_NETPLAY(handle))
      return false;
   if (input_st->bsv_movie_state.flags & (BSV_FLAG_MOVIE_RECORDING | BSV_FLAG_MOVIE_PLAYBACK))
   {
      int32_t file_end        = (int32_t)replay_serialized_len(input_st);
      int64_t read_amt        = 0;
      int32_t file_end_       = swap_if_big32(file_end);
      uint8_t *buf;
      if (file_end < 0)
      {
         RARCH_ERR("[Replay] Replay too long for a save state\n");
         return false;
      }
      ((uint32_t *)buffer)[0] = file_end_;
      buf                     = ((uint8_t *)buffer) + sizeof(uint32_t);
      intfstream_rewind(handle->file);
      read_amt                = intfstream_read(handle->file, buf, file_end);
      intfstream_seek(handle->file, file_end, SEEK_SET);
      if (handle->frame_counter > UINT32_MAX) {
         RARCH_ERR("[Replay] Frame counter too big to fit in 32 bits\n");
         return false;
      }
      /* Bounds checked above, this cast is safe */
      ((uint32_t *)buffer)[1+REPLAY_HEADER_FRAME_COUNT_INDEX] = swap_if_big32((uint32_t)(handle->frame_counter));
      if (read_amt != file_end)
      {
         RARCH_ERR("[Replay] Failed to write correct number of replay bytes into state file: %d / %d.\n",
               (int)read_amt, (int)file_end);
         return false;
      }
   }
   return true;
}

/* @len bytes at @f's position, lent in place where the stream holds
 * them all, otherwise read into *@buf (allocated at @cap bytes on
 * first use).  NULL when the stream has fewer. */
static const uint8_t *bsv_movie_take(intfstream_t *f, uint8_t **buf,
      size_t cap, size_t len)
{
   const uint8_t *lent = NULL;
   int64_t        got;
   if (!len)
      return (const uint8_t*)"";
   got = intfstream_view(f, len, &lent);
   if (got == (int64_t)len && lent)
      return lent;
   if (got > 0)
      intfstream_seek(f, -got, SEEK_CUR);
   if (len > cap || (!*buf && !(*buf = (uint8_t*)malloc(cap))))
      return NULL;
   return intfstream_read(f, *buf, len) == (int64_t)len ? *buf : NULL;
}

/* The other replay is a savestate's, already in memory: it is read
 * where it lies, and this movie's file where its stream lends it, so
 * comparing copies nothing out of either unless the file must be
 * read. */
bool replay_check_same_timeline(bsv_movie_t *movie,
      uint8_t *other_movie, int64_t other_len)
{
   int64_t check_limit = MIN(other_len, intfstream_tell(movie->file));
   uint64_t size1, size2;
   uint8_t keycount1, keycount2, frametok1, frametok2;
   uint16_t btncount1, btncount2;
   const uint8_t *mine, *theirs;
   bool ret          = true;
   size_t check_cap  = MAX(128 << 10, MAX(128 * sizeof(bsv_key_data_t),
            512 * sizeof(bsv_input_data_t)));
   uint8_t *buf      = NULL;
   size_t movie_pos  = intfstream_tell(movie->file);
   int64_t opos      = 0;
   size_t count_at   = REPLAY_HEADER_FRAME_COUNT_INDEX * sizeof(uint32_t);
/* @n bytes of the other replay at opos, NULL past its end */
#define OTHER_TAKE(n) (((uint64_t)(n) <= (uint64_t)(other_len - opos)) \
      ? (opos += (int64_t)(n), other_movie + opos - (int64_t)(n)) : NULL)
#define MINE_TAKE(n) bsv_movie_take(movie->file, &buf, check_cap, (size_t)(n))
   if (other_len < 0)
      return false;
   intfstream_rewind(movie->file);
   mine   = MINE_TAKE(REPLAY_HEADER_LEN_BYTES);
   theirs = OTHER_TAKE(REPLAY_HEADER_LEN_BYTES);
   /* Don't want to compare frame counts */
   if (     !mine || !theirs
         || memcmp(mine, theirs, count_at) != 0
         || memcmp(mine + count_at + sizeof(uint32_t),
                   theirs + count_at + sizeof(uint32_t),
                   REPLAY_HEADER_LEN_BYTES - count_at - sizeof(uint32_t)) != 0)
   {
      RARCH_ERR("[Replay] Headers of two movies differ, not same timeline\n");
      ret = false;
      goto exit;
   }
   intfstream_seek(movie->file, movie->min_file_pos, SEEK_SET);
   /* assumption: both headers have the same state size */
   opos = (int64_t)movie->min_file_pos <= other_len
      ? (int64_t)movie->min_file_pos : other_len;
   if (movie->version == 0)
   {
      int64_t i;
      /* no choice but to memcmp the whole stream against the other */
      for (i = 0; ret && i < check_limit; i += check_cap)
      {
         int64_t read_end = MIN(check_limit - i, (int64_t)check_cap);
         mine   = MINE_TAKE(read_end);
         theirs = OTHER_TAKE(read_end);
         if (!mine || !theirs || memcmp(mine, theirs, (size_t)read_end) != 0)
         {
            RARCH_ERR("[Replay] One or the other replay checkpoint has different byte values\n");
            ret = false;
            goto exit;
         }
      }
      goto exit;
   }
   while (  intfstream_tell(movie->file) < check_limit
         && opos < check_limit)
   {
      if (intfstream_tell(movie->file) < 0)
      {
         RARCH_ERR("[Replay] One or the other replay checkpoint has ended prematurely\n");
         ret = false;
         goto exit;
      }
      /* skip past backref */
      if (movie->version > 1)
      {
         intfstream_seek(movie->file, sizeof(uint32_t), SEEK_CUR);
         opos = MIN(opos + (int64_t)sizeof(uint32_t), other_len);
      }
      keycount1 = UINT8_MAX;
      keycount2 = UINT8_MAX;
      if (     !(mine   = MINE_TAKE(1)) || !(theirs = OTHER_TAKE(1))
            || (keycount1 = *mine) != (keycount2 = *theirs))
      {
         RARCH_ERR("[Replay] Replay checkpoints disagree on key count, %d vs %d (255 means read error)\n", keycount1, keycount2);
         ret = false;
         goto exit;
      }
      if (     !(mine   = MINE_TAKE(keycount1 * sizeof(bsv_key_data_t)))
            || !(theirs = OTHER_TAKE(keycount2 * sizeof(bsv_key_data_t)))
            || memcmp(mine, theirs, keycount1 * sizeof(bsv_key_data_t)) != 0)
      {
         RARCH_ERR("[Replay] Replay checkpoints disagree on key data\n");
         ret = false;
         goto exit;
      }
      if (     !(mine   = MINE_TAKE(2)) || !(theirs = OTHER_TAKE(2))
            || memcmp(mine, theirs, 2) != 0)
      {
         RARCH_ERR("[Replay] Replay checkpoints disagree on input count\n");
         ret = false;
         goto exit;
      }
      memcpy(&btncount1, mine, 2);
      btncount1 = swap_if_big16(btncount1);
      btncount2 = btncount1;
      /* One frame's inputs at most, as the reader's own input_events
       * bound does. */
      if (btncount1 > ARRAY_SIZE(movie->input_events))
      {
         RARCH_ERR("[Replay] Replay frame has too many inputs\n");
         ret = false;
         goto exit;
      }
      if (     !(mine   = MINE_TAKE(btncount1 * sizeof(bsv_input_data_t)))
            || !(theirs = OTHER_TAKE(btncount2 * sizeof(bsv_input_data_t)))
            || memcmp(mine, theirs, btncount1 * sizeof(bsv_input_data_t)) != 0)
      {
         RARCH_ERR("[Replay] Replay checkpoints disagree on input data\n");
         ret = false;
         goto exit;
      }
      if (     !(mine   = MINE_TAKE(1)) || !(theirs = OTHER_TAKE(1))
            || (frametok1 = *mine) != (frametok2 = *theirs))
      {
         RARCH_ERR("[Replay] Replay checkpoints disagree on frame token\n");
         ret = false;
         goto exit;
      }
      switch (frametok1)
      {
         case REPLAY_TOKEN_INVALID:
            RARCH_ERR("[Replay] Both replays are somehow invalid\n");
            ret = false;
            goto exit;
         case REPLAY_TOKEN_REGULAR_FRAME:
            break;
         case REPLAY_TOKEN_CHECKPOINT_FRAME:
            if (     !(mine   = MINE_TAKE(sizeof(uint64_t)))
                  || !(theirs = OTHER_TAKE(sizeof(uint64_t)))
                  || memcmp(mine, theirs, sizeof(uint64_t)) != 0)
            {
               RARCH_ERR("[Replay] Replay checkpoints disagree on size or scheme\n");
               ret = false;
               goto exit;
            }
            memcpy(&size1, mine, sizeof(uint64_t));
            size1 = swap_if_big64(size1);
            size2 = size1;
            if (     !bsv_movie_skip_forward(movie->file, size1)
                  || size2 > (uint64_t)(other_len - opos))
            {
               RARCH_ERR("[Replay] Replay checkpoint size past the end\n");
               ret = false;
               goto exit;
            }
            opos += (int64_t)size2;
            break;
         case REPLAY_TOKEN_CHECKPOINT2_FRAME:
         {
            uint32_t cpsize;
            /* read cp2 header:
               - one byte compression codec, one byte encoding scheme
               - 4 byte uncompressed unencoded size, 4 byte uncompressed encoded size
               - 4 byte compressed, encoded size
               - the data will follow
            */
            if (     !(mine   = MINE_TAKE(2 + sizeof(uint32_t) * 3))
                  || !(theirs = OTHER_TAKE(2 + sizeof(uint32_t) * 3))
                  || memcmp(mine, theirs, 2 + sizeof(uint32_t) * 3) != 0)
            {
               ret = false;
               goto exit;
            }
            memcpy(&cpsize, mine + 10, sizeof(uint32_t));
            cpsize = swap_if_big32(cpsize);
            /* The data is not compared, only stepped over, in both */
            if (     !bsv_movie_skip_forward(movie->file, cpsize)
                  || (uint64_t)cpsize > (uint64_t)(other_len - opos))
            {
               RARCH_ERR("[Replay] Replay checkpoint size past the end\n");
               ret = false;
               goto exit;
            }
            opos += (int64_t)cpsize;
            break;
         }
         default:
            RARCH_ERR("[Replay] Unrecognized frame token in both replays\n");
            ret = false;
            goto exit;
      }
   }
 exit:
#undef OTHER_TAKE
#undef MINE_TAKE
   free(buf);
   intfstream_seek(movie->file, movie_pos, SEEK_SET);
   return ret;
}

bool replay_set_serialized_data(input_driver_state_t *input_st, void *buf,
      size_t len)
{
   uint8_t *buffer                = (uint8_t*)buf;
   bsv_movie_t *handle            = input_st->bsv_movie_state_handle;
   bool playback                  = (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_PLAYBACK)  ? true : false;
   bool recording                 = (input_st->bsv_movie_state.flags & BSV_FLAG_MOVIE_RECORDING) ? true : false;
   /* If there is no current replay, ignore this entirely.
      TODO/FIXME: Later, consider loading up the replay
      and allow the user to continue it?
      Or would that be better done from the replay hotkeys?
    */
   if (!(playback || recording))
      return true;

   if (!handle)
      return false;
   handle->cur_save_valid  = false;
   handle->last_save_valid = false;
   if (!buffer)
   {
      if (recording)
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_FAILED_INCOMPAT);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
         RARCH_ERR("[Replay] %s.\n", _msg);
         return false;
      }

      if (playback)
      {
         const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_HALT_INCOMPAT);
         runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
               MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
         RARCH_WARN("[Replay] %s.\n", _msg);
         movie_stop(input_st);
      }
   }
   else
   {
      int64_t ident;
      uint8_t *header;
      /* @len is the savestate block's size, which the state loader has
       * bounded; the length word and header must fit inside it. */
      if (len < sizeof(uint32_t) + REPLAY_HEADER_LEN_BYTES)
      {
         RARCH_ERR("[Replay] Replay block in state too short\n");
         return false;
      }
      /* avoid unaligned 8-byte read */
      header = buffer + sizeof(uint32_t);
      memcpy(&ident, header + REPLAY_HEADER_IDENTIFIER_INDEX * sizeof(uint32_t), sizeof(ident));
      ident = swap_if_big64(ident);

      if (ident == handle->identifier) /* is compatible? */
      {
         int32_t loaded_len;
         int64_t handle_idx;
         bool same_timeline;

         memcpy(&loaded_len, buffer, sizeof(loaded_len));
         loaded_len = swap_if_big32(loaded_len);

         /* loaded_len is the byte length of the entire embedded replay
          * (header + body) as recorded by replay_get_serialized_data.
          * A malicious save state can declare a negative length (which
          * casts to huge size_t in the downstream intfstream_write)
          * or a length smaller than the replay header itself. Refuse
          * before any seek/write picks it up. */
         if (     loaded_len < (int32_t)REPLAY_HEADER_LEN_BYTES
               || (size_t)loaded_len > len - sizeof(uint32_t))
         {
            RARCH_ERR("[Replay] Refusing malformed replay state "
                  "(loaded_len=%d, must be >= %d)\n",
                  (int)loaded_len, (int)REPLAY_HEADER_LEN_BYTES);
            return false;
         }

         handle_idx            = intfstream_tell(handle->file);
         same_timeline         = replay_check_same_timeline(handle, header, loaded_len);
         /* If the state is part of this replay, go back to that state
            and fast forward/rewind the replay.

            If the savestate movie is after the current replay
            length we can replace the current replay data with it,
            but if it's earlier we can rewind the replay to the
            savestate movie time point.

            This can truncate the current replay if we're in recording mode.
          */
         if (playback && loaded_len > handle_idx)
         {
            const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_FAILED_FUTURE_STATE);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
            RARCH_ERR("[Replay] %s.\n", _msg);
            return false;
         }
         else if (playback && !same_timeline)
         {
            const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_FAILED_WRONG_TIMELINE);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
            RARCH_ERR("[Replay] %s.\n", _msg);
            return false;
         }
         else if (recording && (loaded_len > handle_idx || !same_timeline))
         {
            if (!same_timeline)
            {
               const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_OVERWRITING_REPLAY);
               runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                     MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
               RARCH_WARN("[Replay] %s.\n", _msg);
            }
#ifdef HAVE_STATESTREAM
            if (handle->superblocks)
               uint32s_index_remove_after(handle->superblocks, 0);
            if (handle->blocks)
               uint32s_index_remove_after(handle->blocks, 0);
#endif
            intfstream_rewind(handle->file);
            bsv_movie_put(handle, header, loaded_len);
            handle->write_end = UINT64_MAX;
            /* also need to update/reinit frame_pos,
               frame_counter--rewind won't work properly unless we do. */
            /* TODO: in the future, if same_timeline, don't clear
               indices above and only scan forward from handle_idx. */
            /* TODO use backrefs to help here */
            bsv_movie_scan_from_start(handle, loaded_len);
         }
         else
         {
#ifdef HAVE_STATESTREAM
            if (handle->superblocks)
               uint32s_index_remove_after(handle->superblocks, 0);
            if (handle->blocks)
               uint32s_index_remove_after(handle->blocks, 0);
#endif
            intfstream_seek(handle->file, loaded_len, SEEK_SET);
            /* TODO: in the future, don't clear indices above and only
               update frame counter and remove index entries after the
               loaded movie's frame counter */
            /* TODO use backrefs to help here */
            bsv_movie_scan_from_start(handle, loaded_len);
            if (recording)
               intfstream_truncate(handle->file, loaded_len);
            handle->write_end = UINT64_MAX;
         }
      }
      else
      {
         /* otherwise, if recording do not allow the load */
         if (recording)
         {
            const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_FAILED_INCOMPAT);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_ERROR);
            RARCH_ERR("[Replay] %s.\n", _msg);
            return false;
         }
         /* if in playback, halt playback and go to that state normally */
         if (playback)
         {
            const char *_msg = msg_hash_to_str(MSG_REPLAY_LOAD_STATE_HALT_INCOMPAT);
            runloop_msg_queue_push(_msg, strlen(_msg), 1, 180, true, NULL,
                  MESSAGE_QUEUE_ICON_DEFAULT, MESSAGE_QUEUE_CATEGORY_WARNING);
            RARCH_WARN("[Replay] %s.\n", _msg);
            movie_stop(input_st);
         }
      }
   }
   return true;
}

void bsv_movie_poll(input_driver_state_t *input_st)
{
   bsv_movie_t *handle = input_st->bsv_movie_state_handle;
   if (runloop_key_event_is_frontend())
   {
      int i;
      for (i = 0; i < handle->key_event_count; i++)
      {
         const bsv_key_data_t *k = &handle->key_events[i];
#ifdef HAVE_CHEEVOS
         rcheevos_pause_hardcore();
#endif
         input_keyboard_event_core(k->down, swap_if_big32(k->code),
               swap_if_big32(k->character), swap_if_big16(k->mod), true);
      }
      /* Have to clear here so we don't double-apply key events */
      /* Zero out key events when playing back or recording */
      handle->key_event_count = 0;
   }
}

int16_t bsv_movie_read_state(input_driver_state_t *input_st,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   int16_t bsv_result = 0;
   bsv_movie_t *movie = input_st->bsv_movie_state_handle;
   if (bsv_movie_handle_read_input_event(movie, port, device, idx, id, &bsv_result))
   {
#ifdef HAVE_CHEEVOS
      rcheevos_pause_hardcore();
#endif
      return bsv_result;
   }
   return 0;
}

#ifdef HAVE_STATESTREAM
/* The movie's stream [@which: 0 the encoder's, 1 the decoder's] over
 * @size bytes at @buf, from their start: one stream for the movie's
 * life, pointed at each checkpoint's buffer in turn. */
static intfstream_t *bsv_movie_mem_stream(bsv_movie_t *movie,
      unsigned which, uint8_t *buf, size_t size, bool writable)
{
   intfstream_info_t info;
   info.type             = INTFSTREAM_MEMORY;
   info.memory.buf.data  = buf;
   info.memory.buf.size  = size;
   info.memory.writable  = writable;
   if (     movie->mem_stream[which]
         && intfstream_resize(movie->mem_stream[which], &info))
      return movie->mem_stream[which];
   return (movie->mem_stream[which] = intfstream_open_memory(buf,
            writable ? RETRO_VFS_FILE_ACCESS_READ_WRITE
                     : RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE, size));
}

int64_t bsv_movie_write_deduped_state(bsv_movie_t *movie, uint8_t *state,
      size_t state_size, uint8_t *output, size_t output_capacity)
{
   uint32_t i;
   int64_t encoded_size;
   size_t superblock, block;
   size_t block_byte_size      = movie->blocks->object_size*4;
   size_t superblock_size      = movie->superblocks->object_size;
   size_t superblock_byte_size = superblock_size*block_byte_size;
   size_t superblock_count     = state_size / superblock_byte_size + (state_size % superblock_byte_size != 0);
   /* The superblock index list and the zero-padded tail block share one
    * buffer the movie keeps; the padded block sits behind the list on a
    * 64-byte boundary and is only touched by the final partial
    * superblock, if there is one. */
   size_t superblock_buf_bytes = ((superblock_size * sizeof(uint32_t)) + 63) & ~(size_t)63;
   uint32_t *superblock_buf    = (uint32_t*)bsv_movie_scratch(movie, 2,
         superblock_buf_bytes + block_byte_size);
   uint8_t *padded_block;
   intfstream_t *out_stream    = bsv_movie_mem_stream(movie, 0, output,
         output_capacity, true);
   bool can_compare_saves = movie->last_save_valid && movie->last_save
      && movie->last_save_size >= state_size;
   /* A replay being played back may have sized the list for fewer
    * superblocks. */
   if (     movie->last_save_size < state_size
         || movie->superblock_seq_len < superblock_count)
   {
      free(movie->superblock_seq);
      movie->superblock_seq     = NULL;
      movie->superblock_seq_len = 0;
   }
   if (!movie->superblock_seq)
   {
      movie->cur_save_valid     = false;
      movie->last_save_valid    = false;
      movie->superblock_seq     = (uint32_t*)calloc(superblock_count, sizeof(uint32_t));
      movie->superblock_seq_len = movie->superblock_seq ? superblock_count : 0;
   }
   if (!superblock_buf || !out_stream || !movie->superblock_seq)
      goto fail;
   padded_block = (uint8_t*)superblock_buf + superblock_buf_bytes;
   rmsgpack_write_int(out_stream, BSV_IFRAME_START_TOKEN);
   rmsgpack_write_int(out_stream, movie->frame_counter);
   for (superblock = 0; superblock < superblock_count; superblock++)
   {
      uint32s_insert_result_t found_block;
      movie->enc_superblocks++;
      for (block = 0; block < superblock_size; block++)
      {
         size_t block_start = superblock*superblock_byte_size+block*block_byte_size;
         size_t block_end = MIN(block_start + block_byte_size, state_size);
         if (block_start > state_size)
         {
            /* pad superblocks with zero blocks */
            found_block.index  = 0;
            found_block.is_new = false;
         }
         else if (   can_compare_saves
                  && (++movie->enc_memcmps)
                  && memcmp(movie->last_save + block_start,
                         state + block_start,
                         block_end-block_start) == 0)
         {
            movie->enc_skipped_blocks++;
            found_block.index = uint32s_index_get(movie->superblocks,
                  movie->superblock_seq[superblock])[block];
            found_block.is_new = false;
            /* bump usage count */
            uint32s_index_bump_count(movie->blocks, found_block.index);
         }
         else if (block_start + block_byte_size > state_size)
         {
            memcpy(padded_block, state+block_start, state_size - block_start);
            memset(padded_block + (state_size-block_start),
                  0, block_byte_size-(state_size-block_start));
            found_block = uint32s_index_insert(movie->blocks,
                  (uint32_t*)padded_block,
                  movie->frame_counter);
            movie->enc_hashes++;
         }
         else
         {
            movie->enc_hashes++;
            found_block = uint32s_index_insert(movie->blocks,
                  (uint32_t*)(state+block_start),
                  movie->frame_counter);
         }
         movie->enc_blocks++;
         if (found_block.index == UINT32S_INDEX_NONE)
            goto fail;

         if (found_block.is_new)
         {
            /* write "here is a new block" and new block to file */
            rmsgpack_write_int(out_stream, BSV_IFRAME_NEW_BLOCK_TOKEN);
            rmsgpack_write_int(out_stream, found_block.index);
            /* Cast is fine, a single block can't be super big */
            rmsgpack_write_bin(out_stream, (uint8_t*)uint32s_index_get(movie->blocks, found_block.index), (uint32_t)block_byte_size);
         }
         else
            movie->enc_reused_blocks++;
         superblock_buf[block] = found_block.index;
      }
      found_block = uint32s_index_insert(movie->superblocks, superblock_buf, movie->frame_counter);
      if (found_block.index == UINT32S_INDEX_NONE)
         goto fail;
      if (found_block.is_new)
      {
         /* write "here is a new superblock" and new superblock to file */
         rmsgpack_write_int(out_stream, BSV_IFRAME_NEW_SUPERBLOCK_TOKEN);
         rmsgpack_write_int(out_stream, found_block.index);
         /* Cast is fine, a single superblock can't be billions of blocks long */
         rmsgpack_write_array_header(out_stream, (uint32_t)superblock_size);
         for (i = 0; i < superblock_size; i++)
            rmsgpack_write_int(out_stream, superblock_buf[i]);
      }
      else
         movie->enc_reused_superblocks++;
      movie->superblock_seq[superblock] = found_block.index;
   }
   uint32s_index_commit(movie->blocks);
   /* Superblocks are small enough that there's no real benefit to garbage collecting them */
   /* uint32s_index_commit(movie->superblocks); */
   /* write "here is the superblock seq" and superblock seq to file */
   rmsgpack_write_int(out_stream, BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN);
   /* Cast is fine, we won't have billions of superblocks */
   rmsgpack_write_array_header(out_stream, (uint32_t)superblock_count);
   for (i = 0; i < superblock_count; i++)
       rmsgpack_write_int(out_stream, movie->superblock_seq[i]);
   movie->cur_save_valid = true;
   encoded_size          = intfstream_tell(out_stream);
   movie->enc_checkpoints++;
   movie->enc_bytes_in  += state_size;
   movie->enc_bytes_out += encoded_size;
   return encoded_size;

fail:
   /* The indices may hold blocks this checkpoint never wrote out, so
    * the recording cannot go on; the caller ends it. */
   RARCH_ERR("[STATESTREAM] out of memory encoding checkpoint\n");
   movie->cur_save_valid  = false;
   movie->last_save_valid = false;
   return -1;
}

/* One value of a statestream checkpoint, as rmsgpack_read() reports
 * it: a number, or an array of numbers read into @dst. A block's
 * payload is read by rmsgpack_read_bin_into() instead. */
enum
{
   BSV_DEC_NONE = 0,
   BSV_DEC_NUM,
   BSV_DEC_ARRAY,
   BSV_DEC_OTHER
};

struct bsv_dec_value
{
   uint64_t num;
   uint32_t *dst;       /* an array's numbers land here */
   bsv_movie_t *grow;   /* when set, @dst is its scratch, grown to fit */
   size_t dst_len, n;
   uint32_t len;        /* an array's length */
   uint8_t type;
};

static int bsv_dec_num(uint64_t num, void *data)
{
   struct bsv_dec_value *v = (struct bsv_dec_value*)data;
   if (v->type == BSV_DEC_ARRAY)
   {
      if (v->n >= v->dst_len)
         return -1;
      /* Block and superblock indices are 32-bit */
      v->dst[v->n++] = (uint32_t)num;
      return 0;
   }
   v->type = BSV_DEC_NUM;
   v->num  = num;
   return 0;
}

static int bsv_dec_int(int64_t num, void *data)
{
   return bsv_dec_num((uint64_t)num, data);
}

static int bsv_dec_array_start(uint32_t len, void *data)
{
   struct bsv_dec_value *v = (struct bsv_dec_value*)data;
   if (v->type != BSV_DEC_NONE)
      return -1;
   v->type = BSV_DEC_ARRAY;
   v->len  = len;
   v->n    = 0;
   if (v->grow && v->dst_len < len)
   {
      v->dst     = (uint32_t*)bsv_movie_scratch(v->grow, 2,
            (size_t)len * sizeof(uint32_t));
      v->dst_len = v->dst ? len : 0;
   }
   return len <= v->dst_len ? 0 : -1;
}

/* Anything else is no part of a checkpoint: taken as the wrong type,
 * or an array's end. */
static int bsv_dec_other(void *data)
{
   struct bsv_dec_value *v = (struct bsv_dec_value*)data;
   if (v->type != BSV_DEC_NONE)
      return -1;
   v->type = BSV_DEC_OTHER;
   return 0;
}

static int bsv_dec_bool(int b, void *data)
{
   (void)b;
   return bsv_dec_other(data);
}

static int bsv_dec_string(char *s, uint32_t len, void *data)
{
   (void)len;
   free(s);
   return bsv_dec_other(data);
}

static int bsv_dec_bin(void *buf, uint32_t len, void *data)
{
   (void)len;
   free(buf);
   return bsv_dec_other(data);
}

static int bsv_dec_map_start(uint32_t len, void *data)
{
   (void)len;
   bsv_dec_other(data);
   return -1;
}

static struct rmsgpack_read_callbacks bsv_dec_callbacks = {
   bsv_dec_other,
   bsv_dec_bool,
   bsv_dec_int,
   bsv_dec_num,
   bsv_dec_string,
   bsv_dec_bin,
   bsv_dec_map_start,
   bsv_dec_array_start
};

/* The next value, an array's numbers into @dst_len at @dst (or into
 * @grow's scratch). */
static int bsv_dec_read(intfstream_t *stream, struct bsv_dec_value *v,
      uint32_t *dst, size_t dst_len, bsv_movie_t *grow)
{
   int rv;
   v->type    = BSV_DEC_NONE;
   v->dst     = dst;
   v->dst_len = dst_len;
   v->grow    = grow;
   v->n       = 0;
   v->len     = 0;
   rv = rmsgpack_read(stream, &bsv_dec_callbacks, v);
   return rv;
}

bool bsv_movie_read_deduped_state(bsv_movie_t *movie, uint8_t *encoded, size_t encoded_size)
{
   size_t i, len;
   int rv;
   struct bsv_dec_value v;
   bool ret                    = false;
   size_t state_size           = movie->cur_save_size;
   size_t block_byte_size      = movie->blocks->object_size*4;
   size_t superblock_byte_size = movie->superblocks->object_size*block_byte_size;
   uint32_t *slot;
   uint32_t bin_len            = 0;
   intfstream_t *read_mem      = NULL;
   if (!movie->cur_save) {
      RARCH_ERR("[STATESTREAM] movie has no current serialized save\n");
      goto exit;
   }
   /* The block layout comes from the replay header. */
   if (!block_byte_size || !superblock_byte_size)
   {
      RARCH_ERR("[STATESTREAM] replay has no block layout\n");
      goto exit;
   }
   if (!(read_mem = bsv_movie_mem_stream(movie, 1, encoded, encoded_size,
               false)))
   {
      RARCH_ERR("[STATESTREAM] failed to open the checkpoint\n");
      goto exit;
   }
   movie->dec_checkpoints++;
   /* The sequence is about to describe this checkpoint, not last_save */
   movie->last_save_valid = false;
   if (bsv_dec_read(read_mem, &v, NULL, 0, NULL) < 0 || v.type != BSV_DEC_NUM)
   {
      RARCH_ERR("[STATESTREAM] start token type is wrong\n");
      goto exit;
   }
   if (v.num != BSV_IFRAME_START_TOKEN)
   {
      RARCH_ERR("[STATESTREAM] start token value is wrong\n");
      goto exit;
   }
   if (bsv_dec_read(read_mem, &v, NULL, 0, NULL) < 0 || v.type != BSV_DEC_NUM)
   {
      RARCH_ERR("[STATESTREAM] frame counter type is wrong\n");
      goto exit;
   }
   /*frame_counter = v.num;*/
   while (bsv_dec_read(read_mem, &v, NULL, 0, NULL) >= 0)
   {
      uint32_t index;
      if (v.type != BSV_DEC_NUM)
      {
         RARCH_ERR("[STATESTREAM] state update chunk token type is wrong\n");
         goto exit;
      }
      switch (v.num)
      {
         case BSV_IFRAME_NEW_BLOCK_TOKEN:
            if (bsv_dec_read(read_mem, &v, NULL, 0, NULL) < 0
                  || v.type != BSV_DEC_NUM)
            {
               RARCH_ERR("[STATESTREAM] new block index type is wrong\n");
               goto exit;
            }
            /* Block indexes must be 32bit */
            index = (uint32_t)v.num;
            /* The block is read into the slot the index keeps it in */
            if (     !(slot = uint32s_index_slot(movie->blocks))
                  || rmsgpack_read_bin_into(read_mem, slot,
                     (uint32_t)block_byte_size, &bin_len) < 0)
            {
               RARCH_ERR("[STATESTREAM] new block value type is wrong\n");
               goto exit;
            }
            if (bin_len != block_byte_size)
            {
               RARCH_ERR("[STATESTREAM] new block binary length is wrong: %d vs %d\n",
                     bin_len, block_byte_size);
               goto exit;
            }
            if (!uint32s_index_insert_exact(movie->blocks, index,
                     slot, movie->frame_counter))
            {
               RARCH_ERR("[STATESTREAM] couldn't insert new block at right index %d\n", index);
               goto exit;
            }
            break;
         case BSV_IFRAME_NEW_SUPERBLOCK_TOKEN:
            if (bsv_dec_read(read_mem, &v, NULL, 0, NULL) < 0
                  || v.type != BSV_DEC_NUM)
            {
               RARCH_ERR("[STATESTREAM] new superblock index type is wrong\n");
               goto exit;
            }
            /* Block indices are 32-bit */
            index = (uint32_t)v.num;
            len   = movie->superblocks->object_size;
            /* The numbers go straight into the slot the index keeps
             * the superblock in. */
            if (!(slot = uint32s_index_slot(movie->superblocks)))
            {
               RARCH_ERR("[STATESTREAM] out of memory for superblock\n");
               goto exit;
            }
            rv = bsv_dec_read(read_mem, &v, slot, len, NULL);
            if (v.type != BSV_DEC_ARRAY)
            {
               if (rv < 0)
                  RARCH_ERR("[STATESTREAM] array read failed\n");
               else
                  RARCH_ERR("[STATESTREAM] new superblock contents type is wrong\n");
               goto exit;
            }
            if (v.len != len)
            {
               RARCH_ERR("[STATESTREAM] new superblock contents length is wrong\n");
               goto exit;
            }
            if (rv < 0)
            {
               RARCH_ERR("[STATESTREAM] array read failed\n");
               goto exit;
            }
            if (!uint32s_index_insert_exact(movie->superblocks, index, slot, movie->frame_counter))
            {
               RARCH_ERR("[STATESTREAM] new superblock couldn't be inserted at right index\n");
               goto exit;
            }
            break;
         case BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN:
            /* The sequence is read into the movie's scratch: the list
             * it replaces is compared against below. */
            if (     bsv_dec_read(read_mem, &v, NULL, 0, movie) < 0
                  || v.type != BSV_DEC_ARRAY)
            {
               RARCH_ERR("[STATESTREAM] superblock seq type is wrong\n");
               goto exit;
            }
            len = v.len;
            /* The list is indexed by position in this sequence. */
            if (movie->superblock_seq && movie->superblock_seq_len < len)
            {
               free(movie->superblock_seq);
               movie->superblock_seq     = NULL;
               movie->superblock_seq_len = 0;
            }
            if (!movie->superblock_seq && len)
            {
               if (!(movie->superblock_seq = (uint32_t*)calloc(len, sizeof(uint32_t))))
               {
                  RARCH_ERR("[STATESTREAM] out of memory for superblock seq\n");
                  goto exit;
               }
               movie->superblock_seq_len = len;
               movie->cur_save_valid     = false;
            }
            for (i = 0; i < len; i++)
            {
               size_t j;
               uint32_t *sb;
               uint32_t *prev_sb       = NULL;
               uint32_t superblock_idx = v.dst[i];
               /* if this superblock is the same as last time, no need to scan the blocks. */
               if (movie->cur_save_valid && movie->cur_save && superblock_idx == movie->superblock_seq[i])
               {
                  sb = uint32s_index_get(movie->superblocks, movie->superblock_seq[i]);
                  if (!sb)
                  {
                     RARCH_ERR("[STATESTREAM] superblock %u is not in the replay\n", superblock_idx);
                     goto exit;
                  }
                  uint32s_index_bump_count(movie->superblocks, movie->superblock_seq[i]);
                  /* We do need to increment all the involved block counts though */
                  for (j = 0; j < movie->superblocks->object_size; j++)
                     uint32s_index_bump_count(movie->blocks, sb[j]);
                  continue;
               }
               /* The superblock cur_save holds here: a block it has in
                * the same place is in cur_save already.  Block indexes
                * are only reused after the indexes are cut back, which
                * clears cur_save_valid. */
               if (movie->cur_save_valid)
                  prev_sb = uint32s_index_get(movie->superblocks,
                        movie->superblock_seq[i]);
               movie->superblock_seq[i] = superblock_idx;
               sb = uint32s_index_get(movie->superblocks, superblock_idx);
               if (!sb)
               {
                  RARCH_ERR("[STATESTREAM] superblock %u is not in the replay\n", superblock_idx);
                  goto exit;
               }
               uint32s_index_bump_count(movie->superblocks, superblock_idx);
               for (j = 0; j < movie->superblocks->object_size; j++)
               {
                  uint8_t *block;
                  uint32_t block_idx = sb[j];
                  size_t block_start = MIN(i*superblock_byte_size+j*block_byte_size, state_size);
                  size_t block_end = MIN(block_start+block_byte_size, state_size);
                  /* This (==) can only happen in the last superblock, if it was padded with extra blocks. */
                  if (block_end <= block_start)
                     break;
                  block = (uint8_t *)uint32s_index_get(movie->blocks, block_idx);
                  if (!block)
                  {
                     RARCH_ERR("[STATESTREAM] block %u is not in the replay\n", block_idx);
                     goto exit;
                  }
                  uint32s_index_bump_count(movie->blocks, block_idx);
                  if (!prev_sb || prev_sb[j] != block_idx)
                     memcpy(movie->cur_save+block_start, (uint8_t*)block, block_end-block_start);
               }
            }
            /* Superblocks a short sequence leaves out are the zero one */
            if (len < state_size / superblock_byte_size
                  + (state_size % superblock_byte_size != 0))
            {
               memset(movie->cur_save + len * superblock_byte_size, 0,
                     state_size - len * superblock_byte_size);
               for (i = len; i < movie->superblock_seq_len; i++)
                  movie->superblock_seq[i] = 0;
            }
            /* cur_save holds what the sequence describes: the next
             * checkpoint copies only the superblocks it changes */
            movie->cur_save_valid = true;
            ret = true;
            goto exit;
         default:
            RARCH_ERR("[STATESTREAM] state update chunk token value is invalid: %d @ %x\n", (int)v.num, (unsigned)intfstream_tell(read_mem));
            goto exit;
      }
   }
exit:
   uint32s_index_commit(movie->blocks);
   /* Superblocks are small enough that there's no real benefit to garbage collecting them */
   /* uint32s_index_commit(movie->superblocks); */
   if (!ret)
   {
      RARCH_ERR("[STATESTREAM] made it to end without superblock seq\n");
      /* A failed decode can leave superblock_seq ahead of cur_save. */
      movie->cur_save_valid = false;
      return false;
   }
   return ret;
}
#endif

bool movie_commit_checkpoint(input_driver_state_t *input_st)
{
   if (!input_st->bsv_movie_state_handle)
      return false;
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_FORCE_CHECKPOINT;
   return true;
}

bool movie_seek_to_frame(input_driver_state_t *input_st, int64_t frame)
{
   if (!input_st->bsv_movie_state_handle
         || BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
      return false;
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
   if (!movie_find_checkpoint_before(input_st->bsv_movie_state_handle, frame, true,
               &input_st->bsv_movie_state.seek_target_pos,
               &input_st->bsv_movie_state.seek_target_frame))
      return false;
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_SEEK_TO_FRAME;
   return true;
}

bool movie_skip_to_next_checkpoint(input_driver_state_t *input_st)
{
   bool paused = !!(runloop_get_flags() & RUNLOOP_FLAG_PAUSED);
   /* Can't skip forward in an unpaused recording replay. */
   if (      !input_st->bsv_movie_state_handle
         || (!input_st->bsv_movie_state_handle->playback && !paused)
         || input_st->bsv_movie_state_handle->version == 0
         || BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
      return false;
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_NEXT_CHECKPOINT;
   return true;
}

bool movie_skip_to_prev_checkpoint(input_driver_state_t *input_st)
{
   if (  !input_st->bsv_movie_state_handle
       || input_st->bsv_movie_state_handle->version == 0
       || BSV_MOVIE_IS_NETPLAY(input_st->bsv_movie_state_handle))
      return false;
#ifdef HAVE_CHEEVOS
   if (rcheevos_hardcore_active())
      return false;
#endif
   input_st->bsv_movie_state.flags |= BSV_FLAG_MOVIE_PREV_CHECKPOINT;
   return true;
}
