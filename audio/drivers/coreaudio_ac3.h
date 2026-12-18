/* Included by coreaudio.c for the macOS HAL digital output path. */
#include <unistd.h>

static bool ca_digital_get(AudioObjectID id, AudioObjectPropertySelector key,
      AudioObjectPropertyScope scope, void *value, UInt32 bytes)
{
   AudioObjectPropertyAddress addr = {key, scope, 0};
   UInt32 size = bytes;
   return AudioObjectGetPropertyData(id, &addr, 0, NULL, &size, value) == noErr
         && size == bytes;
}

static bool ca_digital_set(AudioObjectID id, AudioObjectPropertySelector key,
      const void *value, UInt32 bytes)
{
   AudioObjectPropertyAddress addr = {key, kAudioObjectPropertyScopeGlobal, 0};
   return AudioObjectSetPropertyData(id, &addr, 0, NULL, bytes, value) == noErr;
}

static void *ca_digital_array(AudioObjectID id, AudioObjectPropertySelector key,
      AudioObjectPropertyScope scope, UInt32 stride, UInt32 *count)
{
   AudioObjectPropertyAddress addr = {key, scope, 0};
   UInt32 size, actual;
   void *array;
   *count = 0;
   if (AudioObjectGetPropertyDataSize(id, &addr, 0, NULL, &size) || !size)
      return NULL;
   array = malloc(size);
   actual = size;
   if (!array || AudioObjectGetPropertyData(id, &addr, 0, NULL, &actual, array)
         || actual > size || actual % stride)
   {
      free(array);
      return NULL;
   }
   *count = actual / stride;
   return array;
}

static bool ca_digital_carrier(const AudioStreamBasicDescription *f, unsigned rate)
{
   return (f->mFormatID == kAudioFormat60958AC3 || f->mFormatID == 0x49414333u /* IAC3 */)
         && f->mChannelsPerFrame == 2 && f->mSampleRate == rate && !(f->mFormatFlags & kAudioFormatFlagIsBigEndian)
         && f->mFramesPerPacket && (uint64_t)f->mFramesPerPacket * 4 == f->mBytesPerPacket;
}

static bool ca_digital_select(coreaudio_t *dev, unsigned rate,
      AudioStreamBasicDescription *carrier)
{
   UInt32 streams, i;
   AudioStreamID *ids = ca_digital_array(dev->device_id, kAudioDevicePropertyStreams,
         kAudioDevicePropertyScopeOutput, sizeof(*ids), &streams);
   const unsigned rates[] = { rate, 48000, 44100, 32000 };
   unsigned best = (sizeof(rates) / sizeof(rates[0]));
   for (i = 0; i < streams; ++i)
   {
      UInt32 n, j;
      AudioStreamRangedDescription *formats = ca_digital_array(ids[i],
            kAudioStreamPropertyAvailablePhysicalFormats, kAudioObjectPropertyScopeGlobal,
            sizeof(*formats), &n);
      for (j = 0; j < n; ++j)
      {
         unsigned r;
         AudioStreamBasicDescription f = formats[j].mFormat;
         if (f.mFormatID == kAudioFormatLinearPCM && f.mChannelsPerFrame >= dev->channels)
         {
            free(formats);
            free(ids);
            return false;
         }
         for (r = 0; r < best; r++)
         {
            if (formats[j].mSampleRateRange.mMinimum > rates[r] ||
                  formats[j].mSampleRateRange.mMaximum < rates[r])
               continue;
            f.mSampleRate = rates[r];
            if (ca_digital_carrier(&f, rates[r]))
            {
               *carrier = f;
               dev->digital.stream = ids[i];
               dev->digital.index = i;
               best = r;
               break;
            }
         }
      }
      free(formats);
   }
   free(ids);
   return best < (sizeof(rates) / sizeof(rates[0]));
}

static OSStatus ca_digital_changed(AudioObjectID id, UInt32 count,
      const AudioObjectPropertyAddress *addresses, void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   AudioStreamBasicDescription current;
   (void)count; (void)addresses;
   if (ca_digital_get(id, kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, &current, sizeof(current))
         && ca_digital_carrier(&current, dev->digital.rate))
      return noErr;
   retro_atomic_store_release_int(&dev->digital.invalid, 1);
   if (dev->reinit_request)
      retro_atomic_store_release_int(dev->reinit_request, 1);
   return noErr;
}

