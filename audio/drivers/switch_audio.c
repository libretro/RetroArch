/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018      - misson20000
 *  Copyright (C) 2018      - m4xw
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

typedef AudioOutBuffer compat_audio_out_buffer;
#define switch_audio_ipc_init audoutInitialize
#define switch_audio_ipc_finalize audoutExit
/* One released buffer into *out, or none; num says which. */
#define switch_audio_ipc_output_get_released_buffer(a, out, num) audoutGetReleasedAudioOutBuffer(out, &num)
#define switch_audio_ipc_output_append_buffer(a, b) audoutAppendAudioOutBuffer(b)
#define switch_audio_ipc_output_stop(a) audoutStopAudioOut()
#define switch_audio_ipc_output_start(a) audoutStartAudioOut()

#include "../audio_driver.h"
#include "../../verbosity.h"

#define BUFFER_COUNT 5

#define SAMPLE_RATE 48000
#define NUM_CHANNELS 2
#define FRAME_BYTES (NUM_CHANNELS * sizeof(int16_t))

#define SAMPLE_BUFFER_SIZE (((SAMPLE_RATE * NUM_CHANNELS * sizeof(uint16_t)) + 0xfff) & ~0xfff)

typedef struct
{
   compat_audio_out_buffer buffers[BUFFER_COUNT];
   /* Buffers the service has played out and released, taken back
    * without waiting; the next writes fill them. */
   compat_audio_out_buffer *free_buffers[BUFFER_COUNT];
   compat_audio_out_buffer *current_buffer;
   /* Bytes a buffer carries when it is appended: the latency setting
    * spread across the buffers, in whole frames. */
   size_t chunk;
   unsigned free_count;
   bool blocking;
   bool is_paused;
} switch_audio_t;

static uint32_t switch_audio_data_size(void)
{
   static const int framerate    = 1000 / 30;
   static const int sample_count = (SAMPLE_RATE / framerate);
   return (sample_count * NUM_CHANNELS * sizeof(uint16_t));
}

/* The capacity of one service buffer, in bytes. */
static size_t switch_audio_capacity(void)
{
   return (switch_audio_data_size() + 0xfff) & ~0xfff;
}

/* Takes back every buffer the service has released, without waiting.
 * Returns -1 when the service could not be asked. */
static int switch_audio_reap(switch_audio_t *swa)
{
   unsigned n;

   for (n = 0; n < BUFFER_COUNT; n++)
   {
      compat_audio_out_buffer *released = NULL;
      uint32_t num                      = 0;

      if (switch_audio_ipc_output_get_released_buffer(swa, &released, num) != 0)
         return -1;
      if (num < 1 || !released)
         break;
      if (swa->free_count < BUFFER_COUNT)
         swa->free_buffers[swa->free_count++] = released;
   }

   return 0;
}

/* Bytes the driver takes now without waiting: the released buffers,
 * and the rest of the one being filled. */
static size_t switch_audio_room(const switch_audio_t *swa)
{
   size_t room = (size_t)swa->free_count * swa->chunk;
   if (swa->current_buffer && swa->current_buffer->data_size < swa->chunk)
      room += swa->chunk - swa->current_buffer->data_size;
   return room;
}

/* Bound on a wait for the service to release a buffer: one wait, in
 * nanoseconds, and how many before the write is skipped. */
#define SWITCH_AUDIO_WAIT_NS   100000000ULL
#define SWITCH_AUDIO_WAIT_LAPS 8

/* Makes swa->current_buffer a released buffer, waiting for one to be
 * played out when block is set. Returns 1 with a buffer in hand, 0 when
 * none was available and block was not set, -1 on error. The buffer
 * stays current across calls until a write fills and appends it. */
