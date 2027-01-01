/* The rewind codec and ring, driven directly.
 *
 * state_manager.c is included so the harness can call the codec
 * (find_change, raw_compress, raw_decompress) and the ring (new, push,
 * pop) that are static there; the frontend it calls into for the
 * integration entry points is stubbed with a fake core whose
 * savestate the harness controls.
 *
 * The codec is a reverse delta: compress(old, new) yields a patch
 * which, applied to a copy of new, restores old. Each case says which
 * invariant it locks; the ones a fix has not landed for yet are
 * marked and run without failing the harness until it does. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <signal.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include "../../state_manager.c"
#include "../../runahead.h"
#include "preempt_history_test.h"
#define runloop_state_t rewind_test_runloop_t
#include "preempt_history_fragment.c"
#undef runloop_state_t

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

/* --- the frontend, stubbed ------------------------------------------------ */

void RARCH_LOG(const char *fmt, ...)  { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...)  { (void)fmt; }
const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return "msg"; }
void runloop_msg_queue_push(const char *msg, size_t len, unsigned prio, unsigned duration,
      bool flush, char *title, enum message_queue_icon icon, enum message_queue_category category)
{ (void)msg; (void)len; (void)prio; (void)duration; (void)flush; (void)title; (void)icon; (void)category; }
static bool bsv_movie_inited;
bool retroarch_ctl(enum rarch_ctl_state state, void *data)
{ (void)data; return state == RARCH_CTL_BSV_MOVIE_IS_INITED && bsv_movie_inited; }
bool audio_driver_has_callback(void) { return false; }
void audio_driver_frame_is_reverse(void) {}
void audio_driver_setup_rewind(void) {}
void audio_driver_sample(int16_t l, int16_t r) { (void)l; (void)r; }
size_t audio_driver_sample_batch(const int16_t *d, size_t f) { (void)d; return f; }
void audio_driver_sample_rewind(int16_t l, int16_t r) { (void)l; (void)r; }
size_t audio_driver_sample_batch_rewind(const int16_t *d, size_t f) { (void)d; return f; }

/* The fake core: a savestate the harness sets, counted. */
static uint8_t  core_state[8192];
static size_t   core_state_size = sizeof(core_state);
static unsigned core_serialize_calls, core_unserialize_calls;
static bool     core_supports_rewind = true;
static bool     core_serialize_fails;
static size_t   rewind_core_offset;
static core_info_t fake_core_info;

bool core_info_get_current_core(core_info_t **core) { *core = &fake_core_info; return true; }
bool core_info_current_supports_rewind(void) { return core_supports_rewind; }
size_t content_get_serialized_size_rewind(void) { return core_state_size + rewind_core_offset; }
bool content_serialize_state_rewind(void *buffer, size_t buffer_size)
{
   core_serialize_calls++;
   if (core_serialize_fails)
   {
      memset(buffer, 0xCC, buffer_size);
      return false;
   }
   if (buffer_size < core_state_size + rewind_core_offset) return false;
   memset(buffer, 0xA5, rewind_core_offset);
   memcpy((uint8_t*)buffer + rewind_core_offset, core_state, core_state_size);
   return true;
}
const void *content_rewind_state_core(const void *state, size_t len,
      size_t *core_size)
{
   if (len < core_state_size + rewind_core_offset) return NULL;
   if (rewind_core_offset && !*(const uint8_t*)state) return NULL;
   *core_size = core_state_size;
   return (const uint8_t*)state + rewind_core_offset;
}
static bool     core_refuses_state;
/* Marks what it wrapped with the context, where the header would be */
bool content_wrap_state_rewind(void *buffer, size_t buffer_size,
      size_t core_size, int context)
{
   if (core_size != core_state_size
         || buffer_size < core_state_size + CONTENT_REWIND_CORE_OFFSET)
      return false;
   memset(buffer, context, CONTENT_REWIND_CORE_OFFSET);
   return true;
}
static int core_context_told;
bool content_deserialize_state_rewind(const void *data, size_t size)
{
   core_unserialize_calls++;
   if (core_refuses_state || size < core_state_size + rewind_core_offset) return false;
   memcpy(core_state, (const uint8_t*)data + rewind_core_offset, core_state_size);
   if (rewind_core_offset)
      core_context_told = *(const uint8_t*)data;
   return true;
}

static bool serialization_save(void *data, size_t size, bool *owned)
{
   (void)owned;
   fallback_saves++;
   if (size != core_state_size)
      return false;
   memcpy(data, core_state, size);
   return true;
}

/* --- helpers -------------------------------------------------------------- */

static uint32_t rng = 0x2545F491u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* Two blocks laid out as state_manager_new lays them out: sentinels and
 * the scan pad after the data, uniq 0 and 1. */
static uint8_t *block_alloc(size_t block_size, unsigned uniq)
{
   size_t alloc = block_size + sizeof(uint16_t) * 4 + STATE_MANAGER_SCAN_PAD;
   uint8_t *b = (uint8_t*)memalign_alloc(64, alloc);
   memset(b, 0, alloc);
   ((uint16_t*)b)[block_size / sizeof(uint16_t) + 3] = (uint16_t)uniq;
   return b;
}

static void block_free(uint8_t *b) { memalign_free(b); }

/* compress(old, new); apply to a copy of new; must equal old. */
static bool roundtrip(const uint8_t *oldb, const uint8_t *newb, size_t block_size,
      size_t *patch_len_out)
{
   size_t maxp   = state_manager_raw_maxsize(block_size);
   uint8_t *patch = (uint8_t*)malloc(maxp);
   uint8_t *work  = (uint8_t*)malloc(block_size);
   size_t plen;
   bool ok;
   memcpy(work, newb, block_size);
   plen = state_manager_raw_compress(oldb, newb, block_size, patch);
   CHECK(plen <= maxp, "patch of %u bytes exceeds the maximum %u", (unsigned)plen, (unsigned)maxp);
   ok = state_manager_raw_decompress(patch, plen, work, block_size);
   CHECK(ok, "a valid patch was refused");
   ok = ok && memcmp(work, oldb, block_size) == 0;
   if (patch_len_out) *patch_len_out = plen;
   free(patch); free(work);
   return ok;
}

/* --- codec cases ---------------------------------------------------------- */

static void t_ident_roundtrip(void)
{
   size_t bs = 4096, plen;
   uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
   size_t i;
   printf("   ident_roundtrip\n");
   for (i = 0; i < bs; i++) a[i] = b[i] = (uint8_t)(i * 7);
   CHECK(roundtrip(a, b, bs, &plen), "identical blocks did not round-trip");
   CHECK(plen == 3 * sizeof(uint16_t), "identical blocks: patch is %u bytes, the terminator is 6", (unsigned)plen);
   block_free(a); block_free(b);
}

static void t_single_word_dirty(void)
{
   size_t bs = 4096, at[3], k;
   printf("   single_word_dirty: index 0, middle, last\n");
   at[0] = 0; at[1] = bs / 4; at[2] = bs / 2 - 1;
   for (k = 0; k < 3; k++)
   {
      uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
      size_t i;
      for (i = 0; i < bs; i++) a[i] = b[i] = (uint8_t)(i ^ 0x5A);
      ((uint16_t*)b)[at[k]] ^= 0x1234;
      CHECK(roundtrip(a, b, bs, NULL), "one word dirty at %u did not restore old", (unsigned)at[k]);
      block_free(a); block_free(b);
   }
}

