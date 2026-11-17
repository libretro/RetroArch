/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (bsv_statestream_test.c).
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

/* Statestream checkpoints in a replay, decoded by the shipping
 * input/bsv/bsvmovie.c with HAVE_STATESTREAM on.
 *
 * A statestream checkpoint is an rmsgpack stream: new blocks and new
 * superblocks, each defined by index, then the superblocks that make
 * up the state, in order.  Every index and every length in it comes
 * from the replay file.  The lanes:
 *
 *  roundtrip     a state written by bsv_movie_write_checkpoint() and a
 *                changed one written after it decode back to the same
 *                bytes on a fresh handle.  Guards the fixture.
 *  undefined     a sequence naming a superblock the replay never
 *                defined, and a superblock naming a block it never
 *                defined, are refused.
 *  longer seq    a sequence longer than any before it decodes without
 *                writing past the superblock list.
 *  short seq     what a sequence shorter than the state leaves out
 *                decodes as zeros, not as what the buffer held.
 *  record after  recording a checkpoint on a handle whose superblock
 *                list a short sequence sized does not write past it.
 *  no layout     a replay whose header gives no block size is refused.
 *  wrong type    a string where any token, index, superblock or
 *                sequence belongs is refused, and freed.
 *  oom           recording a checkpoint with the Nth allocation failing,
 *                for every N until one gets through, fails the
 *                checkpoint cleanly or writes one that decodes.
 *  oom load      decoding a recorded checkpoint with the Nth allocation
 *                failing, likewise, refuses it or decodes it whole.
 *  steady        after the first checkpoints, recording and decoding
 *                one allocates nothing state-sized, raw or statestream,
 *                plain or zstd, and each decodes to the bytes written.
 *  new_blocks    a checkpoint made of blocks the replay has not seen is
 *                recorded and read back without an allocation per
 *                block: the index keeps them in slabs.
 *  slots         the index hands a collected object's slot to the next
 *                one, and no two objects share one.
 *
 * The block and superblock sizes are small so a state spans many
 * superblocks.  Run under ASan + UBSan, an out-of-bounds access, a
 * NULL read or a leak fails the lane. */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include <boolean.h>
#include <libretro.h>
#include <streams/interface_stream.h>

#include "../../../configuration.h"
#include "../../../runloop.h"
#include "../../../core.h"
#include "../../../msg_hash.h"
#include "../../../input/input_driver.h"
#include "../../../input/bsv/bsvmovie.h"
#include "../../../input/bsv/uint32s_index.h"
#include "../../../libretro-db/rmsgpack.h"
#include <encodings/rzstd.h>

/* Production values from input/bsv/bsvmovie.c. */
#define BSV_IFRAME_START_TOKEN          0x00
#define BSV_IFRAME_NEW_BLOCK_TOKEN      0x01
#define BSV_IFRAME_NEW_SUPERBLOCK_TOKEN 0x02
#define BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN 0x03

#define STATE_SIZE      (8 * 1024)
#define BLOCK_BYTES     64          /* 16 uint32s */
#define SUPERBLOCK_LEN  4           /* blocks per superblock */
#define N_SUPERBLOCKS   (STATE_SIZE / (BLOCK_BYTES * SUPERBLOCK_LEN))
#define STREAM_CAP      (256 * 1024)

/* ---- stub frontend ------------------------------------------------ */

static uint8_t core_state[STATE_SIZE];
static settings_t settings;
static runloop_state_t runloop_st;
static input_driver_state_t input_st;
static unsigned n_fail = 0;

#define CHECK(cond, ...) do { if (!(cond)) { \
   fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); n_fail++; } } while (0)

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_DBG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }

settings_t *config_get_ptr(void) { return &settings; }
runloop_state_t *runloop_state_get_ptr(void) { return &runloop_st; }
/* the two things the replay code asks the run loop by name */
uint32_t runloop_get_flags(void) { return runloop_st.flags; }
bool runloop_key_event_is_frontend(void)
{ return runloop_st.key_event && runloop_st.key_event == runloop_st.frontend_key_event; }
input_driver_state_t *input_state_get_ptr(void) { return &input_st; }
/* the replay is over: the frontend's call for it, on the state above */
void bsv_movie_set_end(void) { input_st.bsv_movie_state.flags |= BSV_FLAG_MOVIE_END; }
bool content_load_state_in_progress(void *data) { (void)data; return false; }
/* There are no save files to write here. */
void content_flush_saves_before_replay_load(void) { }
void input_keyboard_event_core(bool down, unsigned code, uint32_t character,
      uint16_t mod, bool replayed) { (void)down; (void)code; (void)character; (void)mod; (void)replayed; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return "msg"; }
