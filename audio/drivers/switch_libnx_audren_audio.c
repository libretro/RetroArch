/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2019      - misson20000
 *  Copyright (C) 2019      - m4xw
 *  Copyright (C) 2019      - lifajucejo
 *  Copyright (C) 2019      - p-sam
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
#include <string.h>
#include <malloc.h>
#include <stdint.h>

#include <switch.h>

#include <retro_inline.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>

#include "../audio_driver.h"
#include "../../verbosity.h"

#define BUFFER_COUNT 5

/* audrenWaitFrame() is eventWait() with no timeout, so a renderer that
 * has stopped signalling its frame event never returns from it. The
 * waits here take the event themselves and bound it: never reached
 * while the renderer runs - it signals every frame - so the value only
 * decides how long a stopped one takes to be noticed. */
#define AUDREN_STALL_TIMEOUT_NS 256000000ULL
#define AUDREN_WAIT_LAPS        8

/* Zero while the renderer keeps signalling, non-zero once it has gone
 * quiet for the timeout. */
static INLINE int libnx_audren_wait_frame_timeout(void)
{
   return R_FAILED(eventWait(audrenGetFrameEvent(), AUDREN_STALL_TIMEOUT_NS));
}

static const int sample_rate           = 48000;
static const int num_channels          = 2;
/* The device sink takes at most six, so 5.1 is the widest layout this
 * renderer has; the ids are its inputs in order. */
#define AUDREN_MAX_CHANNELS 6
static const uint8_t sink_channels[AUDREN_MAX_CHANNELS] = { 0, 1, 2, 3, 4, 5 };

static const AudioRendererConfig audio_renderer_config =
{
   .output_rate     = AudioRendererOutputRate_48kHz,
   .num_voices      = 24,
   .num_effects     = 0,
   .num_sinks       = 1,
   .num_mix_objs    = 1,
   .num_mix_buffers = 2,
};

typedef struct
{
   AudioDriver drv;
   void* mempool;
   AudioDriverWaveBuf wavebufs[BUFFER_COUNT];
   AudioDriverWaveBuf* current_wavebuf;
   void* current_pool_ptr;
   size_t current_size;
   size_t buffer_size;
   size_t samples;
   /* The renderer and the wave buffer states belong to the thread that
    * writes: write, wait_writable, start and stop all run there, under
    * the audio thread wrapper or on the frontend's own thread without
    * it. write_avail() is the one call the frontend also makes from
    * another thread - rate control's fill, every frame - so the writer
    * publishes the room after every change, and a caller that is not
    * the writer reads that instead of calling into the renderer. */
   retro_atomic_size_t room_cached;
   /* sthread id of the thread that last wrote, started or stopped; 0
    * before any. */
   retro_atomic_size_t writer;
   /* The renderer's own config, kept here rather than taken from the
    * file-scope one: num_mix_buffers follows the channel count, and
    * audrenInitialize() and audrvCreate() have to be handed the same
    * one. */
   AudioRendererConfig cfg;
   /* The layout asked for, and the channels the sink was opened with.
    * They agree unless the count was not one the renderer takes. */
   uint32_t layout;
   unsigned channels;
   bool nonblock;
} libnx_audren_t;

