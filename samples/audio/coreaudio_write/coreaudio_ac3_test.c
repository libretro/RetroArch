/* Compile the driver's digital path with a deterministic HAL and the real encoder. */
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include <retro_atomic.h>
#include <formats/iec61937.h>
#include <formats/rac3.h>
#include "../../../audio/audio_upmix.h"

typedef unsigned UInt32, AudioDeviceID, AudioStreamID, AudioObjectID,
        AudioObjectPropertyScope, AudioObjectPropertySelector, AudioTimeStamp;
typedef int OSStatus;
typedef void *AudioDeviceIOProcID;
typedef struct { UInt32 key, scope, element; } AudioObjectPropertyAddress;
typedef struct {
   double mSampleRate;
   UInt32 mFormatID, mFormatFlags, mChannelsPerFrame, mBytesPerPacket, mFramesPerPacket;
   UInt32 mBytesPerFrame, mBitsPerChannel;
} AudioStreamBasicDescription;
typedef struct {
   AudioStreamBasicDescription mFormat;
   struct { double mMinimum, mMaximum; } mSampleRateRange;
} AudioStreamRangedDescription;
typedef struct {
   UInt32 mNumberBuffers;
   struct { UInt32 mDataByteSize; void *mData; } mBuffers[2];
} AudioBufferList;
enum { noErr, kAudioObjectPropertyScopeGlobal, kAudioDevicePropertyScopeOutput,
   kAudioDevicePropertyStreams, kAudioStreamPropertyAvailablePhysicalFormats,
   kAudioStreamPropertyPhysicalFormat, kAudioStreamPropertyVirtualFormat,
   kAudioFormat60958AC3, kAudioFormatLinearPCM, kAudioFormatFlagIsBigEndian = 16,
   kAudioDevicePropertyHogMode, kAudioDevicePropertySupportsMixing,
   kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global };
#define RARCH_WARN(...) fprintf(stderr, __VA_ARGS__)

/* PCM_MATCHES */

static void check_pcm_readback(void)
{
   AudioStreamBasicDescription want = {0}, got;
   want.mFormatID = kAudioFormatLinearPCM;
   want.mBitsPerChannel = 32;
   want.mChannelsPerFrame = 6;
   want.mFramesPerPacket = 1;
   want.mBytesPerFrame = want.mBytesPerPacket = 24;
   want.mSampleRate = 48000;
   got = want;
   got.mSampleRate = 44100;
   assert(coreaudio_pcm_matches(&got, &want));
   got.mSampleRate = 0.5;
   assert(!coreaudio_pcm_matches(&got, &want));
   got.mSampleRate = NAN;
   assert(!coreaudio_pcm_matches(&got, &want));
   got.mSampleRate = INFINITY;
   assert(!coreaudio_pcm_matches(&got, &want));
   got.mSampleRate = (double)UINT_MAX + 1.0;
   assert(!coreaudio_pcm_matches(&got, &want));
   got.mSampleRate = 44100.5;
   assert(coreaudio_pcm_matches(&got, &want));
   got.mFramesPerPacket++;
   assert(!coreaudio_pcm_matches(&got, &want));
   got = want;
   got.mBytesPerPacket--;
   assert(!coreaudio_pcm_matches(&got, &want));
   got = want;
   got.mFormatFlags ^= 1;
   assert(!coreaudio_pcm_matches(&got, &want));
}

/* DIGITAL_TYPE */
typedef struct {
   coreaudio_digital_t digital;
   AudioDeviceID device_id;
   void *dev;
   size_t write_ptr, read_ptr, usable, period_pull;
   float *buffer;
   unsigned channels, layout;
   bool is_paused, nonblock;
   retro_atomic_size_t filled, consumed, underruns, format_errors;
   retro_atomic_int_t *reinit_request;
} coreaudio_t;

