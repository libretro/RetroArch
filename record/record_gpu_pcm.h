/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RECORD_GPU_PCM_H
#define RECORD_GPU_PCM_H

#include <stdlib.h>
#include <formats/rac3.h>
#include <retro_inline.h>
#include <retro_spsc.h>

/* The encoder has validated the speaker mask. Each set bit contributes
 * one interleaved channel. Only the PCM base owns this allocation. */
static INLINE float *record_gpu_pcm_alloc(uint32_t layout, size_t packet_bytes,
      uint8_t **packet, unsigned *channels)
{
   unsigned count = 0;
   size_t pcm_bytes;
   float *pcm;
   while (layout)
   {
      layout &= layout - 1;
      count++;
   }
   if (!count || count > 6 || !packet_bytes || packet_bytes > RAC3_MAX_FRAME_BYTES)
      return NULL;
   pcm_bytes = 1536 * count * sizeof(float);
   pcm = (float*)calloc(1, pcm_bytes + packet_bytes);
   if (!pcm)
      return NULL;
   *packet = (uint8_t*)pcm + pcm_bytes;
   *channels = count;
   return pcm;
}

static INLINE void record_gpu_pcm_convert(float *dst, const int16_t *src, size_t count)
{
   size_t i, j;
   /* Fixed-size groups let the compiler vectorize even short spans. */
   size_t bulk = count & ~(size_t)15;
   for (i = 0; i < bulk; i += 16)
      for (j = 0; j < 16; j++)
         dst[i + j] = src[i + j] * (1.0f / 32768.0f);
   for (; i < count; i++)
      dst[i] = src[i] * (1.0f / 32768.0f);
}

/* Consume a validated prefix of peek_available. A wrap may split a
 * multichannel frame, but both spans contain whole S16 samples. */
static INLINE void record_gpu_pcm_consume(retro_spsc_t *audio, float *dst,
      const void *span, size_t contiguous, size_t bytes)
{
   size_t first = contiguous < bytes ? contiguous : bytes;
   record_gpu_pcm_convert(dst, (const int16_t*)span, first / sizeof(int16_t));
   if (first < bytes)
      record_gpu_pcm_convert(dst + first / sizeof(int16_t),
            (const int16_t*)audio->buffer, (bytes - first) / sizeof(int16_t));
   retro_spsc_read_end(audio, bytes);
}

#endif
