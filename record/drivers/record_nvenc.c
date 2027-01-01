/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif
#include "record_nvenc.h"
#include "../../gfx/video_driver.h"
#include "../record_native_buffer.h"
#ifdef HAVE_RECORD_NVENC
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <math.h>
#include <file/config_file.h>
#include <string/stdstring.h>
#include <retro_atomic.h>
#include "../record_gpu_dispatch_d3d12.h"
#include "../../gfx/video_thread_wrapper.h"
#include "../../audio/audio_driver.h"
#include "../../audio/audio_upmix.h"
#include "../../configuration.h"
#include "../../command.h"
#include "../../retroarch.h"
#include "../../runloop.h"
#include "../../defaults.h"
#include "../../playlist.h"
#include "../../verbosity.h"

typedef struct record_nvenc_context
{
   uint64_t next_timestamp, origin, captured, audio_frames;
   struct record_nvenc_context *next;
   record_gpu_dispatch_d3d12_t *job;
   void *device;
   char *path;
   unsigned dims, duration, audio_rate, output_mode;
   retro_atomic_int_t failed, stop;
   bool allow_drop, have_origin, video_closed;
   bool audio_enabled, armed;
} record_nvenc_context_t;

static record_nvenc_context_t *record_nvenc_active;
static record_nvenc_context_t *record_nvenc_retired;
static bool record_nvenc_start_requested;

static bool record_nvenc_rate(double fps, unsigned *num, unsigned *den)
{
   uint64_t h0 = 0, h1 = 1, k0 = 1, k1 = 0;
   double value = fps;
   unsigned i;
   if (fps != fps || fps < 1.0 || fps > 1000.0) return false;
   for (i = 0; i < 32; i++)
   {
      uint64_t a, h, k;
      double fraction;
      if (value > UINT_MAX) return false;
      a = (uint64_t)value;
      if ((h1 && a > (UINT_MAX - h0) / h1)
            || (k1 && a > (1000000u - k0) / k1)) return false;
      h = a * h1 + h0; k = a * k1 + k0;
      if (!k || k > 1000000u) return false;
      if (fabs((double)h / k - fps) <= fps * 0.000000001)
      {
         *num = (unsigned)h; *den = (unsigned)k;
         return true;
      }
      h0 = h1; h1 = h; k0 = k1; k1 = k;
      fraction = value - (double)a;
      if (fraction <= 0.0) return false;
      value = 1.0 / fraction;
   }
   return false;
}

static bool record_nvenc_config(const char *path, nvenc_d3d12_config_t *encoder,
      bool *audio_enabled, bool streaming, bool *legacy)
{
   config_file_t *config;
   struct config_file_entry entry;
   char codec[16], format[8];
   bool audio = true, ok = false;
   *legacy = false;
   if (!path || !*path) return false;
   config = config_file_new_from_path_to_string(path);
   if (!config) return false;
   if (!config_get_bool(config, "audio_enable", &audio)) goto done;
   if (config_get_entry(config, "vcodec"))
   {
      if (!config_get_array(config, "vcodec", codec, sizeof(codec))) goto done;
      if (string_is_equal(codec, "h264")) encoder->codec = NVENC_D3D12_H264;
      else if (string_is_equal(codec, "hevc")) encoder->codec = NVENC_D3D12_HEVC;
      else if (string_is_equal(codec, "av1")) encoder->codec = NVENC_D3D12_AV1;
      else goto done;
   }
   if (config_get_entry(config, "format")
         && (!config_get_array(config, "format", format, sizeof(format))
            || !string_is_equal(format, streaming ? "flv" : "mp4"))) goto done;
   if (config_get_entry(config, "rtmp_legacy_commands")
         && (!streaming || !config_get_bool(config, "rtmp_legacy_commands", legacy)))
      goto done;
   if (config_get_entry(config, "video_bit_rate")
         && (!config_get_uint(config, "video_bit_rate", &encoder->bitrate)
            || !encoder->bitrate)) goto done;
   if (config_get_entry_list_head(config, &entry))
      do
      {
         if (!string_is_equal(entry.key, "audio_enable")
               && !string_is_equal(entry.key, "vcodec")
               && !string_is_equal(entry.key, "video_bit_rate")
               && !string_is_equal(entry.key, "format")
               && !(streaming && string_is_equal(entry.key, "rtmp_legacy_commands"))) goto done;
      } while (config_get_entry_list_next(&entry));
   *audio_enabled = audio;
   ok = true;
done:
   config_file_free(config);
   return ok;
}

