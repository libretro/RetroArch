/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <retro_spsc.h>
#include <formats/rac3.h>

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_WORKER)
#include "record_gpu_worker_vulkan.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_OUTPUT)
#include "record_gpu_output_vulkan.h"
#include "record_file_posix.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_SESSION)
#include "record_gpu_session_vulkan_backend.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_DISPATCH)
#include "record_gpu_dispatch_vulkan_backend.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_RENDERER)
#include "record_gpu_renderer_vulkan.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_WORKER)
#include "record_gpu_worker_vulkan_hevc.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_SESSION)
#include "record_gpu_session_vulkan_hevc.h"
#include "record_gpu_session_vulkan_backend.h"
#include "record_gpu_worker_vulkan_hevc.h"
#endif
#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_DISPATCH)
#include "record_gpu_dispatch_vulkan_hevc.h"
#include "record_gpu_dispatch_vulkan_backend.h"
#endif
#if (!defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_OUTPUT)) \
      && defined(HAVE_MF_AUDIO) && defined(HAVE_RTMP) && defined(HAVE_RFLV)
#define RECORD_VULKAN_OUTPUT_STREAM
#include "record_stream_vulkan.h"
#endif
#if (!defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_DISPATCH)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE) \
      && (defined(__linux__) || (defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)))
#include <rthreads/retro_eventcount.h>
#ifdef _WIN32
#if defined(HAVE_MF_AUDIO) && defined(HAVE_RTMP) && defined(HAVE_RFLV) && defined(HAVE_CRYPTO)
#define RECORD_VKD_STREAM
#include <net/net_rtmp_client.h>
#include <net/net_socket.h>
#include <crypto/kdf.h>
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define RECORD_GPU_VULKAN_ONLY and a
 * RECORD_GPU_VULKAN_WITH_<piece> per piece wanted, of WORKER, OUTPUT,
 * SESSION, DISPATCH, RENDERER, HEVC_WORKER, HEVC_SESSION, HEVC_DISPATCH. */

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_WORKER)
struct record_gpu_worker_vulkan
{
   record_gpu_queue_t *queue;
   void *encoder;
   const record_gpu_worker_vulkan_encoder_ops_t *ops;
   record_gpu_frame_t frame;
   vulkan_encode_packet_t packet;
   uint32_t owned;
   bool pending, packet_ready, unlocked, input_end, eos, ended, started, failed;
};
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_OUTPUT)
struct record_gpu_output_vulkan
{
   retro_spsc_t audio;
   uint64_t audio_pts, audio_frames, audio_limit;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   record_stream_gpu_t *stream;
   record_stream_wait_t stream_wait;
#endif
   record_gpu_worker_vulkan_t *worker;
   record_mux_mp4_t *mux;
   record_file_posix_t *file;
   rac3_encoder_t *encoder;
   float *pcm;
   uint8_t *packet;
   size_t frame_bytes, fifo_bytes;
   unsigned rate, channels, staged, timescale;
   retro_atomic_int_t audio_closed, failed;
   bool writing, video_end, audio_end, audio_turn, ended, audio_follow_video;
};
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_SESSION)
enum record_vulkan_session_stage
{
   RVKS_RUNNING, RVKS_OUTPUT, RVKS_DRAIN, RVKS_ABANDON, RVKS_RETIRED
};
struct record_gpu_session_vulkan
{
   void *encoder;
   const record_gpu_session_vulkan_backend_t *backend;
   const vulkan_encode_pool_t *pool;
   record_gpu_queue_t *queue;
   record_gpu_worker_vulkan_t *worker;
   record_gpu_output_vulkan_t *output;
   uint64_t audio_frames;
   retro_atomic_int_t video_closed, audio_closed, cancelled, error, file_error;
   enum record_vulkan_session_stage stage;
};
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_DISPATCH)
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE) \
      && (defined(__linux__) || (defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)))
struct record_gpu_dispatch_vulkan
{
   record_gpu_dispatch_vulkan_config_t config;
   record_gpu_dispatch_vulkan_start_t start;
   vulkan_encode_capture_ops_t capture_ops;
   record_gpu_output_vulkan_config_t output;
   uint64_t last_end, last_ready, audio_frames;
   record_gpu_session_vulkan_t *session;
   record_gpu_queue_t *queue;
   const vulkan_encode_pool_t *pool;
   vulkan_encode_capture_t *capture;
   char *path;
   retro_eventcount_t wake;
   retro_atomic_int_t state, done, video_closed, audio_closed, cancelled, error, file_error;
   bool capture_enabled;
#ifdef RECORD_VKD_STREAM
   net_rtmp_client_t *client;
   net_rtmp_client_view_t connect_view;
   WSAEVENT network_event;
   HANDLE stream_wake;
   long network_mask;
   int network_fd;
   DWORD network_started;
   unsigned network_phase;
   uint8_t random[1528];
   retro_atomic_int_t epoch;
   bool streaming, legacy, bootstrapping;
#endif
#ifdef _WIN32
   HANDLE thread;
#endif
};
#endif
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_DISPATCH)
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE) \
      && (defined(__linux__) || (defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)))
#ifdef RECORD_VKD_STREAM
struct record_vkd_resolve
{
   void (*work)(void*);
   void *job;
   HANDLE wake;
};
#endif
#endif
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_RENDERER)
#define RGV_SEMAPHORES 32
struct record_gpu_renderer_vulkan
{
   uint64_t sequence, last_submit, last_end, pictures;
   uint64_t slot_ready[VULKAN_ENCODE_POOL_SLOTS];
   uint64_t wait_values[RGV_SEMAPHORES], signal_values[RGV_SEMAPHORES];
   VkSemaphore waits[RGV_SEMAPHORES], signals[RGV_SEMAPHORES];
   VkPipelineStageFlags stages[RGV_SEMAPHORES];
   VkSubmitInfo submit;
   VkTimelineSemaphoreSubmitInfo timeline;
   VkCommandBuffer command;
   PFN_vkGetSemaphoreCounterValue counter;
   record_gpu_dispatch_vulkan_t *job;
   const vulkan_encode_pool_t *pool;
   record_gpu_frame_t frame;
   unsigned duration, gop;
   bool recorded, prepared, attempted, uncertain, failed, stopping, closed;
};
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_WORKER)

record_gpu_worker_vulkan_t *record_gpu_worker_vulkan_new_encoder(
      record_gpu_queue_t *queue, void *encoder,
      const record_gpu_worker_vulkan_encoder_ops_t *ops)
{
   record_gpu_worker_vulkan_t *w;
   if (!queue || !encoder || !ops || !ops->submit || !ops->poll ||
         !ops->release || !ops->finish || !ops->wait)
      return NULL;
   w = (record_gpu_worker_vulkan_t*)calloc(1, sizeof(*w));
   if (w)
   {
      w->queue = queue;
      w->encoder = encoder;
      w->ops = ops;
   }
   return w;
}

static int rvgw_h264_submit(void *encoder, unsigned slot, uint64_t timestamp,
      uint64_t duration, uint64_t ready, bool keyframe)
{
   return vulkan_encode_h264_submit((vulkan_encode_h264_t*)encoder, slot,
         timestamp, duration, ready, keyframe);
}

static int rvgw_h264_poll(void *encoder, vulkan_encode_packet_t *packet)
{
   return vulkan_encode_h264_poll((vulkan_encode_h264_t*)encoder, packet);
}

static bool rvgw_h264_release(void *encoder)
{
   return vulkan_encode_h264_release((vulkan_encode_h264_t*)encoder);
}

static int rvgw_h264_finish(void *encoder)
{
   return vulkan_encode_h264_finish((vulkan_encode_h264_t*)encoder);
}

static bool rvgw_h264_wait(void *encoder, uint64_t timeout_ns)
{
   return vulkan_encode_h264_wait((vulkan_encode_h264_t*)encoder, timeout_ns);
}

record_gpu_worker_vulkan_t *record_gpu_worker_vulkan_new(
      record_gpu_queue_t *queue, vulkan_encode_h264_t *encoder)
{
   static const record_gpu_worker_vulkan_encoder_ops_t ops = {
      rvgw_h264_submit, rvgw_h264_poll, rvgw_h264_release, rvgw_h264_finish,
      rvgw_h264_wait
   };
   return record_gpu_worker_vulkan_new_encoder(queue, encoder, &ops);
}

static int record_gpu_worker_vulkan_fail(record_gpu_worker_vulkan_t *w)
{
   w->failed = true;
   return RECORD_GPU_VULKAN_ERROR;
}

int record_gpu_worker_vulkan_step(record_gpu_worker_vulkan_t *w,
      vulkan_encode_packet_t *packet)
{
   int result;
   bool progress = false;
   if (!w || !packet || !w->encoder || w->failed)
      return RECORD_GPU_VULKAN_ERROR;
   if (w->ended)
      return RECORD_GPU_VULKAN_END;
   if (w->packet_ready)
   {
      if (w->unlocked)
         return record_gpu_worker_vulkan_fail(w);
      *packet = w->packet;
      return RECORD_GPU_VULKAN_PACKET;
   }
   result = w->ops->poll(w->encoder, &w->packet);
   if (result == VULKAN_ENCODE_ERROR)
      return record_gpu_worker_vulkan_fail(w);
   if (result == VULKAN_ENCODE_OK)
   {
      if (w->packet.slot >= RECORD_GPU_QUEUE_SLOTS
            || !(w->owned & ((uint32_t)1 << w->packet.slot)))
         return record_gpu_worker_vulkan_fail(w);
      w->packet_ready = true;
      *packet = w->packet;
      return RECORD_GPU_VULKAN_PACKET;
   }
   if (result == VULKAN_ENCODE_END)
   {
      if (!w->eos || !w->input_end || w->owned || w->pending)
         return record_gpu_worker_vulkan_fail(w);
      w->ended = true;
      return RECORD_GPU_VULKAN_END;
   }
   if (!w->pending && !w->input_end)
   {
      result = record_gpu_queue_take(w->queue, &w->frame);
      if (result == RECORD_GPU_QUEUE_ERROR)
         return record_gpu_worker_vulkan_fail(w);
      if (result == RECORD_GPU_QUEUE_OK)
      {
         w->started = w->pending = true;
         w->owned |= (uint32_t)1 << w->frame.slot;
         progress = true;
      }
      else if (result == RECORD_GPU_QUEUE_END)
      {
         w->input_end = true;
         progress = true;
      }
   }
   if (w->pending)
   {
      result = w->ops->submit(w->encoder, w->frame.slot,
            w->frame.timestamp, w->frame.duration,
            w->frame.ready_value, w->frame.keyframe);
      if (result == VULKAN_ENCODE_ERROR)
         return record_gpu_worker_vulkan_fail(w);
      if (result == VULKAN_ENCODE_OK)
      {
         w->pending = false;
         progress = true;
      }
   }
   if (w->input_end && !w->eos)
   {
      result = w->ops->finish(w->encoder);
      if (result == VULKAN_ENCODE_ERROR)
         return record_gpu_worker_vulkan_fail(w);
      if (result == VULKAN_ENCODE_OK)
      {
         w->eos = true;
         progress = true;
      }
   }
   return progress ? RECORD_GPU_VULKAN_PROGRESS : RECORD_GPU_VULKAN_BUSY;
}

bool record_gpu_worker_vulkan_retry_needed(const record_gpu_worker_vulkan_t *w)
{
   return w && w->encoder && !w->ended
      && (w->pending || w->owned || w->input_end);
}

