/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C)      2026 - Rob Loach
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <limits.h>
#include <float.h>

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/retro_eventcount.h>
#endif
#include "../device_list.h"
#include <string/stdstring.h>

#include <SDL3/SDL.h>

#include "../audio_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"

/* SDL3 Audio Driver */

/* Timeout in milliseconds for a blocked playback write to detect a
 * stalled audio device.  Applied per wait; each wake from the stream
 * callback re-arms it, so it bounds continuous silence from the device
 * side.  The capture waits are bounded by the recording device's own
 * period instead - see sdl3_microphone_wait_ms(). */
#define SDL3_AUDIO_STALL_TIMEOUT_MS 256

/* SDL 3.4 takes a buffer into a stream by reference and says when it
 * is done with it, which is what the write_begin/write_end lend needs:
 * the frontend produces into a ring of this driver's, and the ring's
 * span goes into the stream as it is, where SDL_PutAudioStreamData()
 * would copy it into a chunk of its own. */
#if SDL_VERSION_ATLEAST(3, 4, 0)
#define SDL3_AUDIO_HAVE_LEND 1
/* A lent span costs SDL a track of its own - taken from its pool,
 * linked, released through the callback - where a copied write
 * appends into the 4 KiB chunks its queue already has. Below three of
 * those chunks the copy measured as cheap as the lend or cheaper,
 * 5-15% at the 3-8 KiB a video frame's stereo audio comes to; above
 * them the copy spans chunks, SDL copies again to read them back, and
 * the lend measured 5-13% cheaper at 12.5 KiB, 20% at 16 KiB and half
 * the cost at 24 KiB. So a span is lent only past this, and copied in
 * write() otherwise: never more than the copy costs. */
#define SDL3_AUDIO_LEND_MIN_BYTES (3 * 4096)
#endif

/* Context for an audio device. Covered by three different states:
 * 1. Output Driver, used for playback
 * 2. Input Driver, used for recording, like from a microphone
 * 3. Microphone Device, holds the state for each individual microphone */
typedef struct sdl3_audio
{
   SDL_AudioStream *stream; /**< The device stream. */
#ifdef HAVE_THREADS
   /* Notified by the stream callbacks each time the device moves data,
    * and by the removal watch. A waiter registers before it re-checks
    * the stream, so a callback can neither be missed nor be made to
    * wait for the waiter: the device's thread takes no lock. */
   retro_eventcount_t park;
   bool park_init;
#endif
   SDL_AudioSpec spec; /**< The format for the given audio sample. */
   uint32_t layout;    /**< The frontend's mask the stream was opened with. */
   SDL_AtomicU32 devid; /**< The device the stream is bound to. */
   size_t buffer_size; /**< Cap in bytes on queued audio: writes block past it, capture backlog is dropped past it. */
   size_t in_cap; /**< buffer_size converted into input-format bytes; equal to buffer_size outside the write_raw fast path. */
   int raw_rate; /**< Core rate the write_raw fast path set as the stream's input side (int16 stereo); 0 while the input side matches the device spec. */
   int period_frames; /**< Frames the device moves per iteration, as SDL reported at open. The unit the capture waits are bounded in. */
   unsigned latency; /**< The amount of requested latency in milliseconds. */
   float ratio; /**< Frequency ratio currently set on the stream, to skip redundant sets. */
   float gain; /**< Gain currently set on the stream, to skip redundant sets. */
   SDL_AtomicInt device_removed; /**< Becomes true when the stream's device is unplugged; the watch wakes any waiter. */
   bool nonblock; /**< When true, drop samples instead of waiting for the device to clear. */
   bool write_failed; /**< A write failure was logged; the next stay quiet until a reopen. */
   SDL_AtomicInt defunct; /**< True when the device has completely failed. Saves from retrying each frame. */

   /* Frames the device has taken since the stream opened, for the sink
    * rate estimate that drives rate control.
    *
    * This driver reported nothing at all before, so the estimate had
    * only the frontend's own accounting to work from on SDL3. SDL
    * exposes no device clock - there is no position and no timestamp
    * to be had from it - but it does say how much of what was put in
    * is still queued, and what went in less what is still waiting is
    * what the device has taken. That is the shape ALSA uses.
    *
    * Counted in device frames: the write_raw path puts int16 stereo in
    * at the core's rate and lets SDL resample, so its frames are
    * converted by the rate ratio on the way in, the same conversion
    * write_avail() applies to the queue depth.
    *
    * What this does NOT account for is the frequency ratio rate
    * control sets on the stream, which shifts the input-to-output
    * ratio by its own correction - a fraction of a percent. The count
    * is therefore an estimate of the device's consumption and not a
    * reading of it, which is the same standing as the ALSA position
    * and unlike a real device clock. */
   retro_atomic_size_t consumed_frames;
   /* Get callbacks that found the queue short of the device's
    * request, so SDL zero-filled the difference. Counted from init
    * rather than from the stream, the way the frontend reads it: a
    * reopen keeps the count, since a count that went backwards would
    * read as fresh silence to the pipeline and cost it a pass.
    *
    * additional_amount pads the request a little for safety, so a
    * callback landing exactly on the boundary may count without
    * silence played - an upper bound at the edge, on the same
    * estimate standing as consumed_frames. */
   retro_atomic_size_t underruns;
#ifdef SDL3_AUDIO_HAVE_LEND
   /* The lend ring. Spans are lent at lend_pos, in order, and handed
    * to the stream by reference; SDL's release callback counts them
    * back in lend_done once the stream will not read them again, in
    * the order they went in. That is when its reading moves on into
    * the next span, so the span it read last is held even when played
    * out - and read from once more on release, for the resampler's
    * history. lend_pos and lend_put are the writer's alone; lend_done
    * is the only field another thread touches. Allocated once, at
    * init: twice the queue cap, a whole number of frames, so the
    * queue and the span SDL still holds behind it both fit, and no
    * frame is split at the wrap. NULL where the allocation failed,
    * which leaves the copy in write(). */
   uint8_t *lend_ring_buf;
   size_t lend_ring_cap;
   size_t lend_pos;
   size_t lend_put;
   /* Spans this size or smaller are not lent: see
    * SDL3_AUDIO_LEND_MIN_BYTES. */
   size_t lend_min_bytes;
   retro_atomic_size_t lend_done;
#endif
} sdl3_audio_t;

/**
 * Event callback for SDL_EVENT_AUDIO_DEVICE_REMOVED and _ADDED.
 *
 * Matches on the stream's logical device id, so it only fires for
 * streams bound to an explicitly selected device: SDL never sends
 * REMOVED for a logical device opened as the system default - it
 * parks that on a zombie device and migrates it to new hardware
 * itself.  The reopen path therefore cannot fight SDL's migration.
 */
