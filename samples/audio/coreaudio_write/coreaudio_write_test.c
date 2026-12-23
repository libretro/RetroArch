/* Deterministic CoreAudio writer tests. run.py inserts the source functions.
 * Apple calls and the clock are stubbed; this does not test Apple hardware. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <boolean.h>
#include <retro_atomic.h>

typedef unsigned UInt32;
typedef int OSStatus;
typedef unsigned AudioUnitRenderActionFlags;

#define kAudioTimeStampSampleTimeValid 1u
#define kAudioTimeStampHostTimeValid   2u
#define kAudioTimeStampRateScalarValid 4u

typedef struct
{
   double   mSampleTime;
   unsigned long long mHostTime;
   double   mRateScalar;
   UInt32   mFlags;
} AudioTimeStamp;
typedef long long retro_time_t;
typedef struct { unsigned tv_sec, tv_nsec; } mach_timespec_t;
typedef struct { void *mData; size_t mDataByteSize; } AudioBuffer;
typedef struct { unsigned mNumberBuffers; AudioBuffer mBuffers[2]; } AudioBufferList;
typedef struct coreaudio
{
   float *buffer;
   size_t usable, read_ptr, write_ptr, period_pull, max_pull_frames;
   unsigned channels, output_rate, start_failures, unit_revivals;
   retro_atomic_size_t filled, consumed, underruns, max_pull_observed;
   retro_atomic_size_t oversized_pulls, format_errors;
   retro_atomic_int_t worst_short;
   retro_atomic_int_t waiters;
   double   ct_ns_per_tick;
   double   ct_anchor_sample;
   unsigned long long ct_anchor_host;
   int      ct_have_anchor;
   double   ct_sx, ct_sy, ct_sxx, ct_sxy, ct_n;
   retro_atomic_int_t ct_ppm, ct_scalar_ppm;
   bool want_running, unit_running, is_paused, nonblock;
   struct coreaudio *dev, *sema;
} coreaudio_t;

#define noErr 0
#define kAudioUnitScope_Global 0
#define kAudioOutputUnitProperty_IsRunning 0
#define kAudioUnitRenderAction_OutputIsSilence 1

static retro_time_t simulated_usec;
static unsigned waits, signals, starts, running_queries, failures, cases;
static bool stopped, frozen, start_fails, pause_on_wait;
static size_t played;
static unsigned stop_on_wait;
static float input[48000 * 6];
static float output[48000 * 6];
static int semaphore_signal(coreaudio_t *dev) { (void)dev; signals++; return 0; }
static int semaphore_timedwait(coreaudio_t *dev, mach_timespec_t ts);
static OSStatus AudioOutputUnitStart(coreaudio_t *dev)
{
   (void)dev; starts++;
   if (start_fails)
      return -1;
   stopped = false;
   return noErr;
}
static OSStatus AudioUnitGetProperty(coreaudio_t *dev, unsigned prop,
      unsigned scope, unsigned bus, UInt32 *running, UInt32 *size)
{
   (void)dev; (void)prop; (void)scope; (void)bus; (void)size;
   running_queries++;
   *running = !stopped;
   return noErr;
}

/* DRIVER_FUNCTIONS */

static void render(coreaudio_t *dev)
{
   float data[3072 * 6];
   AudioBufferList list;
   AudioUnitRenderActionFlags flags = 0;
   size_t n = dev->period_pull * dev->channels;
   list.mNumberBuffers = 1;
   list.mBuffers[0].mData = data;
   list.mBuffers[0].mDataByteSize = n * sizeof(float);
   coreaudio_audio_write_cb(dev, &flags, NULL, 0,
         (UInt32)dev->period_pull, &list);
   if (played + n <= sizeof(output) / sizeof(output[0]))
      memcpy(output + played, data, n * sizeof(float));
   played += n;
}