static bool record_nvenc_color(nvenc_d3d12_config_t *encoder,
      const struct retro_hdr_metadata *hdr)
{
   if (!encoder || !hdr || hdr->version != 1 || hdr->size < sizeof(*hdr)
         || (unsigned)encoder->codec > NVENC_D3D12_AV1)
      return false;
   if (!hdr->output_mode)
   {
      encoder->format = NVENC_D3D12_BGRA8;
      encoder->color = NVENC_D3D12_COLOR_BT709;
   }
   else
   {
      if (encoder->codec == NVENC_D3D12_H264
            || !((hdr->output_mode == 1 && hdr->color_primaries == 9
                     && hdr->transfer_function == 16)
               || (hdr->output_mode == 2 && hdr->color_primaries == 1
                     && hdr->transfer_function == 8)))
         return false;
      encoder->format = NVENC_D3D12_P010;
      encoder->color = NVENC_D3D12_COLOR_BT2020_PQ;
   }
   encoder->full_range = false;
   return true;
}

static bool record_nvenc_layout(uint32_t layout, unsigned channels)
{
   if (!channels || channels > 6 || audio_layout_channels(layout) != channels)
      return false;
   /* AC-3 represents paired surrounds at the sides. */
   switch (layout & ~AUDIO_SPEAKER_LOW_FREQUENCY)
   {
      case 0x004u:
      case 0x003u:
      case 0x007u:
      case 0x103u:
      case 0x107u:
      case 0x603u:
      case 0x607u:
         return true;
   }
   return false;
}

static void *record_nvenc_init(const struct record_params *params)
{
   nvenc_d3d12_config_t encoder;
   record_gpu_output_config_t output;
   struct retro_hdr_metadata hdr;
   video_device_info_t device;
   record_gpu_capture_d3d12_t *capture;
   record_nvenc_context_t *ctx;
   settings_t *settings = config_get_ptr();
   size_t length;
   bool audio_enabled, legacy;
   bool streaming = recording_state_get_ptr()->streaming_enable;
   if (record_nvenc_active || record_nvenc_retired || !settings || !params
         || !params->filename || !*params->filename) return NULL;
   if (!params->video_gpu_record
         || settings->bools.video_record_game_only || audio_driver_has_callback())
   {
      RARCH_ERR("[NVENC] Requires D3D12 viewport recording without Game Only or an asynchronous core audio callback.\n");
      return NULL;
   }
#if !defined(HAVE_MF_AUDIO) || !defined(HAVE_RTMP) || !defined(HAVE_RFLV) || !defined(HAVE_CRYPTO)
   if (streaming)
   {
      RARCH_ERR("[NVENC] Native streaming is unavailable in this build.\n");
      return NULL;
   }
#endif
   memset(&encoder, 0, sizeof(encoder)); memset(&output, 0, sizeof(output));
   if (!video_driver_get_device(&device) || device.api != VIDEO_DEVICE_D3D12
         || !device.device || !device.queue) return NULL;
   memset(&hdr, 0, sizeof(hdr));
   hdr.version = 1; hdr.size = sizeof(hdr);
   if (!video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr))
      return NULL;
   encoder.device = device.device;
   encoder.slots = recording_native_buffer_count("nvenc", params->video_fifo_frames);
   encoder.width = VIDEO_SCALE_W(params->out_dims);
   encoder.height = VIDEO_SCALE_H(params->out_dims);
   encoder.bitrate = 16000000;
   if (!record_nvenc_rate(params->fps, &encoder.fps_num, &encoder.fps_den)
         || !record_nvenc_config(params->config, &encoder, &audio_enabled, streaming, &legacy))
   {
      RARCH_ERR("[NVENC] Requires a valid frame rate and native MP4/FLV config with an explicit audio_enable setting.\n");
      return NULL;
   }
   if (streaming && ((encoder.codec != NVENC_D3D12_H264 && encoder.codec != NVENC_D3D12_HEVC)
            || (strncmp(params->filename, "rtmp://", 7)
               && strncmp(params->filename, "rtmps://", 8))))
   {
      RARCH_ERR("[NVENC] Streaming requires H.264 or HEVC and an RTMP/RTMPS URL.\n");
      return NULL;
   }
   if (!record_nvenc_color(&encoder, &hdr)
         || (!hdr.output_mode && settings->uints.video_swapchain_bit_depth == 2))
   {
      RARCH_ERR("[NVENC] HDR recording requires HEVC or AV1 with active PQ or scRGB output.\n");
      return NULL;
   }
   if (audio_enabled)
   {
      if ((params->samplerate != 32000.0 && params->samplerate != 44100.0
               && params->samplerate != 48000.0)
            || !record_nvenc_layout(recording_state_get_ptr()->layout, params->channels))
      {
         RARCH_ERR("[NVENC] Audio requires an AC-3 speaker layout (up to six channels) at 32, 44.1 or 48 kHz.\n");
         return NULL;
      }
      if (streaming && (params->samplerate == 32000.0 || params->channels > 2))
      {
         RARCH_ERR("[NVENC] AAC streaming requires mono/stereo at 44.1 or 48 kHz.\n");
         return NULL;
      }
      output.audio_rate = (unsigned)params->samplerate;
      output.audio_layout = recording_state_get_ptr()->layout;
      output.audio_kbps = params->channels > 2 ? 448 : 192;
      output.audio_fifo_frames = output.audio_rate;
   }
   length = strlen(params->filename);
   if (length >= PATH_MAX_LENGTH) return NULL;
   ctx = (record_nvenc_context_t*)calloc(1, sizeof(*ctx) + length + 1);
   if (!ctx) return NULL;
   ctx->path = (char*)(ctx + 1); memcpy(ctx->path, params->filename, length + 1);
   ctx->audio_rate = output.audio_rate;
   ctx->audio_enabled = audio_enabled;
   ctx->armed = false;
   ctx->device = device.device; ctx->dims = params->out_dims;
   ctx->output_mode = hdr.output_mode;
   ctx->duration = encoder.fps_den; ctx->allow_drop = params->allow_frame_drop;
   retro_atomic_int_init(&ctx->failed, 0); retro_atomic_int_init(&ctx->stop, 0);
   capture = record_gpu_capture_d3d12_new(&encoder, device.queue);
   if (!capture)
   {
      free(ctx);
      return NULL;
   }
   output.video.timescale = encoder.fps_num;
   output.video.max_packet_size = streaming
      ? encoder.codec == NVENC_D3D12_HEVC ? 0xfffff7 : 0xfffffa : 16 * 1024 * 1024;
   ctx->job = streaming
      ? record_gpu_dispatch_d3d12_new_stream_owned(capture, &encoder, &output, ctx->path, legacy)
      : record_gpu_dispatch_d3d12_new_owned(capture, &encoder, &output, ctx->path);
   if (!ctx->job)
   {
      record_gpu_capture_d3d12_free(capture);
      free(ctx); return NULL;
   }
   record_nvenc_active = ctx;
   RARCH_LOG("[NVENC] Starting native %s %u/%u fps %s.\n",
         audio_enabled ? streaming ? "AAC/video" : "AC-3/video" : "video-only",
         encoder.fps_num, encoder.fps_den, streaming ? "streaming" : "recording");
   return ctx;
}