void runloop_msg_queue_push(const char *msg, size_t len,
      unsigned prio, unsigned duration, bool flush, char *title,
      enum message_queue_icon icon, enum message_queue_category category)
{
   (void)msg; (void)len; (void)prio; (void)duration; (void)flush;
   (void)title; (void)icon; (void)category;
}

size_t core_serialize_size(void) { return STATE_SIZE; }
bool core_serialize(retro_ctx_serialize_info_t *info)
{
   memcpy(info->data, core_state, STATE_SIZE);
   return true;
}
bool core_unserialize(retro_ctx_serialize_info_t *info)
{
   if (info->size != STATE_SIZE)
      return false;
   memcpy(core_state, info->data_const, STATE_SIZE);
   return true;
}

/* ---- allocation failure ------------------------------------------- */

/* Every malloc, calloc and realloc the linked units make goes through
 * these (-Wl,--wrap).  While armed, the call that brings the count to
 * zero fails, once. */
static long fail_countdown = -1;
static unsigned n_failed_allocs = 0;

void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *ptr, size_t size);

/* While non-zero, allocations of at least this many bytes are counted */
static size_t   big_alloc = 0;
static unsigned n_big_allocs = 0;
/* While set, every allocation is counted */
static bool     count_allocs = false;
static unsigned n_allocs = 0;
/* statestream encoding buffers: half again the state */
static unsigned n_encode_bufs = 0;

static bool alloc_fails(void)
{
   if (fail_countdown < 0)
      return false;
   if (fail_countdown-- == 0)
   {
      n_failed_allocs++;
      return true;
   }
   return false;
}

void *__wrap_malloc(size_t size)
{
   n_allocs += count_allocs;
   if (big_alloc && size >= big_alloc)
      n_big_allocs++;
   if (big_alloc && size == STATE_SIZE + STATE_SIZE / 2)
      n_encode_bufs++;
   return alloc_fails() ? NULL : __real_malloc(size);
}
void *__wrap_calloc(size_t n, size_t size)
{
   n_allocs += count_allocs;
   if (big_alloc && n * size >= big_alloc)
      n_big_allocs++;
   return alloc_fails() ? NULL : __real_calloc(n, size);
}
void *__wrap_realloc(void *ptr, size_t size)
{
   n_allocs += count_allocs;
   if (big_alloc && size >= big_alloc)
      n_big_allocs++;
   return alloc_fails() ? NULL : __real_realloc(ptr, size);
}

/* ---- fixtures ------------------------------------------------------ */

static bsv_movie_t *movie_new(uint32_t block_bytes, uint32_t superblock_len)
{
   bsv_movie_t *m = (bsv_movie_t*)calloc(1, sizeof(*m));
   m->blocks      = uint32s_index_new(block_bytes / 4, 0, 0);
   m->superblocks = uint32s_index_new(superblock_len, 0, 0);
   return m;
}

static void movie_free(bsv_movie_t *m)
{
   if (m->file)
   {
      intfstream_close(m->file);
      free(m->file);
   }
   uint32s_index_free(m->blocks);
   uint32s_index_free(m->superblocks);
   free(m->superblock_seq);
   free(m->cur_save);
   free(m->last_save);
   free(m->ckpt_scratch[0]);
   free(m->ckpt_scratch[1]);
   free(m->ckpt_scratch[2]);
   if (m->mem_stream[0])
   {
      intfstream_close(m->mem_stream[0]);
      free(m->mem_stream[0]);
   }
   if (m->mem_stream[1])
   {
      intfstream_close(m->mem_stream[1]);
      free(m->mem_stream[1]);
   }
   free(m);
}

static void movie_set_stream(bsv_movie_t *m, uint8_t *buf, size_t len)
{
   if (m->file)
   {
      intfstream_close(m->file);
      free(m->file);
   }
   m->file = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, len);
}

/* Wraps an rmsgpack payload in a checkpoint header: state size,
 * encoded size, compressed size (uncompressed, so equal). */
static size_t wrap_checkpoint(uint8_t *out, const uint8_t *payload, uint32_t len)
{
   uint32_t size = STATE_SIZE;
   memcpy(out,     &size, 4);
   memcpy(out + 4, &len,  4);
   memcpy(out + 8, &len,  4);
   memcpy(out + 12, payload, len);
   return 12 + (size_t)len;
}

