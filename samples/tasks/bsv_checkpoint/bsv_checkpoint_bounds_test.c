/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (bsv_checkpoint_bounds_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Bounds test for the checkpoints in a .bsv replay file, read by
 * bsv_movie_load_checkpoint() in input/bsv/bsvmovie.c.
 *
 * A checkpoint starts with three sizes from the file: the state
 * size, the encoded size and the compressed size.  cur_save holds
 * 'size' bytes, uncompressed data is read straight into its decode
 * buffer, and uncompressed raw data is read into cur_save itself,
 * which the movie keeps.  The test feeds the function checkpoints
 * whose sizes disagree, truncated checkpoints and skipped ones, with
 * buffers at their exact sizes so AddressSanitizer reports any
 * overflow, double free or leak, and checks that cur_save_size never
 * claims more than cur_save holds and that a buffer large enough for a
 * checkpoint is kept, whatever size the one before it had.
 *
 * The function below is a verbatim copy, built against the stand-ins
 * that follow; only the uncompressed path is compiled (no zlib, no
 * zstd, no statestream).  If bsv_movie_load_checkpoint,
 * bsv_movie_cur_save_fit, bsv_movie_view, bsv_movie_lend_checkpoint,
 * bsv_movie_scratch or bsv_movie_skip_forward changes, the copy must
 * follow. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#define RARCH_ERR(...)  ((void)0)
#define RARCH_WARN(...) ((void)0)
#define swap_if_big32(x) (x)
#define BSV_FLAG_MOVIE_END 1

/* Production values from input/input_driver.h. */
enum
{
   REPLAY_CHECKPOINT2_COMPRESSION_NONE = 0,
   REPLAY_CHECKPOINT2_COMPRESSION_ZLIB,
   REPLAY_CHECKPOINT2_COMPRESSION_ZSTD
};
enum
{
   REPLAY_CHECKPOINT2_ENCODING_RAW = 0,
   REPLAY_CHECKPOINT2_ENCODING_STATESTREAM
};
typedef enum
{
   REPLAY_CPBEHAVIOR_DESERIALIZE = 0,
   REPLAY_CPBEHAVIOR_UPDATE,
   REPLAY_CPBEHAVIOR_SKIP
} replay_checkpoint_behavior;

/* An in-memory stream: reads stop at the end of the data. */
typedef struct
{
   const uint8_t *data;
   size_t len;
   size_t pos;
} intfstream_t;

static int64_t intfstream_read(intfstream_t *f, void *dst, size_t len)
{
   size_t left = f->pos < f->len ? f->len - f->pos : 0;
   if (left > len)
      left = len;
   memcpy(dst, f->data + f->pos, left);
   f->pos += left;
   return (int64_t)left;
}

/* Like a file, a seek may land past the end; only reads stop there. */
static int64_t intfstream_seek(intfstream_t *f, int64_t off, int whence)
{
   (void)whence;
   f->pos += (size_t)off;
   return 0;
}

static int64_t intfstream_tell(intfstream_t *f) { return (int64_t)f->pos; }

/* While set, lends in place what it holds at the position, as a mapped
 * file does; otherwise it lends nothing, as a file read through its
 * descriptor. */
static bool stream_lends = false;
static int64_t intfstream_view(intfstream_t *f, uint64_t len,
      const uint8_t **ptr)
{
   size_t left = f->pos < f->len ? f->len - f->pos : 0;
   if (!stream_lends)
      return -1;
   if ((uint64_t)left > len)
      left = (size_t)len;
   *ptr    = f->data + f->pos;
   f->pos += left;
   return (int64_t)left;
}
static int64_t intfstream_get_size(intfstream_t *f) { return (int64_t)f->len; }

typedef struct
{
   intfstream_t *file;
   uint8_t *cur_save;
   size_t cur_save_cap;
   size_t cur_save_size;
   int64_t ckpt_lent_pos;
   size_t ckpt_lent_size;
   bool ckpt_lent;
   uint8_t *ckpt_scratch[2];
   size_t ckpt_scratch_cap[2];
   bool cur_save_valid;
   bool checkpoint_ready;
   size_t last_save_size;
} bsv_movie_t;

typedef struct
{
   struct { unsigned flags; } bsv_movie_state;
} input_driver_state_t;

/* The copy below never sets it; the test checks that it stays clear. */
static input_driver_state_t g_input_st;

/* Set to make the copy's next malloc fail. */
static bool fail_next_malloc = false;
static unsigned n_mallocs    = 0;

static void *test_malloc(size_t n)
{
   n_mallocs++;
   if (fail_next_malloc)
   {
      fail_next_malloc = false;
      return NULL;
   }
   return malloc(n);
}

#define malloc(n) test_malloc(n)

/* === verbatim copy: input/bsv/bsvmovie.c === */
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
         /* The whole state is replaced, so cur_save no longer matches
          * the statestream superblock sequence. */
         handle->cur_save_valid = false;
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
/* === end verbatim copy === */
#undef malloc

static int failures = 0;

#define CHECK(cond, what) do { if (!(cond)) { \
   printf("[ERROR] %s: %s\n", (what), #cond); failures++; } } while (0)

/* One checkpoint: its three sizes, then 'avail' bytes of payload. */
static uint8_t *make_checkpoint(uint32_t size, uint32_t encoded,
      uint32_t compressed, size_t avail, size_t *out_len)
{
   uint8_t *buf = (uint8_t*)malloc(12 + avail);
   memcpy(buf,     &size,       4);
   memcpy(buf + 4, &encoded,    4);
   memcpy(buf + 8, &compressed, 4);
   memset(buf + 12, 0x5A, avail);
   *out_len = 12 + avail;
   return buf;
}

static bool load(bsv_movie_t *h, intfstream_t *f, uint8_t *data, size_t len,
      replay_checkpoint_behavior behavior)
{
   f->data = data;
   f->len  = len;
   f->pos  = 0;
   h->file = f;
   return bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, behavior);
}

static void reset(bsv_movie_t *h)
{
   free(h->cur_save);
   free(h->ckpt_scratch[0]);
   free(h->ckpt_scratch[1]);
   memset(h, 0, sizeof(*h));
   g_input_st.bsv_movie_state.flags = 0;
}

int main(void)
{
   bsv_movie_t  h;
   intfstream_t f;
   uint8_t     *data;
   size_t       len;
   memset(&h, 0, sizeof(h));

   /* A well-formed checkpoint loads into cur_save. */
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "well-formed");
   CHECK(h.cur_save && h.cur_save_size == 64 && h.cur_save[63] == 0x5A, "well-formed");
   CHECK(h.checkpoint_ready, "well-formed");
   free(data);
   reset(&h);

   /* Compressed size larger than the state: refused, nothing read. */
   data = make_checkpoint(16, 16, 256, 256, &len);
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "compressed > state");
   CHECK(!(g_input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "compressed > state ended the movie; that is the caller's call");
   free(data);
   reset(&h);

   /* Raw encoded size larger than the state: refused. */
   data = make_checkpoint(16, 256, 256, 256, &len);
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "encoded > state");
   free(data);
   reset(&h);

   /* Truncated payload: refused, and cur_save stays the movie's. */
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "truncated");
   CHECK(h.cur_save != NULL, "truncated");
   free(data);
   reset(&h); /* frees cur_save once */

   /* cur_save cannot be allocated: refused, and no size is recorded
    * for a buffer that does not exist. */
   data = make_checkpoint(64, 64, 64, 64, &len);
   fail_next_malloc = true;
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "no memory");
   CHECK(!h.cur_save && h.cur_save_size == 0, "no memory");
   free(data);
   reset(&h);

   /* A skipped checkpoint leaves the buffer and its size alone, so a
    * later, larger checkpoint still gets a buffer of its own size. */
   data = make_checkpoint(16, 16, 16, 16, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "first");
   free(data);
   data = make_checkpoint(256, 256, 256, 256, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_SKIP), "skip");
   CHECK(h.cur_save_size == 16, "skip keeps size");
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "after skip");
   CHECK(h.cur_save_size == 256 && h.cur_save[255] == 0x5A, "after skip");
   free(data);

   /* A skipped or updated checkpoint cut short is refused as a short
    * read is, not stepped over to past the end; the movie plays on
    * or ends as the caller says. */
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_SKIP), "cut-short skip");
   CHECK(f.pos <= f.len, "cut-short skip went past the end");
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_UPDATE), "cut-short update");
   CHECK(f.pos <= f.len, "cut-short update went past the end");
   CHECK(!(g_input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "cut-short skip ended the movie; that is the caller's call");
   /* A whole one is still stepped over, to its end exactly. */
   free(data);
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_SKIP) && f.pos == len,
         "whole skip");
   free(data);

   /* A smaller checkpoint reuses the buffer and records its size. */
   data = make_checkpoint(32, 32, 32, 32, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "smaller");
   CHECK(h.cur_save_size == 32, "smaller");
   free(data);

   /* Where the stream lends, the state is noted where it lies and
    * cur_save is left alone; cut short, it is not lent and the read
    * refuses it. */
   stream_lends = true;
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "lent");
   CHECK(h.ckpt_lent && h.ckpt_lent_pos == 12 && h.ckpt_lent_size == 64
         && f.pos == len && h.checkpoint_ready && h.cur_save_size == 32,
         "lent");
   free(data);
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE)
         && !h.ckpt_lent, "lent, cut short");
   free(data);
   stream_lends = false;

   /* A larger one the buffer still holds reuses it too. */
   data = make_checkpoint(200, 200, 200, 200, &len);
   n_mallocs = 0;
   CHECK(load(&h, &f, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "regrown");
   CHECK(!n_mallocs && h.cur_save_cap == 256 && h.cur_save_size == 200
         && h.cur_save[199] == 0x5A, "regrown");
   free(data);
   reset(&h);

   if (failures)
   {
      printf("\n%d bsv_checkpoint_bounds check(s) failed\n", failures);
      return 1;
   }
   printf("All bsv_checkpoint_bounds checks passed.\n");
   return 0;
}