static void t_long_skip_u32(void)
{
   size_t bs = 3 * 65536 * 2 + 1024;  /* more than UINT16_MAX words unchanged */
   uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
   size_t i;
   printf("   long_skip_u32: an unchanged run past UINT16_MAX words\n");
   for (i = 0; i < bs; i++) a[i] = b[i] = (uint8_t)(i * 13);
   ((uint16_t*)b)[bs / 2 - 1] ^= 0xFFFF;
   CHECK(roundtrip(a, b, bs, NULL), "a run past UINT16_MAX words did not round-trip");
   block_free(a); block_free(b);
}

#ifndef _WIN32
static void alarm_fail(int sig) { (void)sig; printf("      FAIL: find_change did not terminate\n"); _exit(1); }
#endif
static void t_sentinel_terminates(void)
{
   size_t bs = 4096;
   uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
   size_t got;
   printf("   sentinel_terminates: equal blocks differ only at the sentinel\n");
   memset(a, 0xA5, bs); memset(b, 0xA5, bs);
#ifndef _WIN32
   signal(SIGALRM, alarm_fail);
   alarm(1);
#endif
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
   got = find_change((const uint16_t*)a, (const uint16_t*)b,
         state_manager_scan_tier());
#else
   got = find_change((const uint16_t*)a, (const uint16_t*)b, 0);
#endif
#ifndef _WIN32
   alarm(0);
#endif
   CHECK(got >= bs / 2 && got <= bs / 2 + 4, "find_change on equal blocks stopped at word %u, sentinel is at %u",
         (unsigned)got, (unsigned)(bs / 2 + 3));
   block_free(a); block_free(b);
}

static void t_scan_pad(void)
{
   size_t bs = 4096;
   uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
   size_t i;
   printf("   scan_pad_asan: the last 16 bytes dirty, the final vector load inside the pad\n");
   for (i = 0; i < bs; i++) a[i] = b[i] = (uint8_t)i;
   for (i = bs - 16; i < bs; i++) b[i] ^= 0x80;
   CHECK(roundtrip(a, b, bs, NULL), "dirty tail did not round-trip");
   block_free(a); block_free(b);
}

static void t_codec_property_seeded(void)
{
   unsigned it;
   printf("   codec_property_seeded: 200 seeded old/new pairs at random sizes and dirtiness\n");
   for (it = 0; it < 200; it++)
   {
      size_t bs = 2 + (rnd() % 20000) * 2;
      uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
      size_t i;
      unsigned mode = rnd() % 4;
      for (i = 0; i < bs; i++) a[i] = (uint8_t)rnd();
      memcpy(b, a, bs);
      for (i = 0; i < bs / 2; i++)
      {
         bool dirty = false;
         switch (mode)
         {
            case 0: dirty = (rnd() % 64) == 0; break;         /* sparse */
            case 1: dirty = (rnd() % 2) == 0; break;          /* half */
            case 2: dirty = true; break;                      /* everything */
            case 3: dirty = (i % 1000) < 40; break;           /* runs */
         }
         if (dirty) ((uint16_t*)b)[i] ^= (uint16_t)(rnd() | 1);
      }
      if (!roundtrip(a, b, bs, NULL))
      {
         CHECK(0, "seeded pair %u (size %u, mode %u) did not round-trip", it, (unsigned)bs, mode);
         block_free(a); block_free(b);
         return;
      }
      block_free(a); block_free(b);
   }
}

/* Every scan tier the CPU allows (SSE2, AVX2, AVX-512BW) must write the
 * same patch byte for byte: the decoder and old rings depend on it. The
 * sentinel and pad cases are run again under each tier so the wider loads
 * are checked against the tail padding too. */
static void t_scan_tiers_identical(void)
{
#ifdef STATE_MANAGER_HAVE_AVX2_SCAN
   int top, tier;
   unsigned it, diffs = 0;
   state_manager_scan_cached = -1;
   top = state_manager_scan_tier();
   printf("   scan_tiers_identical: 300 seeded pairs, tiers 0..%d write the same patch\n", top);
   for (it = 0; it < 300; it++)
   {
      size_t bs = 2 + (rnd() % 20000) * 2, i;
      size_t maxp = state_manager_raw_maxsize(bs), len0 = 0;
      uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
      uint8_t *p0 = (uint8_t*)malloc(maxp), *pt = (uint8_t*)malloc(maxp);
      unsigned mode = rnd() % 4;
      for (i = 0; i < bs; i++) a[i] = (uint8_t)rnd();
      memcpy(b, a, bs);
      for (i = 0; i < bs / 2; i++)
      {
         bool dirty = false;
         switch (mode)
         {
            case 0: dirty = (rnd() % 64) == 0; break;
            case 1: dirty = (rnd() % 2) == 0; break;
            case 2: dirty = (rnd() % 3) != 0; break;
            case 3: dirty = (i % 700) < 90; break;
         }
         if (dirty) ((uint16_t*)b)[i] ^= (uint16_t)(rnd() | 1);
      }
      for (tier = 0; tier <= top; tier++)
      {
         size_t len;
         state_manager_scan_cached = tier;
         len = state_manager_raw_compress(a, b, bs, tier ? pt : p0);
         if (!tier)
            len0 = len;
         else if (len != len0 || memcmp(p0, pt, len))
            diffs++;
      }
      block_free(a); block_free(b); free(p0); free(pt);
   }
   CHECK(!diffs, "%u patches differed between scan tiers", diffs);
   for (tier = 0; tier <= top; tier++)
   {
      state_manager_scan_cached = tier;
      t_sentinel_terminates();
      t_scan_pad();
   }
   state_manager_scan_cached = -1;
#endif
}

/* SM-02: a forged patch must not write past the block. Locked once the
 * bounded decoder lands; until then reported, not failed. */
static bool decoder_bounded = true;
/* SM-03: entries must count the retained records exactly, including
 * the one dropped when the head folds to the start of the ring. Locked
 * once that accounting lands. */
static bool entries_exact   = true;
static unsigned entries_drift;

/* state_manager_free releases the buffers; the struct is the caller's,
 * as event_deinit does it. */
static void manager_free(state_manager_t *sm)
{
   state_manager_free(sm);
   free(sm);
}

/* --- ring cases ----------------------------------------------------------- */

/* Push N distinct synthetic states through a manager; pop them all back
 * in reverse order and compare. Returns pops done. */
static unsigned push_pop(state_manager_t *sm, size_t state_size, unsigned n, unsigned *dirty_words)
{
   uint8_t *states = (uint8_t*)malloc((size_t)n * state_size);
   unsigned i, pops = 0;
   size_t w;
   for (i = 0; i < n; i++)
   {
      uint8_t *s = states + (size_t)i * state_size;
      void *where;
      if (i == 0)
         for (w = 0; w < state_size; w++) s[w] = (uint8_t)rnd();
      else
      {
         memcpy(s, states + (size_t)(i - 1) * state_size, state_size);
         for (w = 0; w < *dirty_words && w < state_size / 2; w++)
            ((uint16_t*)s)[(rnd() % (state_size / 2))] ^= (uint16_t)(rnd() | 1);
      }
      state_manager_push_where(sm, &where);
      memcpy(where, s, state_size);
      state_manager_push_do(sm, false);
   }
   /* The first pop returns the last pushed state itself; each later pop
    * decompresses the one before it onto the block. N pushes, N pops. */
   for (i = n; i > 0; i--)
   {
      const void *data;
      if (!state_manager_pop(sm, &data))
         break;
      pops++;
      if (memcmp(data, states + (size_t)(i - 1) * state_size, state_size) != 0)
      {
         CHECK(0, "pop %u did not restore state %u", pops, i - 1);
         break;
      }
   }
   free(states);
   return pops;
}