static int switch_audio_acquire_buffer(switch_audio_t *swa, bool block)
{
   /* The service releases a buffer as it finishes playing one; a
    * service that has stopped - the device change, the console on its
    * way to sleep - releases none. Each wait is bounded and the loop is
    * capped; with no buffer in hand after that, the write is skipped
    * this call. */
   int laps = SWITCH_AUDIO_WAIT_LAPS;

   if (swa->current_buffer)
      return 1;

   if (switch_audio_reap(swa) != 0)
   {
      RARCH_ERR("[Switch audio] Failed to get released buffer.\n");
      return -1;
   }

   while (!swa->free_count)
   {
      if (!block || --laps < 0)
         return 0;
      {
         compat_audio_out_buffer *released = NULL;
         uint32_t num                      = 0;
         if (     audoutWaitPlayFinish(&released, &num, SWITCH_AUDIO_WAIT_NS) == 0
               && num >= 1 && released)
            swa->free_buffers[swa->free_count++] = released;
      }
   }

   swa->current_buffer            = swa->free_buffers[--swa->free_count];
   swa->current_buffer->data_size = 0;
   return 1;
}

/* Waits until a buffer is in hand and returns the room the driver has
 * then; a buffer carries at least a frame of audio, so this always
 * makes progress whatever len is. Returns 0 on error. */
static size_t switch_audio_wait_writable(void *data, size_t len)
{
   switch_audio_t *swa = (switch_audio_t*)data;

   (void)len;
   if (!swa)
      return 0;
   if (switch_audio_acquire_buffer(swa, true) <= 0)
      return 0;
   return switch_audio_room(swa);
}

/* Fills buffers a chunk at a time and appends each one full, until the
 * caller's audio is taken or no buffer is free; non-blocking, that is
 * exactly what write_avail() reported. */
static ssize_t switch_audio_write(void *data, const void *s, size_t len)
{
   size_t written      = 0;
   switch_audio_t *swa = (switch_audio_t*)data;

   if (!swa)
      return -1;

   while (written < len)
   {
      size_t _len;
      int r = switch_audio_acquire_buffer(swa, swa->blocking);
      if (r < 0)
         return written ? (ssize_t)written : -1;
      if (r == 0)
         break;

      _len = swa->chunk - swa->current_buffer->data_size;
      if (_len > len - written)
         _len = len - written;

      memcpy(((uint8_t*)swa->current_buffer->buffer)
            + swa->current_buffer->data_size,
            (const uint8_t*)s + written, _len);
      swa->current_buffer->data_size += _len;
      written                        += _len;

      if (swa->current_buffer->data_size >= swa->chunk)
      {
         swa->current_buffer->buffer_size = switch_audio_capacity();
         if (switch_audio_ipc_output_append_buffer(swa, swa->current_buffer) != 0)
            return -1;
         swa->current_buffer = NULL;
      }
   }

   return (ssize_t)written;
}

/* The buffer being filled, for a whole-frame span of what is left */
static size_t switch_audio_write_begin(void *data, size_t len, void **region)
{
   switch_audio_t *swa = (switch_audio_t*)data;
   size_t span;
   *region             = NULL;
   if (!swa || switch_audio_acquire_buffer(swa, false) <= 0)
      return 0;
   span = swa->chunk - swa->current_buffer->data_size;
   if (span > len)
      span = len;
   span &= ~(size_t)3;
   if (span)
      *region = ((uint8_t*)swa->current_buffer->buffer)
         + swa->current_buffer->data_size;
   return span;
}

static ssize_t switch_audio_write_end(void *data, size_t len)
{
   switch_audio_t *swa = (switch_audio_t*)data;
   len &= ~(size_t)3;
   if (!swa->current_buffer)
      return 0;
   swa->current_buffer->data_size += len;
   if (swa->current_buffer->data_size >= swa->chunk)
   {
      swa->current_buffer->buffer_size = switch_audio_capacity();
      if (switch_audio_ipc_output_append_buffer(swa, swa->current_buffer) != 0)
         return -1;
      swa->current_buffer = NULL;
   }
   return (ssize_t)len;
}