static bool load(bsv_movie_t *m, uint8_t *buf, size_t len)
{
   movie_set_stream(m, buf, len);
   return bsv_movie_load_checkpoint(m, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_STATESTREAM, REPLAY_CPBEHAVIOR_DESERIALIZE);
}

/* A payload with a single sequence of 'n' copies of superblock 'idx',
 * optionally after one superblock definition. */
static size_t make_payload(uint8_t *buf, bool define, uint32_t def_idx,
      uint32_t def_block, uint32_t seq_idx, uint32_t n)
{
   uint32_t i;
   int64_t  len;
   intfstream_t *s = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, STREAM_CAP);
   rmsgpack_write_int(s, BSV_IFRAME_START_TOKEN);
   rmsgpack_write_int(s, 1);
   if (define)
   {
      rmsgpack_write_int(s, BSV_IFRAME_NEW_SUPERBLOCK_TOKEN);
      rmsgpack_write_int(s, def_idx);
      rmsgpack_write_array_header(s, SUPERBLOCK_LEN);
      for (i = 0; i < SUPERBLOCK_LEN; i++)
         rmsgpack_write_int(s, def_block);
   }
   rmsgpack_write_int(s, BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN);
   rmsgpack_write_array_header(s, n);
   for (i = 0; i < n; i++)
      rmsgpack_write_int(s, seq_idx);
   len = intfstream_tell(s);
   intfstream_close(s);
   free(s);
   return (size_t)len;
}

static void fill_state(unsigned seed)
{
   size_t i;
   for (i = 0; i < STATE_SIZE; i++)
      core_state[i] = (uint8_t)((i % 97 == 0) ? seed + i : 0);
}

/* A state of blocks no checkpoint before it held. */
static void fill_new_state(unsigned seed)
{
   size_t i;
   uint32_t x = 0x9e3779b9u * (seed + 1);
   for (i = 0; i < STATE_SIZE; i++)
   {
      x ^= x << 13; x ^= x >> 17; x ^= x << 5;
      core_state[i] = (uint8_t)x;
   }
}

/* Records the current core state as a checkpoint on 'w' and returns
 * the bytes written. */
static size_t record(bsv_movie_t *w, uint8_t *buf)
{
   int64_t n;
   movie_set_stream(w, buf, STREAM_CAP);
   n = bsv_movie_write_checkpoint(w, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
         REPLAY_CHECKPOINT2_ENCODING_STATESTREAM);
   return n > 0 ? (size_t)n : 0;
}

/* ---- lanes --------------------------------------------------------- */

static uint8_t stream_buf[STREAM_CAP];
static uint8_t payload[STREAM_CAP];
static uint8_t ckpt[STREAM_CAP + 12];

static void lane_roundtrip(void)
{
   bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   unsigned seed;
   for (seed = 1; seed <= 2; seed++)
   {
      size_t n;
      fill_state(seed);
      n = record(w, stream_buf);
      CHECK(n > 12, "roundtrip %u: checkpoint written", seed);
      CHECK(load(r, stream_buf, n), "roundtrip %u: checkpoint loads", seed);
      CHECK(r->cur_save && !memcmp(r->cur_save, core_state, STATE_SIZE),
            "roundtrip %u: state decodes to the bytes written", seed);
   }
   movie_free(w);
   movie_free(r);
   puts("[ok] roundtrip");
}

static void lane_undefined(void)
{
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   size_t n;

   /* Superblock 7 was never defined. */
   n = make_payload(payload, false, 0, 0, 7, N_SUPERBLOCKS);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(!load(r, ckpt, n), "undefined superblock is refused");

   /* Superblock 1 names block 9, which was never defined. */
   n = make_payload(payload, true, 1, 9, 1, N_SUPERBLOCKS);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(!load(r, ckpt, n), "undefined block is refused");

   movie_free(r);
   puts("[ok] undefined");
}

static void lane_longer_seq(void)
{
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   size_t n;

   /* Superblock 0 is the zero superblock every index starts with. */
   n = make_payload(payload, false, 0, 0, 0, 2);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(load(r, ckpt, n), "short sequence loads");

   n = make_payload(payload, false, 0, 0, 0, N_SUPERBLOCKS * 4);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(load(r, ckpt, n), "longer sequence loads");
   CHECK(r->superblock_seq_len >= N_SUPERBLOCKS * 4, "list grew to the sequence");

   movie_free(r);
   puts("[ok] longer seq");
}