static int semaphore_timedwait(coreaudio_t *dev, mach_timespec_t ts)
{
   waits++;
   if (waits > 10000)
   {
      puts("FAIL: unbounded wait");
      exit(1);
   }
   if (pause_on_wait)
      dev->is_paused = true;
   if (stop_on_wait && waits == stop_on_wait)
      stopped = true;
   if (stopped || frozen || !dev->unit_running)
      simulated_usec += (retro_time_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
   else
   {
      simulated_usec += dev->period_pull * 1000000 / 48000;
      render(dev);
   }
   return 0;
}

static void init(coreaudio_t *dev, unsigned ms, unsigned channels)
{
   memset(dev, 0, sizeof(*dev));
   stop_on_wait = 0;
   simulated_usec = 0; waits = 0; starts = 0; running_queries = 0; played = 0;
   stopped = frozen = start_fails = pause_on_wait = false;
   dev->usable = (size_t)coreaudio_latency_frames(ms, 48000) * channels;
   dev->buffer = (float*)malloc(dev->usable * sizeof(float));
   if (!dev->buffer) exit(2);
   memset(dev->buffer, 0x5a, dev->usable * sizeof(float));
   dev->channels = channels;
   dev->period_pull = dev->usable / channels / 4;
   dev->max_pull_frames = dev->period_pull;
   dev->want_running = true;
   dev->dev = dev->sema = dev;
   retro_atomic_size_init(&dev->filled, 0);
   retro_atomic_size_init(&dev->consumed, 0);
   retro_atomic_size_init(&dev->underruns, 0);
   retro_atomic_size_init(&dev->max_pull_observed, 0);
   retro_atomic_size_init(&dev->oversized_pulls, 0);
   retro_atomic_size_init(&dev->format_errors, 0);
   retro_atomic_int_init(&dev->worst_short, 0);
   retro_atomic_int_init(&dev->waiters, 0);
}

#define CHECK(test, label) do { cases++; if (!(test)) { \
   printf("FAIL: %s (waits=%u, elapsed=%lld us)\n", label, waits, simulated_usec); \
   failures++; } } while (0)

static void batch(unsigned ms, unsigned channels, unsigned frames)
{
   coreaudio_t dev;
   size_t bytes = frames * channels * sizeof(float);
   size_t result;
   char label[100];
   init(&dev, ms, channels);
   result = (size_t)coreaudio_write(&dev, input, bytes);
   sprintf(label, "%u ms / %u channels / %u frames: full write", ms, channels, frames);
   CHECK(result == bytes, label);
   while (retro_atomic_load_acquire_size(&dev.filled))
      render(&dev);
   CHECK(played >= frames * channels && !memcmp(input, output, bytes),
         "all input samples played in order across wraparound");
   free(dev.buffer);
}

static void short_buffer(unsigned channels, bool underrun)
{
   coreaudio_t dev;
   float data[32], next[32];
   AudioBufferList list;
   AudioUnitRenderActionFlags flags = 0;
   size_t bytes = (2 * channels - 1) * sizeof(float) + 1;
   size_t queued = (underrun ? 0 : 4) * channels;
   size_t i;

   init(&dev, 8, channels);
   if (queued)
      rb_write(&dev, input, queued);
   memset(data, 0x5a, sizeof(data));
   list.mNumberBuffers = 1;
   list.mBuffers[0].mData = data;
   list.mBuffers[0].mDataByteSize = bytes;
   coreaudio_audio_write_cb(&dev, &flags, NULL, 0, 2, &list);
   CHECK(coreaudio_frames_consumed_fallback(&dev) == 2,
         "device time advances by the requested period even with short output");
   CHECK((unsigned)retro_atomic_load_acquire_int(&dev.worst_short) ==
         (underrun ? 1u << 16 : 0u),
         "underrun shortfall counts only frames that fit the output buffer");
   CHECK(dev.read_ptr == (underrun ? 0 : channels),
         "undersized output consumes whole frames only");
   CHECK(underrun || !memcmp(data, input, channels * sizeof(float)),
         "undersized output preserves complete frame");
   for (i = channels * sizeof(float); i < bytes; i++)
      if (((unsigned char*)data)[i])
         break;
   CHECK(i == bytes, "incomplete output frame and trailing byte are silent");
   CHECK(((unsigned char*)data)[bytes] == 0x5a, "output respects byte capacity");
   list.mBuffers[0].mData = next;
   list.mBuffers[0].mDataByteSize = channels * sizeof(float);
   coreaudio_audio_write_cb(&dev, &flags, NULL, 0, 1, &list);
   CHECK(underrun || !memcmp(next, input + channels, channels * sizeof(float)),
         "next callback retains channel alignment");
   free(dev.buffer);
}

/* Underruns of different depths: the recorded worst is the deepest
 * shortfall, in frames, with the ring's fill from that same callback -
 * not a later, shallower one's. */
