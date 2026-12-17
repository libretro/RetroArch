/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#define ALSA_PCM_NEW_HW_PARAMS_API
#define ALSA_PCM_NEW_SW_PARAMS_API
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include <sys/asoundlib.h>
#include <retro_math.h>

#include "../audio_driver.h"
#include "../../verbosity.h"

#define MAX_FRAG_SIZE 3072
#define DEFAULT_RATE 48000

#define CHANNELS 2

typedef struct alsa
{
   snd_pcm_t *pcm;
   /* One block of the caller's audio, handed to the device whole:
    * snd_pcm_write copies it, so the block is free again on return. */
   uint8_t *buffer;
   /* The device's own queue, in bytes, as the channel setup reported
    * it: fragment size times fragments. */
   size_t queue_size;
   /* Times the device reported it had run out of audio. Counted where
    * the status says so, on the write path, which is why it is counted
    * and not said: a log line there costs part of the margin it is
    * reporting on. The frontend shows it and logs the total once at
    * teardown. */
   retro_atomic_size_t underruns;
   unsigned buffer_ptr;
   unsigned buf_size;
   unsigned rate;
   bool nonblock;
   bool has_float;
   bool can_pause;
   bool is_paused;
} alsa_qsa_t;

typedef long snd_pcm_sframes_t;

static void *alsa_qsa_init(const char *device,
      unsigned rate, unsigned latency, 
      unsigned *new_rate)
{
   int err, card, dev;
   snd_pcm_channel_info_t pi;
   snd_pcm_channel_params_t params = {0};
   snd_pcm_channel_setup_t setup   = {0};
   alsa_qsa_t *alsa                = (alsa_qsa_t*)calloc(1, sizeof(alsa_qsa_t));
   if (!alsa)
      return NULL;

   (void)device;

   if ((err = snd_pcm_open_preferred(&alsa->pcm, &card, &dev,
               SND_PCM_OPEN_PLAYBACK)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Audio open error: %s.\n",
            snd_strerror(err));
      goto error;
   }

   if ((err = snd_pcm_nonblock_mode(alsa->pcm, 1)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Can't set blocking mode: %s.\n",
            snd_strerror(err));
      goto error;
   }

   memset(&pi, 0, sizeof(pi));
   pi.channel = SND_PCM_CHANNEL_PLAYBACK;
   if ((err = snd_pcm_channel_info(alsa->pcm, &pi)) < 0)
   {
      RARCH_ERR("[ALSA QSA] snd_pcm_channel_info failed: %s.\n",
            snd_strerror(err));
      goto error;
   }

   memset(&params, 0, sizeof(params));

   params.channel = SND_PCM_CHANNEL_PLAYBACK;
   params.mode    = SND_PCM_MODE_BLOCK;

   params.format.interleave = 1;
   params.format.format     = SND_PCM_SFMT_S16_LE;
   /* The rate the frontend asked for, not a fixed one: a core at
    * 44.1 kHz was played out at 48 and nothing was told, so the
    * pitch was off by a tenth for the whole session. */
   params.format.rate       = rate ? rate : DEFAULT_RATE;
   params.format.voices     = CHANNELS;

   params.start_mode = SND_PCM_START_FULL;
   params.stop_mode  = SND_PCM_STOP_STOP;

   params.buf.block.frag_size = pi.max_fragment_size;
   params.buf.block.frags_min = 2;
   params.buf.block.frags_max = 8;

   RARCH_LOG("[ALSA QSA] Fragment size: %d.\n", params.buf.block.frag_size);
   RARCH_LOG("[ALSA QSA] Min Fragment size: %d.\n", params.buf.block.frags_min);
   RARCH_LOG("[ALSA QSA] Max Fragment size: %d.\n", params.buf.block.frags_max);

   if ((err = snd_pcm_channel_params(alsa->pcm, &params)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Channel Parameter Error: %s.\n",
            snd_strerror(err));
      goto error;
   }

   setup.channel = SND_PCM_CHANNEL_PLAYBACK;

   if ((err = snd_pcm_channel_setup(alsa->pcm, &setup)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Channel Parameter Read Back Error: %s.\n",
            snd_strerror(err));
      goto error;
   }

   /* What the device settled on. The rate it took is the rate the
    * frontend must resample to; it is reported through new_rate,
    * which is how every other driver says so. */
   alsa->rate = params.format.rate;
   if (new_rate)
      *new_rate = alsa->rate;

   /* QNX reports no transfer granularity, so there is nothing for a
    * block size to be rounded to and the block follows the latency.
    * It used to take block_frames * 4 - a number a user set for an
    * Android device's burst, applied here to a different platform. */
   alsa->buf_size = next_pow2(32 * latency);
   if (!alsa->buf_size)
      alsa->buf_size = 256;

   /* The queue the device settled on; what the parameters asked for
    * when the setup does not say. */
   if (setup.buf.block.frag_size > 0 && setup.buf.block.frags > 0)
      alsa->queue_size = (size_t)setup.buf.block.frag_size
            * (size_t)setup.buf.block.frags;
   else
      alsa->queue_size = (size_t)params.buf.block.frag_size
            * (size_t)params.buf.block.frags_max;

   RARCH_LOG("[ALSA QSA] Buffer: a block of %u bytes, a device queue of %u bytes at %u Hz.\n",
         alsa->buf_size, (unsigned)alsa->queue_size, alsa->rate);

   if ((err = snd_pcm_channel_prepare(alsa->pcm,
               SND_PCM_CHANNEL_PLAYBACK)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Channel Prepare Error: %s.\n",
            snd_strerror(err));
      goto error;
   }

   alsa->buffer = (uint8_t*)calloc(1, alsa->buf_size);
   if (!alsa->buffer)
      goto error;

   alsa->has_float = false;
   retro_atomic_size_init(&alsa->underruns, 0);
   alsa->can_pause = true;
   RARCH_LOG("[ALSA QSA] Can pause: %s.\n",
         alsa->can_pause ? "yes" : "no");

   return alsa;

error:
   /* NULL, because that is what the frontend tests for. (void*)-1 was
    * read as a live driver, and the first write dereferenced it. The
    * device and the allocation went with it, one per failed init. */
   if (alsa->pcm)
      snd_pcm_close(alsa->pcm);
   free(alsa->buffer);
   free(alsa);
   return NULL;
}