static bool record_nvenc_finalize(void *data)
{
   record_nvenc_context_t *ctx = (record_nvenc_context_t*)data;
   enum record_gpu_session_error error;
   retro_atomic_cas_int(&ctx->stop, 0, 2);
   record_gpu_dispatch_d3d12_audio_finish(ctx->job);
   record_gpu_dispatch_d3d12_status(ctx->job, &error, NULL, NULL);
   return !error && !retro_atomic_load_acquire_int(&ctx->failed);
}

static void record_nvenc_release(void *data)
{
   record_nvenc_context_t *ctx = (record_nvenc_context_t*)data;
   record_nvenc_active = NULL;
   ctx->next = record_nvenc_retired; record_nvenc_retired = ctx;
}

static bool record_nvenc_audio(void *data, const struct record_audio_data *audio)
{
   record_nvenc_context_t *ctx = (record_nvenc_context_t*)data;
   int result;
   if (!ctx->audio_enabled || !ctx->armed || (audio && !audio->frames)) return true;
   if (retro_atomic_load_acquire_int(&ctx->stop)
         || retro_atomic_load_acquire_int(&ctx->failed)) return false;
   if (!audio || video_state_get_ptr()->av_info.timing.sample_rate != ctx->audio_rate
         || ctx->audio_frames > UINT64_MAX - audio->frames)
      result = RECORD_GPU_OUTPUT_ERROR;
   else
      result = record_gpu_dispatch_d3d12_audio(ctx->job,
            (const int16_t*)audio->data, audio->frames);
   if (result != RECORD_GPU_OUTPUT_PROGRESS)
   {
      retro_atomic_store_release_int(&ctx->failed, 1);
      record_gpu_dispatch_d3d12_cancel(ctx->job);
      return false;
   }
   ctx->audio_frames += audio->frames;
   return true;
}