static bool SDLCALL sdl3_audio_device_removed_watch(void *userdata, SDL_Event *event)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)userdata;

   if (   event->type == SDL_EVENT_AUDIO_DEVICE_REMOVED
       && event->adevice.which == SDL_GetAtomicU32(&sdl->devid))
   {
      RARCH_WARN("[SDL3 audio] Audio %s device was removed.\n",
            event->adevice.recording ? "input" : "output");
      SDL_SetAtomicInt(&sdl->device_removed, 1);
#ifdef HAVE_THREADS
      retro_eventcount_notify(&sdl->park);
#endif
   }
   else if (event->type == SDL_EVENT_AUDIO_DEVICE_ADDED
       && !event->adevice.recording
       && SDL_GetAtomicInt(&sdl->defunct))
   {
      RARCH_LOG("[SDL3 audio] A playback device appeared, retrying audio output.\n");
      SDL_SetAtomicInt(&sdl->defunct, 0);
   }
   return true;
}

/**
 * Looks up an audio device by name, returning the default
 * device ID if the name is empty or not found.
 */
static SDL_AudioDeviceID sdl3_audio_find_device(const char *device, bool recording)
{
   int i;
   bool found = false;
   int count = 0;
   SDL_AudioDeviceID *devices = NULL;
   SDL_AudioDeviceID devid = recording
      ? SDL_AUDIO_DEVICE_DEFAULT_RECORDING
      : SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;

   if (string_is_empty(device))
      return devid;

   devices = recording
      ? SDL_GetAudioRecordingDevices(&count)
      : SDL_GetAudioPlaybackDevices(&count);

   if (!devices)
   {
      RARCH_WARN("[SDL3 audio] Failed to enumerate %s devices: %s.\n",
            recording ? "recording" : "playback", SDL_GetError());
      return devid;
   }

   for (i = 0; i < count; i++)
   {
      if (string_is_equal(SDL_GetAudioDeviceName(devices[i]), device))
      {
         devid = devices[i];
         found = true;
         break;
      }
   }
   SDL_free(devices);

   if (!found)
      RARCH_WARN("[SDL3 audio] Requested %s device \"%s\" not found, using the default device.\n",
            recording ? "recording" : "playback", device);

   return devid;
}

/**
 * Builds a list of strings from the available audio devices.
 *
 * @param recording Whether or not to grab recording devices, or
 *   just playback.
 * @return The list of audio device names, which must be freed with
 *   \c audio_device_list_free() when complete.
 */
static struct audio_device_list *sdl3_audio_device_list(bool recording)
{
   int i;
   int count = 0;
   SDL_AudioDeviceID *devices = NULL;
   struct audio_device_list *sl = audio_device_list_new();

   if (!sl)
      return NULL;

   devices = recording
      ? SDL_GetAudioRecordingDevices(&count)
      : SDL_GetAudioPlaybackDevices(&count);

   if (devices)
   {
      for (i = 0; i < count; i++)
      {
         const char *name = SDL_GetAudioDeviceName(devices[i]);
         if (name)
            audio_device_list_append(sl, name, 0);
      }
      SDL_free(devices);
   }

   return sl;
}

/**
 * Opens the given audio device, paused.
 *
 * It is configured to match native hardware rates to avoid
 * resampling, and sets low-latency buffer periods.
 */
static SDL_AudioDeviceID sdl3_audio_open_device(const char *device,
      bool recording, unsigned rate, unsigned latency, int channels,
      SDL_AudioSpec *spec, int *period_frames)
{
   int frames;
   char frames_str[16];
   const char *device_name = NULL;
   SDL_AudioDeviceID logdev = 0;
   SDL_AudioSpec device_spec = {0};
   int device_sample_frames = 0;
   SDL_AudioDeviceID devid = sdl3_audio_find_device(device, recording);
   settings_t *settings = config_get_ptr();

   if (!SDL_GetAudioDeviceFormat(devid, &device_spec, &device_sample_frames) || device_spec.freq <= 0)
      device_spec.freq = rate;

   /* Aim for a device period of a quarter of the requested latency. */
   frames = (int)((uint64_t)device_spec.freq * latency / 4000);
   if (frames < 1)
      frames = 1;
   snprintf(frames_str, sizeof(frames_str), "%d", frames);
   SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames_str);

   spec->freq = device_spec.freq;
   /* SDL3 converts the format transparently if needed. */
   spec->format = (settings->uints.audio_format_negotiation
         == AUDIO_FORMAT_NEGOTIATION_INT16)
         ? SDL_AUDIO_S16 : SDL_AUDIO_F32;
   spec->channels = channels;

   logdev = SDL_OpenAudioDevice(devid, spec);

   /* Audio hints are global, so clear it now that we've used it. */
   SDL_ResetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
   if (!logdev)
   {
      RARCH_ERR("[SDL3 audio] failed to open SDL audio %s device: %s.\n",
            recording ? "input" : "output", SDL_GetError());
      return 0;
   }
   SDL_PauseAudioDevice(logdev);

   /* Retrieve the device information to set the period_frames. */
   if (!SDL_GetAudioDeviceFormat(logdev, &device_spec,
         &device_sample_frames))
      device_sample_frames = frames;
   *period_frames = device_sample_frames;

   device_name = SDL_GetAudioDeviceName(devid);
   RARCH_DBG("[SDL3 audio] Opened %s device \"%s\": "
         "%u-bit %s, requested %u Hz / %d frame periods, "
         "received %d Hz / %d frame periods.\n",
         recording ? "input" : "output",
         device_name ? device_name : "(default)",
         SDL_AUDIO_BITSIZE(spec->format),
         SDL_AUDIO_ISFLOAT(spec->format) ? "floating-point" : "integer",
         rate, frames, spec->freq, device_sample_frames);

   return logdev;
}

/**
 * Opens the given audio device with a stream bound to it. Not a
 * device stream: the stream outlives a lost device, rebound to
 * another, so a thread querying it never finds it freed.
 */
static SDL_AudioStream *sdl3_audio_open_stream(const char *device,
      bool recording, unsigned rate, unsigned latency, int channels,
      SDL_AudioSpec *spec, int *period_frames)
{
   SDL_AudioStream *stream = NULL;
   SDL_AudioDeviceID logdev = sdl3_audio_open_device(device, recording,
         rate, latency, channels, spec, period_frames);

   if (!logdev)
      return NULL;

   if (     !(stream = SDL_CreateAudioStream(spec, spec))
         || !SDL_BindAudioStream(logdev, stream))
   {
      RARCH_ERR("[SDL3 audio] failed to bind SDL audio %s stream: %s.\n",
            recording ? "input" : "output", SDL_GetError());
      if (stream)
         SDL_DestroyAudioStream(stream);
      SDL_CloseAudioDevice(logdev);
      return NULL;
   }

   return stream;
}

/**
 * Device thread callback which wakes blocked reads/writes when
 * queue space becomes available.
 */
