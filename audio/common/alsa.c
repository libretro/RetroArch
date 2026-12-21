/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 Daniel De Matteis
 *  Copyright (C) 2023 Jesse Talavera-Greenberg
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
#include <lists/string_list.h>
#include <string/stdstring.h>

#include <limits.h>
#include <alsa/asoundlib.h>

#include "alsa.h"

#include "../audio_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"

/* ALSA's own order for a count, which a PCM without a channel map
 * follows: the surround40, surround51 and surround71 devices'. */
static const uint32_t *alsa_default_positions(unsigned channels)
{
   static const uint32_t pos[8] = {
      AUDIO_SPEAKER_FRONT_LEFT, AUDIO_SPEAKER_FRONT_RIGHT,
      AUDIO_SPEAKER_BACK_LEFT,  AUDIO_SPEAKER_BACK_RIGHT,
      AUDIO_SPEAKER_FRONT_CENTER, AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_SPEAKER_SIDE_LEFT,  AUDIO_SPEAKER_SIDE_RIGHT };
   return (channels == 4 || channels == 6 || channels == 8) ? pos : NULL;
}

/* The device's channel map as AUDIO_SPEAKER_ positions, in the order
 * the device takes them. False when the map is unknown, the wrong
 * length, or has a position the frontend has no bit for. */
static bool alsa_positions_of_chmap(snd_pcm_t *pcm, unsigned channels,
      uint32_t *pos)
{
   snd_pcm_chmap_t *map = snd_pcm_get_chmap(pcm);
   unsigned i;
   if (!map)
      return false;
   if (map->channels != channels || channels > AUDIO_LAYOUT_ORDER_MAX)
   {
      free(map);
      return false;
   }
   for (i = 0; i < map->channels; i++)
   {
      switch (map->pos[i])
      {
         case SND_CHMAP_FL:  pos[i] = AUDIO_SPEAKER_FRONT_LEFT;    break;
         case SND_CHMAP_FR:  pos[i] = AUDIO_SPEAKER_FRONT_RIGHT;   break;
         case SND_CHMAP_FC:  pos[i] = AUDIO_SPEAKER_FRONT_CENTER;  break;
         case SND_CHMAP_LFE: pos[i] = AUDIO_SPEAKER_LOW_FREQUENCY; break;
         case SND_CHMAP_RL:  pos[i] = AUDIO_SPEAKER_BACK_LEFT;     break;
         case SND_CHMAP_RR:  pos[i] = AUDIO_SPEAKER_BACK_RIGHT;    break;
         case SND_CHMAP_RC:  pos[i] = AUDIO_SPEAKER_BACK_CENTER;   break;
         case SND_CHMAP_SL:  pos[i] = AUDIO_SPEAKER_SIDE_LEFT;     break;
         case SND_CHMAP_SR:  pos[i] = AUDIO_SPEAKER_SIDE_RIGHT;    break;
         case SND_CHMAP_FLC: pos[i] = AUDIO_SPEAKER_FRONT_LEFT_OF_CENTER;  break;
         case SND_CHMAP_FRC: pos[i] = AUDIO_SPEAKER_FRONT_RIGHT_OF_CENTER; break;
         default:
            free(map);
            return false;
      }
   }
   free(map);
   return true;
}