const record_driver_t record_nvenc = {
   record_nvenc_init, record_nvenc_release, NULL, record_nvenc_audio, record_nvenc_finalize, "nvenc", NULL, NULL, NULL, NULL
};

void record_nvenc_frame_info(struct video_frame_info *info, bool capture)
{
   record_nvenc_context_t *ctx = record_nvenc_active;
   info->recording_gpu = ctx;
   info->recording_gpu_pending = record_nvenc_retired != NULL;
   info->recording_gpu_capture = false; info->recording_gpu_timestamp = 0;
   if (!ctx || !capture || !ctx->armed || recording_state_get_ptr()->data != ctx
         || video_state_get_ptr()->frame_repeat) return;
   if (ctx->next_timestamp > UINT64_MAX - ctx->duration)
   {
      retro_atomic_store_release_int(&ctx->failed, 1);
      record_gpu_dispatch_d3d12_cancel(ctx->job);
      return;
   }
   info->recording_gpu_timestamp = ctx->next_timestamp;
   ctx->next_timestamp += ctx->duration;
   info->recording_gpu_capture = true;
}

bool record_nvenc_gpu_reap(void *data)
{
   record_nvenc_context_t *ctx = (record_nvenc_context_t*)data;
   return !ctx || record_gpu_dispatch_d3d12_video_reap(ctx->job);
}

void record_nvenc_gpu_capture(void *data, void *source, unsigned state,
      unsigned pos, unsigned dims, uint64_t timestamp, unsigned output_mode)
{
   record_nvenc_context_t *ctx = (record_nvenc_context_t*)data;
   int result, stop;
   uint64_t pts;
   if (!ctx) return;
   stop = retro_atomic_load_acquire_int(&ctx->stop);
   if ((stop && stop != 2)
         || retro_atomic_load_acquire_int(&ctx->failed)) return;
   if (output_mode != ctx->output_mode)
   {
      retro_atomic_cas_int(&ctx->stop, 0, 4);
      return;
   }
   if (dims != ctx->dims || VIDEO_POS_X(pos) < 0 || VIDEO_POS_Y(pos) < 0)
   {
      retro_atomic_cas_int(&ctx->stop, 0, 1);
      return;
   }
   pts = ctx->audio_enabled ? timestamp
      : ctx->have_origin ? timestamp - ctx->origin : 0;
   result = record_gpu_dispatch_d3d12_video(ctx->job, source, state,
         VIDEO_POS_X(pos), VIDEO_POS_Y(pos), NULL, 0, pts, ctx->duration,
         !ctx->have_origin, NULL);
   if (result == RECORD_GPU_QUEUE_OK)
   {
      if (!ctx->have_origin)
      {
         ctx->have_origin = true;
         ctx->origin = timestamp;
      }
      ctx->captured++;
   }
   else if (result == RECORD_GPU_QUEUE_ERROR || !ctx->allow_drop)
   {
      retro_atomic_store_release_int(&ctx->failed, 1);
      record_gpu_dispatch_d3d12_cancel(ctx->job);
   }
}

void record_nvenc_stop(void)
{
   if (record_nvenc_active || record_nvenc_start_requested)
      command_event(CMD_EVENT_RECORD_DEINIT, NULL);
}

bool record_nvenc_pending(void)
{
   return record_nvenc_start_requested || record_nvenc_active || record_nvenc_retired;
}

bool record_nvenc_defer_start(void)
{
   record_nvenc_start_requested = true;
   return true;
}

bool record_nvenc_cancel_start(void)
{
   bool requested = record_nvenc_start_requested;
   record_nvenc_start_requested = false;
   return requested;
}