static void SDLCALL sdl3_audio_stream_cb(void *userdata,
      SDL_AudioStream *stream, int additional_amount, int total_amount)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)userdata;

   (void)stream;
   (void)additional_amount;
   (void)total_amount;

#ifdef HAVE_THREADS
   retro_eventcount_notify(&sdl->park);
#else
   (void)sdl;
#endif
}

/**
 * Get callback for the output stream: counts the periods the device
 * zero-filled for want of audio, then wakes blocked writers.
 *
 * The count belongs here rather than in the wake itself, which the
 * capture stream shares: a put callback carries the data the device
 * just delivered in additional_amount, and a microphone delivering
 * audio is the opposite of the device going short.
 */
static void SDLCALL sdl3_audio_out_stream_cb(void *userdata,
      SDL_AudioStream *stream, int additional_amount, int total_amount)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)userdata;

   if (additional_amount > 0)
      retro_atomic_fetch_add_size(&sdl->underruns, 1);
   sdl3_audio_stream_cb(userdata, stream, additional_amount, total_amount);
}

/* What a wait is for. Evaluated by the waiter itself, before and
 * after it registers, so it is a switch rather than a callback. */
enum sdl3_audio_park_for
{
   SDL3_PARK_QUEUE_ROOM = 0, /* need input-format bytes below cap */
   SDL3_PARK_WRITABLE,       /* write_avail() reaches need */
   SDL3_PARK_READABLE        /* the capture stream holds need bytes */
};

static size_t sdl3_audio_write_avail(void *data);
static bool sdl3_audio_stream_ok(sdl3_audio_t *sdl);

static bool sdl3_audio_ready(sdl3_audio_t *ctx,
      enum sdl3_audio_park_for what, size_t need, size_t cap)
{
   int n;
   if (SDL_GetAtomicInt(&ctx->device_removed))
      return true;
   switch (what)
   {
      case SDL3_PARK_QUEUE_ROOM:
         n = SDL_GetAudioStreamQueued(ctx->stream);
         return n < 0 || ((size_t)n < cap && cap - (size_t)n >= need);
      case SDL3_PARK_WRITABLE:
         return sdl3_audio_write_avail(ctx) >= need;
      case SDL3_PARK_READABLE:
         n = SDL_GetAudioStreamAvailable(ctx->stream);
         return n < 0 || (size_t)n >= need;
   }
   return true;
}

/**
 * Sleeps until the stream is ready for what the caller wants, the
 * device is removed, or the device moves data at all, whichever is
 * first; callers loop and look again.
 *
 * @param timeout_ms How long this one wait may block, in milliseconds.
 * @return False if the device stalls/stops moving data (to report short count).
 */
static bool sdl3_audio_wait_for_device(sdl3_audio_t *ctx,
      enum sdl3_audio_park_for what, size_t need, size_t cap, int timeout_ms)
{
#ifdef HAVE_THREADS
   int key;
   if (sdl3_audio_ready(ctx, what, need, cap))
      return true;
   key = retro_eventcount_prepare_wait(&ctx->park);
   if (sdl3_audio_ready(ctx, what, need, cap))
   {
      retro_eventcount_cancel_wait(&ctx->park);
      return true;
   }
   return retro_eventcount_commit_wait_timeout(&ctx->park, key,
         (int64_t)timeout_ms * 1000);
#else
   /* No eventcount without threads: look again each millisecond. */
   Uint64 start = SDL_GetTicks();
   while (!sdl3_audio_ready(ctx, what, need, cap))
   {
      if (SDL_GetTicks() - start >= (Uint64)timeout_ms)
         return false;
      SDL_Delay(1);
   }
   return true;
#endif
}

/**
 * Releases a context's removal watch, stream, and wake signalling.
 */
static void sdl3_audio_destroy_context(sdl3_audio_t *ctx)
{
   /* Stop the watch and the callbacks from touching the park before
    * tearing it down. */
   SDL_RemoveEventWatch(sdl3_audio_device_removed_watch, ctx);

   if (ctx->stream)
   {
      SDL_AudioDeviceID logdev = SDL_GetAudioStreamDevice(ctx->stream);
      SDL_DestroyAudioStream(ctx->stream);
      if (logdev)
         SDL_CloseAudioDevice(logdev);
   }
#ifdef HAVE_THREADS
   if (ctx->park_init)
      retro_eventcount_free(&ctx->park);
   ctx->park_init = false;
#endif
}

static void sdl3_audio_free(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;

   if (sdl)
   {
      /* The stream goes first: destroying it releases every lent
       * span still queued, through the callback, which reads sdl */
      sdl3_audio_destroy_context(sdl);
#ifdef SDL3_AUDIO_HAVE_LEND
      free(sdl->lend_ring_buf);
#endif
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
   }
   free(sdl);
}

/**
 * Prepares a new output stream.
 *
 * Publishes the device id for the removal watch, binds the wake
 * callback, resets write_raw state, prefills silence for latency
 * cushioning, and starts playback.  Removal/wake flags are owned
 * by the callers: init starts from the zeroed allocation and the
 * reopen path re-arms after this returns.
 */
static void sdl3_audio_prime_stream(sdl3_audio_t *sdl)
{
   void *tmp;

   SDL_SetAtomicU32(&sdl->devid, SDL_GetAudioStreamDevice(sdl->stream));
   SDL_SetAudioStreamGetCallback(sdl->stream, sdl3_audio_out_stream_cb, sdl);

   /* A reopen keeps the stream, and with it the raw path's controls. */
   SDL_SetAudioStreamFrequencyRatio(sdl->stream, 1.0f);
   SDL_SetAudioStreamGain(sdl->stream, 1.0f);
   sdl->write_failed = false;
   sdl->raw_rate = 0;
   sdl->in_cap = sdl->buffer_size;
   sdl->ratio = 1.0f;
   sdl->gain = 1.0f;
   retro_atomic_size_init(&sdl->consumed_frames, 0);

   if ((tmp = calloc(1, sdl->buffer_size)))
   {
      if (SDL_PutAudioStreamData(sdl->stream, tmp, (int)sdl->buffer_size))
      {
         /* The priming silence counts too: it is queued like anything
          * else, and leaving it out of what went in while it sits in
          * what is still queued would hold the count at zero until it
          * had drained, and short by that much for ever after. */
         size_t fb = SDL_AUDIO_FRAMESIZE(sdl->spec);
         if (fb)
            retro_atomic_fetch_add_size(&sdl->consumed_frames,
                  sdl->buffer_size / fb);
      }
      free(tmp);
   }

   SDL_ResumeAudioStreamDevice(sdl->stream);
}