static void *libnx_audren_audio_init(
      const char *device, unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   unsigned i, j;
   unsigned channels;
   libnx_audren_t *aud;
   Result rc;
   int mpid;
   size_t mempool_size;
   unsigned real_latency;

   RARCH_LOG("[Audren] Using libnx_audren driver.\n");

   aud = (libnx_audren_t*)calloc(1, sizeof(libnx_audren_t));

   if (!aud)
   {
      RARCH_ERR("[Audren] struct alloc failed.\n");
      goto fail;
   }

   real_latency = MAX(5, latency);
   RARCH_LOG("[Audren] real_latency is %u.\n", real_latency);

   /* What the frontend wants, where the sink takes that many. Six is
    * its ceiling, and a four channel mask is not a count it has, so
    * either opens as stereo and layout() says so. */
   aud->layout   = audio_driver_requested_layout();
   channels      = audio_layout_channels(aud->layout);
   if (channels != 2 && channels != AUDREN_MAX_CHANNELS)
      channels   = (unsigned)num_channels;
   aud->channels = channels;

   aud->cfg                 = audio_renderer_config;
   aud->cfg.num_mix_buffers = (int)channels;

   /* Blocking until the frontend says otherwise: it sets non-blocking
    * at init only when audio sync is off. */
   aud->nonblock     = false;
   /* The latency setting is split across the BUFFER_COUNT wave buffers
    * the renderer plays in turn, so that the buffers together hold the
    * setting and rate control - which sees the total, below - holds it
    * half full. Each buffer is sized in bytes of int16 stereo, a whole
    * number of frames. It used to be sized in frames of the whole
    * setting used as bytes: a quarter of the setting per buffer, five
    * of them in flight, and one of them reported. */
   aud->buffer_size  = ((size_t)real_latency * sample_rate / 1000)
         * channels * sizeof(int16_t) / BUFFER_COUNT;
   aud->buffer_size -= aud->buffer_size % (channels * sizeof(int16_t));
   if (aud->buffer_size < 64 * channels * sizeof(int16_t))
      aud->buffer_size = 64 * channels * sizeof(int16_t);
   aud->samples      = (aud->buffer_size / channels / sizeof(int16_t));
   aud->current_size = 0;
   RARCH_LOG("[Audren] %u ms as %u wave buffers of %u frames (%u ms each).\n",
         real_latency, (unsigned)BUFFER_COUNT, (unsigned)aud->samples,
         (unsigned)(aud->samples * 1000 / sample_rate));
   *new_rate         = sample_rate;

   mempool_size      = (aud->buffer_size * BUFFER_COUNT + (AUDREN_MEMPOOL_ALIGNMENT-1)) &~ (AUDREN_MEMPOOL_ALIGNMENT-1);
   aud->mempool      = memalign(AUDREN_MEMPOOL_ALIGNMENT, mempool_size);
   if (!aud->mempool)
   {
      RARCH_ERR("[Audren] mempool alloc failed.\n");
      goto fail;
   }

   rc = audrenInitialize(&aud->cfg);
   if (R_FAILED(rc))
   {
      RARCH_ERR("[Audren] audrenInitialize: %x.\n", rc);
      goto fail;
   }

   rc = audrvCreate(&aud->drv, &aud->cfg, (int)channels);
   if (R_FAILED(rc))
   {
      RARCH_ERR("[Audren] audrvCreate: %x\n", rc);
      goto fail_init;
   }

   for(i = 0; i < BUFFER_COUNT; i++)
   {
      aud->wavebufs[i].data_raw = aud->mempool;
      aud->wavebufs[i].size = mempool_size;
      aud->wavebufs[i].start_sample_offset = i * aud->samples;
      aud->wavebufs[i].end_sample_offset = aud->wavebufs[i].start_sample_offset + aud->samples;
   }

   aud->current_wavebuf = NULL;

   mpid = audrvMemPoolAdd(&aud->drv, aud->mempool, mempool_size);
   audrvMemPoolAttach(&aud->drv, mpid);

   audrvDeviceSinkAdd(&aud->drv, AUDREN_DEFAULT_DEVICE_NAME,
         (int)channels, sink_channels);

   rc = audrenStartAudioRenderer();
   if (R_FAILED(rc))
   {
      RARCH_ERR("[Audren] audrenStartAudioRenderer: %x.\n", rc);
   }

   audrvVoiceInit(&aud->drv, 0, (int)channels, PcmFormat_Int16, sample_rate);
   audrvVoiceSetDestinationMix(&aud->drv, 0, AUDREN_FINAL_MIX_ID);
   for(i = 0; i < channels; i++)
   {
      for(j = 0; j < channels; j++)
      {
         audrvVoiceSetMixFactor(&aud->drv, 0, i == j ? 1.0f : 0.0f, i, j);
      }
   }

   /* Every wave buffer is free before the first write. */
   retro_atomic_size_init(&aud->room_cached, aud->buffer_size * BUFFER_COUNT);
   retro_atomic_size_init(&aud->writer, 0);
   *new_rate = sample_rate;

   return aud;

fail_init:
   audrenExit();

fail:
   if (aud)
   {
      if (aud->mempool)
         free(aud->mempool);

      free(aud);
   }

   return NULL;
}

/* Free wave buffers, in bytes, plus what is left of the one being
 * filled: the room the driver has across all its stages, as the last
 * update left the states. Published for write_avail() callers on
 * other threads. Writer's thread only. */
static size_t libnx_audren_audio_publish_room(libnx_audren_t *aud)
{
   size_t   free_bufs = 0;
   size_t   room;
   unsigned i;

   for (i = 0; i < BUFFER_COUNT; i++)
      if (     aud->wavebufs[i].state == AudioDriverWaveBufState_Free
            || aud->wavebufs[i].state == AudioDriverWaveBufState_Done)
         free_bufs++;

   /* The one being filled is still in the free state; it is counted
    * by what is left of it, not as a whole. */
   if (aud->current_wavebuf)
   {
      if (free_bufs)
         free_bufs--;
      room = free_bufs * aud->buffer_size
            + (aud->buffer_size - aud->current_size);
   }
   else
      room = free_bufs * aud->buffer_size;
   retro_atomic_store_release_size(&aud->room_cached, room);
   return room;
}

