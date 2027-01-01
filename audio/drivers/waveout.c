/*  RetroArch - A frontend for libretro.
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

/* Audio through the wave output functions of the Windows multimedia
 * library (waveOutOpen and the rest, winmm.dll): what every Windows
 * has had since 3.1, and the only audio a build for Windows 95 or
 * NT 4.0 with no DirectX can count on.
 *
 * The device is given a ring of blocks. A block is filled by write()
 * and handed over when it is full; the device plays them in order and
 * hands each back marked done, setting an event as it does. Nothing
 * here runs on the device's thread - no callback function, so nothing
 * to lock: a block is the driver's or the device's, and the done mark
 * is the one word that crosses, read where it is needed. */

#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <retro_miscellaneous.h>
#include <features/features_cpu.h>

#include "../audio_driver.h"
#include "../../verbosity.h"

/* The ring: enough blocks that one more or less with the device is a
 * small step for the rate control, few enough to be cheap to go
 * through. */
#define WAVEOUT_BLOCKS       8
/* A block no shorter than this, in frames: a device is not asked to
 * take a block every millisecond. */
#define WAVEOUT_BLOCK_FRAMES 256
/* A device that has blocks and hands none back for this long is gone:
 * it still takes them, or takes no more, but plays nothing. */
#define WAVE_STALL_USEC      2000000

/* KSDATAFORMAT_SUBTYPE_PCM, by value: ksmedia.h is out of reach of
 * the oldest SDKs, as in dsound.c. */
static const GUID ra_waveout_subtype_pcm =
   { 0x00000001, 0x0000, 0x0010,
     { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 } };

typedef struct waveout
{
   HWAVEOUT hwo;
   HANDLE   event;        /* set as the device hands a block back */
   WAVEHDR *hdr;          /* the blocks' headers */
   char    *data;         /* ... and their memory, in one piece */
   size_t   block_bytes;
   uint32_t layout;       /* 16-bit frames of this layout's channels */
   unsigned frame_bytes;
   size_t   fill;         /* bytes in the block being filled */
   size_t   frames_done;  /* frames in the blocks handed back so far */
   unsigned cur;          /* the block being filled */
   unsigned oldest;       /* the block the device hands back next */
   unsigned queued;       /* blocks with the device */
   bool     nonblock;
   bool     paused;
   retro_time_t still_since; /* no block handed back since; 0: not waiting */
   retro_atomic_int_t lost; /* the device refused a block, or keeps them */
} waveout_t;

/* Take back the blocks the device is done with. They come back in the
 * order they went. */
static void waveout_reclaim(waveout_t *wo)
{
   unsigned before = wo->queued;
   while (     wo->queued
            && (wo->hdr[wo->oldest].dwFlags & WHDR_DONE))
   {
      wo->frames_done += wo->hdr[wo->oldest].dwBufferLength
         / wo->frame_bytes;
      wo->oldest       = (wo->oldest + 1) % WAVEOUT_BLOCKS;
      wo->queued--;
   }
   if (!wo->queued || wo->queued != before || wo->paused)
      wo->still_since = 0;
   else
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (!wo->still_since)
         wo->still_since = now;
      else if (now - wo->still_since >= WAVE_STALL_USEC)
         retro_atomic_store_release_int(&wo->lost, 1);
   }
}

static void waveout_free(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   unsigned i;

   if (!wo)
      return;
   if (wo->hwo)
   {
      /* every block comes back, played or not */
      waveOutReset(wo->hwo);
      if (wo->hdr)
         for (i = 0; i < WAVEOUT_BLOCKS; i++)
            if (wo->hdr[i].dwFlags & WHDR_PREPARED)
               waveOutUnprepareHeader(wo->hwo, &wo->hdr[i], sizeof(WAVEHDR));
      waveOutClose(wo->hwo);
   }
   if (wo->event)
      CloseHandle(wo->event);
   free(wo->hdr);
   free(wo->data);
   free(wo);
}

/* 16-bit PCM of a layout: the plain format for stereo, and for a
 * wider one WAVEFORMATEXTENSIBLE with the frontend's mask, whose bits
 * are the channel mask's. */