static void lane_short_seq(void)
{
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   size_t n, i, covered = 2 * BLOCK_BYTES * SUPERBLOCK_LEN;
   bool zeros = true;

   r->cur_save      = (uint8_t*)malloc(STATE_SIZE);
   r->cur_save_cap  = STATE_SIZE;
   r->cur_save_size = STATE_SIZE;
   memset(r->cur_save, 0xA5, STATE_SIZE);
   n = make_payload(payload, false, 0, 0, 0, 2);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(load(r, ckpt, n), "short seq: loads");
   for (i = covered; i < STATE_SIZE; i++)
      zeros = zeros && !r->cur_save[i];
   CHECK(zeros, "short seq: the rest of the state is zeros");

   movie_free(r);
   puts("[ok] short seq");
}

static void lane_record_after(void)
{
   bsv_movie_t *m = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   size_t n;

   n = make_payload(payload, false, 0, 0, 0, 1);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(load(m, ckpt, n), "one-superblock sequence loads");

   fill_state(3);
   CHECK(record(m, stream_buf) > 12, "recording after playback writes");
   CHECK(m->superblock_seq_len >= N_SUPERBLOCKS, "list grew to the state");

   movie_free(m);
   puts("[ok] record after");
}

static void lane_no_layout(void)
{
   bsv_movie_t *r = movie_new(0, 0);
   size_t n = make_payload(payload, false, 0, 0, 0, 1);
   n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
   CHECK(!load(r, ckpt, n), "no block layout is refused");
   movie_free(r);
   puts("[ok] no layout");
}

/* A payload with a string at token position 'pos' and valid tokens
 * before it: 0 start token, 1 frame counter, 2 chunk token, 3 new
 * block index, 4 new superblock index, 5 superblock contents, 6
 * superblock sequence. */
static size_t make_wrong_type(uint8_t *buf, unsigned pos)
{
   int64_t len;
   intfstream_t *s = intfstream_open_memory(buf, RETRO_VFS_FILE_ACCESS_READ_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE, STREAM_CAP);
#define TOKEN(p, v) do { if (pos == (p)) goto wrong; rmsgpack_write_int(s, (v)); } while (0)
   TOKEN(0, BSV_IFRAME_START_TOKEN);
   TOKEN(1, 1);
   if (pos == 2)
      goto wrong;
   if (pos == 3)
   {
      rmsgpack_write_int(s, BSV_IFRAME_NEW_BLOCK_TOKEN);
      goto wrong;
   }
   if (pos == 4 || pos == 5)
   {
      rmsgpack_write_int(s, BSV_IFRAME_NEW_SUPERBLOCK_TOKEN);
      TOKEN(4, 1);
      goto wrong;
   }
   rmsgpack_write_int(s, BSV_IFRAME_SUPERBLOCK_SEQ_TOKEN);
#undef TOKEN
wrong:
   rmsgpack_write_string(s, "not a number", 12);
   len = intfstream_tell(s);
   intfstream_close(s);
   free(s);
   return (size_t)len;
}

static void lane_wrong_type(void)
{
   unsigned pos;
   for (pos = 0; pos <= 6; pos++)
   {
      bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
      size_t n = make_wrong_type(payload, pos);
      fill_state(1);
      r->cur_save      = (uint8_t*)calloc(1, STATE_SIZE);
      r->cur_save_cap  = STATE_SIZE;
      r->cur_save_size = STATE_SIZE;
      n = wrap_checkpoint(ckpt, payload, (uint32_t)n);
      CHECK(!load(r, ckpt, n), "wrong type at position %u is refused", pos);
      movie_free(r);
   }
   puts("[ok] wrong type");
}

