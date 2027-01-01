/* Compile the driver's capture callback with a deterministic AudioUnitRender
 * and the production SPSC queue. No Apple SDK or microphone is required. */
#include <stdlib.h>
#include <assert.h>
#include <limits.h>
#define TARGET_OS_IPHONE 1
#include <stdio.h>
#include <string.h>
#include <retro_spsc.h>

typedef unsigned UInt32;
typedef int OSStatus;
typedef unsigned AudioUnitRenderActionFlags;
typedef struct { double sample_time; } AudioTimeStamp;
typedef struct
{
   unsigned mNumberBuffers;
   struct { unsigned mNumberChannels, mDataByteSize; void *mData; } mBuffers[1];
} AudioBufferList;

typedef struct {
   double mSampleRate;
   unsigned mFormatID, mFormatFlags, mFramesPerPacket, mChannelsPerFrame;
   unsigned mBitsPerChannel, mBytesPerFrame, mBytesPerPacket, mReserved;
} AudioStreamBasicDescription;
enum { kAudioFormatLinearPCM = 1, kAudioFormatFlagIsFloat = 1,
   kAudioFormatFlagIsPacked = 2, kLinearPCMFormatFlagIsSignedInteger = 4,
   kAudioFormatFlagIsBigEndian = 8 };
static bool little_endian;
#define is_little_endian() (little_endian)
typedef struct
{
   retro_atomic_int_t running;
   bool capture_requested;
   int park, unit;
   bool ring_init;
   AudioStreamBasicDescription format;
   unsigned sample_rate;
   bool use_float;
   void *cb_buf;
   UInt32 max_frames_per_slice;
   size_t ring_size, cached_room;
   retro_atomic_size_t discard_until;
   retro_atomic_int_t discard_pending;
   retro_spsc_t ring;
} coreaudio_mic_t;

enum { noErr = 0 };
enum render_mode { NORMAL, SHORT_RENDER, SUBFRAME_RENDER, REPLACED_BUFFER, OFFSET_BUFFER, OFFSET_FULL_SIZE,
   EMPTY_RENDER, NULL_RENDER, RENDER_ERROR };
static enum render_mode mode;
static unsigned char scratch[8], replacement[8];
static bool used_fifo;
static unsigned wakes;
static retro_spsc_t *fifo_during_render;
static unsigned read_during_render;

static OSStatus render(AudioBufferList *list)
{
   unsigned i;
   unsigned char *dst = (unsigned char*)list->mBuffers[0].mData;
   assert(dst && list->mBuffers[0].mDataByteSize == sizeof(scratch));
   used_fifo = dst != scratch;
   if (read_during_render)
   {
      unsigned char old_frame[4];
      assert(retro_spsc_read(fifo_during_render, old_frame, read_during_render) ==
            read_during_render);
      for (i = 0; i < read_during_render; i++)
         assert(old_frame[i] == 0);
   }
   if (mode == RENDER_ERROR)
      return -1;
   if (mode == NULL_RENDER)
   {
      list->mBuffers[0].mData = NULL;
      return noErr;
   }
   if (mode == EMPTY_RENDER)
      list->mBuffers[0].mDataByteSize = 0;
   if (mode == REPLACED_BUFFER)
      list->mBuffers[0].mData = dst = replacement;
   if (mode == OFFSET_BUFFER || mode == OFFSET_FULL_SIZE)
   {
      dst += 2;
      list->mBuffers[0].mData = dst;
      list->mBuffers[0].mDataByteSize -= 2;
   }
   if (mode == SHORT_RENDER)
      list->mBuffers[0].mDataByteSize = 5;
   if (mode == SUBFRAME_RENDER)
      list->mBuffers[0].mDataByteSize = 1;
   for (i = 0; i < list->mBuffers[0].mDataByteSize; i++)
      dst[i] = (unsigned char)(i + 1);
   if (mode == OFFSET_FULL_SIZE)
      list->mBuffers[0].mDataByteSize = sizeof(scratch);
   return noErr;
}

#define AudioUnitRender(unit, flags, ts, bus, frames, list) \
   ((void)(flags), (void)(ts), render(list))
#define retro_eventcount_notify(park) ((void)(park), ++wakes)

enum arrival { ALREADY_QUEUED, DURING_PREPARE, DURING_WAIT, NO_INPUT };
static enum arrival arrival;
static retro_spsc_t *reader_fifo;
static unsigned prepares, cancels, waits;
static const unsigned char samples[] = {1, 2, 3, 4, 5, 6, 7, 8};