bool record_gpu_worker_vulkan_wait(const record_gpu_worker_vulkan_t *w,
      uint64_t timeout_ns)
{
   return w && w->encoder && !w->ended && !w->failed && !w->packet_ready
      && w->ops->wait(w->encoder, timeout_ns);
}

bool record_gpu_worker_vulkan_release(record_gpu_worker_vulkan_t *w)
{
   if (!w || !w->encoder || !w->packet_ready)
      return false;
   if (!w->unlocked)
   {
      if (!w->ops->release(w->encoder))
         return false;
      w->unlocked = true;
   }
   if (!record_gpu_queue_release(w->queue, w->packet.slot))
      return false;
   w->owned &= ~((uint32_t)1 << w->packet.slot);
   w->packet_ready = w->unlocked = false;
   return true;
}

bool record_gpu_worker_vulkan_free(record_gpu_worker_vulkan_t *w)
{
   if (!w)
      return true;
   if (w->owned || w->pending || w->packet_ready
         || ((!w->ended) && (w->started || w->eos)))
      return false;
   free(w);
   return true;
}

bool record_gpu_worker_vulkan_abandon(record_gpu_worker_vulkan_t *w)
{
   unsigned slot;
   int result;
   record_gpu_frame_t frame;
   if (!w)
      return true;
   w->encoder = NULL;
   for (slot = 0; slot < RECORD_GPU_QUEUE_SLOTS; slot++)
      if (w->owned & ((uint32_t)1 << slot))
      {
         if (!record_gpu_queue_release(w->queue, slot))
            return false;
         w->owned &= ~((uint32_t)1 << slot);
      }
   for (slot = 0; slot <= RECORD_GPU_QUEUE_SLOTS; slot++)
   {
      result = record_gpu_queue_take(w->queue, &frame);
      if (result == RECORD_GPU_QUEUE_END)
      {
         free(w);
         return true;
      }
      if (result != RECORD_GPU_QUEUE_OK)
         return false;
      if (!record_gpu_queue_release(w->queue, frame.slot))
      {
         w->owned |= (uint32_t)1 << frame.slot;
         return false;
      }
   }
   return false;
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_OUTPUT)

#ifdef RECORD_VULKAN_OUTPUT_STREAM
static int record_vulkan_stream_result(int result)
{
   switch (result)
   {
      case RECORD_GPU_OUTPUT_BUSY: return RECORD_VULKAN_OUTPUT_BUSY;
      case RECORD_GPU_OUTPUT_PROGRESS: return RECORD_VULKAN_OUTPUT_PROGRESS;
      case RECORD_GPU_OUTPUT_END: return RECORD_VULKAN_OUTPUT_END;
      default: return RECORD_VULKAN_OUTPUT_ERROR;
   }
}
#endif

static int record_gpu_output_vulkan_fail(record_gpu_output_vulkan_t *p,
                                  enum record_gpu_output_vulkan_error error)
{
   if (!retro_atomic_load_acquire_int(&p->failed))
      retro_atomic_store_release_int(&p->failed, (int)error);
   return RECORD_VULKAN_OUTPUT_ERROR;
}

static void record_gpu_output_vulkan_destroy(record_gpu_output_vulkan_t *p)
{
   record_mux_mp4_free(p->mux);
   rac3_encoder_free(p->encoder);
   retro_spsc_free(&p->audio);
   free(p->packet);
   free(p->pcm);
   free(p);
}

record_gpu_output_vulkan_t *
record_gpu_output_vulkan_new(record_gpu_worker_vulkan_t *worker,
                             const record_gpu_output_vulkan_config_t *config,
                             const char *path)
{
   record_gpu_output_vulkan_t *p;
   record_mp4_config_t mux;
   if (!worker || !config || !path || !*path || config->video.ac3_header ||
       config->video.ac3_header_size)
      return NULL;
#ifndef RECORD_VULKAN_OUTPUT_STREAM
   if (config->stream_client)
      return NULL;
#endif
   p = (record_gpu_output_vulkan_t *)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   retro_atomic_int_init(&p->audio_closed, config->audio_rate ? 0 : 1);
   retro_atomic_int_init(&p->failed, 0);
   p->worker = worker;
   p->rate = config->audio_rate;
   p->timescale = config->video.timescale;
   p->audio_follow_video = config->audio_follow_video;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (config->stream_client)
   {
      record_gpu_output_config_t stream_config;
      memset(&stream_config, 0, sizeof(stream_config));
      stream_config.video = config->video;
      stream_config.stream_color.primaries = config->video.color_primaries;
      stream_config.stream_color.transfer = config->video.transfer_characteristics;
      stream_config.stream_color.matrix = config->video.matrix_coefficients;
      stream_config.stream_color.range = (config->video.color_primaries
            || config->video.transfer_characteristics || config->video.matrix_coefficients
            || config->video.full_range) ? (config->video.full_range ? 2 : 1) : 0;
      stream_config.stream_color.max_cll = config->video.max_cll;
      stream_config.stream_color.max_fall = config->video.max_fall;
      stream_config.stream_color.mastering = config->video.mastering;
      stream_config.audio_rate = config->audio_rate;
      stream_config.audio_kbps = config->audio_kbps;
      stream_config.audio_layout = config->audio_layout;
      stream_config.audio_fifo_frames = config->audio_fifo_frames;
      stream_config.stream_audio_follow_video = config->audio_follow_video;
      p->stream = record_stream_vulkan_new(worker, &stream_config, config->stream_client);
      if (!p->stream)
         goto error;
      p->stream_wait.network.fd = -1;
      return p;
   }
#endif
   mux = config->video;
   if (p->rate)
   {
      rac3_frame_info_t info;
      size_t size;
      if ((p->rate != 32000 && p->rate != 44100 && p->rate != 48000) ||
          config->audio_fifo_frames < 1536 || config->audio_fifo_frames > p->rate * 2u)
         goto error;
      p->encoder = rac3_encoder_new(p->rate, config->audio_layout, config->audio_kbps);
      if (!p->encoder || rac3_encoder_frame_bytes(p->encoder) > mux.max_packet_size)
         goto error;
      p->packet = (uint8_t *)malloc(RAC3_MAX_FRAME_BYTES);
      p->pcm = (float *)calloc(1536 * 6, sizeof(*p->pcm));
      if (!p->encoder || !p->packet || !p->pcm)
         goto error;
      size = rac3_encode_frame(p->encoder, p->pcm, p->packet, RAC3_MAX_FRAME_BYTES);
      if (!size || rac3_parse_frame_info(p->packet, size, &info) != RAC3_OK ||
          !info.channels || info.channels > 6)
         goto error;
      p->channels = info.channels;
      p->frame_bytes = sizeof(int16_t) * p->channels;
      p->fifo_bytes = config->audio_fifo_frames * p->frame_bytes;
      if (!retro_spsc_init(&p->audio, p->fifo_bytes))
         goto error;
      mux.ac3_header = p->packet;
      mux.ac3_header_size = size;
      /* Header generation must not advance the live encoder's history. */
      rac3_encoder_free(p->encoder);
      p->encoder = rac3_encoder_new(p->rate, config->audio_layout, config->audio_kbps);
      if (!p->encoder)
         goto error;
   }
   else
   {
      if (config->audio_layout || config->audio_kbps || config->audio_fifo_frames)
         goto error;
      p->audio_end = true;
   }
   p->mux = record_mux_mp4_new(&mux);
   if (!p->mux)
      goto error;
   p->file = record_file_posix_new(path);
   if (!p->file)
      goto error;
   return p;
error:
   record_gpu_output_vulkan_destroy(p);
   return NULL;
}

int record_gpu_output_vulkan_audio(record_gpu_output_vulkan_t *p,
                                   const int16_t *samples, size_t frames)
{
   size_t bytes, space, used;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream)
      return record_vulkan_stream_result(record_stream_gpu_audio(p->stream, samples, frames));
#endif
   if (!p || !p->rate || !samples || !frames ||
       frames > p->fifo_bytes / p->frame_bytes ||
       retro_atomic_load_acquire_int(&p->audio_closed) ||
       retro_atomic_load_acquire_int(&p->failed))
      return RECORD_VULKAN_OUTPUT_ERROR;
   bytes = frames * p->frame_bytes;
   space = retro_spsc_write_avail(&p->audio);
   used = p->audio.capacity - space;
   if (used > p->fifo_bytes || bytes > p->fifo_bytes - used)
      return RECORD_VULKAN_OUTPUT_BUSY;
   return retro_spsc_write(&p->audio, samples, bytes) == bytes
              ? RECORD_VULKAN_OUTPUT_PROGRESS
              : RECORD_VULKAN_OUTPUT_ERROR;
}

bool record_gpu_output_vulkan_audio_finish(record_gpu_output_vulkan_t *p)
{
   if (!p)
      return false;
   retro_atomic_store_release_int(&p->audio_closed, 1);
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p->stream)
      return record_stream_gpu_audio_finish(p->stream);
#endif
   return true;
}

static int record_gpu_output_vulkan_audio_step(record_gpu_output_vulkan_t *p)
{
   size_t bytes, frames, size, i;
   int closed;
   if (p->audio_end)
      return RECORD_VULKAN_OUTPUT_BUSY;
   closed = retro_atomic_load_acquire_int(&p->audio_closed);
   bytes = retro_spsc_read_avail(&p->audio);
   frames = bytes / p->frame_bytes;
   if (frames > 1536 - p->staged)
      frames = 1536 - p->staged;
   if (p->audio_follow_video)
   {
      uint64_t available;
      if (p->audio_limit < p->audio_frames)
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
      available = p->audio_limit - p->audio_frames;
      if (frames > available)
         frames = (size_t)available;
      /* Producer closure alone cannot flush a partial block: more submitted
       * pictures may still be queued on the GPU and extend the audio limit. */
      closed = closed && p->video_end;
   }
   if (frames > (uint64_t)-1 - p->audio_frames)
      return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
   if (frames)
   {
      size_t converted = 0;
      unsigned span_index;
      bytes = frames * p->frame_bytes;
      for (span_index = 0; span_index < 2 && converted < bytes; span_index++)
      {
         const void *borrow;
         const int16_t *samples;
         size_t span = retro_spsc_read_begin(&p->audio, &borrow);
         if (span > bytes - converted)
            span = bytes - converted;
         if (!span || span % sizeof(int16_t))
         {
            retro_spsc_read_end(&p->audio, 0);
            return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
         }
         samples = (const int16_t*)borrow;
         for (i = 0; i < span / sizeof(*samples); i++)
            p->pcm[p->staged * p->channels + converted / sizeof(*samples) + i] =
               samples[i] * (1.0f / 32768.0f);
         retro_spsc_read_end(&p->audio, span);
         converted += span;
      }
      if (converted != bytes)
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
      p->staged += (unsigned)frames;
      p->audio_frames += frames;
   }
   if (p->staged < 1536 && !closed)
   {
      p->audio_turn = false;
      return frames ? RECORD_VULKAN_OUTPUT_PROGRESS : RECORD_VULKAN_OUTPUT_BUSY;
   }
   if (!p->staged)
   {
      p->audio_end = true;
      return RECORD_VULKAN_OUTPUT_PROGRESS;
   }
   if (p->audio_pts > (uint64_t)-1 - 1536)
      return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
   if (p->staged < 1536)
      memset(p->pcm + p->staged * p->channels, 0,
            (1536 - p->staged) * p->channels * sizeof(*p->pcm));
   size = rac3_encode_frame(p->encoder, p->pcm, p->packet, RAC3_MAX_FRAME_BYTES);
   if (!size)
      return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
   if (record_mux_mp4_push(p->mux, 2, p->packet, size, p->audio_pts, 1536, true) !=
       RECORD_MP4_OK)
      return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_MUX);
   p->audio_pts += 1536;
   p->staged = 0;
   p->audio_turn = false;
   return RECORD_VULKAN_OUTPUT_PROGRESS;
}

