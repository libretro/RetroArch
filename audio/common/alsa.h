/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2023 The RetroArch team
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


#ifndef _RETROARCH_ALSA
#define _RETROARCH_ALSA

#include <stdint.h>
#include <boolean.h>

/* Header file for common functions that are used by alsa and alsathread. */

/**
 * Used for info that's common to all pcm devices
 * that's relevant for our purposes.
 */
typedef struct alsa_stream_info
{
   size_t buffer_size;
   size_t period_size;
   snd_pcm_uframes_t period_frames;
   unsigned int frame_bits;
   unsigned int rate;
   /* The channels the device was opened with - what was asked for,
    * or stereo when the device would not take that - and, for a
    * wider count, the speaker layout the device's own channel map
    * reports, as AUDIO_SPEAKER_ positions: which pair a six-channel
    * device drives from the back or the sides is the device's to
    * say, not the request's. 0 when no layout could be worked out. */
   unsigned int channels;
   uint32_t     layout;
   /* Device channel k takes the frontend's slot order[k], where
    * permute says the two orders differ. */
   uint8_t      order[8];
   /* The start threshold, which a lent span's commit has to honour
    * itself: snd_pcm_mmap_commit() never starts the stream. */
   snd_pcm_uframes_t start_frames;
   snd_pcm_uframes_t buffer_frames;
   bool has_float;
   bool can_pause;
   /* Opened for mmap access: written through snd_pcm_mmap_writei(),
    * which is the only write such a PCM accepts, and lendable. */
   bool mmap;
   bool permute;
} alsa_stream_info_t;

int alsa_init_pcm(snd_pcm_t **pcm,
      const char* device,
      snd_pcm_stream_t stream,
      unsigned rate,
      unsigned latency,
      unsigned channels,
      alsa_stream_info_t *stream_info,
      unsigned *new_rate,
      int mode);

void alsa_free_pcm(snd_pcm_t *pcm);
void *alsa_device_list_new(void *data);
#ifdef HAVE_RAC3
bool alsa_ac3_device(const char *device, unsigned rate, char *out, size_t cap);
#endif
struct audio_device_list *alsa_device_list_type_new(const char* type);
void alsa_device_list_free(void *data, void *array_list_data);

bool alsa_start_pcm(snd_pcm_t *pcm);
bool alsa_stop_pcm(snd_pcm_t *pcm);

#endif /* _RETROARCH_ALSA */