static void *sdl3_audio_init(const char *device,
      unsigned rate, unsigned latency,
       unsigned *new_rate)
{
   size_t frame_size, min_size;
   int device_sample_frames = 0;
   sdl3_audio_t *sdl = NULL;

   if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
   {
      RARCH_ERR("[SDL3 audio] Failed to initialize audio subsystem: %s.\n", SDL_GetError());
      return NULL;
   }

   if (!(sdl = (sdl3_audio_t*)calloc(1, sizeof(*sdl))))
   {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      return NULL;
   }

#ifdef HAVE_THREADS
   if (!(sdl->park_init = retro_eventcount_init(&sdl->park)))
      goto error;
#endif

   /* The layout the frontend asked for, opened as its channel count
    * only when the device itself has that many: SDL would otherwise
    * fold the channels back to the device's count on its own, and
    * the frontend's stereo mix is the better source for a stereo
    * device than an upmix of it folded again. SDL's channel order is
    * the WAV order - FL FR FC LFE BL BR (SL SR) - which is the
    * frontend's mask order with the rear pair at the back, so what is
    * reported names the back pair for 4, 6 and 8 channels. */
   {
      uint32_t want     = audio_driver_requested_layout();
      unsigned channels = audio_layout_channels(want);
      SDL_AudioSpec dev = {0};
      int dev_frames    = 0;
      sdl->layout       = AUDIO_LAYOUT_STEREO;
      if (channels > 2)
      {
         SDL_AudioDeviceID id = sdl3_audio_find_device(device, false);
         if (!SDL_GetAudioDeviceFormat(id, &dev, &dev_frames) || dev.channels < (int)channels)
         {
            RARCH_LOG("[SDL3 audio] The device has %d channels; layout 0x%03x asked for %u, opening stereo.\n",
                  dev.channels, want, channels);
            channels = 2;
         }
      }
      if (channels == 8)
         sdl->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY
               | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT | AUDIO_SPEAKER_SIDE_LEFT | AUDIO_SPEAKER_SIDE_RIGHT;
      else if (channels == 6)
         sdl->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY
               | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT;
      else if (channels == 4)
         sdl->layout = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_BACK_LEFT | AUDIO_SPEAKER_BACK_RIGHT;
      else
         channels    = 2;
      if (!(sdl->stream = sdl3_audio_open_stream(device, false, rate, latency,
            (int)channels, &sdl->spec, &device_sample_frames)))
      {
         if (channels == 2)
            goto error;
         RARCH_WARN("[SDL3 audio] The device would not open with %u channels; opening stereo.\n", channels);
         sdl->layout = AUDIO_LAYOUT_STEREO;
         if (!(sdl->stream = sdl3_audio_open_stream(device, false, rate, latency,
               2, &sdl->spec, &device_sample_frames)))
            goto error;
      }
      if (sdl->layout != AUDIO_LAYOUT_STEREO)
         RARCH_LOG("[SDL3 audio] Opened %u channels, layout 0x%03x.\n", channels, sdl->layout);
   }

   sdl->latency       = latency;
   sdl->period_frames = device_sample_frames;

   /* Buffer the requested latency's worth of audio. */
   frame_size = SDL_AUDIO_FRAMESIZE(sdl->spec);
   sdl->buffer_size = (size_t)((uint64_t)sdl->spec.freq * latency / 1000) * frame_size;
   min_size = (size_t)(2 * device_sample_frames) * frame_size;
   if (sdl->buffer_size < min_size)
      sdl->buffer_size = min_size;

   *new_rate = sdl->spec.freq;

   RARCH_LOG("[SDL3 audio] Requested %u ms latency for output device, using %d ms.\n",
         latency,
         (int)((sdl->buffer_size / frame_size + device_sample_frames)
            * 1000 / sdl->spec.freq));

   /* Since init, not since the stream: a reopen keeps the count. */
   retro_atomic_size_init(&sdl->underruns, 0);

#ifdef SDL3_AUDIO_HAVE_LEND
   /* Up front, never during play; the cap is fixed for the driver's
    * life, a reopen included. */
   sdl->lend_ring_cap = sdl->buffer_size * 2;
   sdl->lend_ring_buf = (uint8_t*)malloc(sdl->lend_ring_cap);
   sdl->lend_min_bytes = SDL3_AUDIO_LEND_MIN_BYTES;
   retro_atomic_size_init(&sdl->lend_done, 0);
#endif

   /* Publish the device id and register the watch before priming
    * so an unplug during setup is caught. */
   SDL_SetAtomicU32(&sdl->devid, SDL_GetAudioStreamDevice(sdl->stream));
   SDL_AddEventWatch(sdl3_audio_device_removed_watch, sdl);
   sdl3_audio_prime_stream(sdl);

   return sdl;

error:
   sdl3_audio_free(sdl);
   return NULL;
}

/* What the device has taken: everything put in, less what is still
 * queued behind it. See the note on consumed_frames - an estimate of
 * the device's consumption, not a clock read off it, which is why it
 * is reported through frames_consumed() and there is no
 * device_clock_ppm() beside it. */
static size_t sdl3_audio_frames_consumed(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   int           queued;
   size_t        put, waiting, frame_bytes;

   if (!sdl || !sdl->stream)
      return 0;

   put    = retro_atomic_load_acquire_size(&sdl->consumed_frames);
   queued = SDL_GetAudioStreamQueued(sdl->stream);
   if (queued <= 0)
      return put;

   /* SDL counts the queue in the stream's input format, which is the
    * core's on the raw path and the device's otherwise. */
   frame_bytes = sdl->raw_rate ? (2 * sizeof(int16_t))
                               : SDL_AUDIO_FRAMESIZE(sdl->spec);
   if (!frame_bytes)
      return put;
   waiting = (size_t)queued / frame_bytes;
   if (sdl->raw_rate && sdl->spec.freq)
      waiting = (size_t)((uint64_t)waiting * (unsigned)sdl->spec.freq
            / (unsigned)sdl->raw_rate);

   return (waiting < put) ? put - waiting : 0;
}

/* SDL finishes a device's removal, and sends its events, from the
 * main thread's event pump. Without an SDL3 window nothing else pumps. */
static void sdl3_audio_pump_events(void)
{
   /* write_avail() runs several times a frame; a removal noticed a
    * few milliseconds late costs nothing. */
   static Uint64 last_ns = 0;
   Uint64 now_ns;

   if (SDL_WasInit(SDL_INIT_VIDEO) || !SDL_IsMainThread())
      return;
   now_ns = SDL_GetTicksNS();
   if (last_ns && now_ns - last_ns < 4 * SDL_NS_PER_MS)
      return;
   last_ns = now_ns;
   SDL_PumpEvents();
   /* The watch has seen them; nothing else reads them */
   SDL_FlushEvents(SDL_EVENT_TERMINATING, SDL_EVENT_SYSTEM_THEME_CHANGED);
   SDL_FlushEvents(SDL_EVENT_AUDIO_DEVICE_ADDED,
         SDL_EVENT_AUDIO_DEVICE_FORMAT_CHANGED);
}