static bool switch_audio_stop(void *data)
{
   switch_audio_t *swa = (switch_audio_t*) data;
   if (!swa)
      return false;

   /* TODO/FIXME - fix libnx codepath */
   return true;
}

static bool switch_audio_start(void *data, bool is_shutdown)
{
   switch_audio_t *swa = (switch_audio_t*) data;
   if (!swa)
      return false;

   /* TODO/FIXME - fix libnx codepath */
   return true;
}

static bool switch_audio_alive(void *data)
{
   switch_audio_t *swa = (switch_audio_t*) data;
   return (swa && !swa->is_paused);
}

static void switch_audio_free(void *data)
{
   int i;
   switch_audio_t *swa = (switch_audio_t*) data;

   if (!swa)
      return;

   if (!swa->is_paused)
      audoutStopAudioOut();

   audoutExit();
   for (i = 0; i < BUFFER_COUNT; i++)
      free(swa->buffers[i].buffer);
   free(swa);
}

/* audout is PCM_INT16 only; init checks for exactly that format and
 * refuses anything else. Float is not something this service offers. */
static bool switch_audio_use_float(void *data) { return false; }

/* The released buffers, taken back without waiting, and the rest of
 * the one being filled. */
static size_t switch_audio_write_avail(void *data)
{
   switch_audio_t *swa = (switch_audio_t*)data;

   if (!swa)
      return 0;
   switch_audio_reap(swa);
   return switch_audio_room(swa);
}

/* Every buffer carrying its chunk: what the driver holds between
 * write() returning and the service playing it. */
static size_t switch_audio_buffer_size(void *data)
{
   switch_audio_t *swa = (switch_audio_t*)data;
   return swa ? (size_t)BUFFER_COUNT * swa->chunk : 0;
}

static void switch_audio_set_nonblock_state(void *data, bool state)
{
   switch_audio_t *swa = (switch_audio_t*) data;

   if (swa)
      swa->blocking = !state;
}

static void *switch_audio_init(const char *device,
      unsigned rate, unsigned latency,
      unsigned *new_rate)
{
   unsigned i;
   switch_audio_t *swa = (switch_audio_t*) calloc(1, sizeof(*swa));

   if (!swa)
      return NULL;

   if (switch_audio_ipc_init() != 0)
      goto fail;

   if (audoutStartAudioOut() != 0)
      goto fail;

   for (i = 0; i < BUFFER_COUNT; i++)
   {
      swa->buffers[i].buffer_size = switch_audio_capacity();
      swa->buffers[i].data_size   = switch_audio_data_size();

      swa->buffers[i].next        = NULL; /* Unused */
      swa->buffers[i].data_offset = 0;
      swa->buffers[i].buffer      = memalign(0x1000, switch_audio_capacity());

      if (!swa->buffers[i].buffer)
         goto fail_audio_output;

      memset(swa->buffers[i].buffer, 0, switch_audio_capacity());

      if (switch_audio_ipc_output_append_buffer(swa, &swa->buffers[i]) != 0)
         goto fail_audio_output;
   }

   *new_rate           = audoutGetSampleRate();

   swa->current_buffer = NULL;
   swa->free_count     = 0;

   {
      /* The latency setting, spread across the buffers, so that all of
       * them queued hold about that much: whole frames, at least a
       * period's worth, never past a buffer's capacity. */
      size_t capacity = switch_audio_capacity() - switch_audio_capacity() % FRAME_BYTES;
      swa->chunk      = (size_t)*new_rate * latency / 1000 * FRAME_BYTES / BUFFER_COUNT;
      swa->chunk     -= swa->chunk % FRAME_BYTES;
      if (swa->chunk < 64 * FRAME_BYTES)
         swa->chunk = 64 * FRAME_BYTES;
      if (swa->chunk > capacity)
         swa->chunk = capacity;
   }

   /* Blocking until the frontend says otherwise. This used to be
    * assigned block_frames - a frame count into a bool, so any block
    * size at all made the driver blocking - and set_nonblock_state
    * overwrote it on the next call regardless. */
   swa->blocking       = true;
   swa->is_paused      = true;

   RARCH_LOG("[Switch audio] Audio initialized.\n");

   return swa;

fail_audio_output:
/* TODO/FIXME - fix libnx codepath */

/* TODO/FIXME - fix libnx codepath */
fail:
   if (swa)
      free(swa);
   return NULL;
}

