/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Dolby Digital over a non-audio IEC958/HDMI PCM. The frontend and
 * the stereo carrier run at the same frame rate but have different strides. */
#include <alsa/asoundlib.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rac3.h>
#include <formats/iec61937.h>
#include <retro_atomic.h>
#include "../audio_driver.h"
#include "../../verbosity.h"

#define ALSA_AC3_FRAMES (IEC61937_AC3_BURST_BYTES / 4)

typedef struct
{
   snd_pcm_t *pcm;
   rac3_encoder_t *encoder;
   uint32_t layout;
   unsigned stride;
   snd_pcm_uframes_t capacity;
   float input[ALSA_AC3_FRAMES * 6];
   uint8_t encoded[RAC3_MAX_FRAME_BYTES];
   uint8_t burst[IEC61937_AC3_BURST_BYTES];
   unsigned fill, pending;
   /* Gathered input frames, or negative carrier frames still to write. */
   retro_atomic_int_t buffered;
   bool paused, nonblock;
} alsa_ac3_t;

static void alsa_ac3_free(void *data)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   if (!a)
      return;
   if (a->pcm)
      snd_pcm_close(a->pcm);
   rac3_encoder_free(a->encoder);
   free(a);
}

/* Only digital aliases accept the IEC958 channel status arguments.
 * The selector may supply a card and device, never another PCM chain. */
static bool alsa_ac3_device(const char *device, char *out, size_t cap)
{
   const char *args;
   size_t base;
   int n;
   if (!device || !*device)
      device = "iec958";
   base = strcspn(device, ":");
   if (!((base == 6 && !strncmp(device, "iec958", 6))
         || (base == 4 && !strncmp(device, "hdmi", 4))))
      return false;
   args = device + base;
   if (*args && (strspn(args + 1,
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-,=")
            != strlen(args + 1) || strstr(args, "AES")))
      return false;
   n = snprintf(out, cap, "%s%sAES0=0x06,AES3=0x02", device,
         *args ? (args[1] ? "," : "") : ":");
   return n >= 0 && (size_t)n < cap;
}

static void *alsa_ac3_init(const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   char name[256];
   unsigned channels;
   snd_pcm_uframes_t period;
   alsa_ac3_t *a;
   (void)rate;
   if (!alsa_ac3_device(device, name, sizeof(name)))
   {
      RARCH_ERR("[ALSA AC-3] Select an iec958 or hdmi playback device.\n");
      return NULL;
   }
   if (!(a = (alsa_ac3_t*)calloc(1, sizeof(*a))))
      return NULL;
   a->layout = audio_driver_requested_layout();
   if (a->layout == AUDIO_LAYOUT_5POINT1 || a->layout == AUDIO_LAYOUT_7POINT1)
      a->layout = AUDIO_LAYOUT_5POINT1_SURROUND;
   channels = audio_layout_channels(a->layout);
   a->stride = channels * sizeof(float);
   /* Quad's rear pair occupies the same two input slots as AC-3 Ls/Rs. */
   a->encoder = rac3_encoder_new(48000, a->layout == AUDIO_LAYOUT_QUAD
         ? AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT
         : a->layout, channels >= 5 ? 640 : channels >= 3 ? 448 : 256);
   if (!a->encoder || channels > 6 || latency > UINT_MAX / 1000 ||
       snd_pcm_open(&a->pcm, name, SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK
          | SND_PCM_NO_AUTO_RESAMPLE | SND_PCM_NO_AUTO_CHANNELS | SND_PCM_NO_AUTO_FORMAT) < 0 ||
       snd_pcm_set_params(a->pcm, SND_PCM_FORMAT_S16_LE, SND_PCM_ACCESS_RW_INTERLEAVED,
          2, 48000, 0, (latency < 64 ? 64 : latency) * 1000) < 0 ||
       snd_pcm_get_params(a->pcm, &a->capacity, &period) < 0 || a->capacity < ALSA_AC3_FRAMES)
   {
      RARCH_ERR("[ALSA AC-3] Could not configure %s for the 48 kHz digital carrier.\n", name);
      alsa_ac3_free(a);
      return NULL;
   }
   {
      snd_pcm_sw_params_t *sw;
      snd_pcm_sw_params_alloca(&sw);
      if (snd_pcm_sw_params_current(a->pcm, sw) < 0 ||
          snd_pcm_sw_params_set_start_threshold(a->pcm, sw, ALSA_AC3_FRAMES) < 0 ||
          snd_pcm_sw_params(a->pcm, sw) < 0)
      {
         alsa_ac3_free(a);
         return NULL;
      }
   }
   retro_atomic_int_init(&a->buffered, 0);
   if (new_rate)
      *new_rate = 48000;
   return a;
}

/* Return positive once the whole burst is queued, zero under backpressure.
 * A prepare discards the old carrier fragment: restart at the preamble. */
static int alsa_ac3_flush(alsa_ac3_t *a)
{
   unsigned retries = 0;
   while (a->pending)
   {
      snd_pcm_sframes_t n = snd_pcm_writei(a->pcm,
            a->burst + (ALSA_AC3_FRAMES - a->pending) * 4, a->pending);
      if (n > 0)
      {
         a->pending -= (unsigned)n;
         retries = 0;
         continue;
      }
      if (retries++ >= 3)
         return 0;
      if (!n || n == -EAGAIN)
      {
         if (a->nonblock)
            return 0;
         n = snd_pcm_wait(a->pcm, 100);
         if (!n)
            return 0;
         if (n > 0)
            continue;
      }
      if (n == -EINTR)
         continue;
      if ((n != -EPIPE && n != -ESTRPIPE) || snd_pcm_prepare(a->pcm) < 0)
         return -1;
      a->pending = ALSA_AC3_FRAMES;
   }
   return 1;
}

static ssize_t alsa_ac3_write(void *data, const void *buf, size_t len)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   const uint8_t *src = (const uint8_t*)buf;
   size_t done = 0;
   int rc = 1;
   while (!a->paused)
   {
      const float *pcm = a->input;
      size_t take, bytes;
      if (a->pending && (rc = alsa_ac3_flush(a)) <= 0)
         break;
      take = (len - done) / a->stride;
      if (!take)
         break;
      if (take > ALSA_AC3_FRAMES - a->fill)
         take = ALSA_AC3_FRAMES - a->fill;
      bytes = take * a->stride;
      if (take == ALSA_AC3_FRAMES && !((uintptr_t)(src + done) % sizeof(float)))
         pcm = (const float*)(src + done);
      else if (src + done != (uint8_t*)a->input + a->fill * a->stride)
         memcpy((uint8_t*)a->input + a->fill * a->stride, src + done, bytes);
      a->fill += (unsigned)take;
      if (a->fill == ALSA_AC3_FRAMES)
      {
         size_t n = rac3_encode_frame(a->encoder, pcm, a->encoded, sizeof(a->encoded));
         a->fill = 0;
         if (!n || !iec61937_wrap_ac3(a->encoded, n, 0, a->burst, sizeof(a->burst)))
         {
            rc = -1;
            break;
         }
         a->pending = ALSA_AC3_FRAMES;
      }
      done += bytes;
   }
   retro_atomic_store_release_int(&a->buffered, a->pending ? -(int)a->pending : (int)a->fill);
   return !done && rc < 0 ? -1 : (ssize_t)done;
}