/* The same, with the states brought up to date first, as the renderer
 * only reports a finished buffer on an update. Writer's thread only. */
static size_t libnx_audren_audio_room(libnx_audren_t *aud)
{
   audrvUpdate(&aud->drv);
   return libnx_audren_audio_publish_room(aud);
}

/* Taken by every call that touches the renderer, so write_avail() can
 * tell whether its caller is the one thread allowed to. */
static void libnx_audren_audio_claim(libnx_audren_t *aud)
{
   retro_atomic_store_release_size(&aud->writer,
         (size_t)sthread_get_current_thread_id());
}

static size_t libnx_audren_audio_buffer_size(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return 0;

   /* All the buffers: the most the driver holds between write() and
    * the renderer consuming it. */
   return aud->buffer_size * BUFFER_COUNT;
}

static ssize_t libnx_audren_audio_get_free_wavebuf_idx(libnx_audren_t* aud)
{
   unsigned i;

   for (i = 0; i < BUFFER_COUNT; i++)
   {
      if (
            aud->wavebufs[i].state == AudioDriverWaveBufState_Free
         || aud->wavebufs[i].state == AudioDriverWaveBufState_Done)
         return i;
   }

   return -1;
}

/* The wave buffer being filled, a free one taken if there is none */
static bool libnx_audren_audio_current(libnx_audren_t *aud)
{
   ssize_t free_idx = -1;

   if (aud->current_wavebuf)
      return true;

   free_idx = libnx_audren_audio_get_free_wavebuf_idx(aud);
   if (free_idx == -1)
      return false;

   aud->current_wavebuf = &aud->wavebufs[free_idx];
   aud->current_pool_ptr = aud->mempool + (free_idx * aud->buffer_size);
   aud->current_size = 0;
   return true;
}

/* The writer owns the whole wave buffer until it queues it. */
static void libnx_audren_audio_advance(libnx_audren_t *aud, size_t len)
{
   aud->current_size += len;

   if (aud->current_size == aud->buffer_size)
   {
      armDCacheFlush(aud->current_pool_ptr, aud->buffer_size);
      audrvVoiceAddWaveBuf(&aud->drv, 0, aud->current_wavebuf);
      audrvUpdate(&aud->drv);
      if (!audrvVoiceIsPlaying(&aud->drv, 0))
         audrvVoiceStart(&aud->drv, 0);
      aud->current_wavebuf = NULL;
   }
   libnx_audren_audio_publish_room(aud);
}

static size_t libnx_audren_audio_append(
      libnx_audren_t* aud, const void *s, size_t len)
{
   if (!libnx_audren_audio_current(aud))
      return 0;

   if (len > aud->buffer_size - aud->current_size)
      len = aud->buffer_size - aud->current_size;

   memcpy(aud->current_pool_ptr + aud->current_size, s, len);
   libnx_audren_audio_advance(aud, len);

   return len;
}

static size_t libnx_audren_audio_write_begin(void *data, size_t len,
      void **region)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;
   size_t span;
   *region             = NULL;
   if (!aud)
      return 0;
   libnx_audren_audio_claim(aud);
   if (!libnx_audren_audio_current(aud))
      return 0;
   span = aud->buffer_size - aud->current_size;
   if (span > len)
      span = len;
   span -= span % (aud->channels * sizeof(int16_t));
   if (span)
      *region = aud->current_pool_ptr + aud->current_size;
   return span;
}

static ssize_t libnx_audren_audio_write_end(void *data, size_t len)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;
   len -= len % (aud->channels * sizeof(int16_t));
   if (len && aud->current_wavebuf)
      libnx_audren_audio_advance(aud, len);
   return (ssize_t)len;
}