static OSStatus ca_digital_render(AudioDeviceID id, const AudioTimeStamp *now,
      const AudioBufferList *in, const AudioTimeStamp *input_time,
      AudioBufferList *out, const AudioTimeStamp *output_time, void *data)
{
   coreaudio_t *dev = (coreaudio_t*)data;
   size_t block = 1536 * dev->channels;
   size_t room, at = 0;
   uint8_t *dst;
   (void)id; (void)now; (void)in; (void)input_time; (void)output_time;
   if (!out || dev->digital.index >= out->mNumberBuffers)
      return noErr;
   dst = (uint8_t*)out->mBuffers[dev->digital.index].mData;
   room = out->mBuffers[dev->digital.index].mDataByteSize;
   if (!dst || room % 4)
      return noErr;
   if (retro_atomic_load_acquire_int(&dev->digital.invalid))
   {
      memset(dst, 0, room);
      return noErr;
   }
   while (at < room && retro_atomic_load_acquire_size(&dev->filled) >= block)
   {
      size_t take = IEC61937_AC3_BURST_BYTES - dev->digital.offset;
      if (take > room - at)
         take = room - at;
      memcpy(dst + at, dev->digital.bursts + dev->read_ptr + dev->digital.offset, take);
      at += take;
      dev->digital.offset += take;
      if (dev->digital.offset == IEC61937_AC3_BURST_BYTES)
      {
         dev->digital.offset = 0;
         dev->read_ptr = rb_advance(dev->read_ptr, IEC61937_AC3_BURST_BYTES,
               dev->digital.capacity);
         retro_atomic_fetch_sub_size(&dev->filled, block);
         coreaudio_signal(dev);
      }
   }
   if (at < room)
   {
      memset(dst + at, 0, room - at);
      retro_atomic_fetch_add_size(&dev->underruns, 1);
   }
   retro_atomic_fetch_add_size(&dev->consumed, room / 4);
   return noErr;
}

static bool ca_digital_format(AudioStreamID stream, const AudioStreamBasicDescription *want)
{
   unsigned i;
   if (!ca_digital_set(stream, kAudioStreamPropertyPhysicalFormat, want, sizeof(*want)))
      return false;
   for (i = 0; i < 50; i++)
   {
      AudioStreamBasicDescription got;
      if (ca_digital_get(stream, kAudioStreamPropertyPhysicalFormat,
               kAudioObjectPropertyScopeGlobal, &got, sizeof(got))
            && got.mFormatID == want->mFormatID && got.mSampleRate == want->mSampleRate
            && got.mChannelsPerFrame == want->mChannelsPerFrame
            && got.mFormatFlags == want->mFormatFlags && got.mBytesPerPacket == want->mBytesPerPacket)
         return true;
      usleep(10000);
   }
   return false;
}

static void ca_digital_close(coreaudio_t *dev)
{
   pid_t owner = -1;
   if (dev->digital.proc)
   {
      AudioDeviceStop(dev->device_id, dev->digital.proc);
      AudioDeviceDestroyIOProcID(dev->device_id, dev->digital.proc);
   }
   if (dev->digital.listening)
   {
      AudioObjectPropertyAddress addr = { kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, 0 };
      AudioObjectRemovePropertyListener(dev->digital.stream, &addr, ca_digital_changed, dev);
   }
   if (dev->digital.restore && !ca_digital_format(dev->digital.stream, &dev->digital.original))
      RARCH_WARN("[CoreAudio] Could not restore the output stream format.\n");
   if (dev->digital.mixing)
   {
      UInt32 enabled = 1;
      ca_digital_set(dev->device_id, kAudioDevicePropertySupportsMixing, &enabled, sizeof(enabled));
   }
   if (dev->digital.hog)
      ca_digital_set(dev->device_id, kAudioDevicePropertyHogMode, &owner, sizeof(owner));
   rac3_encoder_free(dev->digital.encoder);
   free(dev->digital.bursts);
   memset(&dev->digital, 0, sizeof(dev->digital));
}