static int check_pcm_status(void *data, int channel_type)
{
   snd_pcm_channel_status_t status;
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   int ret          = EOK;

   memset(&status, 0, sizeof (status));
   status.channel = channel_type;

   if ((ret = snd_pcm_channel_status(alsa->pcm, &status)) == 0)
   {
      if (status.status == SND_PCM_STATUS_UNSECURE)
      {
         RARCH_ERR("[ALSA QSA] check_pcm_status got SND_PCM_STATUS_UNSECURE, aborting playback.\n");
         ret = -EPROTO;
      }
      else if (status.status == SND_PCM_STATUS_UNDERRUN)
      {
         retro_atomic_fetch_add_size(&alsa->underruns, 1);
         if ((ret = snd_pcm_channel_prepare(alsa->pcm, channel_type)) < 0)
         {
            RARCH_ERR("[ALSA QSA] Invalid state detected for underrun on snd_pcm_channel_prepare: %s.\n",
                  snd_strerror(ret));
            ret = -EPROTO;
         }
      }
      else if (status.status == SND_PCM_STATUS_OVERRUN)
      {
         RARCH_LOG("[ALSA QSA] check_pcm_status: SNDP_CM_STATUS_OVERRUN.\n");
         if ((ret = snd_pcm_channel_prepare(alsa->pcm, channel_type)) < 0)
         {
            RARCH_ERR("[ALSA QSA] Invalid state detected for overrun on snd_pcm_channel_prepare: %s.\n",
                  snd_strerror(ret));
            ret = -EPROTO;
         }
      }
      else if (status.status == SND_PCM_STATUS_CHANGE)
      {
         RARCH_LOG("[ALSA QSA] check_pcm_status: SNDP_CM_STATUS_CHANGE.\n");
         if ((ret = snd_pcm_channel_prepare(alsa->pcm, channel_type)) < 0)
         {
            RARCH_ERR("[ALSA QSA] Invalid state detected for change on snd_pcm_channel_prepare: %s.\n",
                  snd_strerror(ret));
            ret = -EPROTO;
         }
      }
   }
   else
   {
      RARCH_ERR("[ALSA QSA] check_pcm_status failed: %s.\n", snd_strerror(ret));
      if (ret == -ESRCH)
         ret = -EBADF;
   }

   return ret;
}