static ssize_t libnx_audren_audio_write(void *data,
      const void *s, size_t len)
{
   size_t _len = 0;
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return -1;

   libnx_audren_audio_claim(aud);
   if (aud->nonblock)
   {
      /* No buffer free as the last update saw it: one more update, as
       * write_avail() used to make before every write, then whatever
       * that frees. */
      bool updated = false;
      while (_len < len)
      {
         size_t n = libnx_audren_audio_append(
               aud, s + _len, len - _len);
         _len += n;
         if (n)
            continue;
         if (updated)
            break;
         libnx_audren_audio_room(aud);
         updated = true;
      }
   }
   else
   {
      int laps = AUDREN_WAIT_LAPS;
      while (_len < len)
      {
         _len += libnx_audren_audio_append(
               aud, s + _len, len - _len);
         if (_len != len)
         {
            libnx_audren_audio_room(aud);
            if (--laps < 0)
               break;   /* Report what was taken */
            if (libnx_audren_wait_frame_timeout())
               break;
         }
      }
   }

   return _len;
}

static bool libnx_audren_audio_stop(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return false;

   libnx_audren_audio_claim(aud);
   audrvVoiceStop(&aud->drv, 0);

   return true;
}

static bool libnx_audren_audio_start(void *data, bool is_shutdown)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   (void)is_shutdown;

   if (!aud)
      return false;

   libnx_audren_audio_claim(aud);
   audrvVoiceStart(&aud->drv, 0);

   return true;
}

static bool libnx_audren_audio_alive(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return false;

   return true;
}

static void libnx_audren_audio_free(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return;

   audrvVoiceStop(&aud->drv, 0);
   audrvClose(&aud->drv);
   audrenExit();

   if (aud->mempool)
   {
      free(aud->mempool);
   }

   free(aud);
}

static bool libnx_audren_audio_use_float(void *data)
{
   (void)data;
   /* audrvVoiceInit() takes PcmFormat_Int16 and PcmFormat_Adpcm and
    * rejects everything else, PcmFormat_Float included. */
   return false;
}

/* Waits, a renderer frame at a time, until the wave buffer being
 * filled has room or a free wave buffer exists for the next append to
 * take. Returns the room then, or 0 on error. A whole wave buffer is
 * at least a frame of audio, so progress does not depend on len. */
static size_t libnx_audren_audio_wait_writable(void *data, size_t len)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;
   /* Each wait ends on a timeout; this ends the loop when the renderer
    * keeps running but never frees enough. */
   int laps            = AUDREN_WAIT_LAPS;

   if (!aud)
      return 0;
   libnx_audren_audio_claim(aud);
   /* Capped at half the buffers, so the wait always has an end within
    * a playing renderer's reach. */
   if (len > aud->buffer_size * BUFFER_COUNT / 2)
      len = aud->buffer_size * BUFFER_COUNT / 2;

   for (;;)
   {
      size_t room = libnx_audren_audio_room(aud);
      if (room >= len)
         return room;
      if (--laps < 0)
         break;
      if (libnx_audren_wait_frame_timeout())
         break;
   }
   return 0;
}

/* On the writer's thread - no wrapper, the frontend writing itself -
 * the renderer is brought up to date as before. From any other, the
 * room the writer last published: stale by at most one renderer frame
 * while the writer runs, since its waits update every frame, and never
 * long, since the update that frees a buffer publishes it. */
static size_t libnx_audren_audio_write_avail(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return 0;

   if (     retro_atomic_load_acquire_size(&aud->writer)
         == (size_t)sthread_get_current_thread_id())
      return libnx_audren_audio_room(aud);
   return retro_atomic_load_acquire_size(&aud->room_cached);
}

static void libnx_audren_audio_set_nonblock_state(void *data, bool state)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;

   if (!aud)
      return;

   aud->nonblock    = state;
}

static uint32_t libnx_audren_audio_layout(void *data)
{
   libnx_audren_t *aud = (libnx_audren_t*)data;
   if (!aud || aud->channels != audio_layout_channels(aud->layout))
      return AUDIO_LAYOUT_STEREO;
   return aud->layout;
}

audio_driver_t audio_switch_libnx_audren = {
   libnx_audren_audio_init,
   libnx_audren_audio_write,
   libnx_audren_audio_stop,
   libnx_audren_audio_start,
   libnx_audren_audio_alive,
   libnx_audren_audio_set_nonblock_state,
   libnx_audren_audio_free,
   libnx_audren_audio_use_float,
   "switch_audren",
   NULL, /* device_list_new */
   NULL, /* device_list_free */
   libnx_audren_audio_write_avail,
   libnx_audren_audio_buffer_size,
   NULL, /* write_raw */
   libnx_audren_audio_wait_writable,
   NULL, /* frames_consumed */
   NULL, /* underruns */
   libnx_audren_audio_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   libnx_audren_audio_write_begin,
   libnx_audren_audio_write_end,
   NULL, /* presentation_position */
   NULL, /* set_pass_bytes */
   true  /* lend_complete */
};