static size_t sdl3_audio_write_avail(void *data)
{
   int queued;
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;

   if (!sdl)
      return 0;

   sdl3_audio_pump_events();

   queued = SDL_GetAudioStreamQueued(sdl->stream);
   if (queued < 0)
      return 0;

   /* Convert SDL's stream-format byte count to device-rate bytes,
    * matching the expected units during write_raw. */
   if (sdl->raw_rate)
      queued = (int)((uint64_t)((size_t)queued / (2 * sizeof(int16_t)))
            * (unsigned)sdl->spec.freq / (unsigned)sdl->raw_rate
            * SDL_AUDIO_FRAMESIZE(sdl->spec));

   if ((size_t)queued >= sdl->buffer_size)
      return 0;
   return sdl->buffer_size - (size_t)queued;
}

/* Sleep until the stream callback reports the device moved data, until
 * at least len bytes fit below the queue cap, len capped at half the
 * cap so the wait always ends. Returns the free space then, or 0 when
 * the device has been removed or has stopped moving data. */
static size_t sdl3_audio_wait_writable(void *data, size_t len)
{
   size_t avail;
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   /* Each wait ends on a timeout; this ends the loop when the device
    * keeps moving data but never frees enough. */
   int laps = 8;

   if (len > sdl->buffer_size / 2)
      len = sdl->buffer_size / 2;

   for (;;)
   {
      /* The threaded pipeline writes only after this reports room,
       * so the reopen write() would do has to happen here. */
      if (     SDL_GetAtomicInt(&sdl->device_removed)
            && !sdl3_audio_stream_ok(sdl))
         break;
      avail = sdl3_audio_write_avail(sdl);
      if (avail >= len)
         return avail;
      if (--laps < 0)
         break;
      if (!sdl3_audio_wait_for_device(sdl, SDL3_PARK_WRITABLE, len, 0,
               SDL3_AUDIO_STALL_TIMEOUT_MS))
         break;
   }
   return 0;
}

/**
 * Attempts to reopen a lost audio device.
 *
 * @return True when writes may proceed on the new stream.
 */
static bool sdl3_audio_reopen_default(sdl3_audio_t *sdl)
{
   SDL_AudioSpec spec = {0};
   int device_sample_frames = 0;
   SDL_AudioDeviceID old = SDL_GetAudioStreamDevice(sdl->stream);
   SDL_AudioDeviceID logdev;

   RARCH_WARN("[SDL3 audio] Reopening output on the default device.\n");

   /* The stream itself is kept: write_avail() may be reading it on
    * the main thread. Only its device changes. */
   SDL_UnbindAudioStream(sdl->stream);
   if (old)
      SDL_CloseAudioDevice(old);
   SDL_ClearAudioStream(sdl->stream);

   logdev = sdl3_audio_open_device(NULL, false, (unsigned)sdl->spec.freq,
         sdl->latency, 2, &spec, &device_sample_frames);
   if (     logdev
         && (  !SDL_SetAudioStreamFormat(sdl->stream, &sdl->spec, NULL)
            || !SDL_BindAudioStream(logdev, sdl->stream)))
   {
      SDL_CloseAudioDevice(logdev);
      logdev = 0;
   }

   if (!logdev)
   {
      RARCH_ERR("[SDL3 audio] Failed to reopen on the default device, waiting for one to be added.\n");
      SDL_SetAtomicInt(&sdl->defunct, 1);
      return false;
   }

   sdl->period_frames = device_sample_frames;
   sdl3_audio_prime_stream(sdl);

   /* Re-arm removal tracking now that prime published the new
    * device id.  The new stream is opened on the default device,
    * which never receives REMOVED (SDL migrates it instead), so
    * nothing can race this clear. */
   SDL_SetAtomicInt(&sdl->device_removed, 0);
   return true;
}

/**
 * Checks whether or not the given audio stream is okay, and attempts
 * to reopen it if it was removed.
 *
 * @return False when writing is impossible and the device is gone.
 */
static bool sdl3_audio_stream_ok(sdl3_audio_t *sdl)
{
   sdl3_audio_pump_events();
   if (SDL_GetAtomicInt(&sdl->defunct))
      return false;
   if (SDL_GetAtomicInt(&sdl->device_removed))
      return sdl3_audio_reopen_default(sdl);
   return true;
}

/* Writes run every frame: a stream that keeps failing is said once. */
static void sdl3_audio_write_error(sdl3_audio_t *sdl, const char *what)
{
   if (sdl->write_failed)
      return;
   sdl->write_failed = true;
   RARCH_ERR("[SDL3 audio] Failed to %s: %s.\n", what, SDL_GetError());
}

/**
 * Queues frame-aligned data up to the given cap.
 *
 * Returns a short count if nonblocking, or waits until drained/timed out.
 *
 * @return The number of bytes queued, or -1 when the first write failed.
 */
static ssize_t sdl3_audio_queue(sdl3_audio_t *sdl, const void *s,
      size_t len, size_t cap, size_t frame_size)
{
   size_t size = 0;

   while (size < len)
   {
      int queued;
      size_t avail;

      /* The device is gone; drop the rest and let the next write
       * reopen on the default device. */
      if (SDL_GetAtomicInt(&sdl->device_removed))
         break;

      queued = SDL_GetAudioStreamQueued(sdl->stream);
      if (queued < 0)
         return size ? (ssize_t)size : -1;
      avail  = ((size_t)queued >= cap)
            ? 0 : cap - (size_t)queued;

      /* SDL accepts an int byte count. Only queue whole input frames. */
      if (avail > INT_MAX) avail = INT_MAX;
      avail -= avail % frame_size;

      if (avail == 0)
      {
         /* When the queue is full, and we can't wait on the
          * process for the queue to clear a bit, we're unable
          * to do anything, so skip the rest. */
         if (sdl->nonblock)
            break;

         /* Wait until the get callback is hit and there is space
          * available in the buffer to write. */
         if (!sdl3_audio_wait_for_device(sdl, SDL3_PARK_QUEUE_ROOM,
                  frame_size, cap, SDL3_AUDIO_STALL_TIMEOUT_MS))
            break;
      }
      else
      {
         /* Add as many samples as we are able to without hitting
          * the maximum limit. */
         size_t write_amt = MIN(len - size, avail);
         if (!SDL_PutAudioStreamData(sdl->stream, (const char*)s + size, (int)write_amt))
         {
            sdl3_audio_write_error(sdl, "write to audio stream");
            if (size == 0)
               return -1;
            break;
         }
         size += write_amt;
         /* In device frames, so the raw path's core-rate input is
          * converted the way write_avail() converts the queue. */
         if (frame_size)
         {
            size_t f = write_amt / frame_size;
            if (sdl->raw_rate && sdl->spec.freq)
               f = (size_t)((uint64_t)f * (unsigned)sdl->spec.freq
                     / (unsigned)sdl->raw_rate);
            retro_atomic_fetch_add_size(&sdl->consumed_frames, f);
         }
      }
   }

   return (ssize_t)size;
}