static void worst_short(unsigned channels)
{
   static const unsigned queue[] = { 6, 1, 4, 0, 5 };  /* frames queued */
   coreaudio_t dev;
   float data[8 * 8];
   AudioBufferList list;
   AudioUnitRenderActionFlags flags;
   unsigned i, w;
   init(&dev, 8, channels);
   retro_atomic_store_release_int(&dev.waiters, 1);
   list.mNumberBuffers = 1;
   list.mBuffers[0].mData = data;
   for (i = 0; i < sizeof(queue) / sizeof(queue[0]); i++)
   {
      if (queue[i])
         rb_write(&dev, input, queue[i] * channels);
      flags = 0;
      list.mBuffers[0].mDataByteSize = 8 * channels * sizeof(float);
      signals = 0;
      coreaudio_audio_write_cb(&dev, &flags, NULL, 0, 8, &list);
      CHECK(signals == (queue[i] != 0), "wake the writer when the pull frees space");
   }
   w = (unsigned)retro_atomic_load_acquire_int(&dev.worst_short);
   /* The fourth callback found nothing: eight frames short, none there. */
   CHECK((w >> 16) == 8 && (w & 0xFFFF) == 0,
         "the worst shortfall is kept with its own ring fill");
   CHECK(retro_atomic_load_acquire_size(&dev.underruns) == 5,
         "every short callback counts as an underrun");
   free(dev.buffer);
}

static void partial_byte_request(unsigned channels)
{
   coreaudio_t dev;
   init(&dev, 8, channels);
   rb_write(&dev, input, dev.usable - channels);
   frozen = true;
   CHECK(coreaudio_wait_writable(&dev, channels * sizeof(float) + 1) == 0,
         "one byte beyond a free frame needs another complete frame");
   CHECK(waits == 8, "unaligned byte request obeys the existing bounded wait");
   free(dev.buffer);
}

static void startup_with_short_ring(unsigned channels)
{
   coreaudio_t dev;
   init(&dev, 8, channels);
   dev.period_pull = dev.usable / channels + 1;
   rb_write(&dev, input, dev.usable - channels);
   coreaudio_run(&dev, false);
   CHECK(!dev.unit_running, "a short ring still primes until full");
   rb_write(&dev, input, channels);
   coreaudio_run(&dev, false);
   CHECK(dev.unit_running, "a full ring starts even below one period");
   free(dev.buffer);
}

static void unpublished_lend(unsigned channels)
{
   coreaudio_t dev;
   void *span = NULL;
   size_t i;
   size_t bytes = channels * sizeof(float);
   init(&dev, 8, channels);
   CHECK(coreaudio_write_begin(&dev, bytes, &span) == bytes && span,
         "an empty playback ring lends the first frame");
   if (span)
   {
      memcpy(span, input, bytes);
      render(&dev);
      for (i = 0; i < played; i++)
         if (output[i] != 0.0f)
            break;
      CHECK(i == played && !dev.read_ptr, "an unpublished frame renders as silence");
      coreaudio_write_end(&dev, bytes);
      render(&dev);
      CHECK(!memcmp(output + dev.period_pull * channels, input, bytes),
            "the first frame becomes audible after publication");
   }
   free(dev.buffer);
}

/* A lend may end at the physical boundary even when the FIFO has room
 * beyond it. Abandon or partially commit it before taking the next span. */
static void lend_at_wrap(unsigned channels)
{
   coreaudio_t dev;
   void *span = NULL;
   size_t frame_bytes = channels * sizeof(float);
   size_t start;
   size_t bytes;
   init(&dev, 8, channels);
   bytes = coreaudio_write_begin(&dev, frame_bytes - 1, &span);
   CHECK(!bytes && !span, "a subframe lend returns no span");
   bytes = coreaudio_write_begin(&dev, 2 * frame_bytes - 1, &span);
   CHECK(bytes == frame_bytes && span == dev.buffer,
         "a request-limited lend rounds down to a whole frame");
   CHECK(coreaudio_write_end(&dev, frame_bytes - 1) == 0 &&
         !dev.write_ptr && !retro_atomic_load_acquire_size(&dev.filled) &&
         !dev.unit_running, "a subframe commit releases the lend without publishing");
   start = dev.usable - 2 * channels;
   dev.read_ptr = dev.write_ptr = start;
   bytes = coreaudio_write_begin(&dev, 4 * frame_bytes, &span);
   CHECK(bytes == 2 * frame_bytes && span == dev.buffer + start,
         "lend stops at the last two frames");
   if (bytes != 2 * frame_bytes || !span)
      goto done;
   memcpy(span, input, bytes);
   coreaudio_write_end(&dev, 0);
   CHECK(dev.write_ptr == start && !retro_atomic_load_acquire_size(&dev.filled),
         "abandoning a wrap-boundary lend leaves both frames free");

   bytes = coreaudio_write_begin(&dev, 4 * frame_bytes, &span);
   if (bytes != 2 * frame_bytes || !span)
   {
      CHECK(false, "abandoned span can be borrowed again");
      goto done;
   }
   memcpy(span, input, bytes);
   coreaudio_write_end(&dev, frame_bytes);
   bytes = coreaudio_write_begin(&dev, 3 * frame_bytes, &span);
   CHECK(bytes == frame_bytes && span == dev.buffer + start + channels,
         "partial commit leaves the final frame available to lend");
   if (bytes != frame_bytes || !span)
      goto done;
   memcpy(span, input + channels, bytes);
   coreaudio_write_end(&dev, bytes);

   bytes = coreaudio_write_begin(&dev, 2 * frame_bytes, &span);
   CHECK(bytes == 2 * frame_bytes && span == dev.buffer,
         "next lend starts at the beginning of the ring");
   if (bytes != 2 * frame_bytes || !span)
      goto done;
   memcpy(span, input + 2 * channels, bytes);
   coreaudio_write_end(&dev, bytes);
   dev.period_pull = 4;
   render(&dev);
   CHECK(!memcmp(output, input, 4 * frame_bytes) &&
         !retro_atomic_load_acquire_size(&dev.filled),
         "one pull drains the four committed frames in order");
done:
   free(dev.buffer);
}