static void lane_oom(void)
{
   long nth;
   unsigned clean_failures = 0;
   for (nth = 0; nth < 100000; nth++)
   {
      bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
      bsv_movie_t *r;
      size_t n;
      bool failed;
      fill_state(5);
      movie_set_stream(w, stream_buf, STREAM_CAP);
      n_failed_allocs = 0;
      fail_countdown  = nth;
      n = (size_t)(bsv_movie_write_checkpoint(w,
               REPLAY_CHECKPOINT2_COMPRESSION_NONE,
               REPLAY_CHECKPOINT2_ENCODING_STATESTREAM) > 0
            ? intfstream_tell(w->file) : 0);
      fail_countdown  = -1;
      failed          = n_failed_allocs != 0;
      if (!failed)
      {
         /* Nothing failed: the checkpoint must be whole. */
         r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
         CHECK(n > 12 && load(r, stream_buf, n)
               && !memcmp(r->cur_save, core_state, STATE_SIZE),
               "oom: checkpoint after %ld allocations decodes", nth);
         movie_free(r);
         movie_free(w);
         break;
      }
      if (!n)
         clean_failures++;
      movie_free(w);
   }
   CHECK(clean_failures > 0, "oom: some allocation failure fails the checkpoint");
   printf("[ok] oom (%ld allocations, %u failed the checkpoint)\n", nth, clean_failures);
}

static void lane_oom_load(void)
{
   long nth;
   unsigned refused = 0;
   size_t n;
   bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   fill_state(6);
   n = record(w, stream_buf);
   CHECK(n > 12, "oom load: checkpoint written");
   for (nth = 0; nth < 100000; nth++)
   {
      bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
      bool ok;
      movie_set_stream(r, stream_buf, n);
      n_failed_allocs = 0;
      fail_countdown  = nth;
      ok = bsv_movie_load_checkpoint(r, REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM, REPLAY_CPBEHAVIOR_DESERIALIZE);
      fail_countdown  = -1;
      if (!n_failed_allocs)
      {
         CHECK(ok && !memcmp(r->cur_save, core_state, STATE_SIZE),
               "oom load: checkpoint after %ld allocations decodes", nth);
         movie_free(r);
         break;
      }
      if (ok)
         CHECK(!memcmp(r->cur_save, core_state, STATE_SIZE),
               "oom load: a checkpoint loaded despite a failed allocation is whole");
      else
         refused++;
      movie_free(r);
   }
   movie_free(w);
   CHECK(refused > 0, "oom load: some allocation failure refuses the checkpoint");
   printf("[ok] oom load (%ld allocations, %u refused)\n", nth, refused);
}

/* Checkpoints keep their buffers: a replay records or plays one every
 * few seconds, mid-game, so after the first ones the replay allocates
 * nothing state-sized of its own - not the statestream encoding, not
 * the compressed copy, not the decode (a raw state inflates straight
 * into cur_save). What zstd allocates inside a call is its own: it is
 * measured on the same state through rzstd directly and allowed for.
 * Each encoding with and without zstd, and each state decodes to the
 * bytes written. */
static unsigned codec_big_allocs(void)
{
   static uint8_t z[STATE_SIZE * 2], back[STATE_SIZE];
   size_t zn = 0, bn = 0;
   n_big_allocs = 0;
   big_alloc    = STATE_SIZE / 2;
   rzstd_encode(z, sizeof(z), core_state, STATE_SIZE, 3, &zn);
   rzstd_decode(back, sizeof(back), z, zn, &bn);
   big_alloc    = 0;
   return n_big_allocs;
}

static void lane_steady(void)
{
   static const uint8_t comps[2] = { REPLAY_CHECKPOINT2_COMPRESSION_NONE,
                                     REPLAY_CHECKPOINT2_COMPRESSION_ZSTD };
   static const uint8_t encs[2]  = { REPLAY_CHECKPOINT2_ENCODING_RAW,
                                     REPLAY_CHECKPOINT2_ENCODING_STATESTREAM };
   static uint8_t want[STATE_SIZE];
   unsigned c, e;
   for (c = 0; c < 2; c++)
      for (e = 0; e < 2; e++)
      {
         bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
         bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
         unsigned seed, extra = 0;
         for (seed = 1; seed <= 8; seed++)
         {
            int64_t  n;
            bool     ok;
            unsigned codec = 0, sizable = 0;
            fill_state(seed);
            if (comps[c] == REPLAY_CHECKPOINT2_COMPRESSION_ZSTD
                  && encs[e] == REPLAY_CHECKPOINT2_ENCODING_RAW)
               codec = codec_big_allocs();
            n_big_allocs = 0;
            n_encode_bufs = 0;
            big_alloc    = STATE_SIZE / 2;
            movie_set_stream(w, stream_buf, STREAM_CAP);
            n = bsv_movie_write_checkpoint(w, comps[c], encs[e]);
            movie_set_stream(r, stream_buf, n > 0 ? (size_t)n : 0);
            ok = n > 12 && bsv_movie_load_checkpoint(r, comps[c], encs[e],
                  REPLAY_CPBEHAVIOR_DESERIALIZE);
            big_alloc    = 0;
            /* through the core: a raw uncompressed state is lent to
             * it, not held in cur_save */
            memcpy(want, core_state, STATE_SIZE);
            memset(core_state, 0xEE, STATE_SIZE);
            if (ok)
               bsv_movie_read_next_events(r,
                     REPLAY_CPBEHAVIOR_DESERIALIZE, false);
            CHECK(ok && !memcmp(want, core_state, STATE_SIZE),
                  "steady %u/%u: checkpoint %u decodes", c, e, seed);
            /* A raw state: whatever is state-sized beyond the codec's
             * own is the replay's. A statestream one: its encoding
             * buffer, half again the state, is the replay's (the
             * statestream reader allocates as it goes, its own). */
            sizable = (encs[e] == REPLAY_CHECKPOINT2_ENCODING_RAW)
                  ? (n_big_allocs > codec ? n_big_allocs - codec : 0)
                  : n_encode_bufs;
            /* the first two take the buffers, last_save among them */
            if (seed > 2)
               extra += sizable;
         }
         CHECK(!extra, "steady %u/%u: %u state-sized allocations of the "
               "replay's own after the first checkpoints", c, e, extra);
         movie_free(w);
         movie_free(r);
      }
   printf("[ok] steady (raw and statestream, plain and zstd: nothing "
         "state-sized allocated after the first checkpoints)\n");
}