int alsa_init_pcm(snd_pcm_t **pcm,
   const char* device,
   snd_pcm_stream_t stream,
   unsigned rate,
   unsigned latency,
   unsigned channels,
   alsa_stream_info_t *stream_info,
   unsigned *new_rate,
   int mode)
{
   snd_pcm_format_t format;
   snd_pcm_access_t access;
   snd_pcm_uframes_t buffer_size;
   snd_pcm_hw_params_t *params    = NULL;
   snd_pcm_sw_params_t *sw_params = NULL;
   unsigned latency_usec;
   unsigned periods               = 4;
   const char *alsa_dev           = device ? device : "default";
   int errnum                     = 0;

   if (latency > UINT_MAX / 1000)
   {
      RARCH_ERR("[ALSA] Buffer duration %u ms exceeds the ALSA microsecond range.\n", latency);
      return -EINVAL;
   }
   latency_usec = latency * 1000;

   RARCH_DBG("[ALSA] Requesting device \"%s\" for %s stream...\n", alsa_dev, snd_pcm_stream_name(stream));

   if ((errnum = snd_pcm_open(pcm, alsa_dev, stream, mode)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to open %s stream on device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            alsa_dev,
            snd_strerror(errnum));

      goto error;
   }

   snd_pcm_hw_params_alloca(&params);

   if ((errnum = snd_pcm_hw_params_any(*pcm, params)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to query hardware parameters from %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   /* Honour the audio format-negotiation hint for both directions: 'Int16'
    * skips the float request and uses S16 directly. Capture wants this as
    * much as playback does - the libretro microphone interface is int16
    * only, so a float capture stream is converted back to int16 before the
    * core ever sees it. Either way we fall back to S16 if float is
    * unavailable. */
   if (     config_get_ptr()->uints.audio_format_negotiation
               == AUDIO_FORMAT_NEGOTIATION_INT16)
      format = SND_PCM_FORMAT_S16;
   else
      format = (snd_pcm_hw_params_test_format(*pcm, params, SND_PCM_FORMAT_FLOAT) == 0)
            ? SND_PCM_FORMAT_FLOAT : SND_PCM_FORMAT_S16;
   stream_info->has_float = (format == SND_PCM_FORMAT_FLOAT);

   RARCH_LOG("[ALSA] Using %s sample format for %s device \"%s\".\n",
         snd_pcm_format_name(format),
         snd_pcm_stream_name(stream),
         snd_pcm_name(*pcm)
   );

   /* Playback for the threaded pipeline opens hw and plug PCMs for
    * mmap, so the driver can lend their buffer. An ioplug or extplug
    * PCM - PulseAudio's or PipeWire's - only emulates mmap, and
    * lending it adds the copy it was meant to remove. */
   access            = SND_PCM_ACCESS_RW_INTERLEAVED;
   stream_info->mmap = false;
#ifdef HAVE_THREADS
   if (     stream == SND_PCM_STREAM_PLAYBACK
         && config_get_ptr()->bools.audio_threaded_pipeline
         && (   snd_pcm_type(*pcm) == SND_PCM_TYPE_HW
             || snd_pcm_type(*pcm) == SND_PCM_TYPE_PLUG)
         && snd_pcm_hw_params_test_access(*pcm, params,
               SND_PCM_ACCESS_MMAP_INTERLEAVED) == 0)
      access = SND_PCM_ACCESS_MMAP_INTERLEAVED;
#endif

   if ((errnum = snd_pcm_hw_params_set_access(*pcm, params, access)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to set %s access for %s device \"%s\": %s.\n",
            snd_pcm_access_name(access),
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   if ((errnum = snd_pcm_hw_params_set_format(*pcm, params, format)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to set %s format for %s device \"%s\": %s.\n",
            snd_pcm_format_name(format),
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   /* A wider count than stereo is a request: a device that will not
    * take it gets the next narrower of 6 and 4 it does take, else
    * stereo, and the caller learns the count from
    * stream_info->channels. Stereo itself is required. */
   if (channels > 2)
   {
      unsigned want = channels;
      while (channels > 2
            && snd_pcm_hw_params_test_channels(*pcm, params, channels) < 0)
         channels = (channels > 6) ? 6 : (channels > 4) ? 4 : 2;
      if (     channels > 2
            && (errnum = snd_pcm_hw_params_set_channels(*pcm, params, channels)) < 0)
         channels = 2;
      if (channels != want)
         RARCH_WARN("[ALSA] %s device \"%s\" would not open with %u channels; opening %u.\n",
               snd_pcm_stream_name(stream),
               snd_pcm_name(*pcm),
               want,
               channels);
   }
   if (channels <= 2
         && (errnum = snd_pcm_hw_params_set_channels(*pcm, params, channels)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to set %u-channel audio for %s device \"%s\": %s.\n",
            channels,
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }
   stream_info->frame_bits = snd_pcm_format_physical_width(format) * channels;
   stream_info->channels   = channels;
   stream_info->layout     = 0;
   stream_info->permute    = false;

   /* Don't allow rate resampling when probing for the default rate (but ignore if this call fails) */
   if ((errnum = snd_pcm_hw_params_set_rate_resample(*pcm, params, false)) < 0)
   {
      RARCH_WARN("[ALSA] Failed to request a default unsampled rate for %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));
   }

   if ((errnum = snd_pcm_hw_params_set_rate_near(*pcm, params, &rate, 0)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to request a rate near %uHz for %s device \"%s\": %s.\n",
            rate,
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   stream_info->rate = rate;

   if (new_rate)
      *new_rate = rate;

   if ((snd_pcm_hw_params_set_buffer_time_near(*pcm, params, &latency_usec, NULL)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to request a buffer time near %uus for %s device \"%s\": %s.\n",
            latency_usec,
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;

   }

   if ((errnum = snd_pcm_hw_params_set_periods_near(*pcm, params, &periods, NULL)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to request %u periods per buffer for %s device \"%s\": %s.\n",
            periods,
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   if ((errnum = snd_pcm_hw_params(*pcm, params)) < 0)
   { /* This calls snd_pcm_prepare() under the hood */
      RARCH_ERR("[ALSA] Failed to install hardware parameters for %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   /* Wider than stereo: what the device says its channels are, in
    * its order, or ALSA's order for the count where it says nothing.
    * The driver permutes the frontend's frames into that order. */
   if (channels > 2)
   {
      uint32_t        map[AUDIO_LAYOUT_ORDER_MAX];
      const uint32_t *pos      = map;
      bool            from_map = alsa_positions_of_chmap(*pcm, channels, map);
      bool            identity = true;
      if (!from_map)
         pos = alsa_default_positions(channels);
      if (pos && audio_layout_order(pos, channels, &stream_info->layout,
               stream_info->order, &identity))
      {
         stream_info->permute = !identity;
         RARCH_LOG("[ALSA] %s device \"%s\" opened with %u channels, layout 0x%03x from %s%s.\n",
               snd_pcm_stream_name(stream), snd_pcm_name(*pcm), channels,
               stream_info->layout,
               from_map ? "its channel map" : "ALSA's default order",
               identity ? "" : ", permuted from the frontend's order");
      }
      else
      {
         stream_info->layout = 0;
         RARCH_LOG("[ALSA] %s device \"%s\" opened with %u channels; no usable channel map, the requested layout is assumed.\n",
               snd_pcm_stream_name(stream), snd_pcm_name(*pcm), channels);
      }
   }

   /* Shouldn't have to bother with this,
    * but some drivers are apparently broken. */
   if ((errnum = snd_pcm_hw_params_get_period_size(params, &stream_info->period_frames, NULL)) < 0)
   {
      RARCH_WARN("[ALSA] Failed to get an exact period size from %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));
      RARCH_WARN("[ALSA] Trying the minimum period size instead.\n");

      if ((errnum = snd_pcm_hw_params_get_period_size_min(params, &stream_info->period_frames, NULL)) < 0)
      {
         RARCH_ERR("[ALSA] Failed to get min period size from %s device \"%s\": %s.\n",
               snd_pcm_stream_name(stream),
               snd_pcm_name(*pcm),
               snd_strerror(errnum));
         goto error;
      }
   }

   /* snd_pcm_frames_to_bytes returns a signed count and a negative
    * value is its error; the field it is stored in is unsigned, so
    * the test has to be on the return value. It was made after the
    * store, where it could never be true, and a failure would have
    * been carried on as an enormous size. The error's message came
    * from the frame count too, not from the return. */
   {
      ssize_t bytes = snd_pcm_frames_to_bytes(*pcm, stream_info->period_frames);
      if (bytes < 0)
      {
         RARCH_ERR("[ALSA] Failed to convert a period size of %lu frames to bytes: %s.\n",
               (unsigned long)stream_info->period_frames,
               snd_strerror((int)bytes));
         goto error;
      }
      stream_info->period_size = (size_t)bytes;
   }

   RARCH_LOG("[ALSA] Period: %u periods per buffer (%lu frames, %lu bytes).\n",
         periods,
         stream_info->period_frames,
         stream_info->period_size);

   if ((errnum = snd_pcm_hw_params_get_buffer_size(params, &buffer_size)) < 0)
   {
      RARCH_WARN("[ALSA] Failed to get exact buffer size from %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));
      RARCH_WARN("[ALSA] Trying the maximum buffer size instead.\n");

      if ((errnum = snd_pcm_hw_params_get_buffer_size_max(params, &buffer_size)) < 0)
      {
         RARCH_ERR("[ALSA] Failed to get max buffer size from %s device \"%s\": %s.\n",
               snd_pcm_stream_name(stream),
               snd_pcm_name(*pcm),
               snd_strerror(errnum));
         goto error;
      }
   }


   {
      ssize_t bytes = snd_pcm_frames_to_bytes(*pcm, buffer_size);
      if (bytes < 0)
      {
         RARCH_ERR("[ALSA] Failed to convert a buffer size of %lu frames to bytes: %s.\n",
               (unsigned long)buffer_size,
               snd_strerror((int)bytes));
         goto error;
      }
      stream_info->buffer_size   = (size_t)bytes;
      stream_info->buffer_frames = buffer_size;
   }
   RARCH_LOG("[ALSA] Buffer size: %lu frames (%lu bytes).\n",
         (unsigned long)buffer_size, (unsigned long)stream_info->buffer_size);

   stream_info->can_pause = snd_pcm_hw_params_can_pause(params);

   RARCH_LOG("[ALSA] Can pause: %s.\n", stream_info->can_pause ? "yes" : "no");
   stream_info->mmap = (access == SND_PCM_ACCESS_MMAP_INTERLEAVED);
   if (stream_info->mmap)
      RARCH_LOG("[ALSA] Opened for mmap: the threaded pipeline writes into the device's buffer.\n");

   snd_pcm_sw_params_alloca(&sw_params);

   if ((errnum = snd_pcm_sw_params_current(*pcm, sw_params)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to query current software parameters for %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   if ((errnum = snd_pcm_sw_params_set_start_threshold(*pcm, sw_params, buffer_size / 2)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to set start %lu-frame threshold for %s device \"%s\": %s.\n",
            buffer_size / 2,
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }

   stream_info->start_frames = buffer_size / 2;

   if ((errnum = snd_pcm_sw_params(*pcm, sw_params)) < 0)
   {
      RARCH_ERR("[ALSA] Failed to install software parameters for %s device \"%s\": %s.\n",
            snd_pcm_stream_name(stream),
            snd_pcm_name(*pcm),
            snd_strerror(errnum));

      goto error;
   }


   RARCH_LOG("[ALSA] Initialized %s device \"%s\".\n",
         snd_pcm_stream_name(stream),
         snd_pcm_name(*pcm));

   return 0;

error:
   if (*pcm)
   {
      alsa_free_pcm(*pcm);
      *pcm = NULL;
   }

   return errnum;
}

void alsa_free_pcm(snd_pcm_t *pcm)
{
   if (pcm)
   {
      int errnum = 0;

      if ((errnum = snd_pcm_drop(pcm)) < 0)
      {
         RARCH_WARN("[ALSA] Failed to drop remaining samples in %s stream \"%s\": %s.\n",
               snd_pcm_stream_name(snd_pcm_stream(pcm)),
               snd_pcm_name(pcm),
               snd_strerror(errnum));
      }

      if ((errnum = snd_pcm_close(pcm)) < 0)
      {
         RARCH_WARN("[ALSA] Failed to close %s stream \"%s\": %s.\n",
               snd_pcm_stream_name(snd_pcm_stream(pcm)),
               snd_pcm_name(pcm),
               snd_strerror(errnum));
      }
   }
}

bool alsa_start_pcm(snd_pcm_t *pcm)
{
   int errnum = 0;
   snd_pcm_state_t pcm_state;

   if (!pcm)
      return false;

   pcm_state = snd_pcm_state(pcm);
   switch (pcm_state)
   {
      case SND_PCM_STATE_PAUSED: /* If we're unpausing a valid (but paused) stream... */
         if ((errnum = snd_pcm_pause(pcm, false)) < 0) /* ...but we failed... */
            goto error;

         break;
      case SND_PCM_STATE_SETUP:
         /* A capture device that refused pause was stopped with drop. */
         if ((errnum = snd_pcm_prepare(pcm)) < 0)
            goto error;
         /* fall through */
      case SND_PCM_STATE_PREPARED:
         /* If we're starting this stream for the first time... */
         if ((errnum = snd_pcm_start(pcm)) < 0) /* ..but we failed... */
            goto error;

         break;
      case SND_PCM_STATE_RUNNING:
         RARCH_DBG("[ALSA] %s stream \"%s\" is already running, no action needed.\n",
            snd_pcm_stream_name(snd_pcm_stream(pcm)),
            snd_pcm_name(pcm));
         return true;
      default:
         RARCH_ERR("[ALSA] Failed to start %s stream \"%s\" in unexpected state %s.\n",
                   snd_pcm_stream_name(snd_pcm_stream(pcm)),
                   snd_pcm_name(pcm),
                   snd_pcm_state_name(pcm_state));
         return false;
   }

   RARCH_DBG("[ALSA] Started %s stream \"%s\", transitioning from %s to %s.\n",
             snd_pcm_stream_name(snd_pcm_stream(pcm)),
             snd_pcm_name(pcm),
             snd_pcm_state_name(pcm_state),
             snd_pcm_state_name(snd_pcm_state(pcm)));

   return true;

error:
   RARCH_ERR("[ALSA] Failed to start %s stream \"%s\" in state %s: %s.\n",
             snd_pcm_stream_name(snd_pcm_stream(pcm)),
             snd_pcm_name(pcm),
             snd_pcm_state_name(pcm_state),
             snd_strerror(errnum));

   return false;
}

bool alsa_stop_pcm(snd_pcm_t *pcm)
{
   int errnum = 0;
   snd_pcm_state_t pcm_state;

   if (!pcm)
      return false;

   pcm_state = snd_pcm_state(pcm);
   switch (pcm_state)
   {
      case SND_PCM_STATE_SETUP:
         return true;
      case SND_PCM_STATE_PAUSED:
         RARCH_DBG("[ALSA] %s stream \"%s\" is already paused, no action needed.\n",
            snd_pcm_stream_name(snd_pcm_stream(pcm)),
            snd_pcm_name(pcm));
         return true;
      case SND_PCM_STATE_PREPARED:
         RARCH_DBG("[ALSA] %s stream \"%s\" is prepared but not running, no action needed.\n",
            snd_pcm_stream_name(snd_pcm_stream(pcm)),
            snd_pcm_name(pcm));
         return true;
      case SND_PCM_STATE_RUNNING:
         /* Stop recording even when the device cannot preserve its queue. */
         if (snd_pcm_pause(pcm, true) < 0 && (errnum = snd_pcm_drop(pcm)) < 0)
            goto error;

         break;
      default:
         RARCH_ERR("[ALSA] Failed to stop %s stream \"%s\" in unexpected state %s.\n",
                   snd_pcm_stream_name(snd_pcm_stream(pcm)),
                   snd_pcm_name(pcm),
                   snd_pcm_state_name(pcm_state));

         return false;
   }

   RARCH_DBG("[ALSA] Stopped %s stream \"%s\", transitioning from %s to %s.\n",
             snd_pcm_stream_name(snd_pcm_stream(pcm)),
             snd_pcm_name(pcm),
             snd_pcm_state_name(pcm_state),
             snd_pcm_state_name(snd_pcm_state(pcm)));

   return true;

error:
   RARCH_ERR("[ALSA] Failed to stop %s stream \"%s\" in state %s: %s.\n",
             snd_pcm_stream_name(snd_pcm_stream(pcm)),
             snd_pcm_name(pcm),
             snd_pcm_state_name(pcm_state),
             snd_strerror(errnum));

   return false;
}

#ifdef HAVE_RAC3
/* Only digital aliases accept the IEC958 channel status arguments.
 * The selector may supply a card and device, never another PCM chain. */
bool alsa_ac3_device(const char *device, unsigned rate, char *out, size_t cap)
{
   const char *args;
   size_t base;
   int n;
   if (!device || !*device)
      device = "iec958";
   base = strcspn(device, ":");
   if (!((base == 6 && !strncmp(device, "iec958", 6))
         || (base == 5 && !strncmp(device, "spdif", 5))
         || (base == 4 && !strncmp(device, "hdmi", 4))))
      return false;
   args = device + base;
   if (*args && (strspn(args + 1,
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-,=")
            != strlen(args + 1) || strstr(args, "AES")))
      return false;
   n = snprintf(out, cap, "%s%sAES0=0x06,AES3=0x%02x", device,
         *args ? (args[1] ? "," : "") : ":",
         (unsigned)(rate == 44100 ? IEC958_AES3_CON_FS_44100 :
                    rate == 32000 ? IEC958_AES3_CON_FS_32000 : IEC958_AES3_CON_FS_48000));
   return n >= 0 && (size_t)n < cap;
}

#endif

struct string_list *alsa_device_list_type_new(const char* type)
{
   void **hints, **n;
   union string_list_elem_attr attr;
   struct string_list *s = string_list_new();

   if (!s)
      return NULL;

   attr.i = 0;

   if (snd_device_name_hint(-1, "pcm", &hints) != 0)
   {
      string_list_free(s);
      return NULL;
   }

   n      = hints;

   while (*n)
   {
      char *io = snd_device_name_get_hint(*n, "IOID");

      /* A missing direction means the PCM supports both. */
      if (!io || string_is_equal(io, type))
      {
         char *name = snd_device_name_get_hint(*n, "NAME");
         if (name)
         {
            string_list_append(s, name, attr);
#ifdef HAVE_RAC3
            if (*name && string_is_equal(type, "Output"))
            {
               char device[256];
               if (alsa_ac3_device(name, 48000, device, sizeof(device)))
               {
                  /* The validated carrier name includes longer AES arguments. */
                  snprintf(device, sizeof(device), "ac3:%s", name);
                  string_list_append(s, device, attr);
               }
            }
#endif
            free(name);
         }
      }
      free(io);

      n++;
   }

   /* free hint buffer too */
   snd_device_name_free_hint(hints);

   return s;
}