static AudioStreamRangedDescription formats[2];
static AudioStreamBasicDescription physical;
static pid_t hog = -1;
static UInt32 mixing = 1;
static bool reject_virtual, listening, registered;
static unsigned physical_writes, unsettled_reads;
static bool reject_format, fail_readback;
static int AudioUnitGetProperty(void *u, unsigned k, unsigned s, unsigned bus,
      UInt32 *id, UInt32 *size)
{
   (void)u; (void)k; (void)s; (void)bus; (void)size;
   *id = 1;
   return 0;
}
static int AudioObjectGetPropertyDataSize(unsigned id, AudioObjectPropertyAddress *a,
      unsigned q, void *p, unsigned *size)
{
   (void)id; (void)q; (void)p;
   *size = a->key == kAudioDevicePropertyStreams ? sizeof(UInt32) : sizeof(formats);
   return 0;
}
static int AudioObjectGetPropertyData(unsigned id, AudioObjectPropertyAddress *a,
      unsigned q, void *p, unsigned *size, void *value)
{
   UInt32 stream = 42;
   const void *src;
   (void)id; (void)q; (void)p;
   switch (a->key)
   {
      case kAudioDevicePropertyStreams: src = &stream; break;
      case kAudioStreamPropertyAvailablePhysicalFormats: src = formats; break;
      case kAudioDevicePropertyHogMode: src = &hog; break;
      case kAudioDevicePropertySupportsMixing: src = &mixing; break;
      case kAudioStreamPropertyVirtualFormat:
         if (reject_virtual) return -1;
         /* fall through */
      case kAudioStreamPropertyPhysicalFormat:
         if (fail_readback && physical.mFormatID == kAudioFormat60958AC3)
            return -1;
         src = &physical;
         break;
      default: return -1;
   }
   memcpy(value, src, *size);
   if (a->key == kAudioStreamPropertyPhysicalFormat && unsettled_reads &&
         physical.mFormatID == kAudioFormat60958AC3)
   {
      AudioStreamBasicDescription *format = (AudioStreamBasicDescription*)value;
      switch (unsettled_reads--)
      {
         case 3: format->mFramesPerPacket++; break;
         case 2: format->mBytesPerFrame++; break;
         case 1: format->mBitsPerChannel++; break;
      }
   }
   return 0;
}
static int AudioObjectSetPropertyData(unsigned id, AudioObjectPropertyAddress *a,
      unsigned q, void *p, unsigned size, const void *value)
{
   (void)id; (void)q; (void)p;
   switch (a->key)
   {
      case kAudioStreamPropertyPhysicalFormat:
         physical_writes++;
         if (reject_format) return -1;
         memcpy(&physical, value, size);
         break;
      case kAudioDevicePropertySupportsMixing: memcpy(&mixing, value, size); break;
      case kAudioDevicePropertyHogMode: memcpy(&hog, value, size); break;
      default: return -1;
   }
   return 0;
}
#define AudioObjectAddPropertyListener(i,a,cb,d) ((void)(a), listening = true, 0)
#define AudioObjectRemovePropertyListener(i,a,cb,d) ((void)(a), listening = false)
#define AudioDeviceCreateIOProcID(i,cb,d,p) (registered = true, *(p) = (d), 0)
#define AudioDeviceDestroyIOProcID(i,p) (registered = false)
#define AudioDeviceStop(i,p) ((void)0)
static void coreaudio_signal(coreaudio_t *dev) { (void)dev; }
/* RB_ADVANCE */
/* DIGITAL_FUNCTIONS */

#define CORE_AUDIO_HAS_DIGITAL 1
static void coreaudio_run(coreaudio_t *dev, bool force) { (void)dev; (void)force; }
static bool coreaudio_unit_stalled(coreaudio_t *dev) { (void)dev; return false; }
static void coreaudio_wait(coreaudio_t *dev, size_t want, unsigned ms)
{
   (void)dev; (void)want; (void)ms;
   abort(); /* All writes in this fixture are nonblocking. */
}
/* DIGITAL_WRITER */

