/* The SDL3 audio driver's write_begin/write_end lend.
 *
 * With SDL 3.4 the driver lends the frontend a span of a ring of its
 * own and hands the span to the stream by reference, through
 * SDL_PutAudioStreamDataNoCopy(), where write() copies it into a chunk
 * of SDL's. What has to hold for that to be safe and exact:
 *
 * - what is published reaches the device as it was written, in order,
 *   lent and copied writes interleaved as they were made;
 * - a span is never lent over bytes SDL may still read: the ring's
 *   room comes back only through SDL's release callback - which comes
 *   when SDL's reading moves on into the next span, not when a span
 *   is read through - and spans stop at the ring's wrap;
 * - the stream's queue cap bounds a lend as it bounds a write;
 * - only spans past SDL3_AUDIO_LEND_MIN_BYTES are lent, below which
 *   SDL's own chunked copy measured cheaper; the unbound checks open
 *   with the floor at 0 to look at the ring itself, and one sets it
 *   back;
 * - an abandoned lend, a failed put, the write_raw path and a lost
 *   device leave the ring and the queue as they were;
 * - a clear, as the reopen does, releases everything lent.
 *
 * The first part runs on unbound streams, read back by hand. The
 * second opens the real driver on SDL's disk device, which writes
 * what it plays to a file, and compares that file with what was lent.
 *
 * Builds audio/drivers/sdl3_audio.c itself: the lend pair and its
 * ring are static. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <boolean.h>
#include <SDL3/SDL.h>

#if SDL_VERSION_ATLEAST(3, 4, 0)
/* Fails the put on demand, as SDL does when it cannot get a track */
static bool lend_fail_put;
static bool test_put_nocopy(SDL_AudioStream *s, const void *buf, int len,
      SDL_AudioStreamDataCompleteCallback cb, void *ud)
{
   if (lend_fail_put)
      return SDL_SetError("test: put refused");
   return SDL_PutAudioStreamDataNoCopy(s, buf, len, cb, ud);
}
#define SDL_PutAudioStreamDataNoCopy test_put_nocopy
#endif

#include "../../../audio/drivers/sdl3_audio.c"

#undef SDL_PutAudioStreamDataNoCopy

bool verbosity_is_enabled(void) { return false; }

#ifdef SDL3_AUDIO_HAVE_LEND

static unsigned failures;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: ", __FILE__, __LINE__); \
         printf(__VA_ARGS__); \
         printf("\n"); \
         failures++; \
      } \
   } while (0)

#define FB 4 /* stereo s16 */

static void fill(int16_t *dst, size_t samples, unsigned *seq)
{
   size_t i;
   for (i = 0; i < samples; i++)
      dst[i] = (int16_t)((*seq)++ * 7 - 20000);
}

/* A context with the parts the lend touches, and no device. */
static bool ctx_open(sdl3_audio_t *ctx, size_t buffer_size, size_t ring)
{
   memset(ctx, 0, sizeof(*ctx));
   ctx->spec.format   = SDL_AUDIO_S16;
   ctx->spec.channels = 2;
   ctx->spec.freq     = 48000;
   ctx->stream        = SDL_CreateAudioStream(&ctx->spec, &ctx->spec);
   ctx->park_init     = retro_eventcount_init(&ctx->park);
   ctx->buffer_size   = buffer_size;
   ctx->in_cap        = buffer_size;
   ctx->ratio         = ctx->gain = 1.0f;
   ctx->nonblock      = true;
   ctx->lend_ring_cap = ring;
   ctx->lend_ring_buf = (uint8_t*)malloc(ring);
   ctx->lend_min_bytes = 0;
   retro_atomic_size_init(&ctx->lend_done, 0);
   return ctx->stream && ctx->park_init && ctx->lend_ring_buf;
}

static void ctx_close(sdl3_audio_t *ctx)
{
   sdl3_audio_destroy_context(ctx);
   free(ctx->lend_ring_buf);
}

static size_t done_of(sdl3_audio_t *ctx)
{
   return retro_atomic_load_acquire_size(&ctx->lend_done);
}

/* Lends up to want bytes, writes the next of the sequence into what
 * was lent and publishes it. Returns what was published. */
static size_t lend_once(sdl3_audio_t *ctx, size_t want, unsigned *seq)
{
   void  *region = NULL;
   size_t got    = sdl3_audio_write_begin(ctx, want, &region);
   if (!got || !region)
      return 0;
   fill((int16_t*)region, got / 2, seq);
   return (size_t)sdl3_audio_write_end(ctx, got);
}