audio_driver_t audio_switch = {
   switch_audio_init,
   switch_audio_write,
   switch_audio_stop,
   switch_audio_start,
   switch_audio_alive,
   switch_audio_set_nonblock_state,
   switch_audio_free,
   switch_audio_use_float,
   "switch",
   NULL, /* device_list_new */
   NULL, /* device_list_free */
   switch_audio_write_avail,
   switch_audio_buffer_size, /* buffer_size */
   NULL, /* write_raw */
   switch_audio_wait_writable,
   NULL, /* frames_consumed */
   NULL, /* underruns */
   NULL, /* layout */
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   switch_audio_write_begin,
   switch_audio_write_end
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#include <retro_atomic.h>
#include <limits.h>

#define NX_MIC_SLOTS 4
#define NX_MIC_PAGE 4096

typedef struct nx_mic
{
   AudioInBuffer slot[NX_MIC_SLOTS];
   int submitted[NX_MIC_SLOTS];
   AudioInBuffer *released;
   size_t offset;
   retro_atomic_int_t take;
   retro_atomic_int_t failed;
} nx_mic_t;

static void *nx_mic_init(void) { return &microphone_switch; }
static void nx_mic_free(void *ctx) {}

static void nx_mic_close(void *ctx, void *handle)
{
   nx_mic_t *m = (nx_mic_t*)handle;
   if (m)
   {
      audinStopAudioIn();
      audinExit();
      free(m);
   }
}

static void *nx_mic_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   size_t frames = MAX((size_t)1, 48 * MIN(latency ? latency : 32, 256u) / NX_MIC_SLOTS);
   size_t stride = (frames * 4 + NX_MIC_PAGE - 1) & ~(size_t)(NX_MIC_PAGE - 1);
   size_t header = (sizeof(nx_mic_t) + NX_MIC_PAGE - 1) & ~(size_t)(NX_MIC_PAGE - 1);
   nx_mic_t *m;
   unsigned i;
   if (!ctx || !new_rate || (device && *device && strcmp(device, "default")) ||
         R_FAILED(audinInitialize()))
      return NULL;
   if (audinGetChannelCount() != 2 || audinGetPcmFormat() != PcmFormat_Int16 ||
         !audinGetSampleRate() ||
         !(m = (nx_mic_t*)memalign(NX_MIC_PAGE, header + NX_MIC_SLOTS * stride)))
   {
      audinExit();
      return NULL;
   }
   memset(m, 0, sizeof(*m));
   retro_atomic_int_init(&m->take, 0);
   retro_atomic_int_init(&m->failed, 0);
   for (i = 0; i < NX_MIC_SLOTS; i++)
   {
      AudioInBuffer *b = &m->slot[i];
      b->buffer = (uint8_t*)m + header + i * stride;
      b->buffer_size = stride;
      b->data_size = frames * 4;
      m->submitted[i] = 1;
      if (R_FAILED(audinAppendAudioInBuffer(b)))
      {
         nx_mic_close(ctx, m);
         return NULL;
      }
   }
   *new_rate = audinGetSampleRate();
   return m;
}

static bool nx_mic_alive(const void *ctx, const void *handle)
{
   const nx_mic_t *m = (const nx_mic_t*)handle;
   return m && (retro_atomic_load_acquire_int(&m->take) & 1) &&
         !retro_atomic_load_acquire_int(&m->failed);
}