/* A statestream checkpoint of a state the indices already hold
 * allocates nothing: the encoder's buffers and its output stream are
 * the movie's, kept from the checkpoint before.  With every object
 * hashing alike the index itself allocates as it looks up, so the
 * lane is left out of that build. */
#ifndef uint32s_hash_bytes
static void lane_encoder_allocs(void)
{
   bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   unsigned i, steady = 0;
   fill_state(3);
   for (i = 0; i < 6; i++)
   {
      int64_t n;
      movie_set_stream(w, stream_buf, STREAM_CAP);
      n_allocs     = 0;
      count_allocs = true;
      n = bsv_movie_write_checkpoint(w,
            REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM);
      count_allocs = false;
      CHECK(n > 12, "encoder_allocs: checkpoint %u written", i);
      /* the first two take the buffers */
      if (i >= 2)
         steady += n_allocs;
   }
   CHECK(!steady, "encoder_allocs: %u allocations over four checkpoints "
         "of a known state", steady);
   movie_free(w);
   printf("[ok] encoder_allocs (a known state's checkpoint allocates "
         "nothing)\n");
}

/* Nor does reading one back: the decoder's stream is the movie's, the
 * checkpoint's numbers are read where they lie, and only blocks and
 * superblocks the replay has not seen are allocated (the index keeps
 * them). */
static void lane_decoder_allocs(void)
{
   bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   unsigned i, steady = 0;
   fill_state(5);
   for (i = 0; i < 6; i++)
   {
      int64_t n;
      bool ok;
      movie_set_stream(w, stream_buf, STREAM_CAP);
      n = bsv_movie_write_checkpoint(w,
            REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM);
      movie_set_stream(r, stream_buf, n > 0 ? (size_t)n : 0);
      n_allocs     = 0;
      count_allocs = true;
      ok = n > 12 && bsv_movie_load_checkpoint(r,
            REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM,
            REPLAY_CPBEHAVIOR_DESERIALIZE);
      count_allocs = false;
      CHECK(ok && r->cur_save && !memcmp(r->cur_save, core_state, STATE_SIZE),
            "decoder_allocs: checkpoint %u decodes", i);
      /* the first two take the buffers */
      if (i >= 2)
         steady += n_allocs;
   }
   CHECK(!steady, "decoder_allocs: %u allocations over four checkpoints "
         "of a known state", steady);
   movie_free(w);
   movie_free(r);
   printf("[ok] decoder_allocs (a known state's checkpoint reads back "
         "with no allocation)\n");
}