static bool ca_digital_open(coreaudio_t *dev, unsigned rate, unsigned latency)
{
   AudioStreamBasicDescription carrier, client;
   pid_t owner, self = getpid();
   UInt32 size = sizeof(dev->device_id);
   uint32_t layout = dev->channels > 6 ? AUDIO_LAYOUT_5POINT1 : dev->layout;
   /* RAC3 names its only surround pair SL/SR. The back-pair frontend
    * layouts carry those samples in the same two interleaved slots. */
   uint32_t enc_layout = layout;
   unsigned channels = audio_layout_channels(layout);
   uint64_t slots;
   if (layout == AUDIO_LAYOUT_5POINT1 || layout == AUDIO_LAYOUT_QUAD)
      enc_layout = (layout & ~(AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT))
            | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT;
   if (dev->channels <= 2 || !channels
         || AudioUnitGetProperty(dev->dev, kAudioOutputUnitProperty_CurrentDevice,
               kAudioUnitScope_Global, 0, &dev->device_id, &size)
         || !ca_digital_select(dev, rate, &carrier))
      return false;
   dev->digital.rate = rate = (unsigned)carrier.mSampleRate;
   slots = ((uint64_t)latency * rate + 1535999) / 1536000;
   if (slots < 2)
      slots = 2;
   if (slots > SIZE_MAX / (1536 * channels * sizeof(float)))
      return false;
   if (!ca_digital_get(dev->device_id, kAudioDevicePropertyHogMode,
            kAudioObjectPropertyScopeGlobal, &owner, sizeof(owner)) || owner != -1
         || !ca_digital_set(dev->device_id, kAudioDevicePropertyHogMode, &self, sizeof(self)))
      return false;
   dev->digital.hog = true;
   if (!ca_digital_get(dev->device_id, kAudioDevicePropertyHogMode,
            kAudioObjectPropertyScopeGlobal, &owner, sizeof(owner)))
      goto error;
   if (owner != self)
   {
      dev->digital.hog = false;
      goto error;
   }
   {
      UInt32 mixing, disabled = 0;
      if (ca_digital_get(dev->device_id, kAudioDevicePropertySupportsMixing,
               kAudioObjectPropertyScopeGlobal, &mixing, sizeof(mixing)) && mixing)
      {
         if (!ca_digital_set(dev->device_id, kAudioDevicePropertySupportsMixing,
                  &disabled, sizeof(disabled)))
            goto error;
         dev->digital.mixing = true;
      }
   }
   if (!ca_digital_get(dev->digital.stream, kAudioStreamPropertyPhysicalFormat,
            kAudioObjectPropertyScopeGlobal, &dev->digital.original, sizeof(carrier)))
      goto error;
   dev->digital.restore = true;
   if (!ca_digital_format(dev->digital.stream, &carrier))
      goto error;
   {
      AudioObjectPropertyAddress addr = { kAudioStreamPropertyVirtualFormat,
            kAudioObjectPropertyScopeGlobal, 0 };
      retro_atomic_int_init(&dev->digital.invalid, 0);
      if (AudioObjectAddPropertyListener(dev->digital.stream, &addr, ca_digital_changed, dev))
         goto error;
      dev->digital.listening = true;
   }
   if (!ca_digital_get(dev->digital.stream, kAudioStreamPropertyVirtualFormat,
               kAudioObjectPropertyScopeGlobal, &client, sizeof(client))
         || !ca_digital_carrier(&client, rate))
      goto error;
   dev->digital.capacity = (size_t)slots * IEC61937_AC3_BURST_BYTES;
   dev->digital.bursts = (uint8_t*)malloc(dev->digital.capacity);
   dev->buffer = (float*)malloc(1536 * channels * sizeof(float));
   dev->digital.encoder = rac3_encoder_new(rate, enc_layout, channels >= 5 ? 640 : 448);
   if (!dev->buffer || !dev->digital.bursts || !dev->digital.encoder ||
         AudioDeviceCreateIOProcID(dev->device_id, ca_digital_render, dev, &dev->digital.proc))
      goto error;
   dev->channels = channels;
   dev->layout = layout;
   dev->usable = (size_t)slots * 1536 * channels;
   dev->period_pull = 1536;
   return true;
error:
   ca_digital_close(dev);
   free(dev->buffer);
   dev->buffer = NULL;
   return false;
}

/* Source and queue accounting are in frontend float samples. Only complete
 * bursts become readable; the callback releases a slot after its final byte. */
static bool ca_digital_commit(coreaudio_t *dev, const float *src, size_t count)
{
   size_t block = 1536 * dev->channels;
   size_t used = dev->digital.partial;
   if (used || count != block || (uintptr_t)src % sizeof(float))
   {
      if (src != dev->buffer + used)
         memcpy(dev->buffer + used, src, count * sizeof(float));
      src = dev->buffer;
   }
   if (used + count == block)
   {
      size_t bytes = rac3_encode_frame(dev->digital.encoder, src, dev->digital.frame,
            sizeof(dev->digital.frame));
      if (!bytes || !iec61937_wrap_ac3(dev->digital.frame, bytes, 0,
               dev->digital.bursts + dev->write_ptr, IEC61937_AC3_BURST_BYTES))
         return false;
      dev->write_ptr = rb_advance(dev->write_ptr, IEC61937_AC3_BURST_BYTES,
            dev->digital.capacity);
      dev->digital.partial = 0;
   }
   else
      dev->digital.partial += count;
   retro_atomic_fetch_add_size(&dev->filled, count);
   return true;
}