/* Cache only controls SDL accepted, including partially successful changes. */
static bool sdl3_audio_set_controls(sdl3_audio_t *sdl, float ratio, float gain)
{
   if (ratio != sdl->ratio)
   {
      if (!SDL_SetAudioStreamFrequencyRatio(sdl->stream, ratio)) return false;
      sdl->ratio = ratio;
   }
   if (gain != sdl->gain)
   {
      if (!SDL_SetAudioStreamGain(sdl->stream, gain)) return false;
      sdl->gain = gain;
   }
   return true;
}

static ssize_t sdl3_audio_write(void *data, const void *s, size_t len)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;

   if (!sdl || !sdl3_audio_stream_ok(sdl))
      return -1;

   /* Reset stream format and SDL rate/gain to defaults when exiting
    * write_raw. */
   if (sdl->raw_rate)
   {
      if (!sdl3_audio_set_controls(sdl, 1.0f, 1.0f)) return -1;
      if (!SDL_SetAudioStreamFormat(sdl->stream, &sdl->spec, NULL))
      {
         sdl3_audio_write_error(sdl, "restore stream format");
         return -1;
      }
      sdl->raw_rate = 0;
      sdl->in_cap = sdl->buffer_size;
      sdl->ratio = 1.0f;
      sdl->gain = 1.0f;
   }

   return sdl3_audio_queue(sdl, s, len, sdl->buffer_size, SDL_AUDIO_FRAMESIZE(sdl->spec));
}

/**
 * Bypass RetroArch resampling, send int16 stereo directly to SDL.
 * Returns input frames queued, not output frames produced or played.
 */
static ssize_t sdl3_audio_write_raw(void *data, const int16_t *samples,
      size_t frames, unsigned input_rate, double rate_adjust, float volume)
{
   ssize_t size;
   float ratio;
   const size_t frame_size = 2 * sizeof(int16_t);
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;

   if (!frames) return 0;
   if (!sdl || !samples || !input_rate || input_rate > INT_MAX
         || frames > (size_t)PTRDIFF_MAX / frame_size
         /* SDL supports a frequency ratio of 0.01..100. Check before
          * inversion/narrowing, including NaN, infinity and tiny values. */
         || !(rate_adjust >= 0.01 && rate_adjust <= 100.0)
         || !(volume >= 0.0f && volume <= FLT_MAX))
      return -1;
   ratio = (float)(1.0 / rate_adjust);
   if (!sdl3_audio_stream_ok(sdl))
      return -1;

   /* Set stream input to core-rate int16 stereo and reconfigure
    * only if sample rate changes */
   if (sdl->raw_rate != (int)input_rate)
   {
      SDL_AudioSpec in_spec;
      in_spec.format = SDL_AUDIO_S16;
      in_spec.channels = 2;
      in_spec.freq = (int)input_rate;
      if (!SDL_SetAudioStreamFormat(sdl->stream, &in_spec, NULL))
      {
         sdl3_audio_write_error(sdl, "set raw input format");
         return -1;
      }
      sdl->raw_rate = (int)input_rate;

      /* Convert buffer_size to the input rate, matching SDL's queue metrics. */
      sdl->in_cap = (size_t)((uint64_t)(sdl->buffer_size / SDL_AUDIO_FRAMESIZE(sdl->spec))
            * input_rate / (unsigned)sdl->spec.freq) * frame_size;
   }

   if (!sdl3_audio_set_controls(sdl, ratio, volume)) return -1;

   size = sdl3_audio_queue(sdl, samples, frames * frame_size, sdl->in_cap, frame_size);
   if (size < 0)
      return -1;
   return size / (ssize_t)frame_size;
}

#ifdef SDL3_AUDIO_HAVE_LEND
/* SDL is done with a lent span: the stream played it, or was cleared
 * or destroyed with it queued. Runs on SDL's device thread, or on the
 * writer's inside a clear or a destroy; either way only a count. */
static void SDLCALL sdl3_audio_lend_release(void *userdata,
      const void *buf, int buflen)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)userdata;
   (void)buf;
   if (buflen > 0)
      retro_atomic_fetch_add_size(&sdl->lend_done, (size_t)buflen);
}

/* The lend pair: the ring's next span, up to its wrap, within what
 * the stream's queue cap and the ring's own released room allow, and
 * only a span past lend_min_bytes - smaller ones are cheaper copied.
 * Never on the write_raw path - its stream input is the core's
 * format, not the device's - and never for a lost device, whose
 * reopen belongs to write(), which the frontend falls back to. */
static size_t sdl3_audio_write_begin(void *data, size_t len, void **region)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   size_t fb, span, room, held;

   *region = NULL;
   if (     !sdl || !sdl->lend_ring_buf || sdl->raw_rate
         || len <= sdl->lend_min_bytes
         || SDL_GetAtomicInt(&sdl->device_removed)
         || SDL_GetAtomicInt(&sdl->defunct))
      return 0;
   if (!(fb = SDL_AUDIO_FRAMESIZE(sdl->spec)))
      return 0;

   held = sdl->lend_put - retro_atomic_load_acquire_size(&sdl->lend_done);
   span = sdl->lend_ring_cap - sdl->lend_pos;
   if (span > sdl->lend_ring_cap - held)
      span = sdl->lend_ring_cap - held;
   room = sdl3_audio_write_avail(sdl);
   if (span > room)
      span = room;
   if (span > len)
      span = len;
   if (span > INT_MAX)
      span = INT_MAX;
   span -= span % fb;
   if (span <= sdl->lend_min_bytes)
      return 0;
   *region = sdl->lend_ring_buf + sdl->lend_pos;
   return span;
}

static ssize_t sdl3_audio_write_end(void *data, size_t len)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   size_t fb         = SDL_AUDIO_FRAMESIZE(sdl->spec);

   if (fb)
      len -= len % fb;
   if (!len)
      return 0;
   /* A put that fails takes nothing and releases nothing: the ring
    * stays as it was, and the span is lent again next time. */
   if (!SDL_PutAudioStreamDataNoCopy(sdl->stream,
            sdl->lend_ring_buf + sdl->lend_pos, (int)len,
            sdl3_audio_lend_release, sdl))
   {
      sdl3_audio_write_error(sdl, "lend to audio stream");
      return -1;
   }
   /* The release may already have run on the device's thread; only
    * this thread reads the two together, after both are in. */
   sdl->lend_put += len;
   sdl->lend_pos += len;
   if (sdl->lend_pos == sdl->lend_ring_cap)
      sdl->lend_pos = 0;
   retro_atomic_fetch_add_size(&sdl->consumed_frames, len / fb);
   return (ssize_t)len;
}
#endif

static bool sdl3_audio_stop(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (!sdl)
      return false;
   /* No device while a lost one waits for another: nothing to pause */
   return SDL_PauseAudioStreamDevice(sdl->stream)
      || !SDL_GetAudioStreamDevice(sdl->stream);
}