static void enqueue_samples(void)
{
   assert(retro_spsc_write(reader_fifo, samples, sizeof(samples)) == sizeof(samples));
}

static int retro_eventcount_prepare_wait(int *park)
{
   (void)park;
   prepares++;
   if (arrival == DURING_PREPARE)
      enqueue_samples();
   return 1;
}

static void retro_eventcount_cancel_wait(int *park)
{
   (void)park;
   cancels++;
}

static void retro_eventcount_commit_wait_timeout(int *park, int key, unsigned timeout)
{
   (void)park;
   assert(key == 1 && timeout == 10000);
   waits++;
   if (arrival == DURING_WAIT)
      enqueue_samples();
}

/* DRIVER_FUNCTIONS */

static void capture_case(bool mirror, bool wrap, unsigned limit, unsigned queued,
      enum render_mode result, unsigned frame_bytes, bool concurrent_read)
{
   coreaudio_mic_t mic = {0};
   unsigned char data[32] = {0};
   size_t i, expected, remaining;
   assert(mirror ? retro_spsc_init_mirrored(&mic.ring, limit)
                 : retro_spsc_init(&mic.ring, limit));
   /* Start the render at offset zero or four bytes before the wrap. A
    * mirrored mapping may be larger than its logical capacity. */
   remaining = mic.ring.mask + 1 - queued;
   if (wrap)
      remaining = (remaining - 4) & mic.ring.mask;
   while (remaining)
   {
      size_t step = remaining < mic.ring.capacity ? remaining : mic.ring.capacity;
      assert(retro_spsc_write(&mic.ring, data, step) == step);
      assert(retro_spsc_skip(&mic.ring, step) == step);
      remaining -= step;
   }
   assert(retro_spsc_write(&mic.ring, data, queued) == queued);
   mic.ring_size = limit;
   mic.max_frames_per_slice = sizeof(scratch) / frame_bytes;
   /* The 24-byte FIFO rounds up to 32 bytes. With a mirror it must
    * lend the entire eight-byte render even at maximum logical fill. */
   mic.cb_buf = limit == 24 && mic.ring.mirror ? NULL : scratch;
   mic.format.mBytesPerFrame = frame_bytes;
   mic.format.mChannelsPerFrame = 1;
   retro_atomic_int_init(&mic.running, 1);
   memset(scratch, 0x5a, sizeof(scratch));
   mode = result;
   wakes = 0;
   used_fifo = false;
   fifo_during_render = &mic.ring;
   read_during_render = concurrent_read ? frame_bytes : 0;
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, (UInt32)(sizeof(scratch) / frame_bytes), NULL);
   assert(used_fifo == ((!wrap || mic.ring.mirror != 0) && mic.ring.capacity - queued >= sizeof(scratch)));
   queued -= read_during_render;
   read_during_render = 0;
   fifo_during_render = NULL;
   expected = sizeof(scratch);
   if (result == RENDER_ERROR || result == EMPTY_RENDER || result == NULL_RENDER)
      expected = 0;
   if (result == SHORT_RENDER)
      expected = 4;
   if (result == SUBFRAME_RENDER)
   {
      expected = 0;
      assert(mic.cached_room == 0);
   }
   if (result == OFFSET_BUFFER || result == OFFSET_FULL_SIZE)
      expected = 6;
   if (expected > mic.ring_size - queued)
      expected = mic.ring_size - queued;
   expected -= expected % frame_bytes;
   assert(wakes == (expected != 0));
   assert(retro_spsc_read(&mic.ring, data, sizeof(data)) == queued + expected);
   for (i = 0; i < queued; i++)
      assert(data[i] == 0);
   for (i = 0; i < expected; i++)
      assert(data[queued + i] == i + 1);
   retro_spsc_free(&mic.ring);
}

static void successive_renders(void)
{
   coreaudio_mic_t mic = {0};
   unsigned char output[24];
   unsigned i;
   assert(retro_spsc_init(&mic.ring, 24));
   mic.ring_size = sizeof(output);
   mic.cb_buf = scratch;
   mic.max_frames_per_slice = sizeof(scratch) / 2;
   mic.format.mBytesPerFrame = 2;
   mic.format.mChannelsPerFrame = 1;
   retro_atomic_int_init(&mic.running, 1);
   mode = NORMAL;
   wakes = 0;
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, 0, NULL);
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, (UInt32)mic.ring.capacity, NULL);
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, UINT32_MAX, NULL);
   assert(!wakes && !retro_spsc_read_avail(&mic.ring));
   for (i = 0; i < 4; i++)
      coreaudio_mic_input_cb(&mic, NULL, NULL, 1, 4, NULL);
   assert(wakes == 3 && retro_spsc_read_avail(&mic.ring) == 24);
   assert(retro_spsc_read(&mic.ring, output, 6) == 6);
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, 4, NULL);
   assert(wakes == 4 && retro_spsc_read(&mic.ring, output, sizeof(output)) == 24);
   for (i = 0; i < 24; i++)
      assert(output[i] == (i < 18 ? (i + 6) % 8 + 1 : i - 17));
   retro_spsc_free(&mic.ring);
}