static bool alsa_ac3_stop(void *data)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   if (!a->paused && snd_pcm_drop(a->pcm) < 0)
      return false;
   a->paused = true;
   a->fill = a->pending = 0;
   retro_atomic_store_release_int(&a->buffered, 0);
   return true;
}

static bool alsa_ac3_start(void *data, bool shutdown)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   (void)shutdown;
   if (a->paused && snd_pcm_prepare(a->pcm) < 0)
      return false;
   a->paused = false;
   return true;
}

/* Each complete carrier burst frees the gather buffer for another
 * input block. A short carrier write leaves that buffer unavailable
 * to the next write until the pending burst has drained. */
static size_t alsa_ac3_input_frames(size_t carrier_room)
{
   return carrier_room - carrier_room % ALSA_AC3_FRAMES + ALSA_AC3_FRAMES;
}

static size_t alsa_ac3_avail(void *data)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   snd_pcm_sframes_t n = snd_pcm_avail_update(a->pcm);
   int buffered = retro_atomic_load_acquire_int(&a->buffered);
   if (n == -EPIPE || n == -ESTRPIPE)
   {
      n = a->capacity;
      if (buffered < 0)
         buffered = -ALSA_AC3_FRAMES; /* recovery restarts at the preamble */
   }
   else if (n < 0)
      return 0;
   else if ((snd_pcm_uframes_t)n > a->capacity)
      n = a->capacity;
   if (buffered < 0)
   {
      if (n < -buffered)
         return 0;
      n += buffered;
      buffered = 0;
   }
   return (alsa_ac3_input_frames((size_t)n) - buffered) * a->stride;
}

static size_t alsa_ac3_capacity(void *data)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   return alsa_ac3_input_frames(a->capacity) * a->stride;
}

static size_t alsa_ac3_wait(void *data, size_t len)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   size_t avail;
   if (a->paused)
      return 0;
   /* The device writer also drives a short carrier transfer to completion
    * when the frontend waits before its next PCM submission. */
   if (a->pending)
   {
      int rc = alsa_ac3_flush(a);
      retro_atomic_store_release_int(&a->buffered, -(int)a->pending);
      if (rc <= 0)
         return 0;
   }
   avail = alsa_ac3_avail(a);
   if (avail < len && !a->nonblock)
   {
      snd_pcm_wait(a->pcm, 100);
      avail = alsa_ac3_avail(a);
   }
   return avail;
}

static size_t alsa_ac3_begin(void *data, size_t len, void **region)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   size_t frames = len / a->stride;
   *region = NULL;
   if (a->paused || a->pending || !frames)
      return 0;
   if (frames > ALSA_AC3_FRAMES - a->fill)
      frames = ALSA_AC3_FRAMES - a->fill;
   *region = (uint8_t*)a->input + a->fill * a->stride;
   return frames * a->stride;
}

static ssize_t alsa_ac3_end(void *data, size_t len)
{
   alsa_ac3_t *a = (alsa_ac3_t*)data;
   if (!len)
      return 0;
   return alsa_ac3_write(a, (uint8_t*)a->input + a->fill * a->stride, len);
}

static bool alsa_ac3_alive(void *data) { return !((alsa_ac3_t*)data)->paused; }
static bool alsa_ac3_float(void *data) { (void)data; return true; }
static uint32_t alsa_ac3_layout(void *data) { return ((alsa_ac3_t*)data)->layout; }
static void alsa_ac3_nonblock(void *data, bool on) { ((alsa_ac3_t*)data)->nonblock = on; }

audio_driver_t audio_alsa_ac3 = {
   alsa_ac3_init, alsa_ac3_write, alsa_ac3_stop, alsa_ac3_start,
   alsa_ac3_alive, alsa_ac3_nonblock, alsa_ac3_free, alsa_ac3_float,
   "alsa_ac3", NULL, NULL, alsa_ac3_avail, alsa_ac3_capacity,
   NULL, alsa_ac3_wait, NULL, NULL, alsa_ac3_layout,
   NULL, NULL, NULL, alsa_ac3_begin, alsa_ac3_end
};