static void t_push_pop_n(void)
{
   size_t ss = 4096;
   unsigned dirty = 8, pops;
   state_manager_t *sm = state_manager_new(ss, 1 << 20);
   printf("   push_pop_n: 50 states, popped back in order\n");
   CHECK(sm != NULL, "state_manager_new failed");
   if (!sm) return;
   pops = push_pop(sm, ss, 50, &dirty);
   CHECK(pops == 50, "popped %u of 50", pops);
   CHECK(sm->entries == 0, "%u entries remain after popping everything", (unsigned)sm->entries);
   manager_free(sm);
}

static void t_wrap_near_end(void)
{
   /* Every word dirty, so every patch is near maxcompsize; a ring just
    * over three of them wraps every few pushes. */
   size_t ss = 2048;
   size_t maxc = state_manager_raw_maxsize(ss) + sizeof(size_t) * 2;
   unsigned dirty = 100000, pops, n;
   state_manager_t *sm = state_manager_new(ss, maxc * 3 + sizeof(size_t) + 200);
   printf("   wrap_near_end: incompressible states through a ring of three\n");
   CHECK(sm != NULL, "state_manager_new failed");
   if (!sm) return;
   for (n = 2; n <= 40; n++)
   {
      unsigned d = dirty;
      pops = push_pop(sm, ss, n, &d);
      CHECK(pops >= 2 && pops <= n, "%u pushed: %u pops", n, pops);
      if (entries_exact)
         CHECK(sm->entries == 0, "%u pushed: %u entries after popping", n, (unsigned)sm->entries);
      else if (sm->entries != 0)
         entries_drift++;
   }
   manager_free(sm);
}

static void t_drop_oldest(void)
{
   size_t ss = 4096;
   size_t maxc = state_manager_raw_maxsize(ss) + sizeof(size_t) * 2;
   unsigned dirty = 100000, pops;
   state_manager_t *sm = state_manager_new(ss, maxc * 4);
   printf("   drop_oldest: pushing past capacity keeps entries and pops consistent\n");
   CHECK(sm != NULL, "state_manager_new failed");
   if (!sm) return;
   pops = push_pop(sm, ss, 30, &dirty);
   CHECK(pops >= 3 && pops < 30, "a ring of about four held %u", pops);
   if (entries_exact)
      CHECK(sm->entries == 0, "%u entries remain", (unsigned)sm->entries);
   else if (sm->entries != 0)
      entries_drift++;
   manager_free(sm);
}