static bool sdl3_audio_alive(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (!sdl)
      return false;
   return !SDL_AudioStreamDevicePaused(sdl->stream);
}

static bool sdl3_audio_start(void *data, bool is_shutdown)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (!sdl)
      return false;
   /* The reopen resumes it once a device is back */
   return SDL_ResumeAudioStreamDevice(sdl->stream)
      || !SDL_GetAudioStreamDevice(sdl->stream);
}

static void sdl3_audio_set_nonblock_state(void *data, bool state)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (sdl)
      sdl->nonblock = state;
}

static uint32_t sdl3_audio_layout(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   return sdl ? sdl->layout : AUDIO_LAYOUT_STEREO;
}

static bool sdl3_audio_use_float(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (!sdl)
      return false;
   return SDL_AUDIO_ISFLOAT(sdl->spec.format) != 0;
}

static size_t sdl3_audio_buffer_size(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   if (!sdl)
      return 0;
   return sdl->buffer_size;
}

static void *sdl3_audio_list_new(void *u)
{
   return sdl3_audio_device_list(false);
}

static void sdl3_audio_list_free(void *u, void *slp)
{
   struct audio_device_list *sl = (struct audio_device_list*)slp;

   if (sl)
      audio_device_list_free(sl);
}

static size_t sdl3_audio_underruns(void *data)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)data;
   return sdl ? retro_atomic_load_acquire_size(&sdl->underruns) : 0;
}