static void run_unbound(void)
{
   static int16_t want[8192], got[8192];
   sdl3_audio_t ctx;
   void        *region = NULL;
   unsigned     seq = 0, chk = 0;
   size_t       n, pos, all = 0;
   int          r;

   printf("-- unbound stream --\n");
   if (!ctx_open(&ctx, 4096, 8192))
   {
      CHECK(0, "context: %s", SDL_GetError());
      return;
   }

   /* What is published is queued as it was written */
   n = lend_once(&ctx, 1000, &seq);
   CHECK(n == 1000, "a frame-aligned span of what was asked: %u", (unsigned)n);
   CHECK(SDL_GetAudioStreamQueued(ctx.stream) == 1000, "and queued");
   CHECK(ctx.lend_pos == 1000 && ctx.lend_put == 1000 && done_of(&ctx) == 0,
         "the ring holds it until SDL lets go");
   CHECK(retro_atomic_load_acquire_size(&ctx.consumed_frames) == 250,
         "the consumed count takes it in");
   fill(want, 500, &chk);
   r = SDL_GetAudioStreamData(ctx.stream, got, sizeof(got));
   CHECK(r == 1000 && !memcmp(got, want, 1000), "read back unchanged");
   CHECK(done_of(&ctx) == 0,
         "read through, the span is still held: SDL keeps the last one");
   n = lend_once(&ctx, 1000, &seq);
   r = SDL_GetAudioStreamData(ctx.stream, got, FB);
   CHECK(r == FB && done_of(&ctx) == 1000,
         "and lets it go as its reading moves into the next");
   SDL_GetAudioStreamData(ctx.stream, got, sizeof(got));

   /* Odd sizes are cut to whole frames */
   n = sdl3_audio_write_begin(&ctx, 1003, &region);
   CHECK(n == 1000, "a lend is whole frames");
   CHECK(sdl3_audio_write_end(&ctx, 1003) == 1000, "and so is a publish");
   SDL_GetAudioStreamData(ctx.stream, got, sizeof(got));

   /* Abandoned: nothing queued, the ring where it was */
   pos = ctx.lend_pos;
   n   = sdl3_audio_write_begin(&ctx, 64, &region);
   CHECK(n == 64 && region == (void*)(ctx.lend_ring_buf + pos), "a lend at the ring's head");
   CHECK(sdl3_audio_write_end(&ctx, 0) == 0
         && SDL_GetAudioStreamQueued(ctx.stream) == 0 && ctx.lend_pos == pos,
         "abandoned, it publishes nothing");

   /* The queue cap bounds a lend as it bounds a write */
   SDL_ClearAudioStream(ctx.stream);
   n = lend_once(&ctx, 8192, &seq);
   CHECK(n == 4096, "exactly the queue cap: %u", (unsigned)n);
   CHECK(!sdl3_audio_write_begin(&ctx, 64, &region) && !region,
         "a full queue lends nothing");
   SDL_ClearAudioStream(ctx.stream);
   CHECK(done_of(&ctx) == ctx.lend_put, "a clear releases everything lent");

   /* The wrap: the span stops there, and the top is lent next */
   ctx.lend_pos = ctx.lend_ring_cap - 2 * FB;
   n = sdl3_audio_write_begin(&ctx, 1024, &region);
   CHECK(n == 2 * FB && region == (void*)(ctx.lend_ring_buf + ctx.lend_ring_cap - 2 * FB),
         "a span stops at the wrap");
   sdl3_audio_write_end(&ctx, n);
   CHECK(ctx.lend_pos == 0, "and the ring wraps with it");
   n = sdl3_audio_write_begin(&ctx, 64, &region);
   CHECK(region == (void*)ctx.lend_ring_buf, "the next lend is the ring's top");
   sdl3_audio_write_end(&ctx, 0);
   SDL_ClearAudioStream(ctx.stream);

   /* Bytes SDL still holds are never lent again: a ring smaller than
    * the queue cap fills, and comes back only as SDL reads */
   ctx_close(&ctx);
   if (!ctx_open(&ctx, 1u << 16, 4096))
      return;
   all = 0;
   while ((n = lend_once(&ctx, 1024, &seq)))
      all += n;
   CHECK(all == 4096, "a ring the queue has not read fills: %u", (unsigned)all);
   CHECK(!sdl3_audio_write_begin(&ctx, 64, &region) && !region,
         "and lends nothing more");
   r = SDL_GetAudioStreamData(ctx.stream, got, 1024 + FB);
   CHECK(r == 1024 + FB && done_of(&ctx) == 1024,
         "SDL reads past a span and lets it go");
   n = sdl3_audio_write_begin(&ctx, 4096, &region);
   CHECK(n == 1024 && region == (void*)ctx.lend_ring_buf,
         "and exactly that comes back, at the top: %u", (unsigned)n);
   sdl3_audio_write_end(&ctx, 0);
   SDL_ClearAudioStream(ctx.stream);

   /* Lent and copied writes keep their order */
   chk = seq;
   all = lend_once(&ctx, 400, &seq);
   fill(want, 100, &seq);
   CHECK(sdl3_audio_write(&ctx, want, 200) == 200, "a copy between lends");
   all += 200 + lend_once(&ctx, 400, &seq);
   fill(want, all / 2, &chk);
   r = SDL_GetAudioStreamData(ctx.stream, got, sizeof(got));
   CHECK(r == (int)all && !memcmp(got, want, all),
         "lent, copied, lent: read back in order");

   /* A failed put: -1, and nothing moves */
   pos = ctx.lend_pos;
   n   = ctx.lend_put;
   lend_fail_put = true;
   sdl3_audio_write_begin(&ctx, 64, &region);
   CHECK(sdl3_audio_write_end(&ctx, 64) == -1, "a refused put reports it");
   lend_fail_put = false;
   CHECK(ctx.lend_pos == pos && ctx.lend_put == n
         && SDL_GetAudioStreamQueued(ctx.stream) == 0,
         "and the ring and the queue stay as they were");

   /* Paths the lend stays out of */
   ctx.raw_rate = 32000;
   CHECK(!sdl3_audio_write_begin(&ctx, 64, &region) && !region,
         "the write_raw path refuses");
   ctx.raw_rate = 0;
   SDL_SetAtomicInt(&ctx.device_removed, 1);
   CHECK(!sdl3_audio_write_begin(&ctx, 64, &region) && !region,
         "a lost device refuses: the reopen is write()'s");
   SDL_SetAtomicInt(&ctx.device_removed, 0);
   {
      uint8_t *keep     = ctx.lend_ring_buf;
      ctx.lend_ring_buf = NULL;
      CHECK(!sdl3_audio_write_begin(&ctx, 64, &region) && !region,
            "no ring, no lend: write() copies");
      ctx.lend_ring_buf = keep;
   }

   /* The floor: a span no larger is copied, not lent; past it, lent */
   ctx_close(&ctx);
   if (!ctx_open(&ctx, 1u << 16, 1u << 16))
      return;
   ctx.lend_min_bytes = SDL3_AUDIO_LEND_MIN_BYTES;
   CHECK(!sdl3_audio_write_begin(&ctx, SDL3_AUDIO_LEND_MIN_BYTES, &region) && !region,
         "a span of the floor is not lent");
   n = sdl3_audio_write_begin(&ctx, SDL3_AUDIO_LEND_MIN_BYTES + FB, &region);
   CHECK(n == SDL3_AUDIO_LEND_MIN_BYTES + FB && region,
         "a frame past it is: %u", (unsigned)n);
   sdl3_audio_write_end(&ctx, 0);
   ctx.lend_pos = ctx.lend_ring_cap - SDL3_AUDIO_LEND_MIN_BYTES;
   CHECK(!sdl3_audio_write_begin(&ctx, 1u << 15, &region) && !region,
         "nor a span the wrap cuts to the floor, asked for more");
   ctx.lend_pos       = 0;
   ctx.lend_min_bytes = 0;

   /* Destroying the stream releases what it held, before the ring goes */
   lend_once(&ctx, 256, &seq);
   SDL_DestroyAudioStream(ctx.stream);
   ctx.stream = NULL;
   CHECK(done_of(&ctx) == ctx.lend_put, "a destroy releases everything lent");
   ctx_close(&ctx);
}