void record_nvenc_poll(void)
{
   record_nvenc_context_t **link = &record_nvenc_retired;
   video_driver_state_t *video = video_state_get_ptr();
   if (record_nvenc_start_requested)
   {
      struct video_viewport vp;
      vp.pos         = 0;
      vp.dims        = 0;
      vp.full_dims   = 0;
      if (!recording_state_get_ptr()->enable)
         record_nvenc_start_requested = false;
      else if (video_driver_get_viewport_info(&vp) && VIDEO_SCALE_W(vp.dims)
            && VIDEO_SCALE_H(vp.dims))
      {
         record_nvenc_start_requested = false;
         command_event(CMD_EVENT_RECORD_INIT, NULL);
      }
   }
   if (record_nvenc_active)
   {
      video_device_info_t device;
      struct retro_hdr_metadata hdr;
      record_nvenc_context_t *ctx = record_nvenc_active;
      enum record_gpu_dispatch_state state = record_gpu_dispatch_d3d12_status(ctx->job, NULL, NULL, NULL);
      if (state == RECORD_GPU_DISPATCH_READY) ctx->armed = true;
      if (!video_driver_get_device(&device) || device.device != ctx->device)
         retro_atomic_cas_int(&ctx->stop, 0, 3);
      memset(&hdr, 0, sizeof(hdr));
      hdr.version = 1; hdr.size = sizeof(hdr);
      if (!video_driver_get_display_metadata(RETRO_ENVIRONMENT_GET_HDR_METADATA, &hdr)
            || hdr.output_mode != ctx->output_mode)
         retro_atomic_cas_int(&ctx->stop, 0, 4);
      if (retro_atomic_load_acquire_int(&ctx->stop)
            || retro_atomic_load_acquire_int(&ctx->failed)
            || state >= RECORD_GPU_DISPATCH_DRAINING)
      {
         if (retro_atomic_load_acquire_int(&ctx->stop) == 1)
            RARCH_WARN("[NVENC] %s\n", msg_hash_to_str(MSG_RECORDING_TERMINATED_DUE_TO_RESIZE));
         else if (retro_atomic_load_acquire_int(&ctx->stop) == 4)
            RARCH_WARN("[NVENC] Recording terminated because output encoding changed.\n");
         record_nvenc_stop();
      }
   }
   while (*link)
   {
      record_nvenc_context_t *ctx = *link;
      enum record_gpu_dispatch_state state;
      enum record_gpu_session_error error;
      uint32_t file_error, system_error;
      if (!ctx->video_closed)
      {
         if (video_driver_thread_wrapper_active()
               && video_thread_record_gpu_in_flight(video->data, ctx))
         {
            link = &ctx->next;
            continue;
         }
         if (!record_gpu_dispatch_d3d12_video_finish(ctx->job))
         {
            link = &ctx->next;
            continue;
         }
         ctx->video_closed = true;
      }
      state = record_gpu_dispatch_d3d12_status(ctx->job, &error, &file_error, &system_error);
      if ((state != RECORD_GPU_DISPATCH_DONE && state != RECORD_GPU_DISPATCH_FAILED)
            || !record_gpu_dispatch_d3d12_free(ctx->job))
      {
         link = &ctx->next;
         continue;
      }
      if (state == RECORD_GPU_DISPATCH_DONE && ctx->captured)
      {
         RARCH_LOG("[NVENC] Recording finalized (%llu GPU frames).\n", (unsigned long long)ctx->captured);
         if (ctx->audio_enabled)
            RARCH_LOG("[NVENC] Audio finalized (%llu PCM frames).\n",
                  (unsigned long long)ctx->audio_frames);
#if defined(HAVE_FFMPEG) || defined(HAVE_MPV) || defined(HAVE_WEBMPLAYER)
         if (config_get_ptr()->bools.history_list_enable)
         {
            struct playlist_entry entry = {0};
            entry.path = ctx->path; entry.core_path = (char*)"builtin";
            entry.core_name = (char*)"movieplayer";
            command_playlist_push_write(g_defaults.video_history, &entry);
         }
#endif
      }
      else
         RARCH_ERR("[NVENC] Recording failed (session %u, file %u, system %u).\n", (unsigned)error, file_error, system_error);
      *link = ctx->next; free(ctx);
   }
}
#else
const record_driver_t record_nvenc = { NULL, NULL, NULL, NULL, NULL, "nvenc", NULL, NULL, NULL, NULL };
void record_nvenc_frame_info(struct video_frame_info *info, bool capture)
{
   (void)capture;
   info->recording_gpu = NULL; info->recording_gpu_timestamp = 0;
   info->recording_gpu_pending = info->recording_gpu_capture = false;
}
void record_nvenc_poll(void) { }
void record_nvenc_stop(void) { }
bool record_nvenc_pending(void) { return false; }
bool record_nvenc_defer_start(void) { return false; }
bool record_nvenc_cancel_start(void) { return false; }
bool record_nvenc_gpu_reap(void *data) { (void)data; return true; }
void record_nvenc_gpu_capture(void *data, void *source, unsigned state,
      unsigned pos, unsigned dims, uint64_t timestamp, unsigned output_mode)
{ (void)data; (void)source; (void)state; (void)pos; (void)dims; (void)timestamp; (void)output_mode; }
#endif

bool record_nvenc_can_stream(void)
{
#if defined(HAVE_RECORD_NVENC) && defined(HAVE_NETWORKING) && defined(HAVE_MF_AUDIO) \
      && defined(HAVE_RTMP) && defined(HAVE_RFLV) && defined(HAVE_CRYPTO)
   return true;
#else
   return false;
#endif
}