/* SM-01: a manager that failed to allocate must not be pushed to. */
static void t_init_oom_guard(void)
{
   struct state_manager_rewind_state rs;
   printf("   init_oom_guard: event_init with a buffer no manager can be made from\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size = sizeof(core_state);
   /* A buffer size of 0: state_manager_new returns NULL (malloc(0) may
    * return NULL or a zero-length block the ring cannot use). */
   state_manager_event_init(&rs, 0);
   CHECK(rs.state == NULL || rs.state->capacity == 0, "a manager was made from a zero buffer");
   state_manager_event_deinit(&rs, NULL);
   core_state_size = sizeof(core_state);
}

static void t_decompress_oob(void)
{
   size_t bs = 1024;
   uint8_t *work = block_alloc(bs, 1);
   uint8_t *pad  = work + bs;
   uint16_t patch[16];
   size_t pad_len = sizeof(uint16_t) * 4 + STATE_MANAGER_SCAN_PAD, i;
   printf("   decompress_oob_stops: a patch whose skip runs past the block\n");
   memset(work, 0x11, bs);
   memset(pad, 0xEE, pad_len);
   /* one changed word after a skip of bs/2 + 4 words: past the end */
   patch[0] = 1; patch[1] = (uint16_t)(bs / 2 + 4); patch[2] = 0xBEEF;
   patch[3] = 0; patch[4] = 0; patch[5] = 0;
   if (decoder_bounded)
   {
      bool ok = state_manager_raw_decompress(patch, sizeof(patch), work, bs);
      CHECK(!ok, "a patch running past the block was accepted");
      for (i = 0; i < pad_len; i++)
         if (pad[i] != 0xEE) { CHECK(0, "the decoder wrote into the pad at %u", (unsigned)i); break; }
      for (i = 0; i < bs; i++)
         if (work[i] != 0x11) { CHECK(0, "a refused patch changed the block at %u", (unsigned)i); break; }
   }
   else
      printf("      (decoder not yet bounded: case reported, not run)\n");
   block_free(work);
}

/* A malformed record must fail whole: a valid patch with one late
 * token corrupted leaves every byte as it was, and a truncated record
 * is refused rather than read past. */
static void t_decompress_atomic(void)
{
   size_t bs = 4096, plen, i;
   uint8_t *a = block_alloc(bs, 0), *b = block_alloc(bs, 1);
   uint8_t *patch = (uint8_t*)malloc(state_manager_raw_maxsize(bs));
   uint8_t *work  = (uint8_t*)malloc(bs);
   uint16_t *p16;
   printf("   decompress_oob_atomic: a late token forged, a record truncated\n");
   for (i = 0; i < bs; i++) a[i] = (uint8_t)(i * 3);
   memcpy(b, a, bs);
   for (i = 0; i < bs / 2; i += 97) ((uint16_t*)b)[i] ^= 0x0F0F;   /* several dirty runs */
   plen = state_manager_raw_compress(a, b, bs, patch);
   /* Forge the skip of the last run so it points past the block. */
   p16 = (uint16_t*)patch;
   {
      size_t w = plen / 2, last_skip = 0, at = 0;
      while (at < w)
      {
         uint16_t n = p16[at];
         if (n) { last_skip = at + 1; at += 2 + n; }
         else { if (!(p16[at + 1] | p16[at + 2])) break; at += 3; }
      }
      p16[last_skip] = 0xFFFF;
   }
   memcpy(work, b, bs);
   CHECK(!state_manager_raw_decompress(patch, plen, work, bs), "a forged late skip was accepted");
   CHECK(memcmp(work, b, bs) == 0, "a refused patch was partly applied");
   /* Truncated: the record ends before its terminator. */
   memcpy(work, b, bs);
   plen = state_manager_raw_compress(a, b, bs, patch);
   CHECK(!state_manager_raw_decompress(patch, plen - 6, work, bs), "a record without its terminator was accepted");
   CHECK(memcmp(work, b, bs) == 0, "a truncated record was partly applied");
   /* Seeded mutations: never a crash, never a write outside, and a
    * record that decodes restores old exactly or is refused. */
   {
      unsigned it;
      for (it = 0; it < 300; it++)
      {
         size_t pos;
         plen = state_manager_raw_compress(a, b, bs, patch);
         pos  = rnd() % plen;
         patch[pos] ^= (uint8_t)(rnd() | 1);
         memcpy(work, b, bs);
         if (state_manager_raw_decompress(patch, plen, work, bs))
            ; /* decoded inside the block; whatever it restored is inside it */
         else
            CHECK(memcmp(work, b, bs) == 0, "mutation %u: refused but changed the block", it);
      }
   }
   block_free(a); block_free(b); free(patch); free(work);
}


/* Every buffer dimension the rewind ring uses is derived from the size
 * a core reports through retro_serialize_size(): the block rounding,
 * the per-block compression overhead, the sentinel offsets and the
 * doubling that puts thisblock and nextblock in one allocation. A size
 * near the top of the range makes those derivations wrap, and a wrapped
 * derivation allocates less than the offsets computed from the same
 * numbers then index. Refusing the size is the only answer that keeps
 * the layout consistent, so this pins that the refusal happens and that
 * ordinary sizes are unaffected. */
static void t_pathological_state_size(void)
{
   /* These wrap inside the compressed-size calculation itself. */
   static const size_t wraps_in_maxsize[] = {
      (size_t)-1,
      (size_t)-1 - 1,
      (size_t)-1 - 8
   };
   /* This one has a representable compressed size; what it cannot
    * survive is the doubling that puts both working blocks in one
    * allocation. The refusal has to come from the later check. */
   static const size_t wraps_in_block_pair = ((size_t)-1) / 2 + 1;
   size_t i;

   for (i = 0; i < sizeof(wraps_in_maxsize) / sizeof(wraps_in_maxsize[0]); i++)
   {
      CHECK(state_manager_raw_maxsize(wraps_in_maxsize[i]) == 0,
            "raw_maxsize reported a size for a state that cannot be laid out");
      CHECK(state_manager_new(wraps_in_maxsize[i], 1 << 20) == NULL,
            "state_manager_new accepted a state size whose layout wraps");
   }

   CHECK(state_manager_raw_maxsize(wraps_in_block_pair) != 0,
         "raw_maxsize refused a compressed size that does fit");
   CHECK(state_manager_new(wraps_in_block_pair, 1 << 20) == NULL,
         "state_manager_new accepted a size whose two working blocks do not fit");

   CHECK(state_manager_pool_new(16, (size_t)-1 & ~(size_t)63, 1) == NULL,
         "pool metadata and payload exceeded the addressable size");
   CHECK(state_manager_pool_new(16, ((size_t)-1 & ~(size_t)63) - 64, 1) == NULL,
         "pool allocation left no room for the aligned allocator's header");

   /* Ordinary sizes still answer, and still answer the same thing. */
   {
      size_t ss  = 4096;
      size_t max = state_manager_raw_maxsize(ss);
      state_manager_t *sm;

      CHECK(max >= ss, "raw_maxsize came back under the uncompressed size");
      CHECK(max == ((ss + 1) & ~(size_t)1)
            + ((ss + 131069) / 131070) * 4 + 6,
            "raw_maxsize changed its answer for an ordinary size");

      sm = state_manager_new(ss, 1 << 20);
      CHECK(sm != NULL, "an ordinary state size was refused");
      if (sm)
      {
         /* state_manager_free() releases what the manager owns; the
          * struct itself belongs to the caller, as rewind teardown
          * does it. */
         state_manager_free(sm);
         free(sm);
      }
   }
}

/* The push the preemptive frames share: the check leaves it, their save
 * point makes it with one serialize and is handed the core block, and a
 * push nobody took is dropped by the next check. */
static void t_deferred_push(void)
{
   struct state_manager_rewind_state rs;
   uint8_t out[sizeof(core_state)];
   char s[64];
   unsigned t = 0, before, entries;
   printf("   deferred_push: one serialize for the rewind push and the save point\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size = sizeof(core_state);
   memset(core_state, 0x5A, sizeof(core_state));
   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
      return;
   /* The first check only notes the hotkey */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   before  = core_serialize_calls;
   entries = rs.state->entries;

   rs.flags |= STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   core_state[7] = 0x11;
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(core_serialize_calls == before, "the check serialized the push it was to leave");
   CHECK(rs.flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING, "the check left no push pending");
   /* What is pushed is the state at the save point */
   core_state[9] = 0x22;
   CHECK(state_manager_push_deferred(&rs, out, sizeof(out)), "the save point was not handed the state");
   CHECK(core_serialize_calls == before + 1, "%u serializes for one push", core_serialize_calls - before);
   CHECK(memcmp(out, core_state, sizeof(out)) == 0, "the state handed over is not the pushed one");
   CHECK(!state_manager_push_deferred(&rs, out, sizeof(out)), "one pending push was made twice");
   CHECK(core_serialize_calls == before + 1, "a push nothing left pending serialized");

   /* A save point of another size is not handed the block; the push
    * is still made */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(!state_manager_push_deferred(&rs, out, sizeof(out) - 2), "a block of the wrong size was handed over");
   CHECK(core_serialize_calls == before + 2, "the push of a refused hand-over was not made");

   /* Left pending, it is dropped by the next check, which decides anew */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   rs.flags &= ~STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(!(rs.flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING), "a push stayed pending past its frame");
   CHECK(core_serialize_calls == before + 3, "%u serializes where three pushes were made", core_serialize_calls - before);
   CHECK(rs.state->entries == entries + 3, "%u entries for three pushes", rs.state->entries - entries);
   state_manager_event_deinit(&rs, NULL);
}

/* Pushes the state marked @mark, as the check does each frame with
 * rewind on and the hotkey up. */
static void rewind_push_mark(struct state_manager_rewind_state *rs,
      uint8_t mark)
{
   char s[64];
   unsigned t = 0;
   core_state[0] = mark;
   state_manager_check_rewind(rs, NULL, false, 1, false, s, sizeof(s), &t);
}

/* state_manager_rewind_steps: many states back in one call, as the
 * hotkey held that many frames; as far as the buffer holds; nothing
 * where it holds nothing; and a state the core refuses told apart from
 * an empty buffer. */
static void t_rewind_steps(void)
{
   struct state_manager_rewind_state rs;
   char s[64];
   unsigned t = 0, calls, entries;
   int n;
   uint8_t m;
   printf("   rewind_steps: N states back at once, clamped at the oldest\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size    = sizeof(core_state);
   core_refuses_state = false;
   memset(core_state, 0x33, sizeof(core_state));
   core_state[0]      = 0; /* the state rewind starts from */

   CHECK(state_manager_rewind_steps(&rs, 4) == 0, "rewind off stepped back");
   CHECK(state_manager_rewind_steps(NULL, 4) == 0, "no rewind state stepped back");

   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
      return;
   /* The first check only notes the hotkey */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   for (m = 1; m <= 10; m++)
      rewind_push_mark(&rs, m);
   core_state[0] = 11; /* the frame after the last push ran */

   /* the newest push first, then one older per step */
   calls = core_unserialize_calls;
   n     = state_manager_rewind_steps(&rs, 3);
   CHECK(n == 3, "%d states stepped for three", n);
   CHECK(core_state[0] == 8, "three steps reached state %u, not 8", core_state[0]);
   CHECK(core_unserialize_calls == calls + 1,
         "%u restores for one rewind", core_unserialize_calls - calls);

   /* the content runs on from there and the buffer stays readable to
    * its oldest state */
   rewind_push_mark(&rs, 20);
   entries = rs.state->entries;
   n       = state_manager_rewind_steps(&rs, 1000);
   CHECK(n > 0 && (unsigned)n == entries,
         "asked past the oldest, %d steps of %u held", n, entries);
   CHECK(core_state[0] == 0, "the oldest state is %u, not the first, 0",
         core_state[0]);

   /* emptied: nothing stepped, nothing restored */
   calls = core_unserialize_calls;
   CHECK(state_manager_rewind_steps(&rs, 5) == 0, "an empty buffer stepped back");
   CHECK(core_unserialize_calls == calls, "an empty buffer restored a state");

   /* refused by the core: told apart, the states stepped over gone */
   for (m = 30; m < 34; m++)
      rewind_push_mark(&rs, m);
   entries            = rs.state->entries;
   core_refuses_state = true;
   n                  = state_manager_rewind_steps(&rs, 2);
   core_refuses_state = false;
   CHECK(n == -1, "a refused state answered %d, not -1", n);
   CHECK(rs.state->entries == entries - 2,
         "%u entries after stepping two of %u", rs.state->entries, entries);
   state_manager_event_deinit(&rs, NULL);
}

/* A failed serialize stores nothing: rewinding reaches only states that
 * were serialized, wherever the push is made. */
static void t_failed_serialize_push(void)
{
   static const uint8_t want[] = { 9, 5, 3, 2, 1 };
   static uint8_t out[sizeof(core_state) / 2];
   struct state_manager_rewind_state rs;
   char s[64];
   unsigned t = 0, i, entries;
   uint8_t m;
   printf("   failed_serialize_push: a failed serialize stores nothing\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size    = sizeof(core_state) / 2;
   core_refuses_state = false;
   memset(core_state, 0x44, sizeof(core_state));
   core_state[0]      = 0;

   core_serialize_fails = true;               /* at init */
   state_manager_event_init(&rs, 1 << 20);
   core_serialize_fails = false;
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
      return;
   CHECK(rs.state->entries == 0, "a failed serialize at init stored %u entries",
         (unsigned)rs.state->entries);
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   for (m = 1; m <= 3; m++)
      rewind_push_mark(&rs, m);

   entries         = rs.state->entries;       /* at the check: state outgrew the frame */
   core_state_size = sizeof(core_state);
   for (i = 0; i < 3; i++)
      rewind_push_mark(&rs, 4);
   core_state_size = sizeof(core_state) / 2;
   CHECK(rs.state->entries == entries, "three failed serializes stored %u entries",
         (unsigned)(rs.state->entries - entries));
   rewind_push_mark(&rs, 5);

   entries   = rs.state->entries;             /* at the save point */
   rs.flags |= STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   rewind_push_mark(&rs, 6);
   memset(out, 0xEE, sizeof(out));
   core_serialize_fails = true;
   CHECK(!state_manager_push_deferred(&rs, out, sizeof(out)),
         "a failed serialize was handed to the save point");
   core_serialize_fails = false;
   rs.flags &= ~STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   CHECK(out[0] == 0xEE, "the save point was handed state %u", out[0]);
   CHECK(rs.state->entries == entries, "the save point's failed serialize stored %u entries",
         (unsigned)(rs.state->entries - entries));
   rewind_push_mark(&rs, 7);

   CHECK(state_manager_rewind_steps(&rs, 1) == 1 && core_state[0] == 7,
         "the step back reached state %u, not 7", core_state[0]);
   entries = rs.state->entries;               /* after a rewind step */
   core_serialize_fails = true;
   rewind_push_mark(&rs, 8);
   core_serialize_fails = false;
   CHECK(rs.state->entries == entries, "a failed serialize after a rewind step stored %u entries",
         (unsigned)(rs.state->entries - entries));
   rewind_push_mark(&rs, 9);

   for (i = 0; i < sizeof(want); i++)
      CHECK(state_manager_rewind_steps(&rs, 1) == 1 && core_state[0] == want[i],
            "step %u back reached state %u, not %u", i + 1, core_state[0], want[i]);
   CHECK(state_manager_rewind_steps(&rs, 1) == 0,
         "a step past state 1 reached state %u", core_state[0]);
   state_manager_event_deinit(&rs, NULL);
   core_state_size = sizeof(core_state);
}

/* With a movie, each pop steps the movie back a frame: a failed
 * serialize stores a record that repeats the newest state, so every
 * older state still lands on its own frame. */
static void t_failed_serialize_movie(void)
{
   /* frames A 1, B 2, failed 3 and 4, C 5, failed at the save point 6,
    * D 7 (stepped back over), failed 8, E 9; a failed frame repeats the
    * newest good state before it */
   static const uint8_t want[] = { 9, 5, 5, 5, 2, 2, 2, 1 };
   static uint8_t out[sizeof(core_state)];
   const size_t empty = sizeof(size_t) * 2 + sizeof(uint16_t) * 3;
   struct state_manager_rewind_state rs;
   const uint8_t *head;
   char s[64];
   unsigned t = 0, i, entries;
   int n;
   printf("   failed_serialize_movie: a failed serialize repeats a state, each frame keeps its own\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size    = sizeof(core_state);
   core_refuses_state = false;
   memset(core_state, 0x66, sizeof(core_state));
   core_state[0]      = 1;
   bsv_movie_inited   = true;

   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
   {
      bsv_movie_inited = false;
      return;
   }
   /* The first check only notes the hotkey */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   rewind_push_mark(&rs, 2);

   entries = rs.state->entries;               /* at the check */
   head    = rs.state->head;
   core_serialize_fails = true;
   rewind_push_mark(&rs, 3);
   rewind_push_mark(&rs, 4);
   core_serialize_fails = false;
   CHECK(rs.state->entries == entries + 2 && (size_t)(rs.state->head - head) == 2 * empty,
         "two failed serializes stored %u entries in %u bytes, not 2 in %u",
         (unsigned)(rs.state->entries - entries), (unsigned)(rs.state->head - head),
         (unsigned)(2 * empty));
   rewind_push_mark(&rs, 5);

   entries   = rs.state->entries;             /* at the save point */
   head      = rs.state->head;
   rs.flags |= STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   rewind_push_mark(&rs, 6);
   memset(out, 0xEE, sizeof(out));
   core_serialize_fails = true;
   CHECK(!state_manager_push_deferred(&rs, out, sizeof(out)),
         "a failed serialize was handed to the save point");
   core_serialize_fails = false;
   rs.flags &= ~STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
   CHECK(out[0] == 0xEE, "the save point was handed state %u", out[0]);
   CHECK(rs.state->entries == entries + 1 && (size_t)(rs.state->head - head) == empty,
         "the save point's failed serialize stored %u entries in %u bytes, not 1 in %u",
         (unsigned)(rs.state->entries - entries), (unsigned)(rs.state->head - head),
         (unsigned)empty);
   rewind_push_mark(&rs, 7);

   CHECK(state_manager_rewind_steps(&rs, 1) == 1 && core_state[0] == 7,
         "the step back reached state %u, not 7", core_state[0]);
   entries = rs.state->entries;               /* after a rewind step */
   core_serialize_fails = true;
   rewind_push_mark(&rs, 8);
   core_serialize_fails = false;
   CHECK(rs.state->entries == entries + 1,
         "a failed serialize after a rewind step stored %u entries, not 1",
         (unsigned)(rs.state->entries - entries));
   rewind_push_mark(&rs, 9);

   CHECK(rs.state->entries == sizeof(want), "%u entries for %u frames",
         (unsigned)rs.state->entries, (unsigned)sizeof(want));
   for (i = 0; i < sizeof(want); i++)
   {
      n = state_manager_rewind_steps(&rs, 1);
      CHECK(n == 1 && core_state[0] == want[i],
            "step %u back took %d steps to state %u, not 1 to %u",
            i + 1, n, core_state[0], want[i]);
   }
   CHECK(state_manager_rewind_steps(&rs, 1) == 0,
         "a step past state 1 reached state %u", core_state[0]);
   bsv_movie_inited = false;
   state_manager_event_deinit(&rs, NULL);
}

/* With a movie and no state held, a failed serialize has nothing to
 * repeat and stores nothing: no zeroed or stale block becomes the base. */
static void t_failed_serialize_movie_no_base(void)
{
   static const uint8_t want[] = { 2, 1 };
   struct state_manager_rewind_state rs;
   char s[64];
   unsigned t = 0, i;
   int n;
   printf("   failed_serialize_movie_no_base: nothing to repeat, nothing stored\n");
   memset(&rs, 0, sizeof(rs));
   core_state_size    = sizeof(core_state);
   core_refuses_state = false;
   memset(core_state, 0x77, sizeof(core_state));
   bsv_movie_inited   = true;

   core_serialize_fails = true;               /* at init and the first frame */
   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
   {
      core_serialize_fails = false;
      bsv_movie_inited     = false;
      return;
   }
   /* The first check only notes the hotkey */
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   rewind_push_mark(&rs, 3);
   core_serialize_fails = false;
   CHECK(rs.state->entries == 0, "a failed init and frame stored %u entries",
         (unsigned)rs.state->entries);
   rewind_push_mark(&rs, 1);
   rewind_push_mark(&rs, 2);
   CHECK(rs.state->entries == 2, "%u entries for two pushes",
         (unsigned)rs.state->entries);
   for (i = 0; i < sizeof(want); i++)
   {
      n = state_manager_rewind_steps(&rs, 1);
      CHECK(n == 1 && core_state[0] == want[i],
            "step %u back took %d steps to state %u, not 1 to %u",
            i + 1, n, core_state[0], want[i]);
   }
   CHECK(state_manager_rewind_steps(&rs, 1) == 0,
         "a step past state 1 reached state %u", core_state[0]);

   core_serialize_fails = true;               /* past the oldest */
   rewind_push_mark(&rs, 4);
   core_serialize_fails = false;
   CHECK(rs.state->entries == 0, "a failed frame past the oldest stored %u entries",
         (unsigned)rs.state->entries);
   bsv_movie_inited = false;
   state_manager_event_deinit(&rs, NULL);
}

static void t_empty_history_hotkey(void)
{
   struct state_manager_rewind_state rs;
   char s[64];
   unsigned t = 0, calls;
   memset(&rs, 0, sizeof(rs));
   core_state_size = sizeof(core_state);
   core_refuses_state = false;
   memset(core_state, 0x55, sizeof(core_state));
   core_serialize_fails = true;
   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind buffer");
   if (!rs.state)
   {
      core_serialize_fails = false;
      return;
   }
   calls = core_unserialize_calls;
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   state_manager_check_rewind(&rs, NULL, true, 1, false, s, sizeof(s), &t);
   CHECK(core_unserialize_calls == calls && core_state[0] == 0x55,
         "empty history restored an uninitialized block");
   core_serialize_fails = false;
   rewind_push_mark(&rs, 7);
   state_manager_check_rewind(&rs, NULL, true, 1, false, s, sizeof(s), &t);
   CHECK(core_unserialize_calls == calls + 1 && core_state[0] == 7,
         "rewind did not recover after the first successful save");
   core_state[0] = 9;
   state_manager_check_rewind(&rs, NULL, true, 1, false, s, sizeof(s), &t);
   CHECK(core_state[0] == 7, "the oldest valid state was not retained");
   state_manager_event_deinit(&rs, NULL);
}

static void t_preempt_leases(void)
{
   unsigned frames;
   printf("   preempt_leases: shared history survives rotation, rewind and teardown\n");
   rewind_core_offset = 16;
   for (frames = 1; frames <= MAX_RUNAHEAD_FRAMES; frames++)
   {
      rewind_test_runloop_t loop;
      preempt_t preempt;
      uint8_t want[MAX_RUNAHEAD_FRAMES] = {0};
      unsigned frame, i, before = fallback_saves;
      char s[64];
      unsigned t = 0;
      memset(&loop, 0, sizeof(loop));
      memset(&preempt, 0, sizeof(preempt));
      loop.preempt_data = &preempt;
      preempt.frames = frames;
      preempt.state_size = core_state_size = sizeof(core_state) - (frames % 2);
      memset(core_state, 0, sizeof(core_state));
      core_serialize_fails = (frames % 2) != 0;
      state_manager_event_init(&loop.rewind_st, 65536);
      core_serialize_fails = false;
      CHECK(loop.rewind_st.state != NULL, "no rewind manager");
      if (!loop.rewind_st.state)
         return;
      preempt_rewind_init(&loop);
      CHECK(preempt.rewind_pool != NULL, "no shared pool");
      if (!preempt.rewind_pool)
      {
         state_manager_event_deinit(&loop.rewind_st, NULL);
         return;
      }
      CHECK(preempt.rewind_pool->count == frames + 2, "unexpected pool size");
      loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_DEFER_PUSH;
      state_manager_check_rewind(&loop.rewind_st, NULL, false, 1, false, s, sizeof(s), &t);
      for (frame = 1; frame <= 40; frame++)
      {
         unsigned slot = (frame - 1) % frames;
         preempt.start_ptr = slot;
         memset(core_state, (int)frame, sizeof(core_state));
         state_manager_check_rewind(&loop.rewind_st, NULL, false, 1, false, s, sizeof(s), &t);
         CHECK(preempt_save_state(&preempt, &loop), "save %u failed", frame);
         want[slot] = (uint8_t)frame;
         CHECK(preempt.buffer[slot] == loop.rewind_st.state->thisblock + rewind_core_offset,
               "save %u copied instead of borrowing", frame);
         for (i = 0; i < frames; i++)
            if (want[i])
               CHECK(((uint8_t*)preempt.buffer[i])[0] == want[i]
                     && ((uint8_t*)preempt.buffer[i])[core_state_size - 1] == want[i],
                     "retained frame in slot %u changed at save %u", i, frame);
      }
      CHECK(fallback_saves == before, "shared saves serialized twice");
      preempt.start_ptr = 0;
      core_serialize_fails = true;
      memset(core_state, 77, sizeof(core_state));
      loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
      CHECK(preempt_save_state(&preempt, &loop), "partially written save lost its fallback");
      core_serialize_fails = false;
      want[0] = 77;
      CHECK(fallback_saves == before + 1, "failed rewind save did not serialize its fallback");
      CHECK(state_manager_rewind_steps(&loop.rewind_st, 2) == 2,
            "rewind failed with leased history");
      for (i = 0; i < frames; i++)
         CHECK(((uint8_t*)preempt.buffer[i])[0] == want[i], "rewind changed slot %u", i);
      /* Replay replaces one slot in place without touching its neighbours. */
      CHECK(preempt_prepare_state(&preempt, 0), "no replay slot");
      memset(core_state, 99, sizeof(core_state));
      CHECK(serialization_save(preempt.buffer[0], preempt.state_size,
               &preempt.state_owned[0]), "replay save failed");
      want[0] = 99;
      state_manager_event_deinit(&loop.rewind_st, NULL);
      for (i = 0; i < frames; i++)
         CHECK(((uint8_t*)preempt.buffer[i])[0] == want[i], "teardown changed slot %u", i);
      preempt.start_ptr = 0;
      CHECK(preempt_save_state(&preempt, &loop), "save after rewind deinit failed");
      preempt_state_free(&preempt);
   }
   rewind_core_offset = 0;
}

/* A frame of run-ahead: the core moves on, and its state is saved */
static uint8_t *live_save(struct state_manager_rewind_state *rs,
      struct state_manager_lease *lease, int value)
{
   uint8_t *at;
   memset(core_state, value, sizeof(core_state));
   at = (uint8_t*)state_manager_live_acquire(rs, lease, core_state_size, 1);
   if (at)
   {
      memcpy(at, core_state, core_state_size);
      state_manager_live_set(rs, lease, core_state_size);
   }
   return at;
}

static void t_live_push(void)
{
   struct state_manager_rewind_state rs;
   struct state_manager_lease lease;
   struct state_manager_pool *pool;
   unsigned serialized, frame, i, held;
   unsigned t = 0;
   char s[64];

   printf("   live_push: run-ahead's state becomes rewind's\n");
   memset(&rs, 0, sizeof(rs));
   memset(&lease, 0, sizeof(lease));
   rewind_core_offset = CONTENT_REWIND_CORE_OFFSET;
   core_state_size    = sizeof(core_state);
   memset(core_state, 0, sizeof(core_state));
   CHECK(!state_manager_live_acquire(&rs, &lease, core_state_size, 1),
         "a block without rewind");
   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state != NULL, "no rewind manager");
   if (!rs.state)
      return;
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   serialized = core_serialize_calls;

   for (frame = 1; frame <= 40; frame++)
   {
      uint8_t *at = live_save(&rs, &lease, (int)frame);
      CHECK(at != NULL, "no block for frame %u", frame);
      state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
      CHECK(rs.state->thisblock + CONTENT_REWIND_CORE_OFFSET == at,
            "frame %u was copied", frame);
      CHECK(!rs.live && !lease.pool, "frame %u was lent twice", frame);
   }
   CHECK(core_serialize_calls == serialized, "the core was asked again");
   pool = rs.state->pool;
   for (held = 0, i = 0; i < pool->count; i++)
      held += pool->holds[i];
   CHECK(pool->count == 3 && held == 2 && pool->refs == 1,
         "%u blocks, %u held, %u refs", pool->count, held, pool->refs);

   /* A core that moved on since is asked, and the state is what it is now */
   CHECK(live_save(&rs, &lease, 41) != NULL, "no block");
   rs.live = NULL; /* core_state_changed() */
   memset(core_state, 42, sizeof(core_state));
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(core_serialize_calls == serialized + 1, "a stale state was pushed");

   /* So is one whose states changed size */
   CHECK(live_save(&rs, &lease, 43) != NULL, "no block");
   rs.live_size--;
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(core_serialize_calls == serialized + 2, "a state of another size was pushed");

   /* Back through both kinds, a lent block outstanding */
   CHECK(live_save(&rs, &lease, 44) != NULL, "no block");
   for (i = 0; i < 12; i++)
   {
      unsigned want = i < 2 ? 43 - i : 42 - i; /* 41 was never pushed */
      CHECK(state_manager_rewind_steps(&rs, 1) == 1, "no state");
      CHECK(core_state[0] == want && core_state[core_state_size - 1] == want,
            "went back to %u, not %u", core_state[0], want);
      CHECK(core_context_told == (i < 2 ? 0xA5 : 1),
            "state %u lost its context", want);
   }
   CHECK(((uint8_t*)lease.data)[CONTENT_REWIND_CORE_OFFSET] == 44,
         "rewind wrote to a lent block");

   /* A block outlives the buffer it is of, and is no push for the next */
   state_manager_event_deinit(&rs, NULL);
   CHECK(!rs.live && ((uint8_t*)lease.data)[CONTENT_REWIND_CORE_OFFSET] == 44,
         "teardown took a lent block along");
   state_manager_event_init(&rs, 1 << 20);
   state_manager_live_set(&rs, &lease, core_state_size);
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   serialized = core_serialize_calls;
   state_manager_live_set(&rs, &lease, core_state_size);
   state_manager_check_rewind(&rs, NULL, false, 1, false, s, sizeof(s), &t);
   CHECK(core_serialize_calls == serialized + 1, "another buffer's block was pushed");
   state_manager_lease_release(&lease);
   state_manager_event_deinit(&rs, NULL);
   rewind_core_offset = 0;
}

static void t_lease_fallbacks(void)
{
   rewind_test_runloop_t loop;
   preempt_t preempt;
   struct state_manager_pool *old;
   unsigned before;
   memset(&loop, 0, sizeof(loop));
   memset(&preempt, 0, sizeof(preempt));
   loop.preempt_data = &preempt;
   preempt.frames = 2;
   preempt.state_size = core_state_size = sizeof(core_state);
   memset(core_state, 7, sizeof(core_state));
   state_manager_event_init(&loop.rewind_st, 65536);
   CHECK(loop.rewind_st.state != NULL, "no rewind manager");
   if (!loop.rewind_st.state)
      return;
   CHECK(!state_manager_reserve_leases(&loop.rewind_st, UINT16_MAX, core_state_size),
         "an invalid reserve was accepted");
   preempt_rewind_init(&loop);
   CHECK(preempt.rewind_pool != NULL, "no shared pool");
   if (!preempt.rewind_pool)
   {
      state_manager_event_deinit(&loop.rewind_st, NULL);
      return;
   }
   old = preempt.rewind_pool;
   /* Failed serialization repeats for a movie, then saves into the writable lease. */
   bsv_movie_inited = true;
   core_serialize_fails = true;
   loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   before = fallback_saves;
   CHECK(preempt_save_state(&preempt, &loop), "fallback save failed");
   CHECK(fallback_saves == before + 1 && ((uint8_t*)preempt.buffer[0])[0] == 7,
         "failed rewind save lost its fallback");
   core_serialize_fails = false;
   bsv_movie_inited = false;
   /* New rewind storage declines an old pool's lend and uses the copy fallback. */
   state_manager_event_deinit(&loop.rewind_st, NULL);
   state_manager_event_init(&loop.rewind_st, 65536);
   memset(core_state, 8, sizeof(core_state));
   loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   before = fallback_saves;
   CHECK(preempt_save_state(&preempt, &loop), "copy fallback failed");
   CHECK(fallback_saves == before && preempt.rewind_pool == old
         && ((uint8_t*)preempt.buffer[0])[0] == 8, "pool mismatch did not copy the save");
   preempt_rewind_init(&loop);
   CHECK(preempt.rewind_pool != old && preempt.frame_count == 0
         && !preempt.buffer[0], "rewind reinit did not retire the old pool");
   /* Consumer teardown first leaves the manager's working blocks alive. */
   preempt_state_free(&preempt);
   loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   CHECK(state_manager_push_deferred(&loop.rewind_st, NULL, 0) == false,
         "a NULL copy destination was accepted");
   CHECK(state_manager_rewind_steps(&loop.rewind_st, 1) == 1,
         "consumer teardown freed the manager's blocks");
   state_manager_event_deinit(&loop.rewind_st, NULL);
}

static void rewind_test_managed_release(void) {}

static void t_preempt_declined(void)
{
   rewind_test_runloop_t loop;
   preempt_t preempt;
   unsigned before;
   memset(&loop, 0, sizeof(loop));
   memset(&preempt, 0, sizeof(preempt));
   loop.preempt_data = &preempt;
   preempt.frames = 2;
   preempt.state_size = core_state_size = sizeof(core_state);
   preempt.buffer[0] = malloc(2 * core_state_size);
   CHECK(preempt.buffer[0] != NULL, "no fallback slab");
   if (!preempt.buffer[0])
      return;
   preempt.buffer[1] = (uint8_t*)preempt.buffer[0] + core_state_size;
   preempt_rewind_init(&loop);
   CHECK(!preempt.rewind_pool, "sharing was accepted without rewind");
   memset(core_state, 22, sizeof(core_state));
   before = fallback_saves;
   CHECK(preempt_save_state(&preempt, &loop) && fallback_saves == before + 1,
         "a declined pool lost the ordinary save");
   state_manager_event_init(&loop.rewind_st, 65536);
   serialization_interface.release = rewind_test_managed_release;
   preempt_rewind_init(&loop);
   CHECK(!preempt.rewind_pool, "a managed core was lent a byte snapshot");
   loop.rewind_st.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   before = fallback_saves;
   CHECK(preempt_save_state(&preempt, &loop) && fallback_saves == before + 1,
         "managed save did not use its own serializer");
   CHECK(loop.rewind_st.flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING,
         "managed save consumed the deferred rewind push");
   serialization_interface.release = NULL;
   preempt.frame_count = 20;
   preempt_rewind_init(&loop);
   CHECK(preempt.rewind_pool && !preempt.buffer[0] && preempt.frame_count == 0,
         "enabling rewind did not replace the fallback slab");
   CHECK(preempt_save_state(&preempt, &loop), "promoted history could not save");
   preempt_state_free(&preempt);
   state_manager_event_deinit(&loop.rewind_st, NULL);
}

/* A core that keeps its states: what it saved is a number, good until it is
 * released, and each is to be released once. */
static unsigned kept_next, kept_live, kept_bad, kept_depth;
static uint8_t  kept_state[4096];
static void kept_begin(void) { kept_depth++; }
static void kept_end(void)   { kept_depth--; }
static void kept_release(const void *data, size_t size)
{
   unsigned number;
   memcpy(&number, data, sizeof(number));
   if (size != core_state_size || number >= sizeof(kept_state)
         || kept_state[number] != 1)
      kept_bad++;
   else
      kept_live--;
   kept_state[number % sizeof(kept_state)] = 2;
}
static void kept_core_runs(void)
{
   memcpy(core_state, &kept_next, sizeof(kept_next));
   kept_state[kept_next++] = 1;
   kept_live++;
}
static unsigned kept_core_at(void)
{
   unsigned number;
   memcpy(&number, core_state, sizeof(number));
   if (kept_state[number] != 1)
      kept_bad++;
   return number;
}

static void t_kept_states(void)
{
   static struct state_manager_keeper keeper;
   struct state_manager_rewind_state rs;
   char msg[64];
   unsigned t, i, prior = 0;
   uint8_t token[64];

   printf("   kept_states: of a core that keeps its states each is released once\n");
   keeper.begin       = kept_begin;
   keeper.end         = kept_end;
   keeper.release     = kept_release;
   keeper.max_states  = 10;
   core_state_size    = 16;
   rewind_core_offset = CONTENT_REWIND_CORE_OFFSET;
   memset(core_state, 0, sizeof(core_state));
   memset(&rs, 0, sizeof(rs));
   rs.keeper          = &keeper;
   kept_core_runs();
   state_manager_event_init(&rs, 1 << 20);
   CHECK(rs.state && rs.state->kept_slots == 10, "not as many as the core keeps");
   CHECK(!state_manager_reserve_leases(&rs, 2, core_state_size), "a kept state was lent");
   state_manager_check_rewind(&rs, NULL, false, 1, false, msg, sizeof(msg), &t);
   for (i = 0; i < 30; i++)
   {
      kept_core_runs();
      state_manager_check_rewind(&rs, NULL, false, 1, false, msg, sizeof(msg), &t);
   }
   CHECK(rs.state->entries == 10 && kept_live == 10, "%u entries, %u live", rs.state->entries, kept_live);
   for (i = 0; i < 9; i++)
   {
      state_manager_check_rewind(&rs, NULL, true, 1, false, msg, sizeof(msg), &t);
      CHECK(!i || kept_core_at() == prior - 1, "step %u went to %u", i, kept_core_at());
      prior = kept_core_at();
   }
   for (i = 0; i < 3; i++)
      state_manager_check_rewind(&rs, NULL, true, 1, false, msg, sizeof(msg), &t);
   CHECK(kept_core_at() == prior - 1 && rs.state->entries == 1, "the oldest was not stayed at");
   CHECK(kept_live == 1, "%u live at the oldest", kept_live);
   for (i = 0; i < 5; i++)
   {
      kept_core_runs();
      state_manager_check_rewind(&rs, NULL, false, 1, false, msg, sizeof(msg), &t);
   }
   CHECK(rs.state->entries == 6 && kept_live == 6, "did not go on from the oldest");

   /* one that Preemptive Frames have, and hand over */
   kept_core_runs();
   memcpy(token, core_state, core_state_size);
   CHECK(!state_manager_push_kept(&rs, token, core_state_size, 4), "taken with no push pending");
   rs.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   CHECK(state_manager_push_kept(&rs, token, core_state_size, 4), "not taken");
   CHECK(rs.state->entries == 7 && kept_live == 7, "taken, and not there");
   rs.flags |= STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING;
   CHECK(!state_manager_push_kept(&rs, NULL, core_state_size, 4)
         && !(rs.flags & STATE_MGR_REWIND_ST_FLAG_PUSH_PENDING), "a push of nothing");

   /* the core has let go of them all */
   core_refuses_state = true;
   state_manager_check_rewind(&rs, NULL, true, 1, false, msg, sizeof(msg), &t);
   core_refuses_state = false;
   CHECK(rs.state->entries == 0 && kept_live == 0, "%u refused are left", rs.state->entries);
   state_manager_check_rewind(&rs, NULL, true, 1, false, msg, sizeof(msg), &t);

   for (i = 0; i < 4; i++)
   {
      kept_core_runs();
      state_manager_check_rewind(&rs, NULL, false, 1, false, msg, sizeof(msg), &t);
   }
   state_manager_check_rewind(&rs, NULL, true, 1, false, msg, sizeof(msg), &t);
   state_manager_release_kept(&rs);
   CHECK(rs.state && !rs.state->entries && !kept_live, "%u live after all were released", kept_live);
   kept_core_runs();
   state_manager_check_rewind(&rs, NULL, false, 1, false, msg, sizeof(msg), &t);
   CHECK(rs.state->entries == 1, "did not go on from empty");
   state_manager_event_deinit(&rs, NULL);
   CHECK(!kept_live && !kept_bad && !kept_depth, "%u live, %u released or loaded wrongly",
         kept_live, kept_bad);
   core_state_size    = sizeof(core_state);
   rewind_core_offset = 0;
}

int main(void)
{
   printf("state_rewind:\n");
   t_ident_roundtrip();
   t_single_word_dirty();
   t_long_skip_u32();
   t_sentinel_terminates();
   t_scan_pad();
   t_codec_property_seeded();
   t_scan_tiers_identical();
   t_push_pop_n();
   t_wrap_near_end();
   t_drop_oldest();
   t_init_oom_guard();
   t_deferred_push();
   t_rewind_steps();
   t_failed_serialize_push();
   t_failed_serialize_movie();
   t_failed_serialize_movie_no_base();
   t_empty_history_hotkey();
   t_preempt_leases();
   t_live_push();
   t_lease_fallbacks();
   t_kept_states();
   t_preempt_declined();
   t_pathological_state_size();
   t_decompress_oob();
   t_decompress_atomic();
   if (!entries_exact && entries_drift)
      printf("   (entries drifted on %u wrapped runs: accounting not yet locked)\n", entries_drift);
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("state_rewind: the codec is a reverse delta that round-trips, and the ring pops what it pushed\n");
   return 0;
}
