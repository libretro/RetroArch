#include <alsa/asoundlib.h>
#include <assert.h>
#include "../../../audio/device_list.h"
#include "../../../audio/common/alsa.h"
#include <errno.h>
#include <string.h>
#include <formats/iec61937.h>
#include <formats/rac3.h>
#include "../../../audio/audio_driver.h"

extern uint32_t test_requested_layout;
static const struct hint { const char *name, *io; } devices[] = {
   { "default", NULL }, { "hdmi:CARD=test,DEV=0", "Output" },
   { "iec958:CARD=test", NULL }, { "hdmi:CARD=input", "Input" },
   { "hdmi:CARD=test,AES0=0x04", "Output" }, { "spdif:CARD=test", "Output" }
};

int __wrap_snd_device_name_hint(int card, const char *iface, void ***result)
{
   static void *hints[sizeof(devices) / sizeof(devices[0]) + 1];
   unsigned i;
   assert(card == -1 && !strcmp(iface, "pcm"));
   for (i = 0; i < sizeof(devices) / sizeof(devices[0]); i++)
      hints[i] = (void*)&devices[i];
   *result = hints;
   return 0;
}

char *__wrap_snd_device_name_get_hint(const void *hint, const char *key)
{
   const struct hint *dev = (const struct hint*)hint;
   if (!strcmp(key, "NAME"))
      return strdup(dev->name);
   assert(!strcmp(key, "IOID"));
   return dev->io ? strdup(dev->io) : NULL;
}

int __wrap_snd_device_name_free_hint(void **hints)
{
   (void)hints;
   return 0;
}

static uint8_t carrier[IEC61937_AC3_BURST_BYTES * 2];
static size_t received;
static int block_once, underruns_left, plain_pcm;
static snd_pcm_sframes_t carrier_room;
static unsigned avail_queries;
static int wait_result;
static unsigned waits;
int __real_snd_pcm_wait(snd_pcm_t *pcm, int timeout);
int __wrap_snd_pcm_wait(snd_pcm_t *pcm, int timeout)
{
   if (plain_pcm)
      return __real_snd_pcm_wait(pcm, timeout);
   waits++;
   assert(timeout > 0);
   return wait_result;
}
snd_pcm_sframes_t __wrap_snd_pcm_avail_update(snd_pcm_t *pcm)
{
   (void)pcm;
   avail_queries++;
   return carrier_room;
}

static const char *expected_carrier;
static unsigned expected_rate = 48000;
static int refuse_44100;
int __real_snd_pcm_open(snd_pcm_t **, const char *, snd_pcm_stream_t, int);
int __wrap_snd_pcm_open(snd_pcm_t **pcm, const char *name, snd_pcm_stream_t stream, int mode)
{
   if (plain_pcm)
   {
      assert(!strcmp(name, "null"));
      return __real_snd_pcm_open(pcm, name, stream, mode);
   }
   if (refuse_44100 && strstr(name, "AES3=0x00"))
   {
      refuse_44100 = 0;
      return -EINVAL;
   }
   assert(expected_carrier && !strcmp(name, expected_carrier));
   return __real_snd_pcm_open(pcm, "null", stream, mode);
}

snd_pcm_sframes_t __real_snd_pcm_writei(snd_pcm_t *, const void *, snd_pcm_uframes_t);
snd_pcm_sframes_t __wrap_snd_pcm_writei(snd_pcm_t *pcm, const void *buf, snd_pcm_uframes_t n)
{
   snd_pcm_hw_params_t *hw;
   snd_pcm_format_t format;
   unsigned channels, rate;
   static int replay;
   if (plain_pcm)
      return __real_snd_pcm_writei(pcm, buf, n);
   snd_pcm_hw_params_alloca(&hw);
   assert(snd_pcm_hw_params_current(pcm, hw) == 0);
   assert(snd_pcm_hw_params_get_channels(hw, &channels) == 0 && channels == 2);
   assert(snd_pcm_hw_params_get_rate(hw, &rate, NULL) == 0 && rate == expected_rate);
   assert(snd_pcm_hw_params_get_format(hw, &format) == 0 && format == SND_PCM_FORMAT_S16_LE);
   /* Snapshot the original burst before accepting a short prefix. Verify
    * every retry, including full replays after prepare, byte for byte. */
   {
      static uint8_t original[IEC61937_AC3_BURST_BYTES];
      size_t offset = received % sizeof(original);
      assert(n * 4 == sizeof(original) - offset);
      if (!offset && !replay)
         memcpy(original, buf, sizeof(original));
      else
         assert(!memcmp(original + offset, buf, n * 4));
      replay = 0;
   }
   if (underruns_left && received == 91 * 4)
   {
      replay = 1;
      underruns_left--;
      received = 0; /* The old carrier fragment is lost on prepare. */
      return -EPIPE;
   }
   if (block_once && received)
   {
      block_once = 0;
      return -EAGAIN;
   }
   if (n > 91)
      n = 91;
   assert(received + n * 4 <= sizeof(carrier));
   memcpy(carrier + received, buf, n * 4);
   received += n * 4;
   return n;
}