static bool nx_mic_state(void *handle, bool active)
{
   nx_mic_t *m = (nx_mic_t*)handle;
   int take;
   if (!m || retro_atomic_load_acquire_int(&m->failed))
      return false;
   take = retro_atomic_load_acquire_int(&m->take);
   if ((bool)(take & 1) == active)
      return true;
   if (R_FAILED(active ? audinStartAudioIn() : audinStopAudioIn()))
      return false;
   retro_atomic_store_release_int(&m->take, (take + 1u) & INT_MAX);
   return true;
}

static bool nx_mic_start(void *ctx, void *m) { return nx_mic_state(m, true); }
static bool nx_mic_stop(void *ctx, void *m) { return nx_mic_state(m, false); }

static void nx_mic_release(void *handle, size_t len)
{
   nx_mic_t *m = (nx_mic_t*)handle;
   AudioInBuffer *b = m->released;
   m->offset += len / sizeof(int16_t);
   if (m->offset < b->data_size / 4)
      return;
   m->submitted[b - m->slot] = retro_atomic_load_acquire_int(&m->take);
   if (R_FAILED(audinAppendAudioInBuffer(b)))
      retro_atomic_store_release_int(&m->failed, 1);
   m->released = NULL;
   m->offset = 0;
}

static size_t nx_mic_available(nx_mic_t *m, bool wait)
{
   unsigned i;
   int take = retro_atomic_load_acquire_int(&m->take);
   if (!(take & 1) || retro_atomic_load_acquire_int(&m->failed))
      return 0;
   for (i = 0; i < NX_MIC_SLOTS; i++)
   {
      AudioInBuffer *b = m->released;
      size_t avail;
      if (!b)
      {
         u32 count = 0;
         if (R_FAILED(audinGetReleasedAudioInBuffer(&b, &count)))
            return 0;
         if (!count && wait)
         {
            wait = false;
            if (R_FAILED(audinWaitCaptureFinish(&b, &count, 10000000)))
               return 0;
         }
         if (!count || !b)
            return 0;
         m->released = b;
      }
      avail = (b->data_size / 4 - m->offset) * sizeof(int16_t);
      if (m->submitted[b - m->slot] == take && avail)
         return avail;
      nx_mic_release(m, avail);
   }
   return 0;
}

static void nx_mic_fold(int16_t *dst, const int16_t *src, size_t bytes)
{
   size_t i;
   for (i = 0; i < bytes / sizeof(*dst); i++)
      dst[i] = (int16_t)(((int)src[2 * i] + src[2 * i + 1]) / 2);
}

/* Once audin releases a slot, its stereo frames can be folded in
 * place. The service only sees the slot again after its final release. */
static const void *nx_mic_borrow(void *handle, size_t *len)
{
   nx_mic_t *m = (nx_mic_t*)handle;
   int16_t *src;
   size_t avail = m ? nx_mic_available(m, false) : 0;
   *len = MIN(*len, avail) & ~(sizeof(int16_t) - 1);
   if (!*len)
      return NULL;
   src = (int16_t*)m->released->buffer + 2 * m->offset;
   nx_mic_fold(src, src, *len);
   return src;
}

static size_t nx_mic_wait(void *ctx, void *handle, size_t len)
{
   return handle ? nx_mic_available((nx_mic_t*)handle, true) : 0;
}

static int nx_mic_read(void *ctx, void *handle, void *dst, size_t len)
{
   nx_mic_t *m = (nx_mic_t*)handle;
   size_t avail;
   if (!m || !dst)
      return -1;
   avail = nx_mic_available(m, false);
   len = MIN(len, avail) & ~(size_t)1;
   if (len)
   {
      nx_mic_fold((int16_t*)dst, (int16_t*)m->released->buffer + 2 * m->offset, len);
      nx_mic_release(m, len);
   }
   return (int)len;
}

microphone_driver_t microphone_switch = {
   nx_mic_init, nx_mic_free, nx_mic_read, "switch", NULL, NULL,
   nx_mic_open, nx_mic_close, nx_mic_alive, nx_mic_start, nx_mic_stop,
   NULL, nx_mic_wait, NULL, nx_mic_release, true, nx_mic_borrow
};
#endif