audio_driver_t audio_sdl3 = {
   sdl3_audio_init,
   sdl3_audio_write,
   sdl3_audio_stop,
   sdl3_audio_start,
   sdl3_audio_alive,
   sdl3_audio_set_nonblock_state,
   sdl3_audio_free,
   sdl3_audio_use_float,
   "sdl3",
   sdl3_audio_list_new,
   sdl3_audio_list_free,
   sdl3_audio_write_avail,
   sdl3_audio_buffer_size,
   sdl3_audio_write_raw,
   sdl3_audio_wait_writable,
   sdl3_audio_frames_consumed,
   sdl3_audio_underruns,
   sdl3_audio_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
#ifdef SDL3_AUDIO_HAVE_LEND
   sdl3_audio_write_begin,
   sdl3_audio_write_end
#else
   NULL, /* write_begin */
   NULL  /* write_end */
#endif
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"

/**
 * Stream callback for the microphone to drop stale audio to allow
 * space within the buffer. Past the cap, the oldest frames go down to
 * half of it, the latency asked for, so a stall leaves no lasting lag.
 */
static void SDLCALL sdl3_microphone_stream_cb(void *userdata,
      SDL_AudioStream *stream, int additional_amount, int total_amount)
{
   sdl3_audio_t *mic = (sdl3_audio_t*)userdata;
   int avail         = SDL_GetAudioStreamAvailable(stream);
   int over          = (avail > (int)mic->buffer_size)
         ? avail - (int)(mic->buffer_size / 2) : 0;
   int frame_bytes   = (int)SDL_AUDIO_FRAMESIZE(mic->spec);

   while (over > 0)
   {
      /* Whole frames only, or the read is refused */
      char scratch[1024];
      int  chunk = (over < (int)sizeof(scratch))
            ? over : (int)sizeof(scratch);
      int  got;

      if (frame_bytes > 0)
         chunk -= chunk % frame_bytes;
      if (chunk <= 0)
         break;

      if ((got = SDL_GetAudioStreamData(stream, scratch, chunk)) <= 0)
         break;
      over -= got;
   }

   sdl3_audio_stream_cb(userdata, stream, additional_amount, total_amount);
}

static void *sdl3_microphone_init(void)
{
   sdl3_audio_t *sdl = NULL;

   if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
   {
      RARCH_ERR("[SDL3 audio] Failed to initialize microphone subsystem: %s.\n",
            SDL_GetError());
      return NULL;
   }

   if (!(sdl = (sdl3_audio_t*)calloc(1, sizeof(*sdl))))
   {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      return NULL;
   }
   return sdl;
}

static void sdl3_microphone_free(void *driver_context)
{
   sdl3_audio_t *sdl = (sdl3_audio_t*)driver_context;

   if (sdl)
   {
      SDL_QuitSubSystem(SDL_INIT_AUDIO);
      free(sdl);
   }
}

static void sdl3_microphone_close_mic(void *driver_context, void *mic_context)
{
   sdl3_audio_t *mic = (sdl3_audio_t*)mic_context;

   if (!mic)
      return;

   sdl3_audio_destroy_context(mic);
   RARCH_LOG("[SDL3 audio] Freed microphone.\n");
   free(mic);
}

static void *sdl3_microphone_open_mic(void *driver_context, const char *device,
      unsigned rate, unsigned latency, unsigned *new_rate)
{
   size_t frame_size, min_size;
   int device_sample_frames      = 0;
   sdl3_audio_t *mic = NULL;

   if (!SDL_WasInit(SDL_INIT_AUDIO))
   {
      RARCH_ERR("[SDL3 audio] Attempted to initialize input device before the audio subsystem.\n");
      return NULL;
   }

   if (!(mic = (sdl3_audio_t*)calloc(1, sizeof(*mic))))
      return NULL;

   /* Only print SDL audio devices if verbose logging is enabled */
   if (verbosity_is_enabled())
   {
      struct audio_device_list *sl = sdl3_audio_device_list(true);
      if (sl)
      {
         size_t i;
         RARCH_DBG("[SDL3 audio] %d input devices found:\n", (int)sl->size);
         for (i = 0; i < sl->size; i++)
            RARCH_DBG("[SDL3 audio]    - %s\n", sl->entries[i].name);
         audio_device_list_free(sl);
      }
   }

#ifdef HAVE_THREADS
   if (!(mic->park_init = retro_eventcount_init(&mic->park)))
      goto error;
#endif

   /* Device streams open in a paused state. The frontend starts
    * them with start_mic. Microphones usually provide mono input. */
   if (!(mic->stream = sdl3_audio_open_stream(device, true, rate, latency,
         1, &mic->spec, &device_sample_frames)))
      goto error;

   SDL_SetAtomicU32(&mic->devid, SDL_GetAudioStreamDevice(mic->stream));
   SDL_AddEventWatch(sdl3_audio_device_removed_watch, mic);

   mic->period_frames = device_sample_frames;

   /* Buffer up to double the latency budget. */
   frame_size = SDL_AUDIO_FRAMESIZE(mic->spec);
   mic->buffer_size = (size_t)((uint64_t)mic->spec.freq * latency / 1000) * frame_size * 2;
   min_size = (size_t)(4 * device_sample_frames) * frame_size;
   if (mic->buffer_size < min_size)
      mic->buffer_size = min_size;

   SDL_SetAudioStreamPutCallback(mic->stream, sdl3_microphone_stream_cb, mic);

   if (new_rate)
      *new_rate = mic->spec.freq;

   RARCH_LOG("[SDL3 audio] Requested %u ms latency for input device, capping the backlog at %d ms.\n",
         latency,
         (int)((mic->buffer_size / frame_size) * 1000 / mic->spec.freq));

   return mic;

error:
   sdl3_microphone_close_mic(driver_context, mic);
   return NULL;
}

static bool sdl3_microphone_mic_alive(const void *driver_context, const void *mic_context)
{
   const sdl3_audio_t *mic = (const sdl3_audio_t*)mic_context;
   if (!mic || SDL_GetAtomicInt((SDL_AtomicInt*)&mic->device_removed))
      return false;
   return !SDL_AudioStreamDevicePaused(mic->stream);
}

static bool sdl3_microphone_start_mic(void *driver_context, void *mic_context)
{
   sdl3_audio_t *mic = (sdl3_audio_t*)mic_context;
   if (!mic)
      return false;
   /* What is queued predates the pause. */
   if (SDL_AudioStreamDevicePaused(mic->stream))
      SDL_ClearAudioStream(mic->stream);
   if (!SDL_ResumeAudioStreamDevice(mic->stream))
   {
      RARCH_ERR("[SDL3 audio] Failed to start microphone: %s.\n", SDL_GetError());
      return false;
   }
   RARCH_DBG("[SDL3 audio] Started microphone.\n");
   return true;
}

static bool sdl3_microphone_stop_mic(void *driver_context, void *mic_context)
{
   sdl3_audio_t *mic = (sdl3_audio_t*)mic_context;
   if (!mic)
      return false;
   if (!SDL_PauseAudioStreamDevice(mic->stream))
   {
      RARCH_ERR("[SDL3 audio] Failed to pause microphone: %s.\n", SDL_GetError());
      return false;
   }
   return true;
}

/* How long one capture wait may block: two periods, the time the device
 * takes to put what a read asks for, clamped so an unset or absurd rate
 * still leaves a usable bound.  The capture worker comes back to its
 * exit flag between waits, so this is also how long a close waits for
 * it - the playback stall timeout is far too long to hold that. */
static int sdl3_microphone_wait_ms(const sdl3_audio_t *mic)
{
   int timeout_ms = (int)(((unsigned long)mic->period_frames * 2000ul)
         / (mic->spec.freq > 0 ? (unsigned long)mic->spec.freq : 48000ul));
   if (timeout_ms < 20)
      return 20;
   if (timeout_ms > 200)
      return 200;
   return timeout_ms;
}

/* Sleeps until the capture stream holds a period, then says how many
 * bytes it holds. Parks on the condition the put callback signals, as
 * the read loop does; each wait is bounded so a removed or stalled
 * device returns what there is rather than holding the caller.
 *
 * The target is capped at one device period, the largest amount a wait
 * can be sure of seeing: the callback drops the backlog past
 * buffer_size, so a caller asking for more than the stream will ever
 * hold would wait out every lap and still come back short. */
static size_t sdl3_microphone_wait_readable(void *driver_context,
      void *mic_context, size_t len)
{
   sdl3_audio_t *mic = (sdl3_audio_t*)mic_context;
   int laps          = 8;
   int timeout_ms;
   int want;
   int avail;

   if (!mic || !mic->stream)
      return 0;

   timeout_ms = sdl3_microphone_wait_ms(mic);

   /* Gone for good: pace the capture worker's retries, not spin it. */
   if (SDL_GetAtomicInt(&mic->device_removed))
   {
#ifdef HAVE_THREADS
      if (len)
      {
         int key = retro_eventcount_prepare_wait(&mic->park);
         retro_eventcount_commit_wait_timeout(&mic->park, key,
               (int64_t)timeout_ms * 1000);
      }
#endif
      return 0;
   }

   want       = (int)len;
   if (mic->period_frames > 0)
   {
      int period_bytes = mic->period_frames * SDL_AUDIO_FRAMESIZE(mic->spec);
      if (period_bytes > 0 && want > period_bytes)
         want = period_bytes;
   }

   for (;;)
   {
      if (SDL_GetAtomicInt(&mic->device_removed))
         return 0;
      if ((avail = SDL_GetAudioStreamAvailable(mic->stream)) < 0)
         return 0;
      if (avail >= want)
         return (size_t)avail;
      if (--laps < 0)
         return avail > 0 ? (size_t)avail : 0;
      if (!sdl3_audio_wait_for_device(mic, SDL3_PARK_READABLE,
               (size_t)want, 0, timeout_ms))
         return avail > 0 ? (size_t)avail : 0;
   }
}

static int sdl3_microphone_read(void *driver_context, void *mic_context,
      void *s, size_t len)
{
   size_t size = 0;
   sdl3_audio_t *mic = (sdl3_audio_t*)mic_context;

   if (!driver_context || !mic || !s)
      return -1;

   /* Avoid using a recording device that doesn't exist. */
   if (SDL_GetAtomicInt(&mic->device_removed))
      return -1;

   while (size < len)
   {
      int got;

      /* Safety check. */
      if (SDL_GetAtomicInt(&mic->device_removed))
         break;

      /* A stream that fails fails every frame; the frontend counts
       * the reads that come back empty, so nothing is logged here. */
      got = SDL_GetAudioStreamData(mic->stream, (char*)s + size, (int)(len - size));
      if (got < 0)
      {
         if (size == 0)
            return -1;
         break;
      }
      if (got > 0)
         size += (size_t)got;
      /* Wait until the put callback signals that the device
       * can capture more samples. */
      else if (!sdl3_audio_wait_for_device(mic, SDL3_PARK_READABLE, 1, 0,
               sdl3_microphone_wait_ms(mic)))
         break;
   }

   return (int)size;
}

static bool sdl3_microphone_mic_use_float(const void *driver_context, const void *mic_context)
{
   const sdl3_audio_t *mic = (const sdl3_audio_t*)mic_context;
   if (!mic)
      return false;
   return SDL_AUDIO_ISFLOAT(mic->spec.format) != 0;
}

static struct audio_device_list *sdl3_microphone_device_list_new(const void *driver_context)
{
   return sdl3_audio_device_list(true);
}

static void sdl3_microphone_device_list_free(const void *driver_context,
      struct audio_device_list *devices)
{
   if (devices)
      audio_device_list_free(devices);
}

microphone_driver_t microphone_sdl3 = {
   sdl3_microphone_init,
   sdl3_microphone_free,
   sdl3_microphone_read,
   "sdl3",
   sdl3_microphone_device_list_new,
   sdl3_microphone_device_list_free,
   sdl3_microphone_open_mic,
   sdl3_microphone_close_mic,
   sdl3_microphone_mic_alive,
   sdl3_microphone_start_mic,
   sdl3_microphone_stop_mic,
   sdl3_microphone_mic_use_float,
   sdl3_microphone_wait_readable
};
#endif /* HAVE_MICROPHONE */