int record_gpu_output_vulkan_step(record_gpu_output_vulkan_t *p)
{
   const void *data;
   size_t size;
   vulkan_encode_packet_t packet;
   int result;
   if (!p)
      return RECORD_VULKAN_OUTPUT_ERROR;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p->stream)
      return record_vulkan_stream_result(record_stream_gpu_step(p->stream, 0, &p->stream_wait));
#endif
   if (p->writing)
   {
      uint64_t written = record_file_posix_bytes(p->file);
      result = record_file_posix_step(p->file);
      /* A step writes one bounded chunk: bytes moved are progress */
      if (result == RECORD_FILE_POSIX_BUSY)
         return record_file_posix_bytes(p->file) != written
            ? RECORD_VULKAN_OUTPUT_PROGRESS : RECORD_VULKAN_OUTPUT_BUSY;
      p->writing = false;
      if (result == RECORD_FILE_POSIX_ERROR)
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_FILE);
      if (!record_mux_mp4_release(p->mux))
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_MUX);
      if (!retro_atomic_load_acquire_int(&p->failed))
         return RECORD_VULKAN_OUTPUT_PROGRESS;
   }
   if (retro_atomic_load_acquire_int(&p->failed))
      return RECORD_VULKAN_OUTPUT_ERROR;
   if (p->ended)
      return RECORD_VULKAN_OUTPUT_END;
   if (record_mux_mp4_get(p->mux, &data, &size))
   {
      if (record_file_posix_push(p->file, data, size) != RECORD_FILE_POSIX_OK)
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_FILE);
      p->writing = true;
      return RECORD_VULKAN_OUTPUT_PROGRESS;
   }
   if (p->video_end && p->audio_end)
   {
      if (!record_mux_mp4_finish(p->mux))
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_MUX);
      if (!record_file_posix_finish(p->file))
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_FILE);
      p->ended = true;
      return RECORD_VULKAN_OUTPUT_END;
   }
   if (p->audio_turn)
   {
      result = record_gpu_output_vulkan_audio_step(p);
      if (result != RECORD_VULKAN_OUTPUT_BUSY)
         return result;
   }
   if (!p->video_end)
   {
      result = record_gpu_worker_vulkan_step(p->worker, &packet);
      if (result == RECORD_GPU_VULKAN_ERROR)
         return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_VIDEO);
      if (result == RECORD_GPU_VULKAN_PACKET)
      {
         int mux_result = RECORD_MP4_ERROR;
         if (packet.duration && packet.duration <= 0xffffffffu
               && packet.timestamp <= (uint64_t)-1 - packet.duration)
         {
            uint64_t end = packet.timestamp + packet.duration;
            if (p->audio_follow_video && p->rate)
            {
               uint64_t whole = end / p->timescale;
               uint64_t part = (end % p->timescale) * p->rate / p->timescale;
               if (whole > ((uint64_t)-1 - part) / p->rate)
               {
                  record_gpu_worker_vulkan_release(p->worker);
                  return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_AUDIO);
               }
               p->audio_limit = whole * p->rate + part;
            }
            mux_result = record_mux_mp4_push(
                p->mux, 1, packet.data, packet.size, packet.timestamp,
                (uint32_t)packet.duration, packet.keyframe);
         }
         if (!record_gpu_worker_vulkan_release(p->worker))
            return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_VIDEO);
         if (mux_result != RECORD_MP4_OK)
            return record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_MUX);
         p->audio_turn = true;
         return RECORD_VULKAN_OUTPUT_PROGRESS;
      }
      if (result == RECORD_GPU_VULKAN_END)
         p->video_end = true;
      if (result == RECORD_GPU_VULKAN_END || result == RECORD_GPU_VULKAN_PROGRESS)
      {
         p->audio_turn = true;
         return RECORD_VULKAN_OUTPUT_PROGRESS;
      }
   }
   return record_gpu_output_vulkan_audio_step(p);
}

uint64_t record_gpu_output_vulkan_audio_frames(const record_gpu_output_vulkan_t *p)
{
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream)
      return record_stream_gpu_audio_frames(p->stream);
#endif
   return p ? p->audio_frames : 0;
}

bool record_gpu_output_vulkan_retry_needed(const record_gpu_output_vulkan_t *p)
{
   if (!p)
      return false;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p->stream)
      return p->stream_wait.encoder_retry || p->stream_wait.network.again;
#endif
   if (p->writing)
      return true;
   return !p->ended && !p->video_end && !retro_atomic_load_acquire_int(&p->failed) &&
          record_gpu_worker_vulkan_retry_needed(p->worker);
}

bool record_gpu_output_vulkan_wait(const record_gpu_output_vulkan_t *p,
      uint64_t timeout_ns)
{
   if (!p)
      return false;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p->stream)
      return false;
#endif
   return !p->writing && !p->ended && !p->video_end
      && !retro_atomic_load_acquire_int(&p->failed)
      && record_gpu_worker_vulkan_wait(p->worker, timeout_ns);
}

bool record_gpu_output_vulkan_abort(record_gpu_output_vulkan_t *p)
{
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream)
   {
      record_stream_gpu_abort(p->stream);
      return true;
   }
#endif
   if (!p || p->ended)
      return false;
   record_gpu_output_vulkan_fail(p, RECORD_VULKAN_OUTPUT_ERROR_ABORTED);
   return !p->writing || record_file_posix_cancel(p->file);
}

enum record_gpu_output_vulkan_error
record_gpu_output_vulkan_error(const record_gpu_output_vulkan_t *p)
{
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream)
      switch (record_stream_gpu_error(p->stream))
      {
         case RECORD_GPU_OUTPUT_ERROR_NONE: return RECORD_VULKAN_OUTPUT_ERROR_NONE;
         case RECORD_GPU_OUTPUT_ERROR_VIDEO: return RECORD_VULKAN_OUTPUT_ERROR_VIDEO;
         case RECORD_GPU_OUTPUT_ERROR_AUDIO: return RECORD_VULKAN_OUTPUT_ERROR_AUDIO;
         case RECORD_GPU_OUTPUT_ERROR_MUX: return RECORD_VULKAN_OUTPUT_ERROR_MUX;
         case RECORD_GPU_OUTPUT_ERROR_FILE: return RECORD_VULKAN_OUTPUT_ERROR_FILE;
         case RECORD_GPU_OUTPUT_ERROR_ABORTED: return RECORD_VULKAN_OUTPUT_ERROR_ABORTED;
         default: return RECORD_VULKAN_OUTPUT_ERROR_NETWORK;
      }
#endif
   return p ? (enum record_gpu_output_vulkan_error)retro_atomic_load_acquire_int(
                  &p->failed)
            : RECORD_VULKAN_OUTPUT_ERROR_VIDEO;
}

int record_gpu_output_vulkan_file_error(const record_gpu_output_vulkan_t *p)
{
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream)
      return 0;
#endif
   return record_file_posix_error(p ? p->file : NULL);
}

bool record_gpu_output_vulkan_free(record_gpu_output_vulkan_t *p)
{
   if (!p)
      return true;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p->stream)
   {
      if (!retro_atomic_load_acquire_int(&p->audio_closed)
            || !record_stream_gpu_free(p->stream))
         return false;
      p->stream = NULL;
      record_gpu_output_vulkan_destroy(p);
      return true;
   }
#endif
   if (!retro_atomic_load_acquire_int(&p->audio_closed) || p->writing ||
       (!p->ended && !retro_atomic_load_acquire_int(&p->failed)))
      return false;
   if (!record_file_posix_free(p->file))
      return false;
   record_gpu_output_vulkan_destroy(p);
   return true;
}

bool record_gpu_output_vulkan_network(const record_gpu_output_vulkan_t *p,
      int *fd, bool *read, bool *write)
{
   if (!fd || !read || !write)
      return false;
   *fd = -1;
   *read = *write = false;
#ifdef RECORD_VULKAN_OUTPUT_STREAM
   if (p && p->stream && p->stream_wait.network.fd >= 0)
   {
      *fd = p->stream_wait.network.fd;
      *read = p->stream_wait.network.read;
      *write = p->stream_wait.network.write;
      return true;
   }
#else
   (void)p;
#endif
   return false;
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_SESSION)

static void record_vulkan_session_fail(record_gpu_session_vulkan_t *s,
      enum record_gpu_session_vulkan_error error)
{
   retro_atomic_cas_int(&s->error, 0, (int)error);
}

static bool record_vulkan_h264_drain(void *encoder)
{
   return vulkan_encode_h264_drain((vulkan_encode_h264_t*)encoder);
}

static bool record_vulkan_h264_free(void *encoder)
{
   return vulkan_encode_h264_free((vulkan_encode_h264_t*)encoder);
}