static void waveout_set_format(WAVEFORMATEXTENSIBLE *wfx, uint32_t layout,
      unsigned rate)
{
   WAVEFORMATEX *wf      = &wfx->Format;
   unsigned channels     = audio_layout_channels(layout);
   wf->nChannels         = (WORD)channels;
   wf->nSamplesPerSec    = rate;
   wf->wBitsPerSample    = 16;
   wf->nBlockAlign       = (WORD)(channels * 2);
   wf->nAvgBytesPerSec   = rate * channels * 2;
   if (channels > 2)
   {
      wf->wFormatTag                   = WAVE_FORMAT_EXTENSIBLE;
      wf->cbSize                       = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
      wfx->Samples.wValidBitsPerSample = 16;
      wfx->dwChannelMask               = (DWORD)layout;
      wfx->SubFormat                   = ra_waveout_subtype_pcm;
   }
   else
   {
      wf->wFormatTag                   = WAVE_FORMAT_PCM;
      wf->cbSize                       = 0;
      wfx->Samples.wValidBitsPerSample = 0;
      wfx->dwChannelMask               = 0;
      wfx->SubFormat                   = ra_waveout_subtype_pcm;
   }
}

static void *waveout_init(const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   WAVEFORMATEXTENSIBLE fmt;
   unsigned i;
   UINT dev       = WAVE_MAPPER;
   size_t frames;
   uint32_t layout = audio_driver_requested_layout();
   waveout_t *wo  = (waveout_t*)calloc(1, sizeof(*wo));

   if (!wo)
      return NULL;
   retro_atomic_int_init(&wo->lost, 0);

   /* a device by its number, as waveOutGetDevCaps() counts them */
   if (device && device[0] >= '0' && device[0] <= '9')
      dev = (UINT)strtoul(device, NULL, 10);

   wo->event = CreateEvent(NULL, FALSE, FALSE, NULL);
   if (!wo->event)
      goto error;

   /* The layout asked for; a device that will not take it, which is
    * every one before Windows 2000, is opened stereo. */
   if (!audio_layout_supported(layout))
      layout = AUDIO_LAYOUT_STEREO;
   waveout_set_format(&fmt, layout, rate);
   if (     layout != AUDIO_LAYOUT_STEREO
         && waveOutOpen(&wo->hwo, dev, &fmt.Format, (DWORD_PTR)wo->event, 0,
               CALLBACK_EVENT) != MMSYSERR_NOERROR)
   {
      wo->hwo = NULL;
      RARCH_WARN("[waveout] The device does not open with layout 0x%03x; opening stereo.\n",
            (unsigned)layout);
      layout  = AUDIO_LAYOUT_STEREO;
      waveout_set_format(&fmt, layout, rate);
   }
   if (     !wo->hwo
         && waveOutOpen(&wo->hwo, dev, &fmt.Format, (DWORD_PTR)wo->event, 0,
               CALLBACK_EVENT) != MMSYSERR_NOERROR)
   {
      wo->hwo = NULL;
      RARCH_ERR("[waveout] The device does not open at %u Hz, 16-bit stereo.\n", rate);
      goto error;
   }
   wo->layout      = layout;
   wo->frame_bytes = fmt.Format.nBlockAlign;

   /* the latency asked for, across the ring */
   frames = ((size_t)rate * latency / 1000 + WAVEOUT_BLOCKS - 1)
      / WAVEOUT_BLOCKS;
   if (frames < WAVEOUT_BLOCK_FRAMES)
      frames = WAVEOUT_BLOCK_FRAMES;
   wo->block_bytes = frames * wo->frame_bytes;

   wo->hdr   = (WAVEHDR*)calloc(WAVEOUT_BLOCKS, sizeof(WAVEHDR));
   wo->data  = (char*)calloc(WAVEOUT_BLOCKS, wo->block_bytes);
   if (!wo->hdr || !wo->data)
      goto error;

   for (i = 0; i < WAVEOUT_BLOCKS; i++)
   {
      wo->hdr[i].lpData         = wo->data + i * wo->block_bytes;
      wo->hdr[i].dwBufferLength = (DWORD)wo->block_bytes;
      if (waveOutPrepareHeader(wo->hwo, &wo->hdr[i], sizeof(WAVEHDR))
            != MMSYSERR_NOERROR)
         goto error;
   }

   *new_rate = rate;
   RARCH_LOG("[waveout] %u Hz, layout 0x%03x, %u blocks of %u frames.\n",
         rate, (unsigned)wo->layout, (unsigned)WAVEOUT_BLOCKS, (unsigned)frames);
   return wo;

error:
   waveout_free(wo);
   return NULL;
}

static size_t waveout_write_avail(void *data)
{
   waveout_t *wo = (waveout_t*)data;

   waveout_reclaim(wo);
   if (wo->queued >= WAVEOUT_BLOCKS)
      return 0;
   return (WAVEOUT_BLOCKS - wo->queued) * wo->block_bytes - wo->fill;
}