static void check_burst(rac3_decoder_t *decoder, const uint8_t *burst, unsigned channels)
{
   size_t n, i;
   unsigned type;
   uint8_t frame[RAC3_MAX_FRAME_BYTES];
   rac3_frame_info_t info;
   assert(iec61937_probe(burst, IEC61937_AC3_BURST_BYTES, &type, &n));
   assert(type == IEC61937_AC3 && n <= sizeof(frame) && !(n & 1));
   for (i = 0; i < n; i++)
      frame[i] = burst[8 + (i ^ 1)];
   for (i = 8 + n; i < IEC61937_AC3_BURST_BYTES; i++)
      assert(burst[i] == 0);
   assert(rac3_parse_frame_info(frame, n, &info) == RAC3_OK);
   assert(info.sample_rate == expected_rate && info.channels == channels && info.lfe == (channels == 6));
   assert(info.bitrate == (channels == 6 ? 640000u : channels >= 4 ? 448000u : 256000u) && rac3_frame_crc_ok(frame, n));
   assert(rac3_decode_frame(decoder, frame, n, NULL, &info) == 1536);
}

int main(void)
{
   audio_driver_t *d = &audio_alsa;
   static float input[1536 * 6];
   unsigned rate = 0;
   rac3_decoder_t *decoder = rac3_decoder_new();
   assert(decoder);
   void *h, *region;
   unsigned i;
   assert(!strcmp(d->ident, "alsa"));
   plain_pcm = 1;
   test_requested_layout = AUDIO_LAYOUT_STEREO;
   h = d->init("null", 44100, 64, &rate);
   assert(h && rate == 44100 && d->layout(h) == AUDIO_LAYOUT_STEREO);
   assert(d->write(h, input, 32) == 32);
   d->free(h);
   plain_pcm = 0;
   test_requested_layout = AUDIO_LAYOUT_7POINT1;
   assert(!d->init("ac3:default", 44100, 64, &rate));
   {
      struct audio_device_list *list = (struct audio_device_list*)d->device_list_new(NULL);
      assert(list && list->size == 8);
      assert(!strcmp(list->entries[0].name, "default"));
      assert(!strcmp(list->entries[1].name, devices[1].name));
      assert(!strcmp(list->entries[2].name, "ac3:hdmi:CARD=test,DEV=0"));
      assert(!strcmp(list->entries[3].name, devices[2].name));
      assert(!strcmp(list->entries[4].name, "ac3:iec958:CARD=test"));
      assert(!strcmp(list->entries[5].name, devices[4].name));
      assert(!strcmp(list->entries[6].name, devices[5].name));
      assert(!strcmp(list->entries[7].name, "ac3:spdif:CARD=test"));
      expected_carrier = "spdif:CARD=test,AES0=0x06,AES3=0x02";
      h = d->init(list->entries[7].name, 48000, 64, &rate);
      assert(h && rate == 48000);
      d->free(h);
      expected_carrier = "hdmi:CARD=test,DEV=0,AES0=0x06,AES3=0x02";
      refuse_44100 = 1;
      h = d->init(list->entries[2].name, 44100, 64, &rate);
      d->device_list_free(NULL, list);
      list = alsa_device_list_type_new("Input");
      assert(list && list->size == 3 && !strcmp(list->entries[2].name, devices[3].name));
      audio_device_list_free(list);
   }
   assert(h && rate == 48000 && d->use_float(h));
   assert(d->layout(h) == AUDIO_LAYOUT_5POINT1_SURROUND);
   /* One block fits locally. Waiting for more reports device removal
    * even though that local capacity still appears in an avail query. */
   carrier_room = 0;
   wait_result = -ENODEV;
   assert(d->wait_writable(h, sizeof(input) + 24) == 0 && waits == 1);
   wait_result = 0;
   assert(d->wait_writable(h, sizeof(input) + 24) == sizeof(input) && waits == 2);
   carrier_room = -ENODEV;
   assert(d->wait_writable(h, 24) == 0 && waits == 2);
   carrier_room = 0;
   d->set_nonblock_state(h, true);
   assert(d->write(h, input, 24) == 24);
   carrier_room = 1535;
   assert(d->write_avail(h) == sizeof(input) - 24);
   carrier_room++;
   assert(d->write_avail(h) == 2 * sizeof(input) - 24);
   carrier_room = -ENODEV;
   assert(d->write_avail(h) == 0);
   assert(d->stop(h));
   carrier_room = 1536;
   avail_queries = 0;
   assert(!d->write(h, input, 24));
   assert(!d->write_avail(h) && !avail_queries);
   assert(d->start(h, false));
   assert(d->write_avail(h) == 2 * sizeof(input) && avail_queries == 1);
   for (i = 0; i < sizeof(input) / sizeof(input[0]); i++)
      input[i] = ((int)(i % 71) - 35) / 64.0f;
   assert(d->write_begin(h, sizeof(input), &region) == sizeof(input));
   assert(d->write_end(h, 0) == 0 && !received);
   block_once = 1;
   assert(d->write(h, input, sizeof(input)) == sizeof(input));
   assert(received == 91 * 4);
   /* An empty or sub-frame submission leaves the pending burst alone. */
   assert(d->write(h, NULL, 0) == 0);
   assert(received == 91 * 4);
   assert(d->write(h, input, 6 * sizeof(float) - 1) == 0);
   assert(received == 91 * 4);
   carrier_room = 1536 - 91 - 1;
   assert(d->write_avail(h) == 0);
   carrier_room++;
   assert(d->write_avail(h) == sizeof(input));
   carrier_room += 17;
   assert(d->write_avail(h) == sizeof(input));
   assert(d->write(h, input, 24) == 24);
   assert(received == IEC61937_AC3_BURST_BYTES);
   assert(d->write_begin(h, sizeof(input), &region) == sizeof(input) - 24);
   memcpy(region, input + 6, sizeof(input) - 24);
   assert(d->write_end(h, sizeof(input) - 24) == sizeof(input) - 24);
   assert(received == sizeof(carrier));
   check_burst(decoder, carrier, 6);
   check_burst(decoder, carrier + IEC61937_AC3_BURST_BYTES, 6);
   received = 0;
   underruns_left = 1;
   assert(d->write(h, input, sizeof(input)) == sizeof(input));
   assert(received == IEC61937_AC3_BURST_BYTES);
   check_burst(decoder, carrier, 6);
   assert(d->underruns(h) == 1);

   /* Each prepare accepts the same short prefix before another xrun.
    * The flush must give the writer control back with the burst retained. */
   received = 0;
   underruns_left = 10;
   assert(d->write(h, input, sizeof(input)) == sizeof(input));
   assert(underruns_left == 6 && d->underruns(h) == 5);
   underruns_left = 0;
   d->wait_writable(h, 24);
   assert(received == IEC61937_AC3_BURST_BYTES);
   check_burst(decoder, carrier, 6);
   d->free(h);
   for (i = 2; i <= 4; i += 2)
   {
      static float storage[1536 * 4 + 1];
      uint8_t *unaligned = (uint8_t*)storage + 1;
      uint8_t reference[IEC61937_AC3_BURST_BYTES];
      size_t bytes = 1536 * i * sizeof(float);
      test_requested_layout = i == 2 ? AUDIO_LAYOUT_STEREO : AUDIO_LAYOUT_QUAD;
      h = d->init("ac3:hdmi:CARD=test,DEV=0", 48000, 64, &rate);
      assert(h && d->layout(h) == test_requested_layout);
      received = 0;
      /* Compare the first burst from fresh encoders with identical PCM. */
      assert(d->write(h, input, bytes) == (ssize_t)bytes);
      assert(received == sizeof(reference));
      memcpy(reference, carrier, sizeof(reference));
      d->free(h);

      h = d->init("ac3:hdmi:CARD=test,DEV=0", 48000, 64, &rate);
      assert(h);
      received = 0;
      memcpy(unaligned, input, bytes);
      assert(d->write(h, unaligned, bytes) == (ssize_t)bytes);
      assert(received == sizeof(reference));
      assert(!memcmp(reference, carrier, sizeof(reference)));
      d->free(h);

      h = d->init("ac3:hdmi:CARD=test,DEV=0", 48000, 64, &rate);
      assert(h);
      received = 0;
      assert(d->write(h, input, i * sizeof(float)) == (ssize_t)(i * sizeof(float)));
      assert(d->write_begin(h, bytes, &region) == bytes - i * sizeof(float));
      memset(region, 0, bytes - i * sizeof(float));
      assert(d->write_end(h, 0) == 0 && !received);
      assert(d->write_begin(h, bytes, &region) == bytes - i * sizeof(float));
      memcpy(region, input + i, bytes - i * sizeof(float));
      assert(d->write_end(h, bytes - i * sizeof(float)) == (ssize_t)(bytes - i * sizeof(float)));
      assert(received == IEC61937_AC3_BURST_BYTES);
      rac3_decoder_reset(decoder);
      check_burst(decoder, carrier, i);
      assert(!memcmp(reference, carrier, sizeof(reference)));
      d->free(h);
   }
   for (i = 0; i < 2; i++)
   {
      expected_rate = i ? 44100 : 32000;
      expected_carrier = i ? "hdmi:CARD=test,DEV=0,AES0=0x06,AES3=0x00"
                           : "hdmi:CARD=test,DEV=0,AES0=0x06,AES3=0x03";
      test_requested_layout = AUDIO_LAYOUT_5POINT1;
      h = d->init("ac3:hdmi:CARD=test,DEV=0", expected_rate, 64, &rate);
      assert(h && rate == expected_rate);
      received = 0;
      assert(d->write(h, input, sizeof(input)) == sizeof(input));
      assert(d->write(h, input, sizeof(input)) == sizeof(input));
      assert(received == sizeof(carrier));
      rac3_decoder_reset(decoder);
      check_burst(decoder, carrier, 6);
      check_burst(decoder, carrier + IEC61937_AC3_BURST_BYTES, 6);
      d->free(h);
   }
   rac3_decoder_free(decoder);
   return 0;
}