record_gpu_session_vulkan_t *record_gpu_session_vulkan_allocate(
      unsigned slots, const record_gpu_output_vulkan_config_t *output,
      const char *path)
{
   record_gpu_session_vulkan_t *s;
   if (!output || !path || !*path || !slots || slots > RECORD_GPU_QUEUE_SLOTS
         || output->video.headers || output->video.headers_size
         || output->video.ac3_header || output->video.ac3_header_size
         || output->video.timescale || output->video.color_primaries
         || output->video.transfer_characteristics
         || output->video.matrix_coefficients || output->video.full_range)
      return NULL;
   s = (record_gpu_session_vulkan_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->queue = record_gpu_queue_new(slots);
   if (!s->queue)
   {
      free(s);
      return NULL;
   }
   retro_atomic_int_init(&s->video_closed, 0);
   retro_atomic_int_init(&s->audio_closed, output->audio_rate ? 0 : 1);
   retro_atomic_int_init(&s->cancelled, 0);
   retro_atomic_int_init(&s->error, 0);
   retro_atomic_int_init(&s->file_error, 0);
   s->stage = RVKS_OUTPUT;
   return s;
}

void record_gpu_session_vulkan_start(record_gpu_session_vulkan_t *s,
      void *encoder, const record_gpu_session_vulkan_backend_t *backend,
      const vulkan_encode_pool_t *pool, record_gpu_worker_vulkan_t *worker,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   s->encoder = encoder;
   s->backend = backend;
   s->pool = pool;
   s->worker = worker;
   if (worker)
      s->output = record_gpu_output_vulkan_new(worker, output, path);
   if (s->output)
      s->stage = RVKS_RUNNING;
   else
      record_vulkan_session_fail(s, RECORD_VULKAN_SESSION_STARTUP);
}

record_gpu_session_vulkan_t *record_gpu_session_vulkan_new(
      const vulkan_encode_h264_open_t *config,
      const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   static const record_gpu_session_vulkan_backend_t backend = {
      record_vulkan_h264_drain, record_vulkan_h264_free
   };
   record_gpu_session_vulkan_t *s;
   vulkan_encode_h264_t *encoder = NULL;
   record_gpu_worker_vulkan_t *worker = NULL;
   record_gpu_output_vulkan_config_t mux;
   void *headers;
   size_t size = 0;
   if (!config || !ops)
      return NULL;
   s = record_gpu_session_vulkan_allocate(config->slots, output, path);
   if (!s)
      return NULL;
   mux = *output;
   headers = malloc(65536);
   if (headers)
   {
      encoder = vulkan_encode_h264_open(config, ops);
      if (encoder && vulkan_encode_h264_headers(encoder, headers, 65536, &size))
      {
         worker = record_gpu_worker_vulkan_new(s->queue, encoder);
         mux.video.headers = headers;
         mux.video.headers_size = size;
         mux.video.codec = RECORD_MP4_H264;
         mux.video.bit_depth = 8;
         mux.video.width = config->session.video.width;
         mux.video.height = config->session.video.height;
         mux.video.timescale = config->session.video.fps_num;
         mux.video.color_primaries = 1;
         mux.video.transfer_characteristics = 1;
         mux.video.matrix_coefficients = 1;
         mux.video.full_range = config->session.video.full_range;
      }
   }
   record_gpu_session_vulkan_start(s, encoder, &backend,
         encoder ? vulkan_encode_h264_pool(encoder) : NULL,
         worker, &mux, path);
   free(headers);
   return s;
}

const vulkan_encode_pool_t *record_gpu_session_vulkan_pool(
      const record_gpu_session_vulkan_t *s)
{
   return s && !retro_atomic_load_acquire_int(&s->video_closed)
      && !retro_atomic_load_acquire_int(&s->cancelled)
      && !retro_atomic_load_acquire_int(&s->error)
      ? s->pool : NULL;
}

record_gpu_queue_t *record_gpu_session_vulkan_queue(const record_gpu_session_vulkan_t *s)
{
   return s && !retro_atomic_load_acquire_int(&s->video_closed)
      && !retro_atomic_load_acquire_int(&s->cancelled)
      && !retro_atomic_load_acquire_int(&s->error) ? s->queue : NULL;
}

int record_gpu_session_vulkan_audio(record_gpu_session_vulkan_t *s,
      const int16_t *samples, size_t frames)
{
   if (!s || retro_atomic_load_acquire_int(&s->audio_closed)
         || retro_atomic_load_acquire_int(&s->cancelled)
         || retro_atomic_load_acquire_int(&s->error))
      return RECORD_VULKAN_OUTPUT_ERROR;
   return record_gpu_output_vulkan_audio(s->output, samples, frames);
}

bool record_gpu_session_vulkan_video_finish(record_gpu_session_vulkan_t *s)
{
   if (!s)
      return false;
   if (retro_atomic_load_acquire_int(&s->video_closed))
      return true;
   if (!record_gpu_queue_finish(s->queue))
      return false;
   retro_atomic_store_release_int(&s->video_closed, 1);
   return true;
}

bool record_gpu_session_vulkan_audio_finish(record_gpu_session_vulkan_t *s)
{
   if (!s)
      return false;
   retro_atomic_store_release_int(&s->audio_closed, 1);
   return true;
}

void record_gpu_session_vulkan_cancel(record_gpu_session_vulkan_t *s)
{
   if (s)
      retro_atomic_store_release_int(&s->cancelled, 1);
}

int record_gpu_session_vulkan_step(record_gpu_session_vulkan_t *s)
{
   int result;
   bool closed;
   if (!s)
      return RECORD_VULKAN_OUTPUT_ERROR;
   if (s->stage == RVKS_RETIRED)
      return retro_atomic_load_acquire_int(&s->error)
         ? RECORD_VULKAN_OUTPUT_ERROR : RECORD_VULKAN_OUTPUT_END;
   closed = retro_atomic_load_acquire_int(&s->video_closed)
      && retro_atomic_load_acquire_int(&s->audio_closed);
   if (s->output && retro_atomic_load_acquire_int(&s->audio_closed))
      record_gpu_output_vulkan_audio_finish(s->output);
   if (retro_atomic_load_acquire_int(&s->cancelled))
   {
      record_vulkan_session_fail(s, RECORD_VULKAN_SESSION_CANCELLED);
      if (s->stage == RVKS_RUNNING)
         s->stage = RVKS_OUTPUT;
   }
   switch (s->stage)
   {
      case RVKS_RUNNING:
         result = record_gpu_output_vulkan_step(s->output);
         if (result == RECORD_VULKAN_OUTPUT_ERROR || result == RECORD_VULKAN_OUTPUT_END)
         {
            if (result == RECORD_VULKAN_OUTPUT_ERROR)
               record_vulkan_session_fail(s, RECORD_VULKAN_SESSION_OUTPUT);
            retro_atomic_cas_int(&s->file_error, 0,
                  record_gpu_output_vulkan_file_error(s->output));
            s->stage = RVKS_OUTPUT;
            return RECORD_VULKAN_OUTPUT_PROGRESS;
         }
         return result;
      case RVKS_OUTPUT:
         if (s->output)
         {
            if (retro_atomic_load_acquire_int(&s->error))
               record_gpu_output_vulkan_abort(s->output);
            result = record_gpu_output_vulkan_step(s->output);
            if (result == RECORD_VULKAN_OUTPUT_BUSY)
               return RECORD_VULKAN_OUTPUT_BUSY;
            retro_atomic_cas_int(&s->file_error, 0,
                  record_gpu_output_vulkan_file_error(s->output));
            s->audio_frames = record_gpu_output_vulkan_audio_frames(s->output);
            if (!closed || !record_gpu_output_vulkan_free(s->output))
               return RECORD_VULKAN_OUTPUT_BUSY;
            s->output = NULL;
         }
         if (!closed)
            return RECORD_VULKAN_OUTPUT_BUSY;
         s->stage = RVKS_DRAIN;
         return RECORD_VULKAN_OUTPUT_PROGRESS;
      case RVKS_DRAIN:
         if (s->worker)
            record_gpu_worker_vulkan_release(s->worker);
         if (!s->backend->drain(s->encoder)
               || !s->backend->free(s->encoder))
            return RECORD_VULKAN_OUTPUT_BUSY;
         s->encoder = NULL;
         s->pool = NULL;
         s->stage = RVKS_ABANDON;
         return RECORD_VULKAN_OUTPUT_PROGRESS;
      case RVKS_ABANDON:
         if (!record_gpu_worker_vulkan_abandon(s->worker))
            return RECORD_VULKAN_OUTPUT_BUSY;
         s->worker = NULL;
         if (!record_gpu_queue_free(s->queue))
            return RECORD_VULKAN_OUTPUT_BUSY;
         s->queue = NULL;
         s->stage = RVKS_RETIRED;
         return retro_atomic_load_acquire_int(&s->error)
            ? RECORD_VULKAN_OUTPUT_ERROR : RECORD_VULKAN_OUTPUT_END;
      default:
         break;
   }
   return RECORD_VULKAN_OUTPUT_ERROR;
}

bool record_gpu_session_vulkan_retry_needed(const record_gpu_session_vulkan_t *s)
{
   if (!s || s->stage == RVKS_RETIRED)
      return false;
   if (s->stage == RVKS_RUNNING)
      return record_gpu_output_vulkan_retry_needed(s->output);
   return (s->output && record_gpu_output_vulkan_retry_needed(s->output))
      || (retro_atomic_load_acquire_int(&s->video_closed)
            && retro_atomic_load_acquire_int(&s->audio_closed));
}

bool record_gpu_session_vulkan_wait(const record_gpu_session_vulkan_t *s,
      uint64_t timeout_ns)
{
   return s && s->stage != RVKS_RETIRED && s->output
      && record_gpu_output_vulkan_wait(s->output, timeout_ns);
}

enum record_gpu_session_vulkan_error record_gpu_session_vulkan_error(
      const record_gpu_session_vulkan_t *s, int *file_error)
{
   if (file_error)
      *file_error = s ? retro_atomic_load_acquire_int(&s->file_error) : 0;
   return s ? (enum record_gpu_session_vulkan_error)retro_atomic_load_acquire_int(&s->error)
      : RECORD_VULKAN_SESSION_STARTUP;
}

uint64_t record_gpu_session_vulkan_audio_frames(const record_gpu_session_vulkan_t *s)
{
   return s ? s->audio_frames : 0;
}

bool record_gpu_session_vulkan_free(record_gpu_session_vulkan_t *s)
{
   if (!s)
      return true;
   if (s->stage != RVKS_RETIRED)
      return false;
   free(s);
   return true;
}

bool record_gpu_session_vulkan_network(const record_gpu_session_vulkan_t *s,
      int *fd, bool *read, bool *write)
{
   return record_gpu_output_vulkan_network(s ? s->output : NULL, fd, read, write);
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_DISPATCH)
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE) \
      && (defined(__linux__) || (defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX)))

/* How long the worker waits on the encoder's fence before looking again */
#define RECORD_VKD_GPU_WAIT_NS ((uint64_t)100000000UL)
static void record_vkd_error(record_gpu_dispatch_vulkan_t *j,
      enum record_gpu_session_vulkan_error error, int file_error)
{
   retro_atomic_cas_int(&j->error, 0, (int)error);
   retro_atomic_cas_int(&j->file_error, 0, file_error);
   retro_atomic_store_release_int(&j->state, RECORD_VKD_DRAINING);
}
static enum record_gpu_session_vulkan_error record_vkd_start(record_gpu_dispatch_vulkan_t *j)
{
   enum record_gpu_session_vulkan_error error;
   j->session = j->start(&j->config, &j->output, j->path);
   error = record_gpu_session_vulkan_error(j->session, NULL);
   if (!error && j->capture_enabled
         && !retro_atomic_load_acquire_int(&j->cancelled)
         && !retro_atomic_load_acquire_int(&j->video_closed))
   {
      j->capture = vulkan_encode_capture_new_compiled(
            record_gpu_session_vulkan_pool(j->session), &j->capture_ops, NULL, 0);
      if (!j->capture)
      {
         error = RECORD_VULKAN_SESSION_STARTUP;
         retro_atomic_store_release_int(&j->cancelled, 1);
      }
   }
   if (!error)
   {
      j->pool = record_gpu_session_vulkan_pool(j->session);
      j->queue = record_gpu_session_vulkan_queue(j->session);
   }
   return error;
}
#ifdef RECORD_VKD_STREAM
static void record_vkd_os_error(record_gpu_dispatch_vulkan_t *j)
{
   DWORD error = GetLastError();
   record_vkd_error(j, RECORD_VULKAN_SESSION_OUTPUT,
         (int)(error ? error : ERROR_GEN_FAILURE));
   retro_atomic_store_release_int(&j->cancelled, 1);
}
/* Only setup and final drain have deadlines; live capture uses readiness. */
static DWORD record_vkd_deadline(record_gpu_dispatch_vulkan_t *j, DWORD now)
{
   unsigned phase = j->bootstrapping ? 1 :
      (j->session && retro_atomic_load_acquire_int(&j->video_closed)
       && retro_atomic_load_acquire_int(&j->audio_closed) ? 2 : 0);
   DWORD elapsed, limit = phase == 1 ? 30000 : 10000;
   if (!j->streaming || retro_atomic_load_acquire_int(&j->cancelled))
      phase = 0;
   if (phase != j->network_phase)
   {
      j->network_phase = phase;
      j->network_started = now;
   }
   if (!phase)
      return INFINITE;
   elapsed = now - j->network_started;
   if (elapsed < limit)
      return limit - elapsed;
   SetLastError(ERROR_TIMEOUT);
   record_vkd_os_error(j);
   return 0;
}