static void lane_new_blocks(void)
{
   bsv_movie_t *w = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   bsv_movie_t *r = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   unsigned i, enc = 0, dec = 0;
   unsigned blocks = 6 * (STATE_SIZE / BLOCK_BYTES);
   for (i = 0; i < 8; i++)
   {
      int64_t n;
      bool ok;
      fill_new_state(i);
      movie_set_stream(w, stream_buf, STREAM_CAP);
      n_allocs     = 0;
      count_allocs = true;
      n = bsv_movie_write_checkpoint(w,
            REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM);
      count_allocs = false;
      if (i >= 2)
         enc += n_allocs;
      movie_set_stream(r, stream_buf, n > 0 ? (size_t)n : 0);
      n_allocs     = 0;
      count_allocs = true;
      ok = n > 12 && bsv_movie_load_checkpoint(r,
            REPLAY_CHECKPOINT2_COMPRESSION_NONE,
            REPLAY_CHECKPOINT2_ENCODING_STATESTREAM,
            REPLAY_CPBEHAVIOR_DESERIALIZE);
      count_allocs = false;
      if (i >= 2)
         dec += n_allocs;
      CHECK(ok && r->cur_save && !memcmp(r->cur_save, core_state, STATE_SIZE),
            "new_blocks: checkpoint %u decodes", i);
   }
   /* the lists and the slabs grow now and then; a block is not one */
   CHECK(enc * 8 < blocks, "new_blocks: %u allocations recording %u new "
         "blocks", enc, blocks);
   CHECK(dec * 8 < blocks, "new_blocks: %u allocations reading %u new "
         "blocks", dec, blocks);
   movie_free(w);
   movie_free(r);
   printf("[ok] new_blocks (%u new blocks: %u allocations recorded, %u "
         "read back)\n", blocks, enc, dec);
}

#endif

/* Playback copies only what a checkpoint changes.  A superblock the
 * next sequence repeats is left in cur_save as it is, and so is a block
 * a changed superblock keeps in its place: a mark put in either
 * survives the next load, while the changed block is written over.
 * A raw state decoded into cur_save in between is no longer what the
 * sequence describes, and the checkpoint after it is rebuilt whole. */
static void lane_playback_reuse(void)
{
   bsv_movie_t *w      = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   bsv_movie_t *r      = movie_new(BLOCK_BYTES, SUPERBLOCK_LEN);
   size_t sb_bytes     = BLOCK_BYTES * SUPERBLOCK_LEN;
   size_t keep         = 5 * sb_bytes;
   size_t change       = 3 * sb_bytes;
   size_t keep_block   = change + BLOCK_BYTES;
   size_t bound        = rzstd_compress_bound(STATE_SIZE);
   size_t packed       = 0;
   uint32_t sizes[3];
   size_t n;
   bool ok;

   fill_new_state(1);
   n  = record(w, stream_buf);
   ok = n > 12 && load(r, stream_buf, n);
   CHECK(ok && !memcmp(r->cur_save, core_state, STATE_SIZE),
         "reuse: first checkpoint decodes");
   CHECK(r->cur_save_valid,
         "reuse: a decoded checkpoint is not marked as its sequence's");

   core_state[change] ^= 0xFF;
   n  = record(w, stream_buf);
   if (ok)
   {
      r->cur_save[keep]       ^= 0x5A;
      r->cur_save[keep_block] ^= 0x5A;
   }
   ok = n > 12 && load(r, stream_buf, n);
   CHECK(ok && r->cur_save[change] == core_state[change],
         "reuse: the changed superblock was not decoded");
   CHECK(ok && r->cur_save[keep] == (uint8_t)(core_state[keep] ^ 0x5A),
         "reuse: an unchanged superblock was copied again");
   CHECK(ok && r->cur_save[keep_block]
            == (uint8_t)(core_state[keep_block] ^ 0x5A),
         "reuse: an unchanged block of a changed superblock was copied "
         "again");
   if (ok)
   {
      r->cur_save[keep]       ^= 0x5A;
      r->cur_save[keep_block] ^= 0x5A;
   }
   CHECK(ok && !memcmp(r->cur_save, core_state, STATE_SIZE),
         "reuse: second checkpoint decodes");

   /* A raw state, Zstandard-packed so it is decoded into cur_save
    * rather than lent from the stream. */
   fill_new_state(2);
   CHECK(12 + bound <= sizeof(ckpt) && rzstd_encode(ckpt + 12, bound,
            core_state, STATE_SIZE, 3, &packed) == RZSTD_PROCESS_END,
         "reuse: raw fixture");
   sizes[0] = STATE_SIZE;
   sizes[1] = STATE_SIZE;
   sizes[2] = (uint32_t)packed;
   memcpy(ckpt, sizes, sizeof(sizes));
   movie_set_stream(r, ckpt, 12 + packed);
   ok = bsv_movie_load_checkpoint(r, REPLAY_CHECKPOINT2_COMPRESSION_ZSTD,
         REPLAY_CHECKPOINT2_ENCODING_RAW, REPLAY_CPBEHAVIOR_DESERIALIZE);
   CHECK(ok && !memcmp(r->cur_save, core_state, STATE_SIZE),
         "reuse: raw checkpoint decodes");

   fill_new_state(1);
   core_state[change] ^= 0x0F;
   n  = record(w, stream_buf);
   ok = n > 12 && load(r, stream_buf, n);
   CHECK(ok && !memcmp(r->cur_save, core_state, STATE_SIZE),
         "reuse: checkpoint after a raw state decodes whole");
   movie_free(w);
   movie_free(r);
   puts("[ok] playback_reuse");
}