static void partial_write(unsigned channels)
{
   coreaudio_t dev;
   size_t frame_bytes = channels * sizeof(float);
   init(&dev, 8, channels);
   CHECK(coreaudio_write(&dev, input, frame_bytes - 1) == 0,
         "a fragment alone queues nothing");
   CHECK(!dev.unit_running && !waits, "a fragment cannot force startup or a wait");
   CHECK(coreaudio_write(&dev, input, frame_bytes + sizeof(float)) == (ssize_t)frame_bytes,
         "write reports only its complete frame");
   CHECK(!dev.unit_running && !waits && dev.write_ptr == channels,
         "a trailing fragment preserves the normal startup threshold");
   free(dev.buffer);
}

static void fragment_buffer(unsigned channels)
{
   coreaudio_t dev;
   float data[8];
   AudioBufferList list;
   AudioUnitRenderActionFlags flags = 0x100;
   size_t bytes = channels * sizeof(float) - 1;
   size_t i;
   init(&dev, 8, channels);
   rb_write(&dev, input, channels);
   memset(data, 0x5a, sizeof(data));
   list.mNumberBuffers = 1;
   list.mBuffers[0].mData = data;
   list.mBuffers[0].mDataByteSize = bytes;
   signals = 0;
   retro_atomic_store_release_int(&dev.waiters, 1);
   coreaudio_audio_write_cb(&dev, &flags, NULL, 0, 1, &list);
   CHECK(!signals, "fragment-only output cannot wake a writer for space");
   CHECK(dev.read_ptr == 0, "fragment-only output preserves the complete frame");
   for (i = 0; i < bytes; i++)
      if (((unsigned char*)data)[i])
         break;
   CHECK(i == bytes, "fragment-only output is fully silenced");
   CHECK(((unsigned char*)data)[bytes] == 0x5a, "fragment output respects capacity");
   CHECK(flags == (0x100 | kAudioUnitRenderAction_OutputIsSilence),
         "fragment output preserves flags and marks silence");
   CHECK(retro_atomic_load_acquire_size(&dev.format_errors) == 1,
         "short output storage records a format error");
   free(dev.buffer);
}

/* The lend pair, as the threaded pipeline takes it: wait for room, lend,
 * fill, publish. Every sample plays in order across the ring's wrap, the
 * spans stop at the wrap in whole frames, the first publish starts the
 * unit, and a paused unit lends nothing. */