static DWORD WINAPI record_vkd_resolve_run(void *opaque)
{
   struct record_vkd_resolve *r = (struct record_vkd_resolve*)opaque;
   r->work(r->job);
   SetEvent(r->wake);
   CloseHandle(r->wake);
   free(r);
   return 0;
}

static bool record_vkd_resolve(void (*work)(void*), void *job, void *userdata)
{
   record_gpu_dispatch_vulkan_t *j = (record_gpu_dispatch_vulkan_t*)userdata;
   struct record_vkd_resolve *r;
   HANDLE thread;
   r = (struct record_vkd_resolve*)calloc(1, sizeof(*r));
   if (!r)
      return false;
   r->work = work;
   r->job = job;
   /* The lookup may outlive its canceled recording job. */
   if (!DuplicateHandle(GetCurrentProcess(), j->stream_wake, GetCurrentProcess(),
            &r->wake, 0, FALSE, DUPLICATE_SAME_ACCESS))
   {
      free(r);
      return false;
   }
   thread = CreateThread(NULL, 0, record_vkd_resolve_run, r, 0, NULL);
   if (!thread)
   {
      CloseHandle(r->wake);
      free(r);
      return false;
   }
   if (!CloseHandle(thread))
      record_vkd_os_error(j);
   return true;
}

static int record_vkd_bootstrap(record_gpu_dispatch_vulkan_t *j)
{
   net_rtmp_client_config_t config;
   net_rtmp_codec_capability_t video = {NET_RTMP_CODEC_ENCODE, "avc1"};
   net_rtmp_codec_capability_t audio = {NET_RTMP_CODEC_ENCODE, "mp4a"};
   net_rtmp_codec_caps_t caps;
   enum net_rtmp_client_state state;
   enum record_gpu_session_vulkan_error error;
   if (retro_atomic_load_acquire_int(&j->cancelled)
         || (retro_atomic_load_acquire_int(&j->video_closed)
            && retro_atomic_load_acquire_int(&j->audio_closed)))
      goto failed;
   if (!j->client)
   {
      if (crypto_random_bytes(j->random, sizeof(j->random)) != 0)
         goto failed;
      config.url = j->path;
      config.random = j->random;
      config.dispatch = record_vkd_resolve;
      config.userdata = j;
      config.max_reply = 65536;
      config.time = 0;
      config.streams = 8;
      config.legacy_commands = j->legacy;
      if (j->output.video.codec == RECORD_MP4_HEVC)
         memcpy(video.fourcc, "hvc1", 5);
      else if (j->output.video.codec != RECORD_MP4_H264)
         goto failed;
      caps.video = &video;
      caps.audio = &audio;
      caps.video_count = 1;
      caps.audio_count = j->output.audio_rate ? 1 : 0;
      j->client = net_rtmp_client_new_caps(&config, &caps);
      if (!j->client)
         goto failed;
   }
   state = net_rtmp_client_step(j->client, 0, &j->connect_view);
   if (state == NET_RTMP_CLIENT_FAILED)
      goto failed;
   if (state != NET_RTMP_CLIENT_READY)
      return j->connect_view.again ? RECORD_VULKAN_OUTPUT_PROGRESS : RECORD_VULKAN_OUTPUT_BUSY;
   j->output.stream_client = j->client;
   error = record_vkd_start(j);
   j->bootstrapping = false;
   if (error)
      record_vkd_error(j, error, 0);
   else if (!retro_atomic_load_acquire_int(&j->cancelled))
      retro_atomic_store_release_int(&j->state, RECORD_VKD_READY);
   return RECORD_VULKAN_OUTPUT_PROGRESS;
failed:
   if (j->client)
      net_rtmp_client_cancel(j->client);
   j->bootstrapping = false;
   retro_atomic_cas_int(&j->error, 0, RECORD_VULKAN_SESSION_STARTUP);
   retro_atomic_store_release_int(&j->state, RECORD_VKD_DRAINING);
   return RECORD_VULKAN_OUTPUT_PROGRESS;
}

static int record_vkd_network(record_gpu_dispatch_vulkan_t *j, HANDLE *handle)
{
   WSANETWORKEVENTS events;
   int fd = -1;
   long mask;
   bool read = false, write = false;
   *handle = NULL;
   if (!j->streaming || !j->network_event
         || retro_atomic_load_acquire_int(&j->cancelled))
      return 0;
   if (j->bootstrapping)
   {
      fd = j->connect_view.fd;
      read = j->connect_view.read;
      write = j->connect_view.write;
   }
   else if (j->session)
      record_gpu_session_vulkan_network(j->session, &fd, &read, &write);
   if (fd < 0)
   {
      j->network_fd = -1;
      j->network_mask = 0;
      if (!ResetEvent(j->network_event))
         goto failed;
      return 0;
   }
   mask = FD_CLOSE | (read ? FD_READ : 0) | (write ? FD_WRITE : 0)
      | (j->bootstrapping ? FD_CONNECT : 0);
   if (fd != j->network_fd || mask != j->network_mask)
   {
      if (WSAEventSelect((SOCKET)fd, j->network_event, mask))
         goto socket_failed;
      j->network_fd = fd;
      j->network_mask = mask;
   }
   if (WSAEnumNetworkEvents((SOCKET)fd, j->network_event, &events))
      goto socket_failed;
   *handle = j->network_event;
   return events.lNetworkEvents ? 1 : 0;
socket_failed:
   SetLastError((DWORD)WSAGetLastError());
failed:
   record_vkd_os_error(j);
   return -1;
}
#endif

static int record_vkd_service(record_gpu_dispatch_vulkan_t *j)
{
   enum record_gpu_session_vulkan_error error;
   bool closed = retro_atomic_load_acquire_int(&j->video_closed)
      && retro_atomic_load_acquire_int(&j->audio_closed);
   int result, file_error;
#ifdef RECORD_VKD_STREAM
   if (j->bootstrapping)
      return record_vkd_bootstrap(j);
#endif
   if (!j->session)
   {
#ifdef RECORD_VKD_STREAM
      if (j->client)
      {
         net_rtmp_client_cancel(j->client);
         if (!net_rtmp_client_free(j->client))
            return RECORD_VULKAN_OUTPUT_BUSY;
         j->client = NULL;
         j->output.stream_client = NULL;
         j->connect_view.fd = -1;
      }
#endif
      return closed ? (retro_atomic_load_acquire_int(&j->error)
            ? RECORD_VULKAN_OUTPUT_ERROR : RECORD_VULKAN_OUTPUT_END)
         : RECORD_VULKAN_OUTPUT_BUSY;
   }
   if (retro_atomic_load_acquire_int(&j->cancelled))
      record_gpu_session_vulkan_cancel(j->session);
   if (retro_atomic_load_acquire_int(&j->video_closed))
   {
      /* The producer's closure proves every capture command has retired. */
      vulkan_encode_capture_free(j->capture);
      j->capture = NULL;
      record_gpu_session_vulkan_video_finish(j->session);
   }
   if (retro_atomic_load_acquire_int(&j->audio_closed))
      record_gpu_session_vulkan_audio_finish(j->session);
   if (closed)
      retro_atomic_store_release_int(&j->state, RECORD_VKD_DRAINING);
   result = record_gpu_session_vulkan_step(j->session);
   error = record_gpu_session_vulkan_error(j->session, &file_error);
   if (error)
      record_vkd_error(j, error, file_error);
   if (result == RECORD_VULKAN_OUTPUT_END || result == RECORD_VULKAN_OUTPUT_ERROR)
   {
      j->audio_frames = record_gpu_session_vulkan_audio_frames(j->session);
      if (!record_gpu_session_vulkan_free(j->session))
         return RECORD_VULKAN_OUTPUT_BUSY;
      j->session = NULL;
      return RECORD_VULKAN_OUTPUT_PROGRESS;
   }
   return result;
}
#ifdef RECORD_VKD_STREAM
static bool record_vkd_stream_run(record_gpu_dispatch_vulkan_t *j)
{
   int result;
   if (!network_init() || (j->network_event = WSACreateEvent()) == WSA_INVALID_EVENT)
      record_vkd_os_error(j);
   else
      j->bootstrapping = true;
   for (;;)
   {
      HANDLE handles[2], network;
      DWORD timeout, remaining, count = 1;
      int activity;
      record_vkd_deadline(j, GetTickCount());
      result = record_vkd_service(j);
      if (result == RECORD_VULKAN_OUTPUT_END || result == RECORD_VULKAN_OUTPUT_ERROR)
         break;
      if (result != RECORD_VULKAN_OUTPUT_BUSY)
         continue;
      if (!ResetEvent(j->stream_wake))
      {
         record_vkd_os_error(j);
         return false;
      }
      retro_atomic_fetch_or_int(&j->epoch, 1);
      retro_atomic_thread_fence_seq_cst();
      result = record_vkd_service(j);
      if (result != RECORD_VULKAN_OUTPUT_BUSY)
      {
         retro_atomic_fetch_and_int(&j->epoch, ~1);
         if (result == RECORD_VULKAN_OUTPUT_END || result == RECORD_VULKAN_OUTPUT_ERROR)
            break;
         continue;
      }
      handles[0] = j->stream_wake;
      timeout = j->session && record_gpu_session_vulkan_retry_needed(j->session) ? 1 : INFINITE;
      activity = record_vkd_network(j, &network);
      if (activity > 0)
      {
         retro_atomic_fetch_and_int(&j->epoch, ~1);
         continue;
      }
      if (activity < 0 || (j->client && !j->session && !j->bootstrapping))
         timeout = 1;
      else if (network)
         handles[count++] = network;
      remaining = record_vkd_deadline(j, GetTickCount());
      if (remaining < timeout)
         timeout = remaining;
      if (WaitForMultipleObjects(count, handles, FALSE, timeout) == WAIT_FAILED)
         record_vkd_os_error(j);
      retro_atomic_fetch_and_int(&j->epoch, ~1);
   }
   if (j->network_event)
   {
      if (!WSACloseEvent(j->network_event))
         record_vkd_os_error(j);
      j->network_event = NULL;
   }
   return true;
}
#endif
static void record_vkd_notify(record_gpu_dispatch_vulkan_t *j)
{
#ifdef RECORD_VKD_STREAM
   if (j->streaming)
   {
      if ((retro_atomic_fetch_add_seq_cst_int(&j->epoch, 2) & 1)
            && !SetEvent(j->stream_wake))
         record_vkd_os_error(j);
      return;
   }
#endif
   retro_eventcount_notify(&j->wake);
}