static size_t waveout_buffer_size(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   return WAVEOUT_BLOCKS * wo->block_bytes;
}

/* The block being filled, whole, to the device */
static bool waveout_submit(waveout_t *wo)
{
   WAVEHDR *hdr        = &wo->hdr[wo->cur];
   hdr->dwBufferLength = (DWORD)wo->block_bytes;
   hdr->dwFlags       &= ~WHDR_DONE;
   if (waveOutWrite(wo->hwo, hdr, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
   {
      retro_atomic_store_release_int(&wo->lost, 1);
      return false;
   }
   wo->cur   = (wo->cur + 1) % WAVEOUT_BLOCKS;
   wo->queued++;
   wo->fill  = 0;
   return true;
}

static size_t waveout_write_begin(void *data, size_t len, void **region)
{
   waveout_t *wo = (waveout_t*)data;
   size_t span;
   *region       = NULL;
   waveout_reclaim(wo);
   if (wo->queued >= WAVEOUT_BLOCKS)
      return 0;
   span = wo->block_bytes - wo->fill;
   if (span > len)
      span = len;
   span -= span % wo->frame_bytes;
   if (span)
      *region = wo->hdr[wo->cur].lpData + wo->fill;
   return span;
}

static ssize_t waveout_write_end(void *data, size_t len)
{
   waveout_t *wo = (waveout_t*)data;
   wo->fill     += len;
   if (wo->fill == wo->block_bytes && !waveout_submit(wo))
      return -1;
   return (ssize_t)len;
}

static ssize_t waveout_write(void *data, const void *s, size_t len)
{
   waveout_t *wo     = (waveout_t*)data;
   const char *buf   = (const char*)s;
   size_t written    = 0;
   unsigned waits    = 0;

   if (retro_atomic_load_acquire_int(&wo->lost))
      return -1;

   while (len)
   {
      size_t n;

      waveout_reclaim(wo);

      if (wo->queued >= WAVEOUT_BLOCKS)
      {
         /* every block is with the device */
         if (wo->nonblock || wo->paused)
            break;
         /* a device that hands nothing back in half a second has
          * stopped: what was taken is what was written */
         if (++waits > 5)
            break;
         WaitForSingleObject(wo->event, 100);
         continue;
      }

      n = wo->block_bytes - wo->fill;
      if (n > len)
         n = len;
      memcpy(wo->hdr[wo->cur].lpData + wo->fill, buf, n);
      wo->fill += n;
      buf      += n;
      len      -= n;
      written  += n;

      if (wo->fill == wo->block_bytes)
      {
         if (!waveout_submit(wo))
            return -1;
         waits = 0;
      }
   }

   return (ssize_t)written;
}

/* Until there is room for @len, or a little while: then what there is. */
static size_t waveout_wait_writable(void *data, size_t len)
{
   waveout_t *wo  = (waveout_t*)data;
   size_t most    = WAVEOUT_BLOCKS * wo->block_bytes;
   unsigned waits = 0;
   size_t avail;

   if (len > most)
      len = most;
   for (;;)
   {
      avail = waveout_write_avail(wo);
      if (avail >= len || wo->paused || ++waits > 4)
         break;
      WaitForSingleObject(wo->event, 25);
   }
   return avail;
}

static size_t waveout_frames_consumed(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   waveout_reclaim(wo);
   return wo->frames_done;
}

static bool waveout_stop(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   if (!wo->paused)
   {
      waveOutPause(wo->hwo);
      wo->paused = true;
   }
   return true;
}

static bool waveout_start(void *data, bool is_shutdown)
{
   waveout_t *wo = (waveout_t*)data;
   (void)is_shutdown;
   if (wo->paused)
   {
      waveOutRestart(wo->hwo);
      wo->still_since = 0;
      wo->paused      = false;
   }
   return true;
}

static bool waveout_alive(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   return !wo->paused;
}

static void waveout_set_nonblock_state(void *data, bool state)
{
   waveout_t *wo = (waveout_t*)data;
   wo->nonblock  = state;
}

static bool waveout_use_float(void *data)
{
   (void)data;
   return false;
}

static uint32_t waveout_layout(void *data)
{
   waveout_t *wo = (waveout_t*)data;
   return wo ? wo->layout : AUDIO_LAYOUT_STEREO;
}

static bool waveout_lost(void *data)
{
   return retro_atomic_load_acquire_int(&((waveout_t*)data)->lost) != 0;
}

audio_driver_t audio_waveout = {
   waveout_init,
   waveout_write,
   waveout_stop,
   waveout_start,
   waveout_alive,
   waveout_set_nonblock_state,
   waveout_free,
   waveout_use_float,
   "waveout",
   NULL, /* device_list_new */
   NULL, /* device_list_free */
   waveout_write_avail,
   waveout_buffer_size,
   NULL, /* write_raw */
   waveout_wait_writable,
   waveout_frames_consumed,
   NULL, /* underruns */
   waveout_layout,
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   waveout_write_begin,
   waveout_write_end,
   NULL,  /* presentation_position */
   NULL,  /* set_pass_bytes */
   false, /* lend_complete */
   false, /* lend_tail_readable */
   NULL,  /* queue_write_avail */
   waveout_lost
};

#ifdef HAVE_MICROPHONE
#include "../microphone_driver.h"
#include <limits.h>

#define WAVEIN_BLOCKS 4

typedef struct wavein_mic
{
   HWAVEIN input;
   HANDLE ready;
   WAVEHDR header[WAVEIN_BLOCKS];
   unsigned first;
   DWORD offset;
   int submitted[WAVEIN_BLOCKS];
   retro_atomic_int_t take;
   retro_atomic_int_t failed;
   /* The reader's: a device that records and hands no block back in
    * this take is gone. */
   retro_time_t still_since;
   int still_take;
} wavein_mic_t;

static void *wavein_mic_init(void) { return &microphone_wavein; }
static void wavein_mic_free(void *ctx) {}

static void wavein_mic_close(void *ctx, void *handle)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   unsigned i;
   if (!m)
      return;
   if (m->input)
   {
      waveInReset(m->input);
      for (i = 0; i < WAVEIN_BLOCKS; i++)
         if (m->header[i].dwFlags & WHDR_PREPARED)
            waveInUnprepareHeader(m->input, &m->header[i], sizeof(WAVEHDR));
      /* Keep the buffers alive if the driver still owns a header. */
      if (waveInClose(m->input) != MMSYSERR_NOERROR)
         return;
   }
   if (m->ready)
      CloseHandle(m->ready);
   free(m);
}

static void *wavein_mic_open(void *ctx, const char *device, unsigned rate,
      unsigned latency, unsigned *new_rate)
{
   WAVEFORMATEX fmt;
   wavein_mic_t *m;
   unsigned i;
   UINT id = WAVE_MAPPER;
   size_t bytes;
   if (!ctx || !new_rate || !rate || rate > 192000)
      return NULL;
   if (device && *device && strcmp(device, "default"))
   {
      char *end;
      unsigned long index = strtoul(device, &end, 10);
      if (end == device || (*end && *end != ' ') || index >= waveInGetNumDevs())
         return NULL;
      id = (UINT)index;
   }
   bytes = sizeof(int16_t) * MAX((size_t)1, (size_t)rate *
         MIN(latency ? latency : 32, 256u) / (1000 * WAVEIN_BLOCKS));
   m = (wavein_mic_t*)calloc(1, sizeof(*m) + bytes * WAVEIN_BLOCKS);
   if (!m)
      return NULL;
   retro_atomic_int_init(&m->take, 0);
   retro_atomic_int_init(&m->failed, 0);
   memset(&fmt, 0, sizeof(fmt));
   fmt.wFormatTag = WAVE_FORMAT_PCM;
   fmt.nChannels = 1;
   fmt.wBitsPerSample = 16;
   fmt.nBlockAlign = 2;
   fmt.nSamplesPerSec = rate;
   fmt.nAvgBytesPerSec = 2 * rate;
   m->ready = CreateEvent(NULL, FALSE, FALSE, NULL);
   if (!m->ready || waveInOpen(&m->input, id, &fmt, (DWORD_PTR)m->ready,
            0, CALLBACK_EVENT) != MMSYSERR_NOERROR)
      goto error;
   for (i = 0; i < WAVEIN_BLOCKS; i++)
   {
      WAVEHDR *h = &m->header[i];
      h->lpData = (LPSTR)(m + 1) + i * bytes;
      h->dwBufferLength = (DWORD)bytes;
      m->submitted[i] = 1;
      if (waveInPrepareHeader(m->input, h, sizeof(*h)) != MMSYSERR_NOERROR ||
            waveInAddBuffer(m->input, h, sizeof(*h)) != MMSYSERR_NOERROR)
         goto error;
   }
   *new_rate = rate;
   return m;
error:
   wavein_mic_close(ctx, m);
   return NULL;
}

static bool wavein_mic_alive(const void *ctx, const void *handle)
{
   const wavein_mic_t *m = (const wavein_mic_t*)handle;
   return m && (retro_atomic_load_acquire_int(&m->take) & 1) &&
         !retro_atomic_load_acquire_int(&m->failed);
}

static bool wavein_mic_state(void *handle, bool active)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   int take;
   if (!m || retro_atomic_load_acquire_int(&m->failed))
      return false;
   take = retro_atomic_load_acquire_int(&m->take);
   if ((bool)(take & 1) == active)
      return true;
   if ((active ? waveInStart(m->input) : waveInStop(m->input)) != MMSYSERR_NOERROR)
      return false;
   retro_atomic_store_release_int(&m->take, (take + 1u) & INT_MAX);
   SetEvent(m->ready);
   return true;
}