static void larger_device_pull(void)
{
   coreaudio_mic_t mic = {0};
   unsigned char output[8];
   assert(retro_spsc_init(&mic.ring, sizeof(output)));
   mic.ring_size = sizeof(output);
   mic.max_frames_per_slice = 2;
   mic.format.mBytesPerFrame = 2;
   mic.format.mChannelsPerFrame = 1;
   retro_atomic_int_init(&mic.running, 1);
   mode = NORMAL;
   wakes = 0;
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, 4, NULL);
   assert(used_fifo && wakes == 1);
   /* The same pull on a full ring cannot borrow any storage. */
   coreaudio_mic_input_cb(&mic, NULL, NULL, 1, 4, NULL);
   assert(wakes == 1 && retro_spsc_read(&mic.ring, output, sizeof(output)) == sizeof(output));
   assert(!memcmp(output, samples, sizeof(output)));
   retro_spsc_free(&mic.ring);
}

static void reader_case(unsigned frame_bytes, size_t request, bool wait_first)
{
   coreaudio_mic_t mic = {0};
   unsigned char output[sizeof(samples) + 1] = {0};
   size_t expected = request < sizeof(samples) ? request : sizeof(samples);
   bool needs_wait;
   expected -= expected % frame_bytes;
   needs_wait = expected && arrival != ALREADY_QUEUED;
   assert(retro_spsc_init(&mic.ring, sizeof(samples)));
   mic.ring_init = true;
   mic.ring_size = sizeof(samples);
   mic.format.mBytesPerFrame = frame_bytes;
   reader_fifo = &mic.ring;
   /* Make the next block cross the physical ring boundary. */
   assert(retro_spsc_write(reader_fifo, samples, frame_bytes) == frame_bytes);
   assert(retro_spsc_skip(reader_fifo, frame_bytes) == frame_bytes);
   prepares = cancels = waits = 0;
   if (arrival == ALREADY_QUEUED)
      enqueue_samples();
   if (wait_first)
   {
      size_t ready = coreaudio_mic_wait_readable(NULL, &mic, request);
      bool produced = arrival == ALREADY_QUEUED || (needs_wait && arrival != NO_INPUT);
      assert(ready == (produced ? sizeof(samples) : 0));
      assert(retro_spsc_read_avail(reader_fifo) == ready);
   }
   if (arrival == NO_INPUT)
      expected = 0;
   if (!wait_first || expected)
      assert(coreaudio_mic_read(NULL, &mic, output, request) == (int)expected);
   assert(!memcmp(output, samples, expected) && output[expected] == 0);
   assert(prepares == (unsigned)needs_wait);
   assert(cancels == (needs_wait && arrival == DURING_PREPARE));
   assert(waits == (needs_wait && arrival != DURING_PREPARE));
   assert(retro_spsc_read_avail(reader_fifo) ==
         ((arrival == ALREADY_QUEUED || (needs_wait && arrival != NO_INPUT))
          ? sizeof(samples) - expected : 0));
   if (retro_spsc_read_avail(reader_fifo))
   {
      size_t left = sizeof(samples) - expected;
      assert(coreaudio_mic_read(NULL, &mic, output, sizeof(output)) == (int)left);
      assert(!memcmp(output, samples + expected, left));
   }
   retro_spsc_free(reader_fifo);
}

/* The ring's own bytes, whole and in one piece or not at all. A stop
 * with the loan out leaves the tail to its owner. */
/* A unit that failed to reconnect does not run, and has to be read for
 * the next device change to be seen. */
static void alive_case(void)
{
   coreaudio_mic_t mic;
   memset(&mic, 0, sizeof(mic));
   retro_atomic_int_init(&mic.running, 0);
   if (coreaudio_mic_alive(NULL, &mic))
      abort();
   mic.capture_requested = true;
   if (!coreaudio_mic_alive(NULL, &mic))
      abort();
}