int main(void)
{
   coreaudio_t dev = {0};
   uint8_t out[IEC61937_AC3_BURST_BYTES], expected[sizeof(out)];
   float pcm[1536 * 6] = {0};
   AudioBufferList list = {0};
   unsigned type;
   void *region = NULL;
   size_t bytes;
   check_pcm_readback();
   dev.layout = AUDIO_LAYOUT_7POINT1;
   dev.channels = 8;
   formats[0].mFormat.mFormatID = kAudioFormatLinearPCM;
   formats[0].mFormat.mChannelsPerFrame = 8;
   physical = formats[0].mFormat;
   formats[1].mFormat.mFormatID = kAudioFormat60958AC3;
   formats[1].mFormat.mChannelsPerFrame = 2;
   formats[1].mFormat.mBytesPerPacket = 6144;
   formats[1].mFormat.mFramesPerPacket = 1536;
   formats[1].mSampleRateRange.mMinimum = formats[1].mSampleRateRange.mMaximum = 48000;
   assert(!ca_digital_open(&dev, 48000, 64));
   formats[0].mFormat.mChannelsPerFrame = 2;
   reject_format = true;
   assert(!ca_digital_open(&dev, 48000, 64));
   assert(physical_writes == 1 && hog == -1 && mixing);
   reject_format = false;
   physical_writes = 0;
   fail_readback = true;
   assert(!ca_digital_open(&dev, 48000, 64));
   assert(physical_writes == 2 && physical.mFormatID == kAudioFormatLinearPCM);
   assert(hog == -1 && mixing && !listening && !registered);
   fail_readback = false;
   reject_virtual = true;
   assert(!ca_digital_open(&dev, 48000, 64));
   assert(hog == -1 && mixing && !listening && !registered);
   assert(physical.mFormatID == kAudioFormatLinearPCM);
   reject_virtual = false;
   unsettled_reads = 3;
   assert(ca_digital_open(&dev, 44100, 64));
   assert(!unsettled_reads);
   assert(dev.digital.rate == 48000);
   assert(dev.channels == 6 && registered && listening && !mixing && hog == getpid());
   list.mNumberBuffers = 1;
   list.mBuffers[0].mData = out;
   list.mBuffers[0].mDataByteSize = 100;
   dev.nonblock = true;
   assert(coreaudio_write_begin(&dev, 6 * sizeof(float), &region) == 6 * sizeof(float));
   assert(region == dev.buffer);
   memcpy(region, pcm, 6 * sizeof(float));
   assert(coreaudio_write_end(&dev, 6 * sizeof(float)) == 6 * sizeof(float));
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(retro_atomic_load_acquire_size(&dev.filled) == 6);
   assert(coreaudio_write(&dev, pcm + 6, sizeof(pcm) - 6 * sizeof(float)) ==
         (ssize_t)(sizeof(pcm) - 6 * sizeof(float)));
   {
      uint8_t pause[IEC61937_PAUSE_BURST_BYTES];
      size_t prefix = 100 % sizeof(pause);
      assert(iec61937_pause_burst(sizeof(pause) / 4, pause, sizeof(pause)) == sizeof(pause));
      assert(!memcmp(out, pause, sizeof(pause)) && !memcmp(out + sizeof(pause), pause, prefix));
      /* Finish the pause and read the first carrier frame in the same pull. */
      list.mBuffers[0].mDataByteSize = (UInt32)(sizeof(pause) - prefix + 4);
      ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
      assert(!memcmp(out, pause + prefix, sizeof(pause) - prefix));
      assert(!memcmp(out + sizeof(pause) - prefix, dev.digital.bursts, 4));
      assert(retro_atomic_load_acquire_size(&dev.underruns) == 0);
      assert(retro_atomic_load_acquire_size(&dev.filled) == 1536 * 6);
   }
   /* A malformed pull between valid pulls must not advance the carrier. */
   memset(out, 0x7f, 4);
   list.mBuffers[0].mDataByteSize = 3;
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(!out[0] && !out[1] && !out[2] && out[3] == 0x7f);
   assert(retro_atomic_load_acquire_size(&dev.format_errors) == 1);
   assert(dev.read_ptr == 0 && dev.digital.offset == 4);
   assert(retro_atomic_load_acquire_size(&dev.filled) == 1536 * 6);
   list.mBuffers[0].mData = out + 4;
   list.mBuffers[0].mDataByteSize = 96;
   memcpy(expected, dev.digital.bursts, sizeof(expected));
   assert(iec61937_probe(expected, sizeof(expected), &type, &bytes));
   assert(type == IEC61937_AC3 && bytes > 0);
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(retro_atomic_load_acquire_size(&dev.filled) == 1536 * 6);
   list.mBuffers[0].mData = out + 100;
   list.mBuffers[0].mDataByteSize = sizeof(out) - 100;
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(!memcmp(expected + 4, out + 4, sizeof(out) - 4));
   assert(retro_atomic_load_acquire_size(&dev.filled) == 0);
   assert(coreaudio_write(&dev, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm));
   assert(dev.write_ptr == 0);
   {
      uint8_t pull[2 * IEC61937_AC3_BURST_BYTES];
      size_t burst = IEC61937_AC3_BURST_BYTES;
      unsigned pass;
      for (pass = 0; pass < 2; ++pass)
      {
         size_t first = dev.read_ptr;
         size_t next = rb_advance(first, burst, dev.digital.capacity);
         /* Start once on the final slot (wrap), then on the first (contiguous). */
         assert(coreaudio_write(&dev, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm));
         list.mBuffers[0].mData = pull;
         list.mBuffers[0].mDataByteSize = (UInt32)(2 * burst - 4);
         ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
         assert(!memcmp(pull, dev.digital.bursts + first, burst));
         assert(!memcmp(pull + burst, dev.digital.bursts + next, burst - 4));
         assert(dev.read_ptr == next && dev.digital.offset == burst - 4);
         assert(retro_atomic_load_acquire_size(&dev.filled) == 1536 * 6);
         list.mBuffers[0].mDataByteSize = 4;
         ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
         assert(!memcmp(pull, dev.digital.bursts + next + burst - 4, 4));
         assert(retro_atomic_load_acquire_size(&dev.filled) == 0);
         assert(coreaudio_write(&dev, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm));
         if (!pass)
         {
            list.mBuffers[0].mDataByteSize = (UInt32)burst;
            ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
            assert(coreaudio_write(&dev, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm));
         }
      }
      list.mBuffers[0].mData = out;
   }
   ca_digital_changed(dev.digital.stream,0,NULL,&dev);
   assert(!retro_atomic_load_acquire_int(&dev.digital.invalid));
   physical.mFormatID = kAudioFormatLinearPCM;
   ca_digital_changed(dev.digital.stream,0,NULL,&dev);
   assert(retro_atomic_load_acquire_int(&dev.digital.invalid));
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(retro_atomic_load_acquire_size(&dev.filled) == 1536 * 6);
   ca_digital_close(&dev);
   free(dev.buffer);
   assert(hog == -1 && mixing && !listening && !registered);
   assert(physical.mFormatID == kAudioFormatLinearPCM);
   /* A fallback on the first descriptor must not mask a later exact rate. */
   memset(&dev, 0, sizeof(dev));
   dev.channels = 6;
   dev.layout = AUDIO_LAYOUT_5POINT1;
   dev.nonblock = true;
   retro_atomic_size_init(&dev.filled, 0);
   formats[0] = formats[1];
   formats[1].mSampleRateRange.mMinimum = formats[1].mSampleRateRange.mMaximum = 44100;
   physical = formats[1].mFormat;
   physical.mSampleRate = 44100;
   physical_writes = 0;
   assert(ca_digital_open(&dev, 44100, 64));
   assert(dev.digital.rate == 44100 && physical.mSampleRate == 44100);
   {
      static float three_blocks[3 * 1536 * 6];
      /* One nonblocking call can encode both free slots. The remaining
       * block stays with the caller until a complete slot is released. */
      assert(coreaudio_write(&dev, three_blocks, sizeof(three_blocks)) ==
            (ssize_t)(2 * sizeof(pcm)));
      assert(!coreaudio_write(&dev, pcm, sizeof(pcm)));
      list.mBuffers[0].mData = out;
      list.mBuffers[0].mDataByteSize = sizeof(out);
      ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
      assert(coreaudio_write(&dev, pcm, sizeof(pcm)) == (ssize_t)sizeof(pcm));
   }
   /* Drain both remaining blocks, then request a full pull of pause bursts. */
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(retro_atomic_load_acquire_size(&dev.underruns) == 0);
   ca_digital_render(0,NULL,NULL,NULL,&list,NULL,&dev);
   assert(retro_atomic_load_acquire_size(&dev.underruns) == 1);
   ca_digital_close(&dev);
   free(dev.buffer);
   assert(physical_writes == 0 && physical.mSampleRate == 44100);
   puts("CoreAudio AC-3 negotiation, rollback, burst accounting and invalidation passed");
   return 0;
}