static bool wavein_mic_start(void *ctx, void *m) { return wavein_mic_state(m, true); }
static bool wavein_mic_stop(void *ctx, void *m) { return wavein_mic_state(m, false); }

/* Only the reader requeues completed headers. A loan remains valid
 * through stop/start, which changes the take without touching its bytes. */
static void wavein_mic_release(void *handle, size_t len)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   WAVEHDR *h = &m->header[m->first];
   m->offset += (DWORD)len;
   if (m->offset != h->dwBytesRecorded)
      return;
   m->submitted[m->first] = retro_atomic_load_acquire_int(&m->take);
   h->dwBytesRecorded = 0;
   if (waveInAddBuffer(m->input, h, sizeof(*h)) != MMSYSERR_NOERROR)
      retro_atomic_store_release_int(&m->failed, 1);
   m->first = (m->first + 1) % WAVEIN_BLOCKS;
   m->offset = 0;
}

static size_t wavein_mic_available(wavein_mic_t *m)
{
   unsigned i;
   int take = retro_atomic_load_acquire_int(&m->take);
   if (!(take & 1) || retro_atomic_load_acquire_int(&m->failed))
      return 0;
   for (i = 0; i < WAVEIN_BLOCKS; i++)
   {
      WAVEHDR *h = &m->header[m->first];
      if (!(h->dwFlags & WHDR_DONE))
         break;
      if (h->dwBytesRecorded > h->dwBufferLength || (h->dwBytesRecorded & 1))
      {
         retro_atomic_store_release_int(&m->failed, 1);
         break;
      }
      if (m->submitted[m->first] == take && h->dwBytesRecorded > m->offset)
      {
         m->still_since = 0;
         return h->dwBytesRecorded - m->offset;
      }
      wavein_mic_release(m, h->dwBytesRecorded - m->offset);
   }
   if (i || m->still_take != take)
      m->still_since = 0;
   m->still_take = take;
   {
      retro_time_t now = cpu_features_get_time_usec();
      if (!m->still_since)
         m->still_since = now;
      else if (now - m->still_since >= WAVE_STALL_USEC)
         retro_atomic_store_release_int(&m->failed, 1);
   }
   return 0;
}