static void lend(unsigned ms, unsigned channels, unsigned frames)
{
   coreaudio_t dev;
   size_t total = frames * channels * sizeof(float), done = 0;
   unsigned laps = 0, fallbacks = 0, lent = 0;
   bool aligned = true;
   char label[100];
   void *region;
   init(&dev, ms, channels);
   while (done < total && laps++ < 100000)
   {
      size_t want = total - done, got;
      if (want > dev.period_pull * channels * sizeof(float))
         want = dev.period_pull * channels * sizeof(float);
      coreaudio_wait_writable(&dev, want);
      got = coreaudio_write_begin(&dev, want, &region);
      if (!got)
      {
         /* A frame straddles the wrap: the frontend's fallback. */
         done += (size_t)coreaudio_write(&dev, (const char*)input + done,
               channels * sizeof(float));
         fallbacks++;
         continue;
      }
      if (got % (channels * sizeof(float)) || got > want)
         aligned = false;
      memcpy(region, (const char*)input + done, got);
      done += (size_t)coreaudio_write_end(&dev, got);
      lent++;
   }
   CHECK(lent && !fallbacks, "every writable frame can be lent across repeated wraps");
   sprintf(label, "%u ms / %u channels / %u frames: all of it lent", ms, channels, frames);
   CHECK(done == total, label);
   CHECK(aligned, "every lent span is whole frames within what was asked");
   CHECK(dev.unit_running, "a publish starts the unit");
   while (retro_atomic_load_acquire_size(&dev.filled))
      render(&dev);
   CHECK(played >= frames * channels && !memcmp(input, output, total),
         "every lent sample played in order across the wrap");
   dev.is_paused = true;
   CHECK(!coreaudio_write_begin(&dev, 64, &region) && !region,
         "a paused unit lends nothing");
   free(dev.buffer);
}

static void resume_full_lend(void)
{
   coreaudio_t dev;
   void *span;
   size_t bytes;
   init(&dev, 8, 2);
   bytes = dev.channels * sizeof(float);
   rb_write(&dev, input, dev.usable);
   /* State immediately after resuming playback with the FIFO still full. */
   CHECK(!coreaudio_write_begin(&dev, bytes, &span) && !span,
         "full ring grants no lend");
   CHECK(dev.unit_running && starts == 1, "full ring resumes on a lend without a commit");
   if (dev.unit_running)
      render(&dev);
   CHECK(coreaudio_write_begin(&dev, bytes, &span) == bytes,
         "first pull makes a whole frame available to lend");
   free(dev.buffer);
}

/* A unit the system stops while it is wanted: the wait that finds it
 * returns at once, and the next one starts it and gets its room. */
static void system_stop_restarts(void)
{
   coreaudio_t dev;
   size_t bytes;
   init(&dev, 8, 2);
   bytes = dev.period_pull * dev.channels * sizeof(float);
   rb_write(&dev, input, dev.usable);
   coreaudio_run(&dev, false);
   CHECK(dev.unit_running && starts == 1, "a full ring starts the unit");
   stopped = true;
   CHECK(coreaudio_wait_writable(&dev, bytes) == 0 && waits == 0,
         "a unit the system stopped ends the wait without sleeping");
   CHECK(!dev.unit_running && dev.unit_revivals == 1,
         "a unit the system stopped is no longer counted as running");
   CHECK(coreaudio_wait_writable(&dev, bytes) >= bytes && starts == 2,
         "the next wait starts the unit again and gets room");
   start_fails = true;
   stopped     = true;
   CHECK(coreaudio_wait_writable(&dev, dev.usable * sizeof(float)) == 0,
         "stopped again, the wait gives up");
   coreaudio_wait_writable(&dev, dev.usable * sizeof(float));
   CHECK(dev.start_failures == starts - 2 && dev.start_failures > 0,
         "refused starts are counted");
   free(dev.buffer);
}