#ifdef _WIN32
static DWORD WINAPI record_vkd_run(void *opaque)
#else
static void *record_vkd_run(void *opaque)
#endif
{
   record_gpu_dispatch_vulkan_t *j = (record_gpu_dispatch_vulkan_t*)opaque;
   enum record_gpu_session_vulkan_error error;
   int result, key;
#ifdef RECORD_VKD_STREAM
   if (j->streaming)
   {
      if (!record_vkd_stream_run(j))
         return 0;
      goto finished;
   }
#endif
   if (retro_atomic_load_acquire_int(&j->cancelled))
      error = RECORD_VULKAN_SESSION_CANCELLED;
   else
   {
      error = record_vkd_start(j);
   }
   if (error)
      record_vkd_error(j, error, 0);
   else
   {
      retro_atomic_store_release_int(&j->state, RECORD_VKD_READY);
   }
   for (;;)
   {
      result = record_vkd_service(j);
      if (result == RECORD_VULKAN_OUTPUT_END || result == RECORD_VULKAN_OUTPUT_ERROR)
         break;
      if (result != RECORD_VULKAN_OUTPUT_BUSY)
         continue;
      /* Held up by the encoder's GPU work: wait on its fence, which one
       * frame's encode ends; a producer's notify meanwhile is picked up
       * by the service after it. The bound is a watchdog. */
      if (     j->session
            && record_gpu_session_vulkan_retry_needed(j->session)
            && record_gpu_session_vulkan_wait(j->session, RECORD_VKD_GPU_WAIT_NS))
         continue;
      key = retro_eventcount_prepare_wait(&j->wake);
      result = record_vkd_service(j);
      if (result != RECORD_VULKAN_OUTPUT_BUSY)
      {
         retro_eventcount_cancel_wait(&j->wake);
         if (result == RECORD_VULKAN_OUTPUT_END || result == RECORD_VULKAN_OUTPUT_ERROR)
            break;
         continue;
      }
      if (j->session && record_gpu_session_vulkan_retry_needed(j->session))
         retro_eventcount_commit_wait_timeout(&j->wake, key, 1000);
      else
         retro_eventcount_commit_wait(&j->wake, key);
   }
#ifdef RECORD_VKD_STREAM
finished:
#endif
   if (retro_atomic_load_acquire_int(&j->cancelled))
      retro_atomic_cas_int(&j->error, 0, RECORD_VULKAN_SESSION_CANCELLED);
   retro_eventcount_thread_cleanup();
   retro_atomic_store_release_int(&j->state,
         retro_atomic_load_acquire_int(&j->error) ? RECORD_VKD_FAILED : RECORD_VKD_DONE);
   retro_atomic_store_release_int(&j->done, 1);
   return 0;
}

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new(
      const vulkan_encode_h264_open_t *encoder, const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   return record_gpu_dispatch_vulkan_new_capture(encoder, ops, output, path, NULL);
}

static record_gpu_session_vulkan_t *record_vkd_h264_start(
      const record_gpu_dispatch_vulkan_config_t *config,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   return record_gpu_session_vulkan_new(&config->h264.encoder,
         &config->h264.ops, output, path);
}

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_capture(
      const vulkan_encode_h264_open_t *encoder, const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *path,
      const vulkan_encode_capture_ops_t *capture_ops)
{
   record_gpu_dispatch_vulkan_config_t config;
   if (!encoder || !ops)
      return NULL;
   config.h264.encoder = *encoder;
   config.h264.ops = *ops;
   return record_gpu_dispatch_vulkan_new_backend(&config, record_vkd_h264_start,
         output, path, capture_ops);
}

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_stream(
      const vulkan_encode_h264_open_t *encoder, const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *url,
      const vulkan_encode_capture_ops_t *capture_ops, bool legacy)
{
   record_gpu_dispatch_vulkan_config_t config;
   if (!encoder || !ops || !output || output->video.codec != RECORD_MP4_H264)
      return NULL;
   config.h264.encoder = *encoder;
   config.h264.ops = *ops;
   return record_gpu_dispatch_vulkan_new_backend_stream(&config, record_vkd_h264_start,
         output, url, capture_ops, legacy);
}

static record_gpu_dispatch_vulkan_t *record_vkd_new(
      const record_gpu_dispatch_vulkan_config_t *config,
      record_gpu_dispatch_vulkan_start_t start,
      const record_gpu_output_vulkan_config_t *output, const char *path,
      const vulkan_encode_capture_ops_t *capture_ops, bool streaming, bool legacy)
{
   record_gpu_dispatch_vulkan_t *j;
   size_t length;
#ifndef _WIN32
   pthread_attr_t attributes;
   pthread_t thread;
   int result;
#endif
#ifndef RECORD_VKD_STREAM
   (void)legacy;
   if (streaming)
      return NULL;
#endif
   if (!config || !start || !output || !path || !*path || output->stream_client
         || (streaming && output->video.codec != RECORD_MP4_H264
            && output->video.codec != RECORD_MP4_HEVC)
         || output->video.headers || output->video.headers_size
         || output->video.ac3_header || output->video.ac3_header_size)
      return NULL;
   length = strlen(path);
   if (length == (size_t)-1)
      return NULL;
   j = (record_gpu_dispatch_vulkan_t*)calloc(1, sizeof(*j));
   if (!j)
      return NULL;
   j->path = (char*)malloc(length + 1);
   if (!j->path)
      goto failed;
   memcpy(j->path, path, length + 1);
   j->config = *config;
   j->start = start;
   j->output = *output;
#ifdef RECORD_VKD_STREAM
   j->streaming = streaming;
   j->legacy = legacy;
   j->network_fd = j->connect_view.fd = -1;
   retro_atomic_int_init(&j->epoch, 0);
   if (streaming && !(j->stream_wake = CreateEvent(NULL, TRUE, FALSE, NULL)))
      goto failed;
#endif
   if (capture_ops)
   {
      j->capture_ops = *capture_ops;
      j->capture_enabled = true;
   }
   retro_atomic_int_init(&j->state, RECORD_VKD_STARTING);
   retro_atomic_int_init(&j->done, 0);
   retro_atomic_int_init(&j->video_closed, 0);
   retro_atomic_int_init(&j->audio_closed, output->audio_rate ? 0 : 1);
   retro_atomic_int_init(&j->cancelled, 0);
   retro_atomic_int_init(&j->error, 0);
   retro_atomic_int_init(&j->file_error, 0);
   /* A producer wake must never acquire the fallback mutex. */
   if (!retro_eventcount_init(&j->wake) || j->wake.cond)
      goto failed;
#ifdef _WIN32
   j->thread = CreateThread(NULL, 0, record_vkd_run, j, 0, NULL);
   if (!j->thread)
      goto failed;
#else
   if (pthread_attr_init(&attributes))
      goto failed;
   result = pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
   if (!result)
      result = pthread_create(&thread, &attributes, record_vkd_run, j);
   pthread_attr_destroy(&attributes);
   if (result)
      goto failed;
#endif
   return j;
failed:
#ifdef RECORD_VKD_STREAM
   if (j->stream_wake)
      CloseHandle(j->stream_wake);
#endif
   retro_eventcount_free(&j->wake);
   free(j->path);
   free(j);
   return NULL;
}

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_backend(
      const record_gpu_dispatch_vulkan_config_t *config,
      record_gpu_dispatch_vulkan_start_t start,
      const record_gpu_output_vulkan_config_t *output, const char *path,
      const vulkan_encode_capture_ops_t *ops)
{
   return record_vkd_new(config, start, output, path, ops, false, false);
}
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_backend_stream(
      const record_gpu_dispatch_vulkan_config_t *config,
      record_gpu_dispatch_vulkan_start_t start,
      const record_gpu_output_vulkan_config_t *output, const char *path,
      const vulkan_encode_capture_ops_t *ops, bool legacy)
{
   return record_vkd_new(config, start, output, path, ops, true, legacy);
}

const vulkan_encode_pool_t *record_gpu_dispatch_vulkan_pool(const record_gpu_dispatch_vulkan_t *j)
{
   return j && !retro_atomic_load_acquire_int(&j->video_closed)
      && !retro_atomic_load_acquire_int(&j->cancelled)
      && retro_atomic_load_acquire_int(&j->state) == RECORD_VKD_READY ? j->pool : NULL;
}
vulkan_encode_capture_t *record_gpu_dispatch_vulkan_capture(const record_gpu_dispatch_vulkan_t *j)
{
   return record_gpu_dispatch_vulkan_pool(j) ? j->capture : NULL;
}
int record_gpu_dispatch_vulkan_acquire(record_gpu_dispatch_vulkan_t *j, unsigned *slot)
{
   int state;
   if (!j || retro_atomic_load_acquire_int(&j->video_closed)
         || retro_atomic_load_acquire_int(&j->cancelled))
      return RECORD_GPU_QUEUE_ERROR;
   state = retro_atomic_load_acquire_int(&j->state);
   if (state != RECORD_VKD_READY)
      return state == RECORD_VKD_STARTING ? RECORD_GPU_QUEUE_BUSY : RECORD_GPU_QUEUE_ERROR;
   return record_gpu_queue_acquire(j->queue, slot);
}
bool record_gpu_dispatch_vulkan_submit(record_gpu_dispatch_vulkan_t *j, const record_gpu_frame_t *frame)
{
   if (!j || !frame || !frame->duration || frame->duration > 0xffffffffu
         || frame->timestamp > (uint64_t)-1 - frame->duration
         || frame->timestamp < j->last_end || frame->ready_value <= j->last_ready
         || retro_atomic_load_acquire_int(&j->video_closed)
         || retro_atomic_load_acquire_int(&j->cancelled)
         || retro_atomic_load_acquire_int(&j->state) != RECORD_VKD_READY
         || !record_gpu_queue_submit(j->queue, frame))
      return false;
   j->last_end = frame->timestamp + frame->duration;
   j->last_ready = frame->ready_value;
   record_vkd_notify(j);
   return true;
}
bool record_gpu_dispatch_vulkan_cancel_slot(record_gpu_dispatch_vulkan_t *j)
{
   return j && !retro_atomic_load_acquire_int(&j->video_closed)
      && retro_atomic_load_acquire_int(&j->state) != RECORD_VKD_STARTING
      && j->queue && record_gpu_queue_cancel(j->queue);
}
int record_gpu_dispatch_vulkan_audio(record_gpu_dispatch_vulkan_t *j,
      const int16_t *samples, size_t frames)
{
   int state, result;
   if (!j || retro_atomic_load_acquire_int(&j->audio_closed)
         || retro_atomic_load_acquire_int(&j->cancelled))
      return RECORD_VULKAN_OUTPUT_ERROR;
   state = retro_atomic_load_acquire_int(&j->state);
   if (state != RECORD_VKD_READY)
      return state == RECORD_VKD_STARTING ? RECORD_VULKAN_OUTPUT_BUSY : RECORD_VULKAN_OUTPUT_ERROR;
   result = record_gpu_session_vulkan_audio(j->session, samples, frames);
   if (result == RECORD_VULKAN_OUTPUT_ERROR)
   {
      record_vkd_error(j, RECORD_VULKAN_SESSION_OUTPUT, 0);
      retro_atomic_store_release_int(&j->cancelled, 1);
   }
   if (result != RECORD_VULKAN_OUTPUT_BUSY)
      record_vkd_notify(j);
   return result;
}
bool record_gpu_dispatch_vulkan_video_finish(record_gpu_dispatch_vulkan_t *j)
{
   if (!j)
      return false;
   if (retro_atomic_load_acquire_int(&j->video_closed))
      return true;
   if (retro_atomic_load_acquire_int(&j->state) != RECORD_VKD_STARTING
         && j->queue && !record_gpu_queue_finish(j->queue))
      return false;
   retro_atomic_store_release_int(&j->video_closed, 1);
   record_vkd_notify(j);
   return true;
}
bool record_gpu_dispatch_vulkan_audio_finish(record_gpu_dispatch_vulkan_t *j)
{
   if (!j)
      return false;
   retro_atomic_store_release_int(&j->audio_closed, 1);
   record_vkd_notify(j);
   return true;
}
void record_gpu_dispatch_vulkan_cancel(record_gpu_dispatch_vulkan_t *j)
{
   if (!j)
      return;
   retro_atomic_store_release_int(&j->cancelled, 1);
   record_vkd_notify(j);
}
enum record_gpu_dispatch_vulkan_state record_gpu_dispatch_vulkan_status(
      const record_gpu_dispatch_vulkan_t *j,
      enum record_gpu_session_vulkan_error *error, int *file_error)
{
   int state = j ? retro_atomic_load_acquire_int(&j->state) : RECORD_VKD_FAILED;
   if (error)
      *error = j ? (enum record_gpu_session_vulkan_error)retro_atomic_load_acquire_int(&j->error)
         : RECORD_VULKAN_SESSION_STARTUP;
   if (file_error)
      *file_error = j ? retro_atomic_load_acquire_int(&j->file_error) : 0;
   if (j && state < RECORD_VKD_DRAINING && retro_atomic_load_acquire_int(&j->cancelled))
      state = RECORD_VKD_DRAINING;
   return (enum record_gpu_dispatch_vulkan_state)state;
}
bool record_gpu_dispatch_vulkan_audio_frames(const record_gpu_dispatch_vulkan_t *j,
      uint64_t *frames)
{
   if (!j || !frames || retro_atomic_load_acquire_int(&j->state) < RECORD_VKD_DONE)
      return false;
   *frames = j->audio_frames;
   return true;
}
bool record_gpu_dispatch_vulkan_free(record_gpu_dispatch_vulkan_t *j)
{
   if (!j)
      return true;
   if (!retro_atomic_load_acquire_int(&j->done)
         || !retro_atomic_load_acquire_int(&j->video_closed)
         || !retro_atomic_load_acquire_int(&j->audio_closed))
      return false;
#ifdef _WIN32
   if (WaitForSingleObject(j->thread, 0) != WAIT_OBJECT_0 || !CloseHandle(j->thread))
      return false;
#endif
#ifdef RECORD_VKD_STREAM
   if (j->stream_wake && !CloseHandle(j->stream_wake))
      return false;
#endif
   retro_eventcount_free(&j->wake);
   free(j->path);
   free(j);
   return true;
}
#else
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_backend(
      const record_gpu_dispatch_vulkan_config_t *c,
      record_gpu_dispatch_vulkan_start_t start,
      const record_gpu_output_vulkan_config_t *o, const char *p,
      const vulkan_encode_capture_ops_t *ops)
{ (void)c; (void)start; (void)o; (void)p; (void)ops; return NULL; }
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_stream(
      const vulkan_encode_h264_open_t *e, const vulkan_encode_h264_ops_t *o,
      const record_gpu_output_vulkan_config_t *c, const char *url,
      const vulkan_encode_capture_ops_t *ops, bool legacy)
{ (void)e; (void)o; (void)c; (void)url; (void)ops; (void)legacy; return NULL; }

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_backend_stream(
      const record_gpu_dispatch_vulkan_config_t *c,
      record_gpu_dispatch_vulkan_start_t start,
      const record_gpu_output_vulkan_config_t *o, const char *p,
      const vulkan_encode_capture_ops_t *ops, bool legacy)
{ (void)c; (void)start; (void)o; (void)p; (void)ops; (void)legacy; return NULL; }