static const void *wavein_mic_borrow(void *handle, size_t *len)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   size_t avail = m ? wavein_mic_available(m) : 0;
   *len = MIN(*len, avail) & ~(sizeof(int16_t) - 1);
   if (!*len)
      return NULL;
   return m->header[m->first].lpData + m->offset;
}

static size_t wavein_mic_wait(void *ctx, void *handle, size_t len)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   size_t avail;
   if (!m)
      return 0;
   avail = wavein_mic_available(m);
   if (!avail && wavein_mic_alive(ctx, m))
   {
      WaitForSingleObject(m->ready, 10);
      avail = wavein_mic_available(m);
   }
   return avail;
}

static int wavein_mic_read(void *ctx, void *handle, void *dst, size_t len)
{
   wavein_mic_t *m = (wavein_mic_t*)handle;
   size_t avail;
   if (!m || !dst)
      return -1;
   avail = wavein_mic_available(m);
   len = MIN(avail, len) & ~(size_t)1;
   if (len)
   {
      memcpy(dst, m->header[m->first].lpData + m->offset, len);
      wavein_mic_release(m, len);
   }
   return (int)len;
}

microphone_driver_t microphone_wavein = {
   wavein_mic_init, wavein_mic_free, wavein_mic_read, "wavein", NULL, NULL,
   wavein_mic_open, wavein_mic_close, wavein_mic_alive, wavein_mic_start,
   wavein_mic_stop, NULL, wavein_mic_wait, NULL, wavein_mic_release, true, wavein_mic_borrow
};
#endif