int main(int argc, char **argv)
{
   coreaudio_t dev;
   unsigned i, j, k;
   static const unsigned latencies[] = {8, 16, 64};
   static const unsigned frames[] = {800, 1600, 3200, 48000};
   size_t result;
   for (i = 0; i < sizeof(input) / sizeof(input[0]); i++)
      input[i] = (float)(i + 1);
   if (argc == 1)
   {
      resume_full_lend();
      system_stop_restarts();
   }
   if (argc > 1 && !strcmp(argv[1], "null-output"))
   {
      AudioBufferList list;
      AudioUnitRenderActionFlags flags = 0;
      init(&dev, 8, 2);
      rb_write(&dev, input, 4);
      list.mNumberBuffers = 1;
      list.mBuffers[0].mData = NULL;
      list.mBuffers[0].mDataByteSize = 16;
      coreaudio_audio_write_cb(&dev, &flags, NULL, 0, 2, &list);
      CHECK(dev.read_ptr == 0, "missing output storage preserves queued audio");
      CHECK((flags & kAudioUnitRenderAction_OutputIsSilence) != 0,
            "missing output storage marks silence");
      CHECK(retro_atomic_load_acquire_size(&dev.format_errors) == 1,
            "missing output storage records a format error");
      free(dev.buffer);
      printf("%u checks, %u failures (null output)\n", cases, failures);
      return failures ? 1 : 0;
   }
   CHECK(coreaudio_latency_frames(0, 48000) == 384, "zero latency uses the eight ms floor");
   CHECK(coreaudio_latency_frames(7, 44100) == 352, "subminimum latency floors before rounding");
   CHECK(coreaudio_latency_frames(8, 48000) == 384, "exact minimum latency");
   CHECK(coreaudio_latency_frames(9, 44100) == 396, "above-minimum latency retains complete frames");
   CHECK(coreaudio_latency_frames(60000, 192000) == 11520000, "wide latency-rate product");
   for (j = 1; j <= 8; j++)
      if (j == 1 || !(j % 2))
         lend_at_wrap(j);
   for (j = 2; j <= 6; j += 4)
   {
      short_buffer(j, false);
      short_buffer(j, true);
      worst_short(j);
      partial_byte_request(j);
      partial_write(j);
      unpublished_lend(j);
      startup_with_short_ring(j);
      fragment_buffer(j);
   }
   for (i = 0; i < 3; i++)
      for (j = 2; j <= 6; j += 4)
         for (k = 0; k < 4; k++)
            batch(latencies[i], j, frames[k]);
   for (i = 0; i < 3; i++)
      for (j = 2; j <= 6; j += 4)
         for (k = 0; k < 4; k++)
            lend(latencies[i], j, frames[k]);

   init(&dev, 8, 2);
   dev.period_pull = 16;
   rb_write(&dev, input, dev.usable);
   result = coreaudio_wait_writable(&dev, dev.usable * sizeof(float));
   CHECK(result == dev.usable * sizeof(float) && waits == 24,
         "small pulls keep a large writable wait progressing");
   CHECK(running_queries == 1, "draining FIFO needs only the initial running check");
   free(dev.buffer);

   init(&dev, 8, 2);
   dev.period_pull = 16;
   result = (size_t)coreaudio_write(&dev, input, 2 * dev.usable * sizeof(float));
   CHECK(result == 2 * dev.usable * sizeof(float) && waits == 24 && running_queries == 1,
         "a progressing blocking write needs only one running check");
   free(dev.buffer);

   init(&dev, 8, 2);
   dev.period_pull = 16;
   stop_on_wait = 3;
   result = (size_t)coreaudio_write(&dev, input, 2 * dev.usable * sizeof(float));
   CHECK(result == (dev.usable + 2 * dev.period_pull * dev.channels) * sizeof(float)
         && waits == 3 && running_queries == 2,
         "a mid-write stop returns the accepted prefix after the first stalled wait");
   free(dev.buffer);

   init(&dev, 8, 2);
   frozen = true;
   result = (size_t)coreaudio_write(&dev, input, 800 * 2 * sizeof(float));
   CHECK(result == dev.usable * sizeof(float) && simulated_usec >= 800000 && simulated_usec <= 900000,
         "writer times out when running device makes no progress");
   waits = 0; simulated_usec = 0;
   CHECK(coreaudio_wait_writable(&dev, sizeof(float) * 2) == 0
         && simulated_usec >= 800000 && simulated_usec <= 900000, "writable wait has a bounded stall timeout");
   free(dev.buffer);

   init(&dev, 8, 2);
   start_fails = true;
   result = (size_t)coreaudio_write(&dev, input, 800 * 2 * sizeof(float));
   CHECK(result == dev.usable * sizeof(float) && simulated_usec <= 900000,
         "failed unit start cannot hang writer");
   CHECK(starts == waits + 1, "failed starts are retried once per wait");
   free(dev.buffer);

   init(&dev, 8, 2);
   dev.nonblock = true;
   result = (size_t)coreaudio_write(&dev, input, 800 * 2 * sizeof(float));
   CHECK(result == dev.usable * sizeof(float) && waits == 0,
         "nonblocking writes return immediately with accepted bytes");
   stopped = true;
   CHECK(coreaudio_wait_writable(&dev, 8) == 0 && waits == 0,
         "stopped unit returns immediately");
   free(dev.buffer);

   init(&dev, 8, 2);
   pause_on_wait = true;
   result = (size_t)coreaudio_write(&dev, input, 800 * 2 * sizeof(float));
   CHECK(result == dev.usable * sizeof(float) && waits == 1,
         "pause interrupts writer");
   CHECK(coreaudio_wait_writable(&dev, 8) == 0, "paused unit cannot be writable");
   free(dev.buffer);

   printf("%u checks, %u failures\n", cases, failures);
   return failures ? 1 : 0;
}