bool record_gpu_dispatch_vulkan_audio_frames(const record_gpu_dispatch_vulkan_t *j,
      uint64_t *frames)
{ (void)j; (void)frames; return false; }
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_capture(
      const vulkan_encode_h264_open_t *e, const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *o, const char *p,
      const vulkan_encode_capture_ops_t *capture_ops)
{ (void)e; (void)ops; (void)o; (void)p; (void)capture_ops; return NULL; }
vulkan_encode_capture_t *record_gpu_dispatch_vulkan_capture(const record_gpu_dispatch_vulkan_t *j)
{ (void)j; return NULL; }
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new(
      const vulkan_encode_h264_open_t *e, const vulkan_encode_h264_ops_t *ops,
      const record_gpu_output_vulkan_config_t *o, const char *p)
{ (void)e; (void)ops; (void)o; (void)p; return NULL; }
const vulkan_encode_pool_t *record_gpu_dispatch_vulkan_pool(const record_gpu_dispatch_vulkan_t *j)
{ (void)j; return NULL; }
int record_gpu_dispatch_vulkan_acquire(record_gpu_dispatch_vulkan_t *j, unsigned *slot)
{ (void)j; (void)slot; return RECORD_GPU_QUEUE_ERROR; }
bool record_gpu_dispatch_vulkan_submit(record_gpu_dispatch_vulkan_t *j, const record_gpu_frame_t *f)
{ (void)j; (void)f; return false; }
bool record_gpu_dispatch_vulkan_cancel_slot(record_gpu_dispatch_vulkan_t *j)
{ (void)j; return false; }
int record_gpu_dispatch_vulkan_audio(record_gpu_dispatch_vulkan_t *j, const int16_t *p, size_t n)
{ (void)j; (void)p; (void)n; return RECORD_VULKAN_OUTPUT_ERROR; }
bool record_gpu_dispatch_vulkan_video_finish(record_gpu_dispatch_vulkan_t *j)
{ (void)j; return false; }
bool record_gpu_dispatch_vulkan_audio_finish(record_gpu_dispatch_vulkan_t *j)
{ (void)j; return false; }
void record_gpu_dispatch_vulkan_cancel(record_gpu_dispatch_vulkan_t *j) { (void)j; }
enum record_gpu_dispatch_vulkan_state record_gpu_dispatch_vulkan_status(
      const record_gpu_dispatch_vulkan_t *j, enum record_gpu_session_vulkan_error *e, int *f)
{ (void)j; if (e) *e = RECORD_VULKAN_SESSION_STARTUP; if (f) *f = 0; return RECORD_VKD_FAILED; }
bool record_gpu_dispatch_vulkan_free(record_gpu_dispatch_vulkan_t *j) { return j == NULL; }
#endif
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_RENDERER)
record_gpu_renderer_vulkan_t *record_gpu_renderer_vulkan_new(
      record_gpu_dispatch_vulkan_t *job, unsigned duration, unsigned gop,
      PFN_vkGetSemaphoreCounterValue counter)
{
   record_gpu_renderer_vulkan_t *r;
   if (!job || !duration || !gop || !counter)
      return NULL;
   r = (record_gpu_renderer_vulkan_t*)calloc(1, sizeof(*r));
   if (r)
   {
      r->job = job;
      r->duration = duration;
      r->gop = gop;
      r->counter = counter;
   }
   return r;
}
int record_gpu_renderer_vulkan_record(record_gpu_renderer_vulkan_t *r,
      VkCommandBuffer command, const vulkan_encode_capture_source_t *source,
      uint64_t timestamp)
{
   vulkan_encode_capture_t *capture;
   const vulkan_encode_pool_t *pool;
   unsigned slot;
   int result;
   if (!r || r->recorded || r->failed || r->stopping || !command || !source
         || timestamp < r->last_end || timestamp > (uint64_t)-1 - r->duration
         || r->sequence == (uint64_t)-1)
      return RECORD_GPU_QUEUE_ERROR;
   capture = record_gpu_dispatch_vulkan_capture(r->job);
   if (!capture)
      return record_gpu_dispatch_vulkan_status(r->job, NULL, NULL) == RECORD_VKD_STARTING
         ? RECORD_GPU_QUEUE_BUSY : RECORD_GPU_QUEUE_ERROR;
   pool = record_gpu_dispatch_vulkan_pool(r->job);
   if (!pool || !pool->count || pool->count > VULKAN_ENCODE_POOL_SLOTS
         || (r->pool && r->pool != pool))
      return RECORD_GPU_QUEUE_ERROR;
   r->pool = pool;
   result = record_gpu_dispatch_vulkan_acquire(r->job, &slot);
   if (result != RECORD_GPU_QUEUE_OK)
      return result;
   r->frame.slot = slot;
   r->recorded = true;
   r->prepared = r->attempted = false;
   if (slot >= r->pool->count || !vulkan_encode_capture_record(capture, slot,
            command, source, r->slot_ready[slot] != 0))
   {
      if (record_gpu_dispatch_vulkan_cancel_slot(r->job))
         r->recorded = false;
      else
         r->failed = true;
      return RECORD_GPU_QUEUE_ERROR;
   }
   r->frame.timestamp = timestamp;
   r->frame.duration = r->duration;
   r->frame.ready_value = ++r->sequence;
   r->frame.keyframe = r->pictures % r->gop == 0;
   r->command = command;
   return RECORD_GPU_QUEUE_OK;
}
const VkSubmitInfo *record_gpu_renderer_vulkan_submission(
      record_gpu_renderer_vulkan_t *r, const VkSubmitInfo *submit)
{
   const VkBaseInStructure *node;
   const VkTimelineSemaphoreSubmitInfo *timeline = NULL;
   unsigned i, count = 0, commands = 0;
   uint64_t previous;
   if (r)
      r->prepared = false;
   if (!r || !r->recorded || r->failed || r->attempted || !submit
         || submit->sType != VK_STRUCTURE_TYPE_SUBMIT_INFO
         || !submit->commandBufferCount || submit->commandBufferCount > 64 || !submit->pCommandBuffers
         || submit->waitSemaphoreCount >= RGV_SEMAPHORES
         || submit->signalSemaphoreCount >= RGV_SEMAPHORES
         || (submit->waitSemaphoreCount && (!submit->pWaitSemaphores || !submit->pWaitDstStageMask))
         || (submit->signalSemaphoreCount && !submit->pSignalSemaphores))
      return NULL;
   for (i = 0; i < submit->commandBufferCount; i++)
      if (submit->pCommandBuffers[i] == r->command)
         commands++;
   if (commands != 1)
      return NULL;
   for (node = (const VkBaseInStructure*)submit->pNext; node; node = node->pNext)
   {
      if (++count > 64)
         return NULL;
      if (node->sType == VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO
            || node->sType == VK_STRUCTURE_TYPE_D3D12_FENCE_SUBMIT_INFO_KHR
            || (node->sType == VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO
               && ((const VkProtectedSubmitInfo*)node)->protectedSubmit))
         return NULL;
      if (node->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
      {
         if (timeline || node != submit->pNext)
            return NULL;
         timeline = (const VkTimelineSemaphoreSubmitInfo*)node;
      }
   }
   if (timeline && (timeline->waitSemaphoreValueCount != submit->waitSemaphoreCount
         || timeline->signalSemaphoreValueCount != submit->signalSemaphoreCount
         || (submit->waitSemaphoreCount && !timeline->pWaitSemaphoreValues)
         || (submit->signalSemaphoreCount && !timeline->pSignalSemaphoreValues)))
      return NULL;
   previous = r->slot_ready[r->frame.slot];
   for (i = 0; i < submit->waitSemaphoreCount; i++)
   {
      if (submit->pWaitSemaphores[i] == r->pool->ready || submit->pWaitSemaphores[i] == r->pool->done)
         return NULL;
      r->waits[i] = submit->pWaitSemaphores[i];
      r->stages[i] = submit->pWaitDstStageMask[i];
      r->wait_values[i] = timeline ? timeline->pWaitSemaphoreValues[i] : 0;
   }
   if (previous)
   {
      r->waits[i] = r->pool->done;
      r->stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      r->wait_values[i] = previous;
   }
   for (i = 0; i < submit->signalSemaphoreCount; i++)
   {
      if (submit->pSignalSemaphores[i] == r->pool->ready || submit->pSignalSemaphores[i] == r->pool->done)
         return NULL;
      r->signals[i] = submit->pSignalSemaphores[i];
      r->signal_values[i] = timeline ? timeline->pSignalSemaphoreValues[i] : 0;
   }
   r->signals[i] = r->pool->ready;
   r->signal_values[i] = r->frame.ready_value;
   r->timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
   r->timeline.pNext = timeline ? timeline->pNext : submit->pNext;
   r->timeline.waitSemaphoreValueCount = submit->waitSemaphoreCount + (previous ? 1 : 0);
   r->timeline.pWaitSemaphoreValues = r->wait_values;
   r->timeline.signalSemaphoreValueCount = submit->signalSemaphoreCount + 1;
   r->timeline.pSignalSemaphoreValues = r->signal_values;
   r->submit = *submit;
   r->submit.pNext = &r->timeline;
   r->submit.waitSemaphoreCount = r->timeline.waitSemaphoreValueCount;
   r->submit.pWaitSemaphores = r->submit.waitSemaphoreCount ? r->waits : NULL;
   r->submit.pWaitDstStageMask = r->submit.waitSemaphoreCount ? r->stages : NULL;
   r->submit.signalSemaphoreCount++;
   r->submit.pSignalSemaphores = r->signals;
   r->prepared = true;
   return &r->submit;
}
bool record_gpu_renderer_vulkan_submitted(record_gpu_renderer_vulkan_t *r, VkResult result)
{
   if (!r || !r->recorded || !r->prepared || r->attempted)
      return false;
   r->attempted = true;
   if (result != VK_SUCCESS)
   {
      r->uncertain = r->failed = true;
      return false;
   }
   r->last_submit = r->frame.ready_value;
   r->slot_ready[r->frame.slot] = r->last_submit;
   if (!record_gpu_dispatch_vulkan_submit(r->job, &r->frame))
   {
      r->failed = true;
      return false;
   }
   r->last_end = r->frame.timestamp + r->frame.duration;
   r->pictures++;
   r->recorded = false;
   return true;
}
bool record_gpu_renderer_vulkan_discard(record_gpu_renderer_vulkan_t *r)
{
   if (!r || !r->recorded || r->attempted
         || !record_gpu_dispatch_vulkan_cancel_slot(r->job))
      return false;
   r->recorded = r->prepared = false;
   return true;
}
static int rgv_close(record_gpu_renderer_vulkan_t *r)
{
   if (r->closed)
      return RECORD_GPU_QUEUE_OK;
   if (r->recorded && !record_gpu_dispatch_vulkan_cancel_slot(r->job))
      return RECORD_GPU_QUEUE_BUSY;
   r->recorded = false;
   if (!record_gpu_dispatch_vulkan_video_finish(r->job))
      return RECORD_GPU_QUEUE_BUSY;
   r->closed = true;
   return RECORD_GPU_QUEUE_OK;
}
int record_gpu_renderer_vulkan_finish(record_gpu_renderer_vulkan_t *r, bool quiesced)
{
   uint64_t value, required;
   VkResult result;
   if (!r)
      return RECORD_GPU_QUEUE_ERROR;
   r->stopping = true;
   if (r->closed)
      return RECORD_GPU_QUEUE_OK;
   if (!quiesced)
   {
      if (r->recorded && !r->attempted)
         return RECORD_GPU_QUEUE_BUSY;
      required = r->uncertain ? r->frame.ready_value : r->last_submit;
      if (required)
      {
         result = r->counter(r->pool->device, r->pool->ready, &value);
         if (result != VK_SUCCESS)
            return result == VK_ERROR_DEVICE_LOST ? RECORD_VKR_DEVICE_LOST : RECORD_GPU_QUEUE_ERROR;
         if (value < required)
            return RECORD_GPU_QUEUE_BUSY;
      }
   }
   return rgv_close(r);
}
bool record_gpu_renderer_vulkan_abandon_lost(record_gpu_renderer_vulkan_t *r,
      VkResult native_result)
{
   if (!r || native_result != VK_ERROR_DEVICE_LOST)
      return false;
   r->stopping = r->failed = true;
   record_gpu_dispatch_vulkan_cancel(r->job);
   return rgv_close(r) == RECORD_GPU_QUEUE_OK;
}
bool record_gpu_renderer_vulkan_free(record_gpu_renderer_vulkan_t *r)
{
   if (r && !r->closed)
      return false;
   free(r);
   return true;
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_WORKER)
static int rvgw_hevc_submit(void *encoder, unsigned slot, uint64_t timestamp,
      uint64_t duration, uint64_t ready, bool keyframe)
{
   return vulkan_encode_hevc_submit((vulkan_encode_hevc_t*)encoder, slot,
         timestamp, duration, ready, keyframe);
}

static int rvgw_hevc_poll(void *encoder, vulkan_encode_packet_t *packet)
{
   return vulkan_encode_hevc_poll((vulkan_encode_hevc_t*)encoder, packet);
}

static bool rvgw_hevc_release(void *encoder)
{
   return vulkan_encode_hevc_release((vulkan_encode_hevc_t*)encoder);
}

static int rvgw_hevc_finish(void *encoder)
{
   return vulkan_encode_hevc_finish((vulkan_encode_hevc_t*)encoder);
}

static bool rvgw_hevc_wait(void *encoder, uint64_t timeout_ns)
{
   return vulkan_encode_hevc_wait((vulkan_encode_hevc_t*)encoder, timeout_ns);
}

record_gpu_worker_vulkan_t *record_gpu_worker_vulkan_new_hevc(
      record_gpu_queue_t *queue, vulkan_encode_hevc_t *encoder)
{
   static const record_gpu_worker_vulkan_encoder_ops_t ops = {
      rvgw_hevc_submit, rvgw_hevc_poll, rvgw_hevc_release, rvgw_hevc_finish,
      rvgw_hevc_wait
   };
   return record_gpu_worker_vulkan_new_encoder(queue, encoder, &ops);
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_SESSION)
static bool record_vulkan_hevc_drain(void *encoder)
{
   return vulkan_encode_hevc_drain((vulkan_encode_hevc_t*)encoder);
}

static bool record_vulkan_hevc_free(void *encoder)
{
   return vulkan_encode_hevc_free((vulkan_encode_hevc_t*)encoder);
}

record_gpu_session_vulkan_t *record_gpu_session_vulkan_new_hevc(
      const vulkan_encode_hevc_open_t *config,
      const vulkan_encode_hevc_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   static const record_gpu_session_vulkan_backend_t backend = {
      record_vulkan_hevc_drain, record_vulkan_hevc_free
   };
   record_gpu_session_vulkan_t *s;
   vulkan_encode_hevc_t *encoder = NULL;
   record_gpu_worker_vulkan_t *worker = NULL;
   record_gpu_output_vulkan_config_t mux;
   void *headers;
   size_t size = 0;
   if (!config || !ops || (unsigned)config->session.video.color > VULKAN_ENCODE_HEVC_HLG)
      return NULL;
   s = record_gpu_session_vulkan_allocate(config->slots, output, path);
   if (!s)
      return NULL;
   mux = *output;
   headers = malloc(65536);
   if (headers)
   {
      encoder = vulkan_encode_hevc_open(config, ops);
      if (encoder && vulkan_encode_hevc_headers(encoder, headers, 65536, &size))
      {
         static const unsigned colors[4][3] = {
            {2, 2, 2}, {1, 1, 1}, {9, 16, 9}, {9, 18, 9}
         };
         unsigned color = (unsigned)config->session.video.color;
         worker = record_gpu_worker_vulkan_new_hevc(
               record_gpu_session_vulkan_queue(s), encoder);
         mux.video.headers = headers;
         mux.video.headers_size = size;
         mux.video.codec = RECORD_MP4_HEVC;
         mux.video.bit_depth = config->session.video.bit_depth;
         mux.video.width = config->session.video.width;
         mux.video.height = config->session.video.height;
         mux.video.timescale = config->session.video.fps_num;
         mux.video.color_primaries = colors[color][0];
         mux.video.transfer_characteristics = colors[color][1];
         mux.video.matrix_coefficients = colors[color][2];
         mux.video.full_range = config->session.video.full_range;
      }
   }
   record_gpu_session_vulkan_start(s, encoder, &backend,
         encoder ? vulkan_encode_hevc_pool(encoder) : NULL,
         worker, &mux, path);
   free(headers);
   return s;
}
#endif

#if !defined(RECORD_GPU_VULKAN_ONLY) || defined(RECORD_GPU_VULKAN_WITH_HEVC_DISPATCH)
static record_gpu_session_vulkan_t *record_vkd_hevc_start(
      const record_gpu_dispatch_vulkan_config_t *config,
      const record_gpu_output_vulkan_config_t *output, const char *path)
{
   vulkan_encode_hevc_open_t encoder = config->hevc.encoder;
   if (!encoder.session.video.ctb_size)
   {
      VkVideoProfileInfoKHR profile;
      VkVideoEncodeH265ProfileInfoKHR codec;
      VkVideoCapabilitiesKHR capabilities;
      VkVideoEncodeCapabilitiesKHR encode;
      VkVideoEncodeH265CapabilitiesKHR hevc;
      if (!config->hevc.ops.session.capabilities)
         return NULL;
      memset(&profile, 0, sizeof(profile));
      memset(&codec, 0, sizeof(codec));
      memset(&capabilities, 0, sizeof(capabilities));
      memset(&encode, 0, sizeof(encode));
      memset(&hevc, 0, sizeof(hevc));
      profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
      profile.pNext = &codec;
      profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
      profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
      profile.lumaBitDepth = profile.chromaBitDepth = encoder.session.video.bit_depth == 10
         ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
      codec.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
      codec.stdProfileIdc = encoder.session.video.bit_depth == 10
         ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN;
      capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
      capabilities.pNext = &encode;
      encode.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;
      encode.pNext = &hevc;
      hevc.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR;
      if (config->hevc.ops.session.capabilities(encoder.session.physical,
               &profile, &capabilities) != VK_SUCCESS)
         return NULL;
      encoder.session.video.ctb_size = (hevc.ctbSizes & VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR) ? 64
         : (hevc.ctbSizes & VK_VIDEO_ENCODE_H265_CTB_SIZE_32_BIT_KHR) ? 32
         : (hevc.ctbSizes & VK_VIDEO_ENCODE_H265_CTB_SIZE_16_BIT_KHR) ? 16 : 0;
      if (!encoder.session.video.ctb_size)
         return NULL;
   }
   return record_gpu_session_vulkan_new_hevc(&encoder, &config->hevc.ops, output, path);
}
record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_hevc(
      const vulkan_encode_hevc_open_t *encoder,
      const vulkan_encode_hevc_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *path,
      const vulkan_encode_capture_ops_t *capture_ops)
{
   record_gpu_dispatch_vulkan_config_t config;
   if (!encoder || !ops)
      return NULL;
   config.hevc.encoder = *encoder;
   config.hevc.ops = *ops;
   return record_gpu_dispatch_vulkan_new_backend(&config, record_vkd_hevc_start,
         output, path, capture_ops);
}

record_gpu_dispatch_vulkan_t *record_gpu_dispatch_vulkan_new_hevc_stream(
      const vulkan_encode_hevc_open_t *encoder,
      const vulkan_encode_hevc_ops_t *ops,
      const record_gpu_output_vulkan_config_t *output, const char *url,
      const vulkan_encode_capture_ops_t *capture_ops, bool legacy)
{
   record_gpu_dispatch_vulkan_config_t config;
   if (!encoder || !ops || !output || output->video.codec != RECORD_MP4_HEVC)
      return NULL;
   config.hevc.encoder = *encoder;
   config.hevc.ops = *ops;
   return record_gpu_dispatch_vulkan_new_backend_stream(&config, record_vkd_hevc_start,
         output, url, capture_ops, legacy);
}
#endif
