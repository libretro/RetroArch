/*  RetroArch - A frontend for libretro.
 *  Copyright (c) 2024 Aleksander Mazur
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

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_endianness.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "record_wav.h"
#include "../../verbosity.h"

/* Through "data"'s size, with the format chunk's extension */
#define RECORD_WAV_HEADER   68
#define RECORD_WAV_RIFF_AT  4
/* What both sizes, of 32 bits, can count, in whole frames of up to eight
 * channels */
#define RECORD_WAV_MAX_DATA (0xfffffff0u - RECORD_WAV_HEADER)

typedef struct
{
   RFILE *file;
   size_t frame_bytes;
   uint32_t data_bytes;    /* written so far */
   unsigned data_size_at;  /* where the header has them */
   bool full;              /* closed at the size limit, complete */
   bool failed;            /* closed where it could not be written */
   bool ours;              /* there was no such file before */
   char path[1];
} record_wav_t;

static uint8_t *record_wav_put(uint8_t *out, uint32_t value, unsigned bytes)
{
   for (; bytes; bytes--, value >>= 8)
      *out++ = (uint8_t)value;
   return out;
}

static uint8_t *record_wav_tag(uint8_t *out, const char *tag)
{
   memcpy(out, tag, 4);
   return out + 4;
}

static bool record_wav_write(record_wav_t *wav, const void *data,
      size_t bytes)
{
   return filestream_write(wav->file, data, (int64_t)bytes)
      == (int64_t)bytes;
}

static bool record_wav_write_header(record_wav_t *wav, unsigned channels,
      uint32_t rate)
{
   static const uint8_t pcm_guid[14] = {
      0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00,
      0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71
   };
   uint8_t header[RECORD_WAV_HEADER];
   uint8_t *out     = header;
   bool extended    = channels > 2;
   unsigned block   = channels * 2;
   unsigned size    = extended ? 68 : 44;
   /* Of a recording that is never finished; put right when it is. Four
    * hours, or what fits. */
   uint32_t length  = RECORD_WAV_MAX_DATA;
   if (rate < length / (4 * 60 * 60) / block)
      length        = 4 * 60 * 60 * rate * block;

   out = record_wav_tag(out, "RIFF");
   out = record_wav_put(out, size - 8 + length, 4);
   out = record_wav_tag(out, "WAVE");
   out = record_wav_tag(out, "fmt ");
   out = record_wav_put(out, extended ? 40 : 16, 4);
   out = record_wav_put(out, extended ? 0xfffe : 1, 2);
   out = record_wav_put(out, channels, 2);
   out = record_wav_put(out, rate, 4);
   out = record_wav_put(out, rate * block, 4);
   out = record_wav_put(out, block, 2);
   out = record_wav_put(out, 16, 2);
   if (extended)
   {
      out = record_wav_put(out, 22, 2);
      out = record_wav_put(out, 16, 2);
      /* The speakers of quad, 5.1 and 7.1, in the order they arrive */
      out = record_wav_put(out, channels == 4 ? 0x33
            : channels == 6 ? 0x3f : channels == 8 ? 0x63f : 0, 4);
      out = record_wav_put(out, 1, 2);
      memcpy(out, pcm_guid, sizeof(pcm_guid));
      out += sizeof(pcm_guid);
   }
   out = record_wav_tag(out, "data");
   record_wav_put(out, length, 4);

   wav->frame_bytes  = block;
   wav->data_size_at = size - 4;
   return record_wav_write(wav, header, size);
}

static bool record_wav_put_at(record_wav_t *wav, unsigned offset,
      uint32_t value)
{
   uint8_t bytes[4];
   record_wav_put(bytes, value, 4);
   return filestream_seek(wav->file, offset,
            RETRO_VFS_SEEK_POSITION_START) == 0
      && record_wav_write(wav, bytes, 4);
}

static bool record_wav_close(record_wav_t *wav)
{
   bool ok   = record_wav_put_at(wav, RECORD_WAV_RIFF_AT,
            wav->data_size_at + 4 - 8 + wav->data_bytes)
      && record_wav_put_at(wav, wav->data_size_at, wav->data_bytes);
   /* The last of it may be written only now */
   if (filestream_close(wav->file) != 0)
      ok     = false;
   wav->file = NULL;
   return ok;
}