/* How many times a blocking write retries a device that says it is
 * full before giving up and reporting what went. A device that has
 * stopped draining - stopped, or gone - would otherwise hold the
 * calling thread for ever, and the caller can do something with a
 * short write. */
#define QSA_WRITE_RETRIES 128

/* The caller owns a direct block until this synchronous write returns.
 * Keep only bytes the device did not take, including a refused block. */
static snd_pcm_sframes_t alsa_qsa_submit(alsa_qsa_t *alsa, const void *block)
{
   snd_pcm_sframes_t written = snd_pcm_write(alsa->pcm, block, alsa->buf_size);
   size_t used = written > 0 ? MIN((size_t)written, alsa->buf_size) : 0;
   alsa->buffer_ptr = alsa->buf_size - (unsigned)used;
   if (alsa->buffer_ptr && (used || block != alsa->buffer))
      memmove(alsa->buffer, (const uint8_t*)block + used, alsa->buffer_ptr);
   return written;
}

static ssize_t alsa_qsa_write(void *data, const void *buf, size_t len)
{
   ssize_t _len = 0;
   unsigned retries = 0;
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;

   while (len)
   {
      size_t avail_write = MIN(alsa->buf_size - alsa->buffer_ptr, len);

      const void *block = alsa->buffer;

      if (avail_write)
      {
         if (avail_write == alsa->buf_size)
            block = buf;
         else
            memcpy(alsa->buffer + alsa->buffer_ptr, buf, avail_write);

         alsa->buffer_ptr   += avail_write;
         buf                 = (void*)((uint8_t*)buf + avail_write);
         len                -= avail_write;
         _len               += avail_write;
      }

      if (alsa->buffer_ptr >= alsa->buf_size)
      {
         snd_pcm_sframes_t frames = alsa_qsa_submit(alsa, block);

         if (frames <= 0)
         {
            int ret;

            /* The device is full. The block stays where it is - it is
             * written again on the next call - and the caller is told
             * how much was taken, which is what a non-blocking write
             * means. It used to advance the index and clear the
             * pointer here, which threw the block away and reported
             * it as written: silent dropouts on every full device,
             * and in blocking mode a spin that dropped a block a
             * turn until the caller's length ran out. */
            /* Bytes taken from the caller include the retained block; a block staged and not yet given to the device
             * was taken on this call or an earlier one either way, and
             * goes out on the next. So the count is _len, and a call
             * that finds the staging already full and the device
             * refusing takes nothing and says so. */
            if (frames == -EAGAIN)
            {
               if (alsa->nonblock || ++retries > QSA_WRITE_RETRIES)
                  return _len;
               continue;
            }

            ret = check_pcm_status(alsa, SND_PCM_CHANNEL_PLAYBACK);

            if (ret == -EPROTO || ret == -EBADF)
               return -1;
            if (++retries > QSA_WRITE_RETRIES)
               return _len;
            /* Prepared again after an underrun: the block goes out
             * on the next turn of the loop. */
            continue;
         }

         retries = 0;
      }
   }

   return _len;
}

/* The full staging block to the device, once, without waiting. True
 * when it went; a refused block stays staged for the next try. */
static bool alsa_qsa_flush(alsa_qsa_t *alsa, bool *fatal)
{
   snd_pcm_sframes_t frames = alsa_qsa_submit(alsa, alsa->buffer);
   if (frames > 0)
      return true;
   if (frames != -EAGAIN)
   {
      int ret = check_pcm_status(alsa, SND_PCM_CHANNEL_PLAYBACK);
      if (ret == -EPROTO || ret == -EBADF)
         *fatal = true;
   }
   return false;
}

static size_t alsa_qsa_write_begin(void *data, size_t len, void **region)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   bool fatal       = false;
   size_t span;
   *region          = NULL;
   if (     alsa->buffer_ptr >= alsa->buf_size
         && !alsa_qsa_flush(alsa, &fatal))
      return 0;
   span  = alsa->buf_size - alsa->buffer_ptr;
   if (span > len)
      span = len;
   span &= ~(size_t)3;
   if (span)
      *region = alsa->buffer + alsa->buffer_ptr;
   return span;
}