static void loan_case(void)
{
   coreaudio_mic_t mic = {0};
   unsigned char output[sizeof(samples)];
   const void *lent;
   assert(retro_spsc_init(&mic.ring, 16));
   mic.ring_init = true;
   mic.ring_size = 16;
   mic.format.mBytesPerFrame = 4;
   reader_fifo = &mic.ring;
   assert(!coreaudio_mic_borrow(&mic, 4));
   enqueue_samples();
   assert(!coreaudio_mic_borrow(&mic, 0) && !coreaudio_mic_borrow(&mic, 6));
   assert(!coreaudio_mic_borrow(&mic, 12));
   lent = coreaudio_mic_borrow(&mic, 4);
   assert(lent == mic.ring.buffer && !memcmp(lent, samples, 4));
   coreaudio_mic_discard(&mic);
   assert(retro_spsc_read_avail(&mic.ring) == 8);
   coreaudio_mic_release(&mic, 4);
   assert(retro_spsc_read_avail(&mic.ring) == 4);
   /* The rest is stale; what follows is not, and wraps. */
   enqueue_samples();
   lent = coreaudio_mic_borrow(&mic, 8);
   assert(lent == mic.ring.buffer + 8 && !memcmp(lent, samples, 8));
   coreaudio_mic_release(&mic, 8);
   /* A loan of everything there, and a discard that finds none of it. */
   enqueue_samples();
   assert(coreaudio_mic_borrow(&mic, 8));
   coreaudio_mic_discard(&mic);
   coreaudio_mic_release(&mic, 8);
   arrival = ALREADY_QUEUED;
   enqueue_samples();
   assert(coreaudio_mic_wait_readable(NULL, &mic, 8) == 8);
   assert(coreaudio_mic_read(NULL, &mic, output, 8) == 8 && !memcmp(output, samples, 8));
   /* Four bytes either side of the wrap: read() crosses it. */
   assert(retro_spsc_write(&mic.ring, output, 8) == 8 && retro_spsc_write(&mic.ring, output, 4) == 4);
   assert(retro_spsc_skip(&mic.ring, 12) == 12);
   enqueue_samples();
   if (!mic.ring.mirror)
      assert(!coreaudio_mic_borrow(&mic, 8));
   assert(coreaudio_mic_read(NULL, &mic, output, 8) == 8 && !memcmp(output, samples, 8));
   retro_spsc_free(&mic.ring);
}

int main(void)
{
   static const unsigned limits[] = {12, 16, 24};
   unsigned mirror, wrap, i_limit, queued, result, frame_bytes;
   unsigned render_cases = 0;
   unsigned endian, floating;
   for (endian = 0; endian < 2; endian++)
      for (floating = 0; floating < 2; floating++)
      {
         coreaudio_mic_t mic = {0};
         little_endian = endian != 0;
         mic.sample_rate = 44100;
         coreaudio_mic_set_format(&mic, floating != 0);
         assert(!!(mic.format.mFormatFlags & kAudioFormatFlagIsBigEndian) == !little_endian);
         assert(mic.format.mBytesPerFrame == (floating ? 4u : 2u));
      }
   for (mirror = 0; mirror <= 1; mirror++)
      for (wrap = 0; wrap <= 1; wrap++)
         for (i_limit = 0; i_limit < sizeof(limits) / sizeof(limits[0]); i_limit++)
            for (frame_bytes = 2; frame_bytes <= 4; frame_bytes += 2)
               for (queued = 0; queued <= limits[i_limit]; queued += frame_bytes)
                  for (result = NORMAL; result <= RENDER_ERROR; result++)
                  {
                     capture_case(mirror != 0, wrap != 0, limits[i_limit], queued,
                           (enum render_mode)result, frame_bytes, false);
                     render_cases++;
                     if (queued)
                     {
                        capture_case(mirror != 0, wrap != 0, limits[i_limit], queued,
                              (enum render_mode)result, frame_bytes, true);
                        render_cases++;
                     }
                  }
   {
      static const size_t requests[] = {0, 1, 3, 4, 7, 8, SIZE_MAX};
      unsigned frame, wait_first, i;
      for (frame = 2; frame <= 4; frame += 2)
         for (wait_first = 0; wait_first <= 1; wait_first++)
            for (arrival = ALREADY_QUEUED; arrival <= NO_INPUT; arrival++)
               for (i = 0; i < sizeof(requests) / sizeof(requests[0]); i++)
                  reader_case(frame, requests[i], wait_first != 0);
   }
   successive_renders();
   larger_device_pull();
   loan_case();
   alive_case();
   printf("%u capture render cases and 112 capture reader cases passed\n",
         render_cases + 2);
   return 0;
}
