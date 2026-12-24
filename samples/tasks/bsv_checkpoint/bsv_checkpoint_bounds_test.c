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
 * The function is the shipping one: bsvmovie.c is included below, over
 * the real memory stream.  malloc can be made to fail and the stream to
 * lend nothing, and a seek may land past the end as a file's may.  Only
 * the uncompressed path is compiled (no zlib, no zstd, no statestream);
 * the rest of bsvmovie.c is never called, and the link drops it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <boolean.h>
#include <streams/interface_stream.h>

/* Set to make bsvmovie.c's next malloc fail. */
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

/* While set, the stream lends in place what it holds at the position,
 * as a mapped file does; otherwise it lends nothing, as a file read
 * through its descriptor. */
static bool stream_lends = false;

static int64_t test_view(intfstream_t *f, uint64_t len, const uint8_t **ptr)
{
   if (!stream_lends)
      return -1;
   return intfstream_view(f, len, ptr);
}

/* A file lets a seek land past its end, where the memory stream refuses
 * it: allowed here too, and noted. */
static bool seeked_past_end = false;

static int64_t test_seek(intfstream_t *f, int64_t off, int whence)
{
   if (     whence == SEEK_CUR
         && off > intfstream_get_size(f) - intfstream_tell(f))
   {
      seeked_past_end = true;
      return 0;
   }
   return intfstream_seek(f, off, whence);
}

#define malloc(n)                    test_malloc(n)
#define intfstream_seek(f, off, w)   test_seek((f), (off), (w))
#define intfstream_view(f, len, ptr) test_view((f), (len), (ptr))
#include "../../../input/bsv/bsvmovie.c"
#undef intfstream_view
#undef intfstream_seek
#undef malloc

static input_driver_state_t g_input_st;

input_driver_state_t *input_state_get_ptr(void) { return &g_input_st; }

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }

static int failures = 0;

#define CHECK(cond, what) do { if (!(cond)) { \
   printf("[ERROR] %s: %s\n", (what), #cond); failures++; } } while (0)

/* One checkpoint: its three sizes, then 'avail' bytes of payload. */
static uint8_t *make_checkpoint(uint32_t size, uint32_t encoded,
      uint32_t compressed, size_t avail, size_t *out_len)
{
   uint8_t *buf = (uint8_t*)malloc(12 + avail);
   size       = swap_if_big32(size);
   encoded    = swap_if_big32(encoded);
   compressed = swap_if_big32(compressed);
   memcpy(buf,     &size,       4);
   memcpy(buf + 4, &encoded,    4);
   memcpy(buf + 8, &compressed, 4);
   memset(buf + 12, 0x5A, avail);
   *out_len = 12 + avail;
   return buf;
}

static void unload(bsv_movie_t *h)
{
   if (!h->file)
      return;
   intfstream_close(h->file);
   free(h->file);
   h->file = NULL;
}

static bool load(bsv_movie_t *h, uint8_t *data, size_t len,
      replay_checkpoint_behavior behavior)
{
   unload(h);
   if (!(h->file = intfstream_open_memory(data, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, len)))
      return false;
   return bsv_movie_load_checkpoint(h, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_RAW, behavior);
}

static void reset(bsv_movie_t *h)
{
   unload(h);
   free(h->cur_save);
   free(h->ckpt_scratch[0]);
   free(h->ckpt_scratch[1]);
   memset(h, 0, sizeof(*h));
   g_input_st.bsv_movie_state.flags = 0;
}

int main(void)
{
   static bsv_movie_t h;
   uint8_t           *data;
   size_t             len;

   /* A well-formed checkpoint loads into cur_save. */
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "well-formed");
   CHECK(h.cur_save && h.cur_save_size == 64 && h.cur_save[63] == 0x5A, "well-formed");
   CHECK(h.checkpoint_ready, "well-formed");
   free(data);
   reset(&h);

   /* Compressed size larger than the state: refused, nothing read. */
   data = make_checkpoint(16, 16, 256, 256, &len);
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "compressed > state");
   CHECK(!(g_input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "compressed > state ended the movie; that is the caller's call");
   free(data);
   reset(&h);

   /* Raw encoded size larger than the state: refused. */
   data = make_checkpoint(16, 256, 256, 256, &len);
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "encoded > state");
   free(data);
   reset(&h);

   /* Truncated payload: refused, and cur_save stays the movie's. */
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "truncated");
   CHECK(h.cur_save != NULL, "truncated");
   free(data);
   reset(&h); /* frees cur_save once */

   /* cur_save cannot be allocated: refused, and no size is recorded
    * for a buffer that does not exist. */
   data = make_checkpoint(64, 64, 64, 64, &len);
   fail_next_malloc = true;
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "no memory");
   CHECK(!h.cur_save && h.cur_save_size == 0, "no memory");
   free(data);
   reset(&h);

   /* A skipped checkpoint leaves the buffer and its size alone, so a
    * later, larger checkpoint still gets a buffer of its own size. */
   data = make_checkpoint(16, 16, 16, 16, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "first");
   free(data);
   data = make_checkpoint(256, 256, 256, 256, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_SKIP), "skip");
   CHECK(h.cur_save_size == 16, "skip keeps size");
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "after skip");
   CHECK(h.cur_save_size == 256 && h.cur_save[255] == 0x5A, "after skip");
   free(data);

   /* A skipped or updated checkpoint cut short is refused as a short
    * read is, not stepped over to past the end; the movie plays on
    * or ends as the caller says. */
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_SKIP), "cut-short skip");
   CHECK(!seeked_past_end, "cut-short skip went past the end");
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_UPDATE), "cut-short update");
   CHECK(!seeked_past_end, "cut-short update went past the end");
   CHECK(!(g_input_st.bsv_movie_state.flags & BSV_FLAG_MOVIE_END),
         "cut-short skip ended the movie; that is the caller's call");
   /* A whole one is still stepped over, to its end exactly. */
   free(data);
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_SKIP) && intfstream_tell(h.file) == (int64_t)len,
         "whole skip");
   free(data);

   /* A smaller checkpoint reuses the buffer and records its size. */
   data = make_checkpoint(32, 32, 32, 32, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "smaller");
   CHECK(h.cur_save_size == 32, "smaller");
   free(data);

   /* Where the stream lends, the state is noted where it lies and
    * cur_save is left alone; cut short, it is not lent and the read
    * refuses it. */
   stream_lends = true;
   data = make_checkpoint(64, 64, 64, 64, &len);
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "lent");
   CHECK(h.ckpt_lent && h.ckpt_lent_pos == 12 && h.ckpt_lent_size == 64
         && intfstream_tell(h.file) == (int64_t)len && h.checkpoint_ready && h.cur_save_size == 32,
         "lent");
   free(data);
   data = make_checkpoint(64, 64, 64, 10, &len);
   CHECK(!load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE)
         && !h.ckpt_lent, "lent, cut short");
   free(data);
   stream_lends = false;

   /* A larger one the buffer still holds reuses it too. */
   data = make_checkpoint(200, 200, 200, 200, &len);
   n_mallocs = 0;
   CHECK(load(&h, data, len, REPLAY_CPBEHAVIOR_DESERIALIZE), "regrown");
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