static ssize_t alsa_qsa_write_end(void *data, size_t len)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   bool fatal       = false;
   len             &= ~(size_t)3;
   alsa->buffer_ptr += (unsigned)len;
   if (alsa->buffer_ptr >= alsa->buf_size)
      alsa_qsa_flush(alsa, &fatal);
   return fatal ? -1 : (ssize_t)len;
}

static bool alsa_qsa_stop(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;

   if (alsa->can_pause && !alsa->is_paused)
   {
      int ret = snd_pcm_playback_pause(alsa->pcm);
      if (ret < 0)
         return false;

      alsa->is_paused = true;
   }

   return true;
}

static bool alsa_qsa_alive(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   if (alsa)
      return !alsa->is_paused;
   return false;
}

static bool alsa_qsa_start(void *data, bool is_shutdown)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;

   if (alsa->can_pause && alsa->is_paused)
   {
      int ret = snd_pcm_playback_resume(alsa->pcm);

      if (ret < 0)
      {
         RARCH_ERR("[ALSA QSA] Failed to unpause: %s.\n",
               snd_strerror(ret));
         return false;
      }

      alsa->is_paused = false;
   }

   return true;
}

static void alsa_qsa_set_nonblock_state(void *data, bool state)
{
   int err;
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;

   if ((err = snd_pcm_nonblock_mode(alsa->pcm, state)) < 0)
   {
      RARCH_ERR("[ALSA QSA] Can't set blocking mode to %d: %s.\n", state,
            snd_strerror(err));
      return;
   }

   alsa->nonblock = state;
}

static bool alsa_qsa_use_float(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   return alsa->has_float;
}

static void alsa_qsa_free(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;

   if (alsa)
   {
      if (alsa->pcm)
      {
         snd_pcm_close(alsa->pcm);
         alsa->pcm = NULL;
      }
      free(alsa->buffer);
      free(alsa);
   }
}

/* What a non-blocking write takes now: the rest of the staging block,
 * and as many whole blocks as the device queue has room for - a block
 * goes to the device whole or not at all. A paused device takes
 * nothing, so only the staging counts then. */
static size_t alsa_qsa_write_avail(void *data)
{
   snd_pcm_channel_status_t status;
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   size_t      room = alsa->buf_size - alsa->buffer_ptr;

   if (alsa->is_paused)
      return room;

   memset(&status, 0, sizeof(status));
   status.channel = SND_PCM_CHANNEL_PLAYBACK;
   if (snd_pcm_channel_status(alsa->pcm, &status) == 0 && status.free > 0)
   {
      size_t free_bytes = ((size_t)status.free < alsa->queue_size)
            ? (size_t)status.free : alsa->queue_size;
      room += free_bytes - free_bytes % alsa->buf_size;
   }
   return room;
}

/* The staging block and the device queue: everything between write()
 * returning and the device playing it. */
static size_t alsa_qsa_buffer_size(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   return alsa->buf_size + alsa->queue_size;
}

static size_t alsa_qsa_underruns(void *data)
{
   alsa_qsa_t *alsa = (alsa_qsa_t*)data;
   return alsa ? retro_atomic_load_acquire_size(&alsa->underruns) : 0;
}

audio_driver_t audio_alsa = {
   alsa_qsa_init,
   alsa_qsa_write,
   alsa_qsa_stop,
   alsa_qsa_start,
   alsa_qsa_alive,
   alsa_qsa_set_nonblock_state,
   alsa_qsa_free,
   alsa_qsa_use_float,
   "alsa",
   NULL,
   NULL,
   alsa_qsa_write_avail,
   alsa_qsa_buffer_size,
   NULL, /* write_raw */
   NULL, /* wait_writable */
   NULL, /* frames_consumed */
   alsa_qsa_underruns,
   NULL, /* layout */
   NULL, /* frames_consumed_fallback */
   NULL, /* device_clock_ppm */
   NULL, /* thread_grant */
   alsa_qsa_write_begin,
   alsa_qsa_write_end
};