/* The real driver on SDL's disk device: what it plays, written to a
 * file, is what was lent. */
static void run_disk(void)
{
   static const char *path = "sdl3_lend_out.raw";
   sdl3_audio_t *sdl;
   unsigned      rate = 0, seq = 1, chk = 1;
   size_t        lent = 0, copied = 0, target = 4 * 16384;
   size_t        n, fsize, last = 0;
   void         *raw;
   SDL_AudioSpec dev = {0};
   int           dev_frames = 0;
   bool          match = false;

   printf("-- disk device --\n");
   config_get_ptr()->uints.audio_format_negotiation =
         AUDIO_FORMAT_NEGOTIATION_INT16;
   SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "disk");
   SDL_SetHint(SDL_HINT_AUDIO_DISK_OUTPUT_FILE, path);
   SDL_SetHint(SDL_HINT_AUDIO_DISK_TIMESCALE, "0.25");
   remove(path);

   /* A queue cap with room for spans past the floor */
   if (!(sdl = (sdl3_audio_t*)sdl3_audio_init(NULL, 48000, 250, &rate)))
   {
      CHECK(0, "init on the disk device: %s", SDL_GetError());
      return;
   }
   CHECK(sdl->lend_ring_buf && sdl->lend_ring_cap == sdl->buffer_size * 2,
         "init allocates the ring, twice the queue cap");
   CHECK(sdl->lend_min_bytes == SDL3_AUDIO_LEND_MIN_BYTES,
         "and sets the floor");
   CHECK(sdl->spec.format == SDL_AUDIO_S16 && sdl->spec.channels == 2,
         "the stream takes stereo s16");
   SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(sdl->stream), &dev, &dev_frames);

   /* The sequence in 16 KiB writes, lent where the floor and the
    * ring's wrap allow and copied where they do not */
   while (lent < target)
   {
      void  *region = NULL;
      size_t want   = target - lent < 16384 ? target - lent : 16384;
      size_t room   = sdl3_audio_wait_writable(sdl, want);
      if (!room)
         break;
      n = sdl3_audio_write_begin(sdl, want, &region);
      if (!n)
      {
         static int16_t tmp[16384 / 2];
         size_t  m = want;
         fill(tmp, m / 2, &seq);
         CHECK(sdl3_audio_write(sdl, tmp, m) == (ssize_t)m, "copy fallback");
         copied += m;
         lent   += m;
         continue;
      }
      fill((int16_t*)region, n / 2, &seq);
      CHECK(sdl3_audio_write_end(sdl, n) == (ssize_t)n, "published");
      lent += n;
      last  = n;
   }
   CHECK(lent == target, "all of it went in: %u of %u",
         (unsigned)lent, (unsigned)target);
   CHECK(copied * 4 <= target, "most of it through the lend: %u copied",
         (unsigned)copied);

   /* Drain, then the device has let go of every span but the last
    * it read, which SDL holds until it reads on */
   {
      int laps = 400;
      while (SDL_GetAudioStreamQueued(sdl->stream) > 0 && laps--)
         SDL_Delay(5);
      SDL_Delay(50);
   }
   CHECK(sdl->lend_put - retro_atomic_load_acquire_size(&sdl->lend_done)
         <= last,
         "played out, every span released but the last: %u of %u",
         (unsigned)retro_atomic_load_acquire_size(&sdl->lend_done),
         (unsigned)sdl->lend_put);
   sdl3_audio_free(sdl);

   /* The file, in the device's format: the sequence, unbroken, after
    * the priming silence */
   raw = SDL_LoadFile(path, &fsize);
   CHECK(raw != NULL, "the disk device wrote its file");
   if (raw)
   {
      SDL_AudioSpec s16 = { SDL_AUDIO_S16, 2, 0 };
      Uint8  *conv = NULL;
      int     clen = 0;
      if (!dev.freq)
         dev = s16, dev.freq = 48000;
      s16.freq = dev.freq;
      if (SDL_ConvertAudioSamples(&dev, (const Uint8*)raw, (int)fsize,
               &s16, &conv, &clen))
      {
         const int16_t *pcm = (const int16_t*)conv;
         size_t samples = (size_t)clen / 2, i, at = samples, total = target / 2;
         int16_t first;
         fill(&first, 1, &chk);
         for (i = 0; i < samples; i++)
            if (pcm[i] == first)
            {
               at = i;
               break;
            }
         if (at + total <= samples)
         {
            static int16_t want[48000];
            chk = 1;
            fill(want, total, &chk);
            match = !memcmp(pcm + at, want, total * 2);
         }
         CHECK(at + total <= samples, "the sequence is all there: %u samples from %u of %u",
               (unsigned)total, (unsigned)at, (unsigned)samples);
         CHECK(match, "and played exactly as lent, in order");
         SDL_free(conv);
      }
      else
         CHECK(0, "convert: %s", SDL_GetError());
      SDL_free(raw);
   }
   remove(path);
}
#endif

int main(void)
{
#ifdef SDL3_AUDIO_HAVE_LEND
   if (!SDL_Init(0))
   {
      printf("SDL_Init: %s\n", SDL_GetError());
      return 1;
   }
   run_unbound();
   run_disk();
   SDL_Quit();
   printf("SDL3 lend: %u failures\n", failures);
   return failures ? 1 : 0;
#else
   printf("SDL3 lend: SDL %d.%d.%d has no SDL_PutAudioStreamDataNoCopy, "
         "the driver copies; nothing to test\n",
         SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_MICRO_VERSION);
   return 0;
#endif
}