/* The disk is full, or gone. The sizes are put right for what the file
 * did take, which needs no room: what is buffered for the end of it
 * would keep them from being written, so it is opened anew. One with
 * no sound in it is not kept. */
static void record_wav_fail(record_wav_t *wav)
{
   int64_t size;
   unsigned header  = wav->data_size_at + 4;
   wav->failed      = true;
   if (wav->file)
      filestream_close(wav->file);
   RARCH_ERR("[WAV] Cannot write to \"%s\".\n", wav->path);
   if ((wav->file   = filestream_open(wav->path,
               RETRO_VFS_FILE_ACCESS_READ_WRITE
             | RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      size          = filestream_get_size(wav->file);
      if (size >= (int64_t)(header + wav->frame_bytes))
      {
         wav->data_bytes = (uint32_t)((size - header)
               / wav->frame_bytes * wav->frame_bytes);
         filestream_truncate(wav->file, header + (int64_t)wav->data_bytes);
         record_wav_close(wav);
         return;
      }
      filestream_close(wav->file);
      wav->file     = NULL;
      if (wav->ours)
         filestream_delete(wav->path);
   }
}

static void *record_wav_new(const struct record_params *params)
{
   record_wav_t *wav;
   size_t len = strlen(params->filename);
   if (!params->channels || params->channels > 8
         || !(wav = (record_wav_t*)calloc(1, sizeof(*wav) + len)))
      return NULL;
   memcpy(wav->path, params->filename, len + 1);
   wav->ours  = !path_is_valid(wav->path);
   if (!(wav->file = filestream_open(params->filename,
               RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      RARCH_ERR("[WAV] Cannot create \"%s\".\n", params->filename);
   else if (!record_wav_write_header(wav, params->channels,
            (uint32_t)(params->samplerate + 0.5)))
      record_wav_fail(wav);
   else
      return wav;
   free(wav);
   return NULL;
}

static bool record_wav_samples(record_wav_t *wav, const int16_t *samples,
      size_t count)
{
#if RETRO_IS_BIG_ENDIAN
   uint16_t swapped[1024];
   while (count)
   {
      size_t i;
      size_t n = count > 1024 ? 1024 : count;
      for (i = 0; i < n; i++)
         swapped[i] = swap_if_big16((uint16_t)samples[i]);
      if (!record_wav_write(wav, swapped, n * sizeof(*swapped)))
         return false;
      samples += n;
      count   -= n;
   }
   return true;
#else
   return record_wav_write(wav, samples, count * sizeof(*samples));
#endif
}

static bool record_wav_push_audio(void *data,
      const struct record_audio_data *audio_data)
{
   size_t frames, room;
   record_wav_t *wav = (record_wav_t*)data;

   if (!wav || !audio_data || !wav->file)
      return false;
   if (!(frames = audio_data->frames))
      return true;

   room = (RECORD_WAV_MAX_DATA - wav->data_bytes) / wav->frame_bytes;
   if (frames > room)
      frames = room;
   if (frames && !record_wav_samples(wav,
            (const int16_t*)audio_data->data,
            frames * wav->frame_bytes / sizeof(int16_t)))
   {
      record_wav_fail(wav);
      return false;
   }
   wav->data_bytes += (uint32_t)(frames * wav->frame_bytes);
   if (frames == room)
   {
      RARCH_LOG("[WAV] Size limit reached.\n");
      if (!(wav->full = record_wav_close(wav)))
         record_wav_fail(wav);
      return wav->full;
   }
   return true;
}

static bool record_wav_ended(void *data)
{
   return !((record_wav_t*)data)->file;
}

static bool record_wav_finalize(void *data)
{
   record_wav_t *wav = (record_wav_t*)data;
   if (!wav)
      return false;
   if (!wav->file)
      return wav->full;
   if (record_wav_close(wav))
      return true;
   record_wav_fail(wav);
   return false;
}

static void record_wav_free(void *data)
{
   record_wav_t *wav = (record_wav_t*)data;
   if (!wav)
      return;
   if (wav->file)
      filestream_close(wav->file);
   free(wav);
}

const record_driver_t record_wav = {
   record_wav_new,
   record_wav_free,
   NULL,
   record_wav_push_audio,
   record_wav_finalize,
   "wav", NULL, NULL, NULL, record_wav_ended
};