static void lane_slots(void)
{
   static const size_t sizes[2] = { 1, 5 };
   unsigned s;
   for (s = 0; s < 2; s++)
   {
      uint32s_index_t *idx = uint32s_index_new(sizes[s], 0, 0);
      uint32_t obj[5] = {0}, first = 0;
      size_t slabs = 0;
      unsigned round, i;
      bool intact = true;
      for (round = 0; round < 4; round++)
      {
         for (i = 0; i < 9000; i++)
         {
            uint32s_insert_result_t res;
            obj[0] = 1 + i + round * 100000;
            res    = uint32s_index_insert(idx, obj, round + 1);
            if (!i)
               first = res.index;
            intact = intact && res.is_new && res.index == first + i;
         }
         /* each object still holds what went into it */
         for (i = 0; i < 9000; i++)
         {
            uint32_t *got = uint32s_index_get(idx, first + i);
            obj[0] = 1 + i + round * 100000;
            intact = intact && got
               && !memcmp(got, obj, sizes[s] * sizeof(uint32_t));
         }
         if (!round)
            slabs = idx->slabs_size.count;
         uint32s_index_remove_after(idx, 0);
      }
      memset(obj, 0, sizeof(obj));
      CHECK(intact, "slots %u: an object lost its contents", s);
      CHECK(slabs > 1 && idx->slabs_size.count == slabs,
            "slots %u: %u slabs after the first round, %u after the last",
            s, (unsigned)slabs, (unsigned)idx->slabs_size.count);
      CHECK(uint32s_index_count(idx) == 1 && uint32s_index_get(idx, 0)
            && !memcmp(uint32s_index_get(idx, 0), obj,
               sizes[s] * sizeof(uint32_t)), "slots %u: the zero object", s);
      /* an insert takes only the slot it was lent */
      CHECK(!uint32s_index_insert_exact(idx, 1, obj, 1),
            "slots %u: took an object that is not its slot", s);
      uint32s_index_free(idx);
   }
   puts("[ok] slots");
}

/* With an argument, runs only the lane of that name. */
int main(int argc, char **argv)
{
   const char *only = argc > 1 ? argv[1] : NULL;
   setvbuf(stdout, NULL, _IONBF, 0);
   if (!only || !strcmp(only, "roundtrip"))
      lane_roundtrip();
   if (!only || !strcmp(only, "undefined"))
      lane_undefined();
   if (!only || !strcmp(only, "longer"))
      lane_longer_seq();
   if (!only || !strcmp(only, "shortseq"))
      lane_short_seq();
   if (!only || !strcmp(only, "record"))
      lane_record_after();
   if (!only || !strcmp(only, "layout"))
      lane_no_layout();
   if (!only || !strcmp(only, "wrongtype"))
      lane_wrong_type();
   if (!only || !strcmp(only, "oom"))
      lane_oom();
   if (!only || !strcmp(only, "oomload"))
      lane_oom_load();
   if (!only || !strcmp(only, "steady"))
      lane_steady();
#ifndef uint32s_hash_bytes
   if (!only || !strcmp(only, "encoder_allocs"))
      lane_encoder_allocs();
   if (!only || !strcmp(only, "decoder_allocs"))
      lane_decoder_allocs();
   if (!only || !strcmp(only, "new_blocks"))
      lane_new_blocks();
#endif
   if (!only || !strcmp(only, "playback_reuse"))
      lane_playback_reuse();
   if (!only || !strcmp(only, "slots"))
      lane_slots();
   if (n_fail)
   {
      fprintf(stderr, "bsv_statestream_test: %u check(s) failed\n", n_fail);
      return 1;
   }
   puts("bsv_statestream_test: all lanes pass");
   return 0;
}
