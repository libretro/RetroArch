/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2017-2019 - Andrés Suárez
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
#include <stdio.h>
#include <stdlib.h>

#include <compat/msvc.h>
#include <compat/strl.h>

#include <boolean.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#include <retro_atomic.h>
#include <gfx/scaler/scaler.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/video_frame.h>
#include <file/config_file.h>
#include <audio/audio_resampler.h>
#include <audio/sinc_resampler_int16.h>
#include <features/features_cpu.h>
#include <string/stdstring.h>
#include <audio/conversion/float_to_s16.h>
#include <audio/conversion/s16_to_float.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef FFEMU_PERF
#include <time.h>
#endif

#if defined(__linux__)
#include <errno.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#define FFMPEG_HAVE_THREAD_NICE 1
#endif

#include "record_ffmpeg.h"

#ifdef __cplusplus
extern "C" {
#endif

#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/mathematics.h>
#include <libavutil/avutil.h>
#include <libavutil/avstring.h>
#include <libavutil/opt.h>
#include <libavutil/version.h>
#include <libavformat/avformat.h>
#ifdef HAVE_AV_CHANNEL_LAYOUT
#include <libavutil/channel_layout.h>
#endif
#include <libavutil/avconfig.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>

#ifdef __cplusplus
}
#endif

#include "../../retroarch.h"
#include "../../runloop.h"
#include "../../performance_counters.h"
#include "../../verbosity.h"

#ifndef FFMPEG3
#define FFMPEG3 ((LIBAVUTIL_VERSION_INT < AV_VERSION_INT(56, 6, 100)) || \
      (LIBAVCODEC_VERSION_INT < AV_VERSION_INT(58, 10, 100)))
#endif

/* avcodec_get_supported_config() was added in lavc 61.13.100 (FFmpeg 7.1)
 * and the AVCodec.sample_fmts / AVCodec.supported_samplerates arrays it
 * replaces were deprecated at the same time, then removed entirely in
 * lavc 63 (FFmpeg 9). Use the new API as soon as it is available so a
 * single codepath covers FFmpeg 7.1 through 9+, and keep the old struct
 * members for FFmpeg 7.0 and older. */
#define HAVE_AVCODEC_GET_SUPPORTED_CONFIG \
      (LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100))

#ifndef AV_INPUT_BUFFER_MIN_SIZE
#define AV_INPUT_BUFFER_MIN_SIZE 16384
#endif

/* Rows as FFmpeg would align them, and as many as it would allocate:
 * encoders may read a little past the picture. */
#define FFMPEG_FRAME_ALIGN 64
#define FFMPEG_FRAME_ROWS(height) (((height) + 31) & ~31)

#define HAVE_CH_LAYOUT (LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(57, 28, 100))

struct ff_video_info
{
   AVCodecContext *codec;
   const AVCodec *encoder;

   /* What the encoder is given, in a buffer it can keep a reference to:
    * without one FFmpeg allocates a buffer and copies it. The next frame
    * is written over it, or, while the encoder keeps it, into another
    * one of the pool. */
   AVFrame *conv_frame;
   AVBufferPool *conv_pool;
   size_t conv_size;
   int64_t frame_cnt;

   /* Output pixel format. */
   enum AVPixelFormat pix_fmt;
   /* Input pixel format. Only used by sws. */
   enum AVPixelFormat in_pix_fmt;

   unsigned frame_drop_ratio;
   unsigned frame_drop_count;

   /* Input pixel size. */
   size_t pix_size;

   AVFormatContext *format;

   struct scaler_ctx scaler;
   struct SwsContext *sws;
   bool use_sws;
   bool direct_yuv;
};

struct ff_audio_info
{
   AVCodecContext *codec;
   const AVCodec *encoder;

   /* The block being filled, as the encoder takes it: when planar, each
    * channel's plane_frames samples in turn. It is the frame's buffer,
    * from a pool as the video's. */
   uint8_t *buffer;
   size_t plane_frames;
   size_t frames_in_buffer;

   int64_t frame_cnt;

   AVFrame *frame;
   AVBufferPool *frame_pool;

   /* Most lossy audio codecs only support certain sampling rates.
    * Could use libswresample, but it doesn't support floating point ratios.
    * Use either S16 or (planar) float for simplicity.
    */
   const retro_resampler_t *resampler;
   void *resampler_data;
   /* The float resampler is stereo: a wider frame goes through one
    * instance per pair at the same ratio on the same count, which
    * produces the same number of frames for every pair. resampler_data
    * is the first pair's; the others follow here. */
   void *resampler_pair[3];
   float *pair_in, *pair_out;
   size_t pair_frames;

   /* When the encoder consumes s16 and a resample is required, use the
    * integer sinc resampler so the game signal never detours through
    * float (s16 -> resample -> s16 directly). */
   void *resampler_int16;

   bool use_float;
   bool is_planar;
   unsigned sample_size;

   float *float_conv;
   size_t float_conv_frames;

   float *resample_out;
   size_t resample_out_frames;

   int16_t *fixed_conv;
   size_t fixed_conv_frames;

   double ratio;
};

struct ff_muxer_info
{
   AVFormatContext *ctx;
   AVStream *astream;
   AVStream *vstream;
};

struct ff_config_param
{
   config_file_t *conf;
   char vcodec[64];
   char acodec[64];
   char format[64];
   enum AVPixelFormat out_pix_fmt;
   unsigned threads;
   unsigned frame_drop_ratio;
   unsigned sample_rate;
   float scale_factor;

   bool audio_enable;
   /* Keep same naming conventions as libavcodec. */
   bool audio_qscale;
   int audio_global_quality;
   int audio_bit_rate;
   bool video_qscale;
   int video_global_quality;
   int video_bit_rate;
   /* Rate control / GOP for bitrate-constrained outputs (RTMP).
    * 0 (or <0 for max_b_frames) leaves the encoder default. */
   int video_max_rate;
   int video_buf_size;
   float video_gop_seconds;
   int video_max_b_frames;
   /* Bits per pixel per frame used to derive a bitrate for hardware
    * encoders when the preset is CRF-based (hardware has no CRF). */
   float video_hw_bpp;

   AVDictionary *video_opts;
   AVDictionary *audio_opts;
};

typedef struct ffmpeg
{
   struct ff_video_info video;
   struct ff_audio_info audio;
   struct ff_muxer_info muxer;
   struct ff_config_param config;

   struct record_params params;

   AVPacket *pkt;

   /* Each queued descriptor holds one slot until conversion finishes.
    * A lend or duplicate leaves its slot untouched. Only the producer
    * advances video_slot. The joined worker's queue drains on finalize. */
   retro_spsc_t audio_fifo;
   retro_spsc_t attr_fifo;
   uint8_t *video_slots;
   size_t video_stride;
   unsigned video_slot;
   bool fifos_init;
   /* Encoder-owned until the thread is joined. */
   bool encode_failed;
   /* The file or connection takes no more, for ffmpeg_ended() */
   retro_atomic_int_t output_failed;
   sthread_t *thread;

   /* Set by init_thread(), cleared by deinit_thread(); the encoder
    * thread's loop condition and the push paths' bail-out.  Was a
    * volatile bool, which TSan flagged against the clear. */
   retro_atomic_int_t alive;
   /* The sleeps, neither with a lock: the encoder waits on data, which
    * a push notifies after writing, and a push that finds no room
    * waits on space, which the encoder notifies after each read.
    * deinit_thread() notifies both once alive is clear. */
   retro_eventcount_t data;
   retro_eventcount_t space;
   bool data_init;
   bool space_init;

   /* Drop-on-full accounting. Written by the producer only; the
    * totals are read after the encoder thread has been joined. */
   uint64_t video_frames_in;
   uint64_t video_frames_dropped;
   /* Frames dropped since the last queued one; rides along with the
    * next frame so the encoder leaves a pts gap for them. */
   unsigned video_pts_pending;
   /* With audio, video is placed on the audio clock: every audio frame
    * the core produced is its real elapsed time, and video_next_pts is
    * the pts the encoder gives the next queued frame. Cores that don't
    * present every tick (30 fps games on a 60 Hz core, frame skip,
    * run-ahead) then still get the right spacing. Producer only. */
   uint64_t audio_frames_in;
   int64_t  video_next_pts;
   /* For cores that stop producing audio: ffmpeg_fill_audio_gap(). */
   uint64_t audio_frames_at_last_video;
   unsigned video_frames_without_audio;
   double   silence_frac;
   /* Encoder thread: scratch for params.rotation, fb_dims pixels,
    * allocated on first use. */
   uint8_t *video_rot_buf;
   unsigned video_fifo_frames;
   bool     allow_frame_drop;

   /* Audio bytes dropped on a full queue and still owed to it as
    * silence, so the sample-count timeline never loses time. */
   size_t   audio_silence_pending;
   uint64_t audio_bytes_dropped;

   /* Encoder thread: pts of the last keyframe forced for
    * video_gop_seconds. */
   int64_t  video_last_key_pts;
} ffmpeg_t;

/* The frame and the drops right before it. */
struct ff_video_attr
{
   struct record_video_data vid;
   struct record_video_lease lease;    /* done is NULL for the others */
   unsigned pts_skip;
};

/* How long a push waits for room before looking at alive again. The
 * encoder notifies space on every read and deinit_thread() on the way
 * out, so this only bounds a wake that never comes. */
#define FFMPEG_PUSH_WAIT_US 100000

/* Returns the encoder's list of supported sample formats, terminated by
 * AV_SAMPLE_FMT_NONE, or NULL if the encoder does not restrict sample
 * formats (or the list could not be queried). */
static const enum AVSampleFormat *ffmpeg_codec_sample_formats(
      const AVCodec *codec)
{
#if HAVE_AVCODEC_GET_SUPPORTED_CONFIG
   const void *fmts = NULL;
   if (avcodec_get_supported_config(NULL, codec,
         AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, &fmts, NULL) < 0)
      return NULL;
   return (const enum AVSampleFormat*)fmts;
#else
   return codec->sample_fmts;
#endif
}

/* Returns the encoder's list of supported sample rates, terminated by 0,
 * or NULL if the encoder does not restrict sample rates (or the list
 * could not be queried). */
static const int *ffmpeg_codec_supported_samplerates(const AVCodec *codec)
{
#if HAVE_AVCODEC_GET_SUPPORTED_CONFIG
   const void *rates = NULL;
   if (avcodec_get_supported_config(NULL, codec,
         AV_CODEC_CONFIG_SAMPLE_RATE, 0, &rates, NULL) < 0)
      return NULL;
   return (const int*)rates;
#else
   return codec->supported_samplerates;
#endif
}

static bool ffmpeg_codec_has_sample_format(enum AVSampleFormat fmt,
      const enum AVSampleFormat *fmts)
{
   unsigned i;

   /* A NULL list means the encoder does not restrict sample formats. */
   if (!fmts)
      return true;

   for (i = 0; fmts[i] != AV_SAMPLE_FMT_NONE; i++)
      if (fmt == fmts[i])
         return true;
   return false;
}

static void ffmpeg_audio_resolve_format(struct ff_audio_info *audio,
      const AVCodec *codec)
{
   const enum AVSampleFormat *sample_fmts = ffmpeg_codec_sample_formats(codec);

   audio->codec->sample_fmt = AV_SAMPLE_FMT_NONE;

   if (ffmpeg_codec_has_sample_format(AV_SAMPLE_FMT_FLTP, sample_fmts))
   {
      audio->codec->sample_fmt = AV_SAMPLE_FMT_FLTP;
      audio->use_float         = true;
      audio->is_planar         = true;
      RARCH_LOG("[FFmpeg] Using sample format FLTP.\n");
   }
   else if (ffmpeg_codec_has_sample_format(AV_SAMPLE_FMT_FLT, sample_fmts))
   {
      audio->codec->sample_fmt = AV_SAMPLE_FMT_FLT;
      audio->use_float         = true;
      audio->is_planar         = false;
      RARCH_LOG("[FFmpeg] Using sample format FLT.\n");
   }
   else if (ffmpeg_codec_has_sample_format(AV_SAMPLE_FMT_S16P, sample_fmts))
   {
      audio->codec->sample_fmt = AV_SAMPLE_FMT_S16P;
      audio->use_float         = false;
      audio->is_planar         = true;
      RARCH_LOG("[FFmpeg] Using sample format S16P.\n");
   }
   else if (ffmpeg_codec_has_sample_format(AV_SAMPLE_FMT_S16, sample_fmts))
   {
      audio->codec->sample_fmt = AV_SAMPLE_FMT_S16;
      audio->use_float         = false;
      audio->is_planar         = false;
      RARCH_LOG("[FFmpeg] Using sample format S16.\n");
   }
   audio->sample_size = audio->use_float ? sizeof(float) : sizeof(int16_t);
}

static void ffmpeg_audio_resolve_sample_rate(ffmpeg_t *handle,
      const AVCodec *codec)
{
   struct ff_config_param *params  = &handle->config;
   struct record_params *param     = &handle->params;
   const int *supported_samplerates = ffmpeg_codec_supported_samplerates(codec);

   /* We'll have to force resampling to some supported sampling rate.
    * A NULL list means the encoder accepts any sample rate, in which
    * case the input rate is kept as-is. */
   if (supported_samplerates && !params->sample_rate)
   {
      unsigned i;
      int input_rate = (int)param->samplerate;

      /* Favor closest sampling rate, but always prefer ratio > 1.0. */
      int best_rate  = supported_samplerates[0];
      int best_diff  = best_rate - input_rate;

      for (i = 1; supported_samplerates[i]; i++)
      {
         bool better_rate = false;
         int diff         = supported_samplerates[i] - input_rate;

         if (best_diff < 0)
            better_rate   = (diff > best_diff);
         else
            better_rate   = ((diff >= 0) && (diff < best_diff));

         if (better_rate)
         {
            best_rate = supported_samplerates[i];
            best_diff = diff;
         }
      }

      params->sample_rate = best_rate;
      RARCH_LOG("[FFmpeg] Using output sampling rate: %d.\n", best_rate);
   }
}

/* An empty block to fill */
static bool ffmpeg_audio_next_buffer(struct ff_audio_info *audio)
{
   int size;
   int channels;
   AVBufferRef *buf;
   AVFrame *frame = audio->frame;

   if (frame->buf[0] && av_buffer_is_writable(frame->buf[0]))
      return true;
   if (!(buf = av_buffer_pool_get(audio->frame_pool)))
      return false;

#if HAVE_CH_LAYOUT
   channels          = audio->codec->ch_layout.nb_channels;
#else
   channels          = audio->codec->channels;
#endif
   size              = av_samples_get_buffer_size(NULL, channels,
         (int)audio->plane_frames, audio->codec->sample_fmt, 1);
   av_buffer_unref(&frame->buf[0]);
   frame->buf[0]     = buf;
   frame->nb_samples = (int)audio->plane_frames;
   audio->buffer     = buf->data;
   return size > 0 && avcodec_fill_audio_frame(frame, channels,
         audio->codec->sample_fmt, buf->data, size, 1) >= 0;
}

/* A picture to convert into */
static bool ffmpeg_video_next_buffer(struct ff_video_info *video)
{
   AVBufferRef *buf;
   AVFrame *frame = video->conv_frame;

   if (frame->buf[0] && av_buffer_is_writable(frame->buf[0]))
      return true;
   if (!(buf = av_buffer_pool_get(video->conv_pool)))
      return false;
   av_buffer_unref(&frame->buf[0]);
   frame->buf[0]  = buf;
   return av_image_fill_arrays(frame->data, frame->linesize, buf->data,
         video->pix_fmt, frame->width, FFMPEG_FRAME_ROWS(frame->height),
         FFMPEG_FRAME_ALIGN) >= 0;
}

static bool ffmpeg_init_audio(ffmpeg_t *handle, const char *audio_resampler)
{
   int nb_channels;
   struct ff_config_param *params  = &handle->config;
   struct ff_audio_info *audio     = &handle->audio;
   struct record_params *param     = &handle->params;
   const AVCodec *codec            = avcodec_find_encoder_by_name(
         *params->acodec ? params->acodec : "flac");
   if (!codec)
   {
      RARCH_ERR("[FFmpeg] Cannot find acodec %s.\n",
            *params->acodec ? params->acodec : "flac");
      return false;
   }

   audio->encoder               = codec;

   audio->codec                 = avcodec_alloc_context3(codec);

   audio->codec->codec_type     = AVMEDIA_TYPE_AUDIO;
   /* The default layout for the count: mono, stereo, quad, 5.1 (the
    * pair at the back), 7.1 - FL FR FC LFE BL BR SL SR, the order the
    * frames arrive in. */
#if HAVE_CH_LAYOUT
   av_channel_layout_default(&audio->codec->ch_layout, (int)param->channels);
#else
   audio->codec->channels       = param->channels;
   audio->codec->channel_layout = av_get_default_channel_layout((int)param->channels);
#endif

   ffmpeg_audio_resolve_format(audio, codec);
   ffmpeg_audio_resolve_sample_rate(handle, codec);

   /* A core already at the encoder's rate is left as it is. */
   if (params->sample_rate && params->sample_rate != param->samplerate)
   {
      audio->ratio              = (double)params->sample_rate
         / param->samplerate;
      audio->codec->sample_rate = params->sample_rate;
      audio->codec->time_base   = av_d2q(1.0 / params->sample_rate, 1000000);

      /* For an s16 encoder, resample directly in the integer domain and
       * skip the s16<->float round-trip on the game signal.  For a float
       * encoder, keep the float resampler (its output is needed as float
       * anyway). */
      /* The integer sinc resampler is interleaved-stereo only, so it is
       * used only for 2-channel s16 output; mono and float keep the
       * float path. */
      if (!audio->use_float && param->channels == 2)
      {
         /* Pass the raw ratio as bandwidth_mod, matching the main audio
          * path: <1.0 (downsampling) lowers the cutoff for anti-aliasing,
          * >=1.0 (upsampling) leaves it unchanged. */
         audio->resampler_int16 = sinc_resampler_int16_init_simd(
               audio->ratio, SINC_INT16_QUALITY_NORMAL, 0,
               (unsigned)cpu_features_get());
      }

      if (!audio->resampler_int16)
      {
         unsigned i, npairs = (param->channels + 1) / 2;
         retro_resampler_realloc(
               &audio->resampler_data,
               &audio->resampler,
               audio_resampler,
               RESAMPLER_QUALITY_DONTCARE,
               audio->ratio);
         for (i = 1; i < npairs && i < 4; i++)
         {
            const retro_resampler_t *drv = NULL;
            retro_resampler_realloc(&audio->resampler_pair[i - 1], &drv,
                  audio_resampler, RESAMPLER_QUALITY_DONTCARE, audio->ratio);
            if (!audio->resampler_pair[i - 1])
            {
               RARCH_ERR("[FFmpeg] Cannot create the resampler for channel pair %u.\n", i);
               return false;
            }
         }
      }
   }
   else
   {
      audio->codec->sample_rate = (int)roundf(param->samplerate);
      audio->codec->time_base   = av_d2q(1.0 / param->samplerate, 1000000);
   }

   if (params->audio_qscale)
   {
      audio->codec->flags             |= AV_CODEC_FLAG_QSCALE;
      audio->codec->global_quality     = params->audio_global_quality;
   }
   else if (params->audio_bit_rate)
      audio->codec->bit_rate           = params->audio_bit_rate;

   /* Allow experimental codecs. */
   audio->codec->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;

   if (handle->muxer.ctx->oformat->flags & AVFMT_GLOBALHEADER)
      audio->codec->flags             |= AV_CODEC_FLAG_GLOBAL_HEADER;

   if (avcodec_open2(audio->codec, codec,
            params->audio_opts ? &params->audio_opts : NULL) != 0)
      return false;

   /* If not set (PCM), just set something. */
   if (!audio->codec->frame_size)
      audio->codec->frame_size = 1024;

#if HAVE_CH_LAYOUT
   nb_channels = audio->codec->ch_layout.nb_channels;
#else
   nb_channels = audio->codec->channels;
#endif

   /* A round number, so that each plane is as aligned as the first */
   audio->plane_frames = (audio->codec->frame_size + 31) & ~31;
   audio->frame_pool   = av_buffer_pool_init(audio->plane_frames
         * nb_channels * audio->sample_size + FFMPEG_FRAME_ALIGN,
         av_buffer_allocz);

   if (!audio->frame_pool || !(audio->frame = av_frame_alloc()))
      return false;
   audio->frame->format = audio->codec->sample_fmt;
#if HAVE_CH_LAYOUT
   av_channel_layout_copy(&audio->frame->ch_layout, &audio->codec->ch_layout);
#else
   audio->frame->channel_layout = audio->codec->channel_layout;
#endif

   return ffmpeg_audio_next_buffer(audio);
}

/* Returns the encoder's supported pixel formats, terminated by
 * AV_PIX_FMT_NONE, or NULL if unrestricted / unknown. */
static const enum AVPixelFormat *ffmpeg_codec_pix_fmts(const AVCodec *codec)
{
#if HAVE_AVCODEC_GET_SUPPORTED_CONFIG
   const void *fmts = NULL;
   if (avcodec_get_supported_config(NULL, codec,
         AV_CODEC_CONFIG_PIX_FORMAT, 0, &fmts, NULL) < 0)
      return NULL;
   return (const enum AVPixelFormat*)fmts;
#else
   return codec->pix_fmts;
#endif
}

/* H.264 encoders that take frames from system memory, tried in order.
 * VAAPI is left out: it needs a hw_frames_ctx upload path. */
static const char *const ffmpeg_hw_h264_encoders[] = {
   "h264_nvv4l2",       /* Tegra (L4T FFmpeg) */
   "h264_nvmpi",        /* Tegra/Jetson (jetson-ffmpeg) */
   "h264_v4l2m2m",      /* V4L2 mem2mem: RPi, Exynos, ... */
   "h264_rkmpp",        /* Rockchip */
   "h264_nvenc",        /* NVIDIA desktop */
   "h264_amf",          /* AMD */
   "h264_qsv",          /* Intel */
   "h264_videotoolbox", /* Apple */
   "h264_mediacodec",   /* Android */
   NULL
};

/* Pick YUV420P, else NV12, from what the encoder accepts. */
static enum AVPixelFormat ffmpeg_hw_pick_pix_fmt(const AVCodec *codec)
{
   unsigned i;
   bool has_nv12                    = false;
   const enum AVPixelFormat *fmts   = ffmpeg_codec_pix_fmts(codec);

   if (!fmts)
      return AV_PIX_FMT_YUV420P;

   for (i = 0; fmts[i] != AV_PIX_FMT_NONE; i++)
   {
      if (fmts[i] == AV_PIX_FMT_YUV420P)
         return AV_PIX_FMT_YUV420P;
      if (fmts[i] == AV_PIX_FMT_NV12)
         has_nv12 = true;
   }
   return has_nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_NONE;
}

/* Allocates and opens handle->video.codec; frees it on failure. */
static bool ffmpeg_open_video_codec(ffmpeg_t *handle,
      const AVCodec *codec, enum AVPixelFormat pix_fmt,
      unsigned out_w, unsigned out_h, bool hw, AVDictionary **opts)
{
   struct ff_config_param *params  = &handle->config;
   struct ff_video_info *video     = &handle->video;
   struct record_params *param     = &handle->params;
   AVCodecContext *c;

   /* Ensure even dimensions for chroma-subsampled pixel formats.
    * Odd dimensions cause encoder init failure with e.g. libx264.
    * Round up (pad) rather than down so no source pixels are lost. */
   if (     pix_fmt == AV_PIX_FMT_YUV420P
         || pix_fmt == AV_PIX_FMT_YUV422P
         || pix_fmt == AV_PIX_FMT_NV12)
   {
      out_w = (out_w + 1) & ~1;
      out_h = (out_h + 1) & ~1;
   }

   if (!(c = avcodec_alloc_context3(codec)))
      return false;

   c->codec_type          = AVMEDIA_TYPE_VIDEO;
   c->width               = out_w;
   c->height              = out_h;
   c->time_base           = av_d2q((double)
         params->frame_drop_ratio /param->fps, 1000000); /* Arbitrary big number. */
   c->framerate           = av_inv_q(c->time_base);
   c->sample_aspect_ratio = av_d2q(
         param->aspect_ratio * out_h / out_w, 255);
   c->pix_fmt             = pix_fmt;
   c->thread_count        = params->threads;

   if (params->video_qscale)
   {
      c->flags          |= AV_CODEC_FLAG_QSCALE;
      c->global_quality  = params->video_global_quality;
   }
   else if (params->video_bit_rate)
      c->bit_rate = params->video_bit_rate;
   else if (hw)
   {
      /* No CRF in hardware; derive a bitrate from the preset. */
      float bpp   = params->video_hw_bpp > 0.0f
         ? params->video_hw_bpp : 0.1f;
      double rate = (double)bpp * out_w * out_h
         * param->fps / params->frame_drop_ratio;
      if (rate < 500000.0)
         rate = 500000.0;
      c->bit_rate = (int64_t)rate;
   }

   if (params->video_max_rate)
      c->rc_max_rate    = params->video_max_rate;
   if (params->video_buf_size)
      c->rc_buffer_size = params->video_buf_size;
   if (params->video_max_b_frames >= 0)
      c->max_b_frames   = params->video_max_b_frames;
   if (params->video_gop_seconds > 0.0f)
   {
      int gop = (int)(params->video_gop_seconds * param->fps
            / params->frame_drop_ratio + 0.5f);
      if (gop < 1)
         gop = 1;
      c->gop_size = gop;
   }

   if (handle->muxer.ctx->oformat->flags & AVFMT_GLOBALHEADER)
      c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

   if (avcodec_open2(c, codec, opts) != 0)
   {
      avcodec_free_context(&c);
      return false;
   }

   video->codec    = c;
   video->encoder  = codec;
   param->out_dims = VIDEO_SCALE_PACK(out_w, out_h);
   return true;
}

/* Try the hardware H.264 encoders this FFmpeg build has, in order. */
static bool ffmpeg_open_hw_h264(ffmpeg_t *handle,
      unsigned out_w, unsigned out_h, enum AVPixelFormat *out_fmt)
{
   unsigned i;
   struct ff_config_param *params = &handle->config;

   for (i = 0; ffmpeg_hw_h264_encoders[i]; i++)
   {
      AVDictionary *opts   = NULL;
      enum AVPixelFormat fmt;
      const AVCodec *codec = avcodec_find_encoder_by_name(
            ffmpeg_hw_h264_encoders[i]);

      if (!codec)
         continue;
      if ((fmt = ffmpeg_hw_pick_pix_fmt(codec)) == AV_PIX_FMT_NONE)
      {
         RARCH_LOG("[FFmpeg] %s: no YUV420P/NV12 input, skipping.\n",
               codec->name);
         continue;
      }

      /* x264's private options mean nothing to these. Ask for CBR where
       * there's an "rc" knob; an encoder without one leaves the option
       * unused, and the stream is then held only by the generic rate
       * limits. */
      if (params->video_max_rate)
         av_dict_set(&opts, "rc", "cbr", 0);

      if (ffmpeg_open_video_codec(handle, codec, fmt, out_w, out_h,
               true, &opts))
      {
         if (av_dict_get(opts, "rc", NULL, 0))
            RARCH_WARN("[FFmpeg] %s has no rate control option: not CBR.\n",
                  codec->name);
         av_dict_free(&opts);
         *out_fmt = fmt;
         RARCH_LOG("[FFmpeg] Using hardware encoder %s (%s).\n",
               codec->name, av_get_pix_fmt_name(fmt));
         return true;
      }
      av_dict_free(&opts);
      RARCH_WARN("[FFmpeg] Hardware encoder %s failed to open.\n",
            codec->name);
   }
   return false;
}

/* What a repeat shows that comes before any picture, as when the first
 * readback from the GPU is still under way: zeroes are green in YUV. */
static void ffmpeg_video_black(struct ff_video_info *video)
{
   AVFrame *frame = video->conv_frame;
#if LIBAVUTIL_VERSION_INT >= AV_VERSION_INT(56, 4, 100)
   unsigned i;
   ptrdiff_t linesize[4];
   for (i = 0; i < 4; i++)
      linesize[i] = frame->linesize[i];
   av_image_fill_black(frame->data, linesize, video->pix_fmt,
         AVCOL_RANGE_UNSPECIFIED, frame->width, frame->height);
#else
   if (video->direct_yuv)
      memset(frame->data[1], 128, frame->buf[0]->data
            + video->conv_size - frame->data[1]);
#endif
}

static bool ffmpeg_init_video(ffmpeg_t *handle)
{
   int size;
   AVFrame *frame;
   struct ff_config_param *params  = &handle->config;
   struct ff_video_info *video     = &handle->video;
   struct record_params *param     = &handle->params;
   const AVCodec *codec            = NULL;
   enum AVPixelFormat pix_fmt      = AV_PIX_FMT_BGR24;
   bool opened                     = false;
   unsigned out_w, out_h;

   switch (param->pix_fmt)
   {
      case FFEMU_PIX_RGB565:
         video->scaler.in_fmt = SCALER_FMT_RGB565;
         video->in_pix_fmt    = AV_PIX_FMT_RGB565;
         video->pix_size      = 2;
         break;

      case FFEMU_PIX_BGR24:
         video->scaler.in_fmt = SCALER_FMT_BGR24;
         video->in_pix_fmt    = AV_PIX_FMT_BGR24;
         video->pix_size      = 3;
         break;

      case FFEMU_PIX_ARGB8888:
         video->scaler.in_fmt = SCALER_FMT_ARGB8888;
         video->in_pix_fmt    = AV_PIX_FMT_RGB32;
         video->pix_size      = 4;
         break;

      default:
         return false;
   }

   /* Useful to set scale_factor to 2 for chroma subsampled formats to
    * maintain full chroma resolution. (Or just use 4:4:4 or RGB ...)
    */
   out_w = (float)VIDEO_SCALE_W(param->out_dims) * params->scale_factor;
   out_h = (float)VIDEO_SCALE_H(param->out_dims) * params->scale_factor;

   /* Hardware H.264 replaces libx264 for the built-in presets only;
    * an explicit vcodec in a custom config is left alone. */
   if (     param->hw_encoder
         && !params->conf
         && string_is_equal(params->vcodec, "libx264"))
   {
      opened = ffmpeg_open_hw_h264(handle, out_w, out_h, &pix_fmt);
      if (!opened)
         RARCH_WARN("[FFmpeg] No usable hardware H.264 encoder,"
               " falling back to libx264.\n");
   }

   if (!opened)
   {
      if (*params->vcodec)
         codec = avcodec_find_encoder_by_name(params->vcodec);
      else
      {
         /* By default, lossless video. */
         av_dict_set(&params->video_opts, "qp", "0", 0);
         codec = avcodec_find_encoder_by_name("libx264rgb");
      }

      if (!codec)
      {
         RARCH_ERR("[FFmpeg] Cannot find vcodec %s.\n",
               *params->vcodec ? params->vcodec : "libx264rgb");
         return false;
      }

      if (params->out_pix_fmt != AV_PIX_FMT_NONE)
         pix_fmt = params->out_pix_fmt;

      if (!ffmpeg_open_video_codec(handle, codec, pix_fmt, out_w, out_h,
               false, params->video_opts ? &params->video_opts : NULL))
         return false;
   }

   out_w = VIDEO_SCALE_W(param->out_dims);
   out_h = VIDEO_SCALE_H(param->out_dims);

   /* Don't use swscaler unless format is not something "in-house" scaler
    * supports.
    *
    * libswscale doesn't scale RGB -> RGB correctly (goes via YUV first),
    * and it's non-trivial to fix upstream as it's heavily geared towards YUV.
    * If we're dealing with strange formats or YUV, just use libswscale.
    */
   video->pix_fmt = pix_fmt;
   switch (pix_fmt)
   {
      case AV_PIX_FMT_BGR24:
         video->scaler.out_fmt = SCALER_FMT_BGR24;
         break;
      case AV_PIX_FMT_RGB32:
         video->scaler.out_fmt = SCALER_FMT_ARGB8888;
         break;
      default:
         video->use_sws = true;
         break;
   }

   /* These need no scaler at the picture's size or twice that */
   video->direct_yuv = pix_fmt == AV_PIX_FMT_YUV420P
      || pix_fmt == AV_PIX_FMT_NV12;

   video->frame_drop_ratio = params->frame_drop_ratio;

   if ((size = av_image_get_buffer_size(video->pix_fmt, out_w,
               FFMPEG_FRAME_ROWS(out_h), FFMPEG_FRAME_ALIGN)) < 0)
      return false;
   video->conv_size  = size;
   /* Zeroed, so padding pixels (from rounding odd dimensions up to
    * even) are black rather than uninitialized. */
   video->conv_pool  = av_buffer_pool_init(size + FFMPEG_FRAME_ALIGN,
         av_buffer_allocz);
   if (!video->conv_pool || !(frame = av_frame_alloc()))
      return false;
   frame->width      = out_w;
   frame->height     = out_h;
   frame->format     = video->pix_fmt;
   video->conv_frame = frame;

   if (!ffmpeg_video_next_buffer(video))
      return false;
   ffmpeg_video_black(video);
   return true;
}

/* RTMP ingest (Twitch, YouTube, Facebook, Kick) wants H.264 + AAC-LC in
 * FLV, CBR video, a fixed 2 s keyframe interval and 44.1/48 kHz audio.
 * Twitch caps non-partner video at 6000 kbps and audio at 160 kbps. */
static void ffmpeg_config_rtmp(struct ff_config_param *params,
      unsigned preset)
{
   int kbps;

   switch (preset)
   {
      case RECORD_CONFIG_TYPE_STREAMING_LOW_QUALITY:
         kbps = 2500;
         break;
      case RECORD_CONFIG_TYPE_STREAMING_MED_QUALITY:
         kbps = 4500;
         break;
      default:
         kbps = 6000;
         break;
   }

   params->video_qscale       = false;
   params->video_bit_rate     = kbps * 1000;
   params->video_max_rate     = kbps * 1000;
   params->video_buf_size     = kbps * 1000;
   params->video_gop_seconds  = 2.0f;
   params->video_max_b_frames = 0;

   /* CBR instead of CRF. nal-hrd=cbr makes x264 pad to a true CBR
    * stream, which is what the ingest servers expect. */
   av_dict_set(&params->video_opts, "crf", NULL, 0);
   av_dict_set(&params->video_opts, "nal-hrd", "cbr", 0);
   /* No extra keyframes on scene cuts: ingest wants a fixed cadence.
    * (keyint_min can't do this; x264 clamps it to keyint/2+1.) */
   av_dict_set(&params->video_opts, "x264-params", "scenecut=0", 0);

   params->audio_qscale       = false;
   params->audio_bit_rate     = 160000;
   params->sample_rate        = 48000;
   av_dict_set(&params->audio_opts, "audio_global_quality", NULL, 0);
}

static bool ffmpeg_init_config_common(struct ff_config_param *params,
      unsigned preset,
      bool video_gpu_record,
      unsigned video_record_scale_factor,
      unsigned video_stream_scale_factor,
      unsigned streaming_mode,
      unsigned video_record_threads)
{
   params->video_max_b_frames = -1;

   switch (preset)
   {
      case RECORD_CONFIG_TYPE_RECORDING_LOW_QUALITY:
      case RECORD_CONFIG_TYPE_STREAMING_LOW_QUALITY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 75;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libx264", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "aac", sizeof(params->acodec));

         params->video_hw_bpp         = 0.05f;
         av_dict_set(&params->video_opts, "preset", "ultrafast", 0);
         av_dict_set(&params->video_opts, "tune", "film", 0);
         av_dict_set(&params->video_opts, "crf", "35", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "75", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_MED_QUALITY:
      case RECORD_CONFIG_TYPE_STREAMING_MED_QUALITY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 75;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libx264", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "aac", sizeof(params->acodec));

         params->video_hw_bpp         = 0.1f;
         av_dict_set(&params->video_opts, "preset", "superfast", 0);
         av_dict_set(&params->video_opts, "tune", "film", 0);
         av_dict_set(&params->video_opts, "crf", "25", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "75", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_HIGH_QUALITY:
      case RECORD_CONFIG_TYPE_STREAMING_HIGH_QUALITY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 100;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libx264", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "aac", sizeof(params->acodec));

         params->video_hw_bpp         = 0.2f;
         av_dict_set(&params->video_opts, "preset", "superfast", 0);
         av_dict_set(&params->video_opts, "tune", "film", 0);
         av_dict_set(&params->video_opts, "crf", "15", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "100", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 80;
         params->out_pix_fmt          = AV_PIX_FMT_BGR24;

         strlcpy_lit(params->vcodec, "libx264rgb", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "flac", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "qp", "0", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "100", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_WEBM_FAST:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 50;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libvpx", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "libopus", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "deadline", "realtime", 0);
         av_dict_set(&params->video_opts, "crf", "14", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "50", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_WEBM_HIGH_QUALITY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 75;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libvpx", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "libopus", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "deadline", "realtime", 0);
         av_dict_set(&params->video_opts, "crf", "4", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "75", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_GIF:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 4;
         params->audio_enable         = false;
         params->audio_global_quality = 0;
         params->out_pix_fmt          = AV_PIX_FMT_RGB8;

         strlcpy_lit(params->vcodec, "gif", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "framerate", "30", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "0", 0);
         break;
      case RECORD_CONFIG_TYPE_RECORDING_APNG:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = false;
         params->audio_global_quality = 0;
         params->out_pix_fmt          = AV_PIX_FMT_RGB24;

         strlcpy_lit(params->vcodec, "apng", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "pred", "avg", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "0", 0);
         break;
      case RECORD_CONFIG_TYPE_STREAMING_NETPLAY:
         params->threads              = video_record_threads;
         params->frame_drop_ratio     = 1;
         params->audio_enable         = true;
         params->audio_global_quality = 50;
         params->out_pix_fmt          = AV_PIX_FMT_YUV420P;

         strlcpy_lit(params->vcodec, "libx264", sizeof(params->vcodec));
         strlcpy_lit(params->acodec, "aac", sizeof(params->acodec));

         av_dict_set(&params->video_opts, "preset", "ultrafast", 0);
         av_dict_set(&params->video_opts, "tune", "zerolatency", 0);
         av_dict_set(&params->video_opts, "crf", "20", 0);
         av_dict_set(&params->audio_opts, "audio_global_quality", "50", 0);

         /* TO-DO: detect if hwaccel is available and use it instead of the preset above
            strlcpy_lit(params->vcodec, "h264_nvenc", sizeof(params->vcodec));
            strlcpy_lit(params->acodec, "aac", sizeof(params->acodec));

            av_dict_set(&params->video_opts, "preset", "llhp", 0);
            av_dict_set(&params->video_opts, "tune", "zerolatency", 0);
            av_dict_set(&params->video_opts, "zerolatency", "1", 0);
            av_dict_set(&params->video_opts, "-rc-lookahead", "0", 0);
            av_dict_set(&params->video_opts, "x264-params", "threads=0:intra-refresh=1:b-frames=0", 0);
            av_dict_set(&params->audio_opts, "audio_global_quality", "100", 0);
            */

         break;
      default:
         break;
   }

   if (preset <= RECORD_CONFIG_TYPE_RECORDING_LOSSLESS_QUALITY)
   {
      if (!video_gpu_record)
         params->scale_factor = (video_record_scale_factor > 0) ?
            video_record_scale_factor : 1;
      else
         params->scale_factor = 1;
      strlcpy_lit(params->format, "matroska", sizeof(params->format));
   }
   else if (preset >= RECORD_CONFIG_TYPE_RECORDING_WEBM_FAST && preset < RECORD_CONFIG_TYPE_RECORDING_GIF)
   {
      if (!video_gpu_record)
         params->scale_factor = (video_record_scale_factor > 0) ?
            video_record_scale_factor : 1;
      else
         params->scale_factor = 1;
      strlcpy_lit(params->format, "webm", sizeof(params->format));
   }
   else if (preset >= RECORD_CONFIG_TYPE_RECORDING_GIF && preset < RECORD_CONFIG_TYPE_RECORDING_APNG)
   {
      if (!video_gpu_record)
         params->scale_factor = (video_record_scale_factor > 0) ?
            video_record_scale_factor : 1;
      else
         params->scale_factor = 1;
      strlcpy_lit(params->format, "gif", sizeof(params->format));
   }
   else if (preset < RECORD_CONFIG_TYPE_STREAMING_LOW_QUALITY)
   {
      params->scale_factor = 1;
      strlcpy_lit(params->format, "apng", sizeof(params->format));
   }
   else if (preset <= RECORD_CONFIG_TYPE_STREAMING_HIGH_QUALITY)
   {
      if (!video_gpu_record)
         params->scale_factor = (video_stream_scale_factor > 0) ?
            video_stream_scale_factor : 1;
      else
         params->scale_factor = 1;
      if (     streaming_mode == STREAMING_MODE_YOUTUBE
            || streaming_mode == STREAMING_MODE_TWITCH
            || streaming_mode == STREAMING_MODE_FACEBOOK
            || streaming_mode == STREAMING_MODE_KICK)
      {
         strlcpy_lit(params->format, "flv", sizeof(params->format));
         ffmpeg_config_rtmp(params, preset);
      }
      else
         strlcpy_lit(params->format, "mpegts", sizeof(params->format));
   }
   else if (preset == RECORD_CONFIG_TYPE_STREAMING_NETPLAY)
   {
      params->scale_factor = 1;
      strlcpy_lit(params->format, "mpegts", sizeof(params->format));
   }

   return true;
}

static bool ffmpeg_init_config(struct ff_config_param *params,
      const char *config)
{
   struct config_file_entry entry;
   char pix_fmt[64]         = {0};

   params->out_pix_fmt      = AV_PIX_FMT_NONE;
   params->scale_factor     = 1;
   params->threads          = 1;
   params->frame_drop_ratio = 1;
   params->audio_enable     = true;
   params->video_max_b_frames = -1;

   if (!config)
      return true;

   RARCH_LOG("[FFmpeg] Loading FFmpeg config \"%s\".\n", config);

   if (!(params->conf = config_file_new_from_path_to_string(config)))
   {
      RARCH_ERR("[FFmpeg] Failed to load FFmpeg config \"%s\".\n", config);
      return false;
   }

   config_get_array(params->conf, "vcodec", params->vcodec,
         sizeof(params->vcodec));
   config_get_array(params->conf, "acodec", params->acodec,
         sizeof(params->acodec));
   config_get_array(params->conf, "format", params->format,
         sizeof(params->format));

   config_get_uint(params->conf, "threads", &params->threads);

   if (!config_get_uint(params->conf, "frame_drop_ratio",
            &params->frame_drop_ratio) || !params->frame_drop_ratio)
      params->frame_drop_ratio = 1;

   if (!config_get_bool(params->conf, "audio_enable", &params->audio_enable))
      params->audio_enable = true;

   config_get_uint(params->conf, "sample_rate", &params->sample_rate);
   config_get_float(params->conf, "scale_factor", &params->scale_factor);

   params->audio_qscale = config_get_int(params->conf, "audio_global_quality",
         &params->audio_global_quality);
   config_get_int(params->conf, "audio_bit_rate", &params->audio_bit_rate);
   params->video_qscale = config_get_int(params->conf, "video_global_quality",
         &params->video_global_quality);
   config_get_int(params->conf, "video_bit_rate", &params->video_bit_rate);

   if (config_get_array(params->conf, "pix_fmt", pix_fmt, sizeof(pix_fmt)))
   {
      params->out_pix_fmt = av_get_pix_fmt(pix_fmt);
      if (params->out_pix_fmt == AV_PIX_FMT_NONE)
      {
         RARCH_ERR("[FFmpeg] Cannot find pix_fmt \"%s\".\n", pix_fmt);
         return false;
      }
   }

   if (!config_get_entry_list_head(params->conf, &entry))
      return true;

   do
   {
      if (strstr(entry.key, "video_") == entry.key)
      {
         const char *key = entry.key + STRLEN_CONST("video_");
         av_dict_set(&params->video_opts, key, entry.value, 0);
      }
      else if (strstr(entry.key, "audio_") == entry.key)
      {
         const char *key = entry.key + STRLEN_CONST("audio_");
         av_dict_set(&params->audio_opts, key, entry.value, 0);
      }
   } while (config_get_entry_list_next(&entry));

   return true;
}

static bool ffmpeg_init_muxer_pre(ffmpeg_t *handle)
{
   AVFormatContext *ctx;
#if !FFMPEG3
   size_t _len;
#endif
   ctx                    = avformat_alloc_context();
   handle->muxer.ctx      = ctx;
   /* NULL-check ctx: ffmpeg_free cleans up handle->muxer.ctx via
    * avformat_free_context which NULL-tolerates (see ffmpeg
    * docs).  ctx->* writes below NULL-deref on OOM. */
   if (!ctx)
      return false;
#if !FFMPEG3
   _len                   = MIN(strlen(handle->params.filename) + 1, PATH_MAX_LENGTH);
   ctx->url               = (char*)av_malloc(_len);
   /* NULL-check ctx->url: strlcpy on the next line NULL-derefs
    * on OOM.  ctx->url is freed by avformat_free_context as
    * part of the muxer teardown in ffmpeg_free. */
   if (!ctx->url)
      return false;
   strlcpy(ctx->url, handle->params.filename, _len);
#else
   strlcpy(ctx->filename, handle->params.filename, sizeof(ctx->filename));
#endif

   if (*handle->config.format)
      ctx->oformat = av_guess_format(handle->config.format, NULL, NULL);
   else
#if !FFMPEG3
      ctx->oformat = av_guess_format(NULL, ctx->url, NULL);
#else
   ctx->oformat = av_guess_format(NULL, ctx->filename, NULL);
#endif

   if (!ctx->oformat)
      return false;

#if !FFMPEG3
   if (avio_open(&ctx->pb, ctx->url, AVIO_FLAG_WRITE) < 0)
#else
   if (avio_open(&ctx->pb, ctx->filename, AVIO_FLAG_WRITE) < 0)
#endif
      return false;

   return true;
}

static bool ffmpeg_init_muxer_post(ffmpeg_t *handle)
{
   AVStream *stream = avformat_new_stream(handle->muxer.ctx,
         handle->video.encoder);

   avcodec_parameters_from_context(stream->codecpar, handle->video.codec);
   stream->time_base                          = handle->video.codec->time_base;
   handle->muxer.vstream                      = stream;
   handle->muxer.vstream->sample_aspect_ratio =
      handle->video.codec->sample_aspect_ratio;

   if (handle->config.audio_enable)
   {
      stream = avformat_new_stream(handle->muxer.ctx,
            handle->audio.encoder);
      avcodec_parameters_from_context(stream->codecpar, handle->audio.codec);
      stream->time_base     = handle->audio.codec->time_base;
      handle->muxer.astream = stream;
   }

   av_dict_set(&handle->muxer.ctx->metadata, "title",
         "RetroArch Video Dump", 0);

   return avformat_write_header(handle->muxer.ctx, NULL) >= 0;
}

/* Audio queue depth in seconds of input audio. */
#define AUDIO_FIFO_SECONDS         2
/* Video queue depth, from video_record_fifo_frames. */
#define DEFAULT_VIDEO_FIFO_FRAMES 32
#define MIN_VIDEO_FIFO_FRAMES      8
#define MAX_VIDEO_FIFO_FRAMES    128
/* Shorten deep queues to fit, keeping at least eight frames. */
#define VIDEO_FIFO_BYTES_MAX \
   ((size_t)(sizeof(void*) > 4 ? 1024 : 256) * 1024 * 1024)

/* Reported at exit with perfcnt_enable, and readable live from the
 * menu, which reads and resets them on the frontend's thread: so only
 * the push_* side, which runs there. */
static struct retro_perf_counter ffmpeg_perf_push_video   = {0};
static struct retro_perf_counter ffmpeg_perf_push_audio   = {0};

static bool ffmpeg_perf_enabled(void)
{
   return runloop_state_get_ptr()->perfcnt_enable;
}

static void ffmpeg_perf_init(void)
{
   performance_counter_init(ffmpeg_perf_push_video,   "record_push_video");
   performance_counter_init(ffmpeg_perf_push_audio,   "record_push_audio");
}

static void ffmpeg_thread(void *data);

/* Encoder threads run this much nicer than the core, in drop mode
 * only: with blocking on, a starved encoder just stalls the game. */
#define ENCODER_NICE_DELTA 10

#ifdef FFMPEG_HAVE_THREAD_NICE
/* Linux nice is per thread and a new thread takes its creator's, so a
 * thread that lowers itself before it opens the encoders has every
 * thread they spawn run lowered too, and nothing else. */
static void ffmpeg_lower_this_thread(void)
{
   int cur;
   id_t tid = (id_t)syscall(SYS_gettid);

   errno = 0;
   cur   = getpriority(PRIO_PROCESS, tid);
   if (cur == -1 && errno)
      return;
   /* Raising nice never needs privileges. */
   setpriority(PRIO_PROCESS, tid, cur + ENCODER_NICE_DELTA);
}

typedef struct
{
   ffmpeg_t *handle;
   const char *audio_resampler;
   bool ok;
} ffmpeg_open_job_t;

static void ffmpeg_open_codecs_lowered(void *data)
{
   ffmpeg_open_job_t *job = (ffmpeg_open_job_t*)data;
   ffmpeg_lower_this_thread();
   job->ok = ffmpeg_init_video(job->handle)
      && (  !job->handle->config.audio_enable
          || ffmpeg_init_audio(job->handle, job->audio_resampler));
}
#endif

static bool init_thread(ffmpeg_t *handle)
{
   unsigned vf = handle->video_fifo_frames;
   double rate = handle->params.samplerate > 0.0
         ? handle->params.samplerate : 48000.0;

   /* Keep SIMD overreads within this slot, away from the next writer. */
   uint64_t frame_bytes = (uint64_t)VIDEO_SCALE_W(handle->params.fb_dims)
         * VIDEO_SCALE_H(handle->params.fb_dims) * handle->video.pix_size;
   uint64_t stride = (frame_bytes + 127) & ~(uint64_t)63;

   if (!frame_bytes || stride > SIZE_MAX / MIN_VIDEO_FIFO_FRAMES)
      return false;
   if (vf < MIN_VIDEO_FIFO_FRAMES || vf > MAX_VIDEO_FIFO_FRAMES)
      vf = DEFAULT_VIDEO_FIFO_FRAMES;
   if ((uint64_t)vf * stride > VIDEO_FIFO_BYTES_MAX)
   {
      vf = (unsigned)(VIDEO_FIFO_BYTES_MAX / stride);
      if (vf < MIN_VIDEO_FIFO_FRAMES)
         vf = MIN_VIDEO_FIFO_FRAMES;
   }

   handle->data_init  = retro_eventcount_init(&handle->data);
   handle->space_init = retro_eventcount_init(&handle->space);
   if (!handle->data_init || !handle->space_init)
   {
      if (handle->data_init)
         retro_eventcount_free(&handle->data);
      if (handle->space_init)
         retro_eventcount_free(&handle->space);
      handle->data_init = handle->space_init = false;
      return false;
   }
   handle->fifos_init =
         retro_spsc_init(&handle->audio_fifo, (size_t)(rate * AUDIO_FIFO_SECONDS)
               * handle->params.channels * sizeof(int16_t));
   if (handle->fifos_init)
   {
      handle->video_stride = (size_t)stride;
      handle->fifos_init = false;
      for (; vf >= MIN_VIDEO_FIFO_FRAMES; vf /= 2)
      {
         if (stride > SIZE_MAX / vf)
            continue;
         handle->video_slots = (uint8_t*)av_malloc(handle->video_stride * vf);
         if (handle->video_slots)
         {
            handle->fifos_init = retro_spsc_init(&handle->attr_fifo,
                  sizeof(struct ff_video_attr) * vf);
            break;
         }
      }
   }
   handle->video_fifo_frames = vf;
   if (!handle->fifos_init)
   {
      RARCH_ERR("[FFmpeg] Failed to allocate recording queues"
            " (%u video frames).\n", vf);
      retro_spsc_free(&handle->audio_fifo);
      retro_spsc_free(&handle->attr_fifo);
      av_freep(&handle->video_slots);
      retro_eventcount_free(&handle->data);
      retro_eventcount_free(&handle->space);
      handle->data_init = handle->space_init = false;
      return false;
   }

   retro_atomic_store_release_int(&handle->alive, 1);
   handle->thread    = sthread_create(ffmpeg_thread, handle);
   if (!handle->thread)
   {
      RARCH_ERR("[FFmpeg] Failed to create encoder thread.\n");
      retro_atomic_store_release_int(&handle->alive, 0);
      retro_eventcount_free(&handle->data);
      retro_eventcount_free(&handle->space);
      handle->data_init = handle->space_init = false;
      return false;
   }

   RARCH_LOG("[FFmpeg] Video queue: %u frames (%.1f MiB), drop-on-full: %s.\n",
         vf, (double)handle->video_stride * vf / (1024.0 * 1024.0),
         handle->allow_frame_drop ? "yes" : "no");

   return true;
}

static void deinit_thread(ffmpeg_t *handle)
{
   if (!handle->thread)
      return;

   retro_atomic_store_release_int(&handle->alive, 0);
   retro_eventcount_notify(&handle->data);
   retro_eventcount_notify(&handle->space);
   sthread_join(handle->thread);

   retro_eventcount_free(&handle->data);
   retro_eventcount_free(&handle->space);
   handle->data_init = handle->space_init = false;

   handle->thread = NULL;
}

static void deinit_thread_buf(ffmpeg_t *handle)
{
   struct ff_video_attr attr;
   if (!handle->fifos_init)
      return;
   /* The frames never encoded still go back */
   while (retro_spsc_read_avail(&handle->attr_fifo) >= sizeof(attr))
   {
      retro_spsc_read(&handle->attr_fifo, &attr, sizeof(attr));
      if (attr.lease.done)
         attr.lease.done(attr.lease.owner, attr.lease.slot);
   }
   retro_spsc_free(&handle->audio_fifo);
   retro_spsc_free(&handle->attr_fifo);
   av_freep(&handle->video_slots);
   handle->fifos_init = false;
}

static void ffmpeg_free(void *data)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   if (!handle)
      return;

   deinit_thread(handle);
   deinit_thread_buf(handle);

   if (handle->video_frames_in > 0)
      RARCH_LOG("[FFmpeg] Recording ended: %llu video frames in,"
            " %llu dropped (%.2f%%).\n",
            (unsigned long long)handle->video_frames_in,
            (unsigned long long)handle->video_frames_dropped,
            100.0 * (double)handle->video_frames_dropped
                  / (double)handle->video_frames_in);
   if (handle->audio_bytes_dropped && handle->params.samplerate > 0.0)
      RARCH_LOG("[FFmpeg] Recording ended: %.2f s of audio replaced"
            " with silence.\n",
            (double)handle->audio_bytes_dropped
            / (handle->params.samplerate
               * handle->params.channels * sizeof(int16_t)));

   av_free(handle->video_rot_buf);
   handle->video_rot_buf = NULL;

   avcodec_free_context(&handle->audio.codec);

   av_frame_free(&handle->audio.frame);
   av_buffer_pool_uninit(&handle->audio.frame_pool);

   avcodec_free_context(&handle->video.codec);

   av_frame_free(&handle->video.conv_frame);
   av_buffer_pool_uninit(&handle->video.conv_pool);

   scaler_ctx_gen_reset(&handle->video.scaler);

   if (handle->video.sws)
      sws_freeContext(handle->video.sws);

   if (handle->config.conf)
      config_file_free(handle->config.conf);
   if (handle->config.video_opts)
      av_dict_free(&handle->config.video_opts);
   if (handle->config.audio_opts)
      av_dict_free(&handle->config.audio_opts);

   if (handle->audio.resampler && handle->audio.resampler_data)
      handle->audio.resampler->free(handle->audio.resampler_data);
   if (handle->audio.resampler)
   {
      unsigned i;
      for (i = 0; i < 3; i++)
         if (handle->audio.resampler_pair[i])
            handle->audio.resampler->free(handle->audio.resampler_pair[i]);
   }
   memset(handle->audio.resampler_pair, 0, sizeof(handle->audio.resampler_pair));
   av_freep(&handle->audio.pair_in);
   av_freep(&handle->audio.pair_out);
   handle->audio.pair_frames    = 0;
   handle->audio.resampler      = NULL;
   handle->audio.resampler_data = NULL;

   if (handle->audio.resampler_int16)
      sinc_resampler_int16_free(handle->audio.resampler_int16);
   handle->audio.resampler_int16 = NULL;

   av_free(handle->audio.float_conv);
   av_free(handle->audio.resample_out);
   av_free(handle->audio.fixed_conv);
   /* The muxer context owns its streams, their codec parameters, its
    * metadata and its url; releasing just the struct left the rest
    * behind on every session. */
   /* Failed before finalize: the open ffmpeg_init_muxer_pre made */
   if (handle->muxer.ctx && handle->muxer.ctx->pb)
      avio_closep(&handle->muxer.ctx->pb);
   avformat_free_context(handle->muxer.ctx);
   av_packet_free(&handle->pkt);

   free(handle);

   av_log_set_callback(av_log_default_callback);

#if FFMPEG3
   avformat_network_deinit();
#endif
}

/* Route libav* logging into RetroArch's log, which is flushed per line
 * and so survives a crash. FFmpeg's level follows the frontend log
 * level: Debug gets AV_LOG_VERBOSE (codec set-up in detail), Info gets
 * AV_LOG_INFO, and so on. Never AV_LOG_DEBUG: encoders log every frame
 * there (libx264's frame= ... QP= lines), from the encoder threads. */
/* FFmpeg often builds one line out of several av_log() calls, so
 * pieces are collected until a newline. Calls come from any thread. */
static void ffmpeg_av_log_emit(int level, const char *line)
{
   if (level <= AV_LOG_ERROR)
      RARCH_ERR("[FFmpeg/lav] %s\n", line);
   else if (level <= AV_LOG_WARNING)
      RARCH_WARN("[FFmpeg/lav] %s\n", line);
   else if (level <= AV_LOG_INFO)
      RARCH_LOG("[FFmpeg/lav] %s\n", line);
   else
      RARCH_DBG("[FFmpeg/lav] %s\n", line);
}

/* A line being built.  With pointer atomics each thread building one
 * holds a slot of its own, claimed with a compare-and-swap and let go
 * once the line is out, so no line has another thread's pieces in it
 * and no call waits on another; without them, one line under a lock. */
typedef struct
{
#ifdef RETRO_ATOMIC_HAS_PTR
   retro_atomic_ptr_t owner;  /* the thread building it, or NULL */
#endif
   void  *ctx;
   size_t len;
   int    level;
   int    prefix;
   char   line[1024];
} ffmpeg_av_log_line_t;

#ifdef RETRO_ATOMIC_HAS_PTR
#define FFMPEG_AV_LOG_SLOTS 8
static ffmpeg_av_log_line_t ffmpeg_av_log_slots[FFMPEG_AV_LOG_SLOTS];

/* The calling thread's slot, claimed if it has none; NULL when every
 * slot is another thread's, and the piece is then a line of its own. */
static ffmpeg_av_log_line_t *ffmpeg_av_log_slot(void)
{
   void    *me = (void*)(sthread_get_current_thread_id() | 1);
   unsigned i;
   for (i = 0; i < FFMPEG_AV_LOG_SLOTS; i++)
      if (retro_atomic_load_acquire_ptr(&ffmpeg_av_log_slots[i].owner) == me)
         return &ffmpeg_av_log_slots[i];
   for (i = 0; i < FFMPEG_AV_LOG_SLOTS; i++)
   {
      ffmpeg_av_log_line_t *l = &ffmpeg_av_log_slots[i];
      if (     !retro_atomic_load_acquire_ptr(&l->owner)
            && retro_atomic_cas_ptr(&l->owner, NULL, me))
      {
         l->ctx    = NULL;
         l->len    = 0;
         l->prefix = 1;
         return l;
      }
   }
   return NULL;
}
#else
static slock_t             *ffmpeg_av_log_lock;
static ffmpeg_av_log_line_t ffmpeg_av_log_one = { NULL, 0, 0, 1, {0} };
#endif

/* Adds @piece to @l; true once the line is out. */
static bool ffmpeg_av_log_add(ffmpeg_av_log_line_t *l, int level,
      const char *piece)
{
   size_t _len;
   if (!l->len || level < l->level)
      l->level = level;
   l->len += strlcpy(l->line + l->len, piece, sizeof(l->line) - l->len);
   if (l->len >= sizeof(l->line))
      l->len = sizeof(l->line) - 1;

   _len = l->len;
   if (     (!_len || l->line[_len - 1] != '\n')
         && _len != sizeof(l->line) - 1)
      return false;
   while (_len && (l->line[_len - 1] == '\n' || l->line[_len - 1] == '\r'))
      l->line[--_len] = '\0';
   if (_len)
      ffmpeg_av_log_emit(l->level, l->line);
   l->len     = 0;
   l->line[0] = '\0';
   return true;
}

static void ffmpeg_av_log_cb(void *avcl, int level, const char *fmt,
      va_list vl)
{
   char piece[1024];
   ffmpeg_av_log_line_t *l;

   if (level > av_log_get_level())
      return;

#ifdef RETRO_ATOMIC_HAS_PTR
   if (!(l = ffmpeg_av_log_slot()))
   {
      int prefix = 1;
      av_log_format_line2(avcl, level, fmt, vl, piece, sizeof(piece),
            &prefix);
      string_trim_whitespace_right(piece);
      if (*piece)
         ffmpeg_av_log_emit(level, piece);
      return;
   }
#else
   if (ffmpeg_av_log_lock)
      slock_lock(ffmpeg_av_log_lock);
   l = &ffmpeg_av_log_one;
#endif

   /* A partial line from another context (another codec) is finished
    * on its own rather than spliced with this one. */
   if (l->len && avcl != l->ctx)
   {
      ffmpeg_av_log_emit(l->level, l->line);
      l->len     = 0;
      l->line[0] = '\0';
      l->prefix  = 1;
   }
   l->ctx = avcl;

   av_log_format_line2(avcl, level, fmt, vl, piece, sizeof(piece),
         &l->prefix);

#ifdef RETRO_ATOMIC_HAS_PTR
   if (ffmpeg_av_log_add(l, level, piece))
      retro_atomic_store_release_ptr(&l->owner, NULL);
#else
   ffmpeg_av_log_add(l, level, piece);
   if (ffmpeg_av_log_lock)
      slock_unlock(ffmpeg_av_log_lock);
#endif
}

static void ffmpeg_av_log_init(void)
{
   int av_level;

   if (!verbosity_is_enabled())
      av_level = AV_LOG_ERROR;
   else
   {
      switch (verbosity_get_log_level())
      {
         case 0:  av_level = AV_LOG_VERBOSE; break;
         case 1:  av_level = AV_LOG_INFO;    break;
         case 2:  av_level = AV_LOG_WARNING; break;
         default: av_level = AV_LOG_ERROR;   break;
      }
   }

#ifndef RETRO_ATOMIC_HAS_PTR
   /* Created once and kept: the callback may still be in use by
    * another libav* user when a recording ends. */
   if (!ffmpeg_av_log_lock)
      ffmpeg_av_log_lock = slock_new();
#endif

   av_log_set_level(av_level);
   av_log_set_callback(ffmpeg_av_log_cb);
}

static void *ffmpeg_new(const struct record_params *params)
{
   ffmpeg_t *handle     = (ffmpeg_t*)calloc(1, sizeof(*handle));
   if (!handle)
      return NULL;

#if FFMPEG3
   av_register_all();
   avformat_network_init();
#endif

   retro_atomic_int_init(&handle->output_failed, 0);

   ffmpeg_av_log_init();

   ffmpeg_perf_init();

   handle->params            = *params;
   handle->pkt               = av_packet_alloc();
   handle->allow_frame_drop  = params->allow_frame_drop;
   handle->video_fifo_frames = params->video_fifo_frames;

   switch (params->preset)
   {
      case RECORD_CONFIG_TYPE_RECORDING_CUSTOM:
      case RECORD_CONFIG_TYPE_STREAMING_CUSTOM:
         if (!ffmpeg_init_config(
                  &handle->config,
                  params->config))
            goto error;
         break;
      default:
         ffmpeg_init_config_common(
               &handle->config,
               params->preset,
               params->video_gpu_record,
               params->video_record_scale_factor,
               params->video_stream_scale_factor,
               params->streaming_mode,
               params->video_record_threads
               );
         break;
   }

   if (!ffmpeg_init_muxer_pre(handle))
      goto error;

   {
      bool ok = false;
#ifdef FFMPEG_HAVE_THREAD_NICE
      bool opened = false;
      /* In drop mode the encoders are opened on a thread that has
       * lowered itself, so the threads they start run lowered. */
      if (handle->allow_frame_drop)
      {
         ffmpeg_open_job_t job;
         sthread_t *opener;
         job.handle          = handle;
         job.audio_resampler = params->audio_resampler;
         job.ok              = false;
         if ((opener = sthread_create(ffmpeg_open_codecs_lowered, &job)))
         {
            sthread_join(opener);
            ok     = job.ok;
            opened = true;
         }
      }
      if (!opened)
#endif
         ok = ffmpeg_init_video(handle)
            && (  !handle->config.audio_enable
                || ffmpeg_init_audio(handle, params->audio_resampler));
      if (!ok)
         goto error;
   }

   if (!ffmpeg_init_muxer_post(handle))
      goto error;

   if (!init_thread(handle))
      goto error;

   return handle;

error:
   ffmpeg_free(handle);
   return NULL;
}

static bool ffmpeg_video_fifo_has_room(ffmpeg_t *handle)
{
   /* The byte ring rounds up to a power of two. Limit occupancy to
    * the actual slot count, including the frame being converted. */
   return handle->attr_fifo.capacity - retro_spsc_write_avail(&handle->attr_fifo)
         < sizeof(struct ff_video_attr) * handle->video_fifo_frames;
}

static uint8_t *ffmpeg_video_slot(ffmpeg_t *handle)
{
   return handle->video_slots + handle->video_stride * handle->video_slot;
}

static void ffmpeg_audio_write_silence(ffmpeg_t *handle);

/* Video frames in a row without audio before the core is taken to have
 * gone silent: short enough to be imperceptible, long enough that cores
 * delivering audio in bursts aren't affected. */
#define SILENT_VIDEO_FRAMES 4

/* A core that produces no audio for a while (rather than silence) left
 * that time out of the audio track, desyncing everything after it, and
 * with video on the audio clock it would stall video too. After
 * SILENT_VIDEO_FRAMES frames without audio, owe one frame period of
 * silence per video frame, backfilling the ones already seen. */
static void ffmpeg_fill_audio_gap(ffmpeg_t *handle)
{
   unsigned frames_to_fill;
   double samples;
   uint64_t whole;

   if (     !handle->config.audio_enable
         || handle->params.samplerate <= 0.0
         || handle->params.fps <= 0.0)
      return;

   if (handle->audio_frames_in != handle->audio_frames_at_last_video)
   {
      handle->audio_frames_at_last_video = handle->audio_frames_in;
      handle->video_frames_without_audio = 0;
      return;
   }

   if (++handle->video_frames_without_audio < SILENT_VIDEO_FRAMES)
      return;

   frames_to_fill = (handle->video_frames_without_audio == SILENT_VIDEO_FRAMES)
      ? SILENT_VIDEO_FRAMES : 1;
   samples        = frames_to_fill * handle->params.samplerate
      / handle->params.fps + handle->silence_frac;
   whole          = (uint64_t)samples;
   handle->silence_frac = samples - (double)whole;

   handle->audio_frames_in            += whole;
   handle->audio_silence_pending      += (size_t)whole
      * handle->params.channels * sizeof(int16_t);
   handle->audio_frames_at_last_video  = handle->audio_frames_in;
   ffmpeg_audio_write_silence(handle);
   retro_eventcount_notify(&handle->data);
}

static void ffmpeg_video_pack(uint8_t *dst, const uint8_t *src,
      ptrdiff_t pitch, unsigned rows, size_t row_bytes)
{
   if (pitch >= 0 && (size_t)pitch == row_bytes)
   {
      memcpy(dst, src, (size_t)rows * row_bytes);
      return;
   }
   while (rows)
   {
      memcpy(dst, src, row_bytes);
      dst += row_bytes;
      if (--rows)
         src += pitch;
   }
}

/* Count a presented period only after a successful read or an
 * intentional skip. A pending asynchronous read is neither. */
static bool ffmpeg_video_skip(ffmpeg_t *handle)
{
   unsigned phase = handle->video.frame_drop_count;
   ffmpeg_fill_audio_gap(handle);
   if (++handle->video.frame_drop_count == handle->video.frame_drop_ratio)
      handle->video.frame_drop_count = 0;
   return phase != 0;
}

static void ffmpeg_video_drop(ffmpeg_t *handle)
{
   handle->video_frames_dropped++;
   handle->video_pts_pending++;
}

/* A direct read has filled the unpublished slot. A lend stays with
 * the encoder from the moment *lent is set until lease.done. */
static bool ffmpeg_push_video_impl(void *data,
      const struct record_video_data *vid, bool direct,
      const struct record_video_lease *lease, bool *lent)
{
   unsigned rows;
   struct ff_video_attr attr;
   ffmpeg_t *handle = (ffmpeg_t*)data;

   if (!handle || !vid || !retro_atomic_load_acquire_int(&handle->alive))
      return false;
   if (ffmpeg_video_skip(handle))
      return true;

   /* Tightly pack our frame to conserve memory.
    * libretro tends to use a very large pitch.
    */
   attr.vid           = *vid;
   attr.pts_skip      = 0;
   attr.lease.done    = NULL;
   attr.lease.owner   = NULL;
   attr.lease.slot    = 0;

   if (attr.vid.is_dupe)
   {
      attr.vid.dims  = 0;
      attr.vid.pitch = 0;
   }
   else if (lease)
      attr.lease     = *lease;
   else
      attr.vid.pitch = (int)(VIDEO_SCALE_W(attr.vid.dims)
            * handle->video.pix_size);

   rows = VIDEO_SCALE_H(attr.vid.dims);
   if (!lease && (uint64_t)rows * attr.vid.pitch > handle->video_stride - 64)
      return false;

   handle->video_frames_in++;

   /* Drop mode: a full queue costs this frame, never the frontend. */
   if (     !direct && handle->allow_frame_drop
         && !ffmpeg_video_fifo_has_room(handle))
   {
      ffmpeg_video_drop(handle);
      return true;
   }

   for (;;)
   {
      int key;
      if (!retro_atomic_load_acquire_int(&handle->alive))
         return false;

      if (direct || ffmpeg_video_fifo_has_room(handle))
         break;

      key = retro_eventcount_prepare_wait(&handle->space);
      if (     !retro_atomic_load_acquire_int(&handle->alive)
            || ffmpeg_video_fifo_has_room(handle))
         retro_eventcount_cancel_wait(&handle->space);
      else
         retro_eventcount_commit_wait_timeout(&handle->space, key,
               FFMPEG_PUSH_WAIT_US);
   }

   attr.pts_skip             = handle->video_pts_pending;
   if (     handle->config.audio_enable
         && handle->audio_frames_in
         && handle->params.samplerate > 0.0)
   {
      /* This frame's place on the audio timeline, in codec time base
       * units; never behind the previous frame. */
      double  secs   = (double)handle->audio_frames_in
         / handle->params.samplerate;
      int64_t target = (int64_t)(secs * handle->params.fps
            / handle->video.frame_drop_ratio + 0.5);
      attr.pts_skip  = (target > handle->video_next_pts)
         ? (unsigned)(target - handle->video_next_pts) : 0;
   }
   handle->video_next_pts   += (int64_t)attr.pts_skip + 1;
   handle->video_pts_pending = 0;

   if (direct)
   {
      if (vid->pitch < 0)
         attr.vid.pitch = -attr.vid.pitch;
   }
   else if (attr.lease.done)
      *lent = true;
   else if (!vid->is_dupe)
   {
      uint8_t *dst = ffmpeg_video_slot(handle);
      ffmpeg_video_pack(dst, (const uint8_t*)vid->data, vid->pitch,
            rows, (size_t)attr.vid.pitch);
      attr.vid.data = dst;
   }

   if (++handle->video_slot == handle->video_fifo_frames)
      handle->video_slot = 0;
   retro_spsc_write(&handle->attr_fifo, &attr, sizeof(attr));
   retro_eventcount_notify(&handle->data);

   return true;
}

static const int16_t ffmpeg_silence[1024] = {0};

/* Writes as much owed silence as fits, in whole frames. */
static void ffmpeg_audio_write_silence(ffmpeg_t *handle)
{
   size_t avail = retro_spsc_write_avail(&handle->audio_fifo);
   size_t todo  = handle->audio_silence_pending;
   size_t frame = handle->params.channels * sizeof(int16_t);

   if (todo > avail)
      todo = avail - (avail % frame);

   handle->audio_silence_pending -= todo;
   while (todo)
   {
      void *dst;
      size_t span = retro_spsc_write_begin(&handle->audio_fifo, &dst);
      size_t chunk = MIN(todo, span);
      memset(dst, 0, chunk);
      retro_spsc_write_end(&handle->audio_fifo, chunk);
      todo -= chunk;
   }
}

static bool ffmpeg_push_audio_impl(void *data,
      const struct record_audio_data *audio_data)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   size_t frame_bytes, remaining;
   const uint8_t *src;

   if (!handle || !audio_data)
      return false;

   if (!handle->config.audio_enable)
      return true;

   frame_bytes = handle->params.channels * sizeof(int16_t);
   remaining = audio_data->frames;
   src = (const uint8_t*)audio_data->data;
   handle->audio_frames_in += audio_data->frames;

   if (handle->allow_frame_drop)
   {
      size_t need = remaining * frame_bytes;
      if (!retro_atomic_load_acquire_int(&handle->alive))
         return false;
      /* A chunk that doesn't fit is owed as silence, not waited for. */
      if (handle->audio_silence_pending)
         ffmpeg_audio_write_silence(handle);
      if (handle->audio_silence_pending ||
            retro_spsc_write_pair(&handle->audio_fifo, src, need, NULL, 0) != need)
      {
         handle->audio_silence_pending += need;
         handle->audio_bytes_dropped   += need;
      }
      retro_eventcount_notify(&handle->data);
      return true;
   }

   for (;;)
   {
      int key;
      if (!retro_atomic_load_acquire_int(&handle->alive))
         return false;

      /* Silence owed from a gap goes in first, in order. */
      if (handle->audio_silence_pending)
      {
         ffmpeg_audio_write_silence(handle);
         retro_eventcount_notify(&handle->data);
      }
      if (!handle->audio_silence_pending)
      {
         size_t written = retro_spsc_write_frames(&handle->audio_fifo, src,
               remaining, frame_bytes);
         if (written)
         {
            src += written * frame_bytes;
            remaining -= written;
            retro_eventcount_notify(&handle->data);
         }
         if (!remaining)
            return true;
      }

      key = retro_eventcount_prepare_wait(&handle->space);
      if (     !retro_atomic_load_acquire_int(&handle->alive)
            || retro_spsc_write_avail(&handle->audio_fifo) >= frame_bytes)
         retro_eventcount_cancel_wait(&handle->space);
      else
         retro_eventcount_commit_wait_timeout(&handle->space, key,
               FFMPEG_PUSH_WAIT_US);
   }

}

/* Lend a slot only for a frame that can reach the encoder. */
static bool ffmpeg_push_video_readback(void *data, unsigned dims, void *video,
      bool (*read_bgrx)(void *, uint8_t *, bool, bool *), bool idle)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   struct record_video_data vid;
   bool bottom_up = false;
   uint8_t *dst;
   size_t pixels = (size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims);
   if (!handle || handle->video.pix_size != 4 || !pixels
         || pixels > (handle->video_stride - 64) / 4
         || !retro_atomic_load_acquire_int(&handle->alive))
      return false;

   if (handle->video.frame_drop_count)
      return ffmpeg_video_skip(handle);
   if (!ffmpeg_video_fifo_has_room(handle))
   {
      if (!handle->allow_frame_drop)
         return false;
      ffmpeg_video_skip(handle);
      handle->video_frames_in++;
      ffmpeg_video_drop(handle);
      return true;
   }

   dst = ffmpeg_video_slot(handle);
   if (read_bgrx(video, dst, idle, &bottom_up))
   {
      vid.data    = bottom_up ? dst + (pixels - VIDEO_SCALE_W(dims)) * 4 : dst;
      vid.dims    = dims;
      vid.pitch   = (int)VIDEO_SCALE_W(dims) * (bottom_up ? -4 : 4);
      vid.is_dupe = false;
      vid.rgba    = false;
      ffmpeg_push_video_impl(data, &vid, true, NULL, NULL);
   }
   return true;
}

static bool ffmpeg_push_video(void *data,
      const struct record_video_data *vid)
{
   bool ret;
   bool perf = ffmpeg_perf_enabled();
   performance_counter_start_plus(perf, ffmpeg_perf_push_video);
   ret = ffmpeg_push_video_impl(data, vid, false, NULL, NULL);
   performance_counter_stop_plus(perf, ffmpeg_perf_push_video);
   return ret;
}

static bool ffmpeg_push_video_lend(void *data,
      const struct record_video_data *vid,
      const struct record_video_lease *lease)
{
   bool perf;
   bool lent = false;
   if (!data || vid->is_dupe || !vid->data)
      return false;
   perf      = ffmpeg_perf_enabled();
   performance_counter_start_plus(perf, ffmpeg_perf_push_video);
   ffmpeg_push_video_impl(data, vid, false, lease, &lent);
   performance_counter_stop_plus(perf, ffmpeg_perf_push_video);
   /* A frame that was dropped, or came after the encoder stopped */
   if (!lent)
      lease->done(lease->owner, lease->slot);
   return true;
}

static bool ffmpeg_push_audio(void *data,
      const struct record_audio_data *audio_data)
{
   bool ret;
   bool perf = ffmpeg_perf_enabled();
   performance_counter_start_plus(perf, ffmpeg_perf_push_audio);
   ret = ffmpeg_push_audio_impl(data, audio_data);
   performance_counter_stop_plus(perf, ffmpeg_perf_push_audio);
   return ret;
}

static enum record_audio_convert_result ffmpeg_push_audio_convert(void *data,
      size_t frames, unsigned channels, record_audio_fill_t fill, const void *source)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   size_t bytes;
   void *dst;
   bool perf;
   if (!handle->config.audio_enable)
      return RECORD_CONVERT_HANDLED;
   if (!channels || channels != handle->params.channels
         || frames > SIZE_MAX / sizeof(int16_t) / channels
         || !retro_atomic_load_acquire_int(&handle->alive))
      return RECORD_CONVERT_FAILED;
   bytes = frames * channels * sizeof(int16_t);
   if (handle->audio_silence_pending)
   {
      if (!handle->allow_frame_drop)
         return RECORD_CONVERT_FALLBACK;
      ffmpeg_audio_write_silence(handle);
   }
   if (handle->audio_silence_pending ||
         !retro_spsc_write_reserve(&handle->audio_fifo, &dst, bytes))
   {
      /* A chunk that fits across the wrap still goes through push_audio.
       * A chunk that cannot fit is accounted without converting it. */
      if (!handle->allow_frame_drop ||
            (!handle->audio_silence_pending && retro_spsc_write_avail(&handle->audio_fifo) >= bytes))
         return RECORD_CONVERT_FALLBACK;
      handle->audio_frames_in += frames;
      handle->audio_silence_pending += bytes;
      handle->audio_bytes_dropped += bytes;
      retro_eventcount_notify(&handle->data);
      return RECORD_CONVERT_HANDLED;
   }
   perf = ffmpeg_perf_enabled();
   performance_counter_start_plus(perf, ffmpeg_perf_push_audio);
   fill((int16_t*)dst, source, 0, frames);
   retro_spsc_write_end(&handle->audio_fifo, bytes);
   handle->audio_frames_in += frames;
   retro_eventcount_notify(&handle->data);
   performance_counter_stop_plus(perf, ffmpeg_perf_push_audio);
   return RECORD_CONVERT_HANDLED;
}

/* A packet the muxer would not have may be the only one. What the
 * output could not take, a full disk or a lost connection, stays so:
 * nothing after it is written either. */
static void ffmpeg_write_failed(ffmpeg_t *handle)
{
   AVIOContext *pb       = handle->muxer.ctx->pb;
   handle->encode_failed = true;
   if (pb && pb->error < 0)
      retro_atomic_store_release_int(&handle->output_failed, 1);
}

static bool encode_video(ffmpeg_t *handle, AVFrame *frame)
{
   int ret;
   /* avcodec_receive_packet() supplies the packet's own buffer; nothing
    * of ours is preset on it. */
   AVPacket *pkt = handle->pkt;

   ret = avcodec_send_frame(handle->video.codec, frame);
   if (ret < 0)
   {
      char msg[AV_ERROR_MAX_STRING_SIZE];
      av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
      RARCH_ERR("[FFmpeg] Cannot send video frame. Error code: %s.\n", msg);
      handle->encode_failed = true;
      return false;
   }

   while (ret >= 0)
   {
      ret = avcodec_receive_packet(handle->video.codec, pkt);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
         break;
      else if (ret < 0)
      {
         char msg[AV_ERROR_MAX_STRING_SIZE];
         av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
         RARCH_ERR("[FFmpeg] Cannot receive video packet. Error code: %s.\n", msg);
         handle->encode_failed = true;
         return false;
      }

      av_packet_rescale_ts(pkt, handle->video.codec->time_base,
            handle->muxer.vstream->time_base);

      pkt->stream_index = handle->muxer.vstream->index;

      ret = av_interleaved_write_frame(handle->muxer.ctx, pkt);
      if (ret < 0)
      {
         char msg[AV_ERROR_MAX_STRING_SIZE];
         av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
         RARCH_ERR("[FFmpeg] Cannot write video packet to output file. Error code: %s.\n", msg);
         ffmpeg_write_failed(handle);
         return false;
      }

      av_packet_unref(pkt);
   }
   return true;
}

static void ffmpeg_scale_input(ffmpeg_t *handle,
      const struct record_video_data *vid)
{
   unsigned src_w = VIDEO_SCALE_W(vid->dims);
   unsigned src_h = VIDEO_SCALE_H(vid->dims);
   /* Scale every frame to the output size, except one exactly a pixel
    * short of it (the padding to even dimensions), which is copied 1:1. */
   unsigned out_w = VIDEO_SCALE_W(handle->params.out_dims);
   unsigned out_h = VIDEO_SCALE_H(handle->params.out_dims);
   unsigned dst_w = (src_w + 1 == out_w) ? src_w : out_w;
   unsigned dst_h = (src_h + 1 == out_h) ? src_h : out_h;

   /* Attempt to preserve more information if we scale down. */
   bool shrunk = dst_w < src_w || dst_h < src_h;

   bool twice = dst_w == src_w * 2 && dst_h == src_h * 2;
   bool same  = dst_w == src_w && dst_h == src_h;

   if (     handle->video.direct_yuv && !vid->rgba
         && (twice || (same && handle->video.pix_size != 4)))
      conv_pixels_yuv420(handle->video.conv_frame->data,
            handle->video.conv_frame->linesize, vid->data,
            (int)src_w, (int)src_h, vid->pitch,
            (int)handle->video.pix_size, twice);
   else if (handle->video.direct_yuv && same
         && handle->video.pix_size == 4)
      conv_argb8888_yuv420(handle->video.conv_frame->data,
            handle->video.conv_frame->linesize, vid->data,
            (int)src_w, (int)src_h, vid->pitch, vid->rgba);
   /* swscale takes a detour through YUV for this one */
   else if (handle->video.pix_fmt == AV_PIX_FMT_RGB8 && !vid->rgba
         && (same || twice))
      conv_pixels_rgb332(handle->video.conv_frame->data[0], vid->data,
            (int)src_w, (int)src_h, handle->video.conv_frame->linesize[0],
            vid->pitch, (int)handle->video.pix_size, twice);
   /* The scaler is set up for one format of input */
   else if (handle->video.use_sws || vid->rgba)
   {
      int linesize      = vid->pitch;

      handle->video.sws = sws_getCachedContext(handle->video.sws,
            src_w, src_h,
            vid->rgba ? AV_PIX_FMT_RGBA : handle->video.in_pix_fmt,
            dst_w, dst_h,
            handle->video.pix_fmt,
            shrunk ? SWS_BILINEAR : SWS_POINT, NULL, NULL, NULL);

      sws_scale(handle->video.sws, (const uint8_t* const*)&vid->data,
            &linesize, 0, src_h, handle->video.conv_frame->data,
            handle->video.conv_frame->linesize);
   }
   else
   {
      /* Row order may change at the same dimensions. */
      handle->video.scaler.in_stride = vid->pitch;
      video_frame_record_scale(
            &handle->video.scaler,
            handle->video.conv_frame->data[0],
            vid->data,
            dst_w,
            dst_h,
            handle->video.conv_frame->linesize[0],
            src_w,
            src_h,
            vid->pitch,
            shrunk);
   }
}

/* One contiguous output run, reading backwards or down a column. */
static void ffmpeg_rotate_run(uint8_t *dst, const uint8_t *src,
      ptrdiff_t step, unsigned count, unsigned bpp)
{
   unsigned i;
   switch (bpp)
   {
      case 2:
         for (i = 0; i < count; i++)
            memcpy(dst + i * 2, src + (ptrdiff_t)i * step, 2);
         break;
      case 3:
         for (i = 0; i < count; i++)
            memcpy(dst + i * 3, src + (ptrdiff_t)i * step, 3);
         break;
      case 4:
         for (i = 0; i < count; i++)
            memcpy(dst + i * 4, src + (ptrdiff_t)i * step, 4);
         break;
   }
}

/* Counter-clockwise quarter turns. For a transpose, visit a strip
 * of source rows at a time so their cache lines stay hot. */
static void ffmpeg_rotate_frame(uint8_t *dst, int dst_pitch,
      const uint8_t *src, unsigned w, unsigned h, int src_pitch,
      unsigned bpp, unsigned rot)
{
   unsigned x, y;
   if (!w || !h)
      return;
   if (rot == 2)
   {
      for (y = 0; y < h; y++)
         ffmpeg_rotate_run(dst + (size_t)(h - 1 - y) * dst_pitch,
               src + (ptrdiff_t)y * src_pitch + (size_t)(w - 1) * bpp,
               -(ptrdiff_t)bpp, w, bpp);
      return;
   }

   for (y = 0; y < h; y += 32)
   {
      unsigned rows = MIN(h - y, 32u);
      unsigned sy   = rot == 1 ? y : h - 1 - y;
      ptrdiff_t step = rot == 1 ? src_pitch : -(ptrdiff_t)src_pitch;
      const uint8_t *row = src + (ptrdiff_t)sy * src_pitch;
      for (x = 0; x < w; x++)
      {
         unsigned dy = rot == 1 ? w - 1 - x : x;
         ffmpeg_rotate_run(dst + (size_t)dy * dst_pitch + y * bpp,
               row + (size_t)x * bpp, step, rows, bpp);
      }
   }
}

static void ffmpeg_prepare_video_frame(ffmpeg_t *handle,
      const struct record_video_data *vid)
{
   struct record_video_data rotated;

   if (vid->is_dupe)
      return;
   if (!ffmpeg_video_next_buffer(&handle->video))
   {
      handle->encode_failed = true;
      return;
   }

   if (handle->params.rotation && vid->data)
   {
      unsigned bpp = (unsigned)handle->video.pix_size;
      unsigned w   = VIDEO_SCALE_W(vid->dims);
      unsigned h   = VIDEO_SCALE_H(vid->dims);
      unsigned rot = handle->params.rotation & 3;
      unsigned dims = (rot & 1) ? VIDEO_SCALE_PACK(h, w) : vid->dims;
      AVFrame *frame = handle->video.conv_frame;
      /* No conversion, padding or scaling remains after rotation. */
      if (!handle->video.use_sws && !vid->rgba && dims == handle->params.out_dims
            && handle->video.in_pix_fmt == handle->video.pix_fmt)
      {
         ffmpeg_rotate_frame(frame->data[0], frame->linesize[0],
               (const uint8_t*)vid->data, w, h, vid->pitch, bpp, rot);
         return;
      }
      if (!handle->video_rot_buf)
         handle->video_rot_buf = (uint8_t*)av_malloc(
               VIDEO_SCALE_AREA(handle->params.fb_dims) * bpp);
      if (     handle->video_rot_buf
            && (size_t)w * h <= VIDEO_SCALE_AREA(handle->params.fb_dims))
      {
         rotated        = *vid;
         rotated.data   = handle->video_rot_buf;
         rotated.dims   = dims;
         rotated.pitch  = (int)(VIDEO_SCALE_W(rotated.dims) * bpp);
         ffmpeg_rotate_frame(handle->video_rot_buf, rotated.pitch,
               (const uint8_t*)vid->data, w, h, vid->pitch, bpp, rot);
         vid            = &rotated;
      }
   }

   ffmpeg_scale_input(handle, vid);
}

static bool ffmpeg_encode_prepared_frame(ffmpeg_t *handle, unsigned pts_skip)
{
   /* Leave a gap for dropped frames so A/V stays aligned. */
   handle->video.frame_cnt      += pts_skip;

   handle->video.conv_frame->pts = handle->video.frame_cnt;

   /* gop_size counts frames, so pts gaps (drops, cores presenting
    * every other tick) stretch it in time; force keyframes on time. */
   handle->video.conv_frame->pict_type = AV_PICTURE_TYPE_NONE;
   if (handle->config.video_gop_seconds > 0.0f)
   {
      int64_t ticks = (int64_t)(handle->config.video_gop_seconds
            * handle->params.fps / handle->video.frame_drop_ratio + 0.5);
      if (ticks < 1)
         ticks = 1;
      if (handle->video.frame_cnt - handle->video_last_key_pts >= ticks)
      {
         handle->video.conv_frame->pict_type = AV_PICTURE_TYPE_I;
         handle->video_last_key_pts          = handle->video.frame_cnt;
      }
   }

   if (!encode_video(handle, handle->video.conv_frame))
      return false;

   handle->video.frame_cnt++;
   return true;
}

/* A span of interleaved samples to its channels' planes. It starts
 * @offset samples into the block, which may be between two channels: a
 * wrap of the queue splits a frame anywhere. */
static void ffmpeg_planar_s16_span(int16_t *out, const int16_t *src,
      size_t offset, size_t count, size_t plane_frames, unsigned channels)
{
   size_t i;
   unsigned ch;
   if (channels == 2 && !(offset & 1) && !(count & 1))
   {
      int16_t *left  = out + offset / 2;
      int16_t *right = left + plane_frames;
      for (i = 0; i < count / 2; i++)
      {
         left[i]  = src[2 * i];
         right[i] = src[2 * i + 1];
      }
      return;
   }
   for (ch = 0; ch < channels && ch < count; ch++)
   {
      size_t sample  = offset + ch;
      int16_t *plane = out + (sample % channels) * plane_frames
         + sample / channels;
      for (i = ch; i < count; i += channels)
         *plane++ = src[i];
   }
}

static void ffmpeg_planar_float_span(float *out, const float *src,
      size_t offset, size_t count, size_t plane_frames, unsigned channels)
{
   size_t i;
   unsigned ch;
   if (channels == 2 && !(offset & 1) && !(count & 1))
   {
      float *left  = out + offset / 2;
      float *right = left + plane_frames;
      for (i = 0; i < count / 2; i++)
      {
         left[i]  = src[2 * i];
         right[i] = src[2 * i + 1];
      }
      return;
   }
   for (ch = 0; ch < channels && ch < count; ch++)
   {
      size_t sample = offset + ch;
      float *plane  = out + (sample % channels) * plane_frames
         + sample / channels;
      for (i = ch; i < count; i += channels)
         *plane++ = src[i];
   }
}

static void ffmpeg_planar_s16_to_float_span(float *out, const int16_t *src,
      size_t offset, size_t count, size_t plane_frames, unsigned channels)
{
   size_t i;
   unsigned ch;
   if (channels == 2 && !(offset & 1) && !(count & 1))
   {
      float *left  = out + offset / 2;
      float *right = left + plane_frames;
      for (i = 0; i < count / 2; i++)
      {
         left[i]  = src[2 * i]     * (1.0f / 32768.0f);
         right[i] = src[2 * i + 1] * (1.0f / 32768.0f);
      }
      return;
   }
   for (ch = 0; ch < channels && ch < count; ch++)
   {
      size_t sample = offset + ch;
      float *plane  = out + (sample % channels) * plane_frames
         + sample / channels;
      for (i = ch; i < count; i += channels)
         *plane++ = src[i] * (1.0f / 32768.0f);
   }
}

/* Samples to their place in the block, @offset of them into it */
static void ffmpeg_audio_store(struct ff_audio_info *audio,
      unsigned channels, const void *src, bool src_float,
      size_t offset, size_t count)
{
   bool planar = audio->is_planar && channels > 1;
   if (!audio->use_float)
   {
      int16_t *out = (int16_t*)audio->buffer;
      if (planar)
         ffmpeg_planar_s16_span(out, (const int16_t*)src, offset, count,
               audio->plane_frames, channels);
      else
         memcpy(out + offset, src, count * sizeof(*out));
   }
   else
   {
      float *out = (float*)audio->buffer;
      if (planar && src_float)
         ffmpeg_planar_float_span(out, (const float*)src, offset, count,
               audio->plane_frames, channels);
      else if (planar)
         ffmpeg_planar_s16_to_float_span(out, (const int16_t*)src, offset,
               count, audio->plane_frames, channels);
      else if (src_float)
         memcpy(out + offset, src, count * sizeof(*out));
      else
         convert_s16_to_float(out + offset, (const int16_t*)src, count,
               1.0f);
   }
}

static bool encode_audio(ffmpeg_t *handle, bool dry)
{
   int ret;
   AVFrame *frame = handle->audio.frame;
   AVPacket *pkt = handle->pkt;

   if (!dry)
   {
      frame->nb_samples = (int)handle->audio.frames_in_buffer;
      frame->pts        = handle->audio.frame_cnt;
   }

   ret = avcodec_send_frame(handle->audio.codec, dry ? NULL : frame);
   if (ret < 0)
   {
      char msg[AV_ERROR_MAX_STRING_SIZE];

      av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
      RARCH_ERR("[FFmpeg] Cannot send audio frame. Return code: %s.\n", msg);
      handle->encode_failed = true;
      return false;
   }

   while (ret >= 0)
   {
      ret = avcodec_receive_packet(handle->audio.codec, pkt);
      if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
         break;
      else if (ret < 0)
      {
         char msg[AV_ERROR_MAX_STRING_SIZE];

         av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
         RARCH_ERR("[FFmpeg] Cannot receive audio packet. Return code: %s.\n", msg);
         handle->encode_failed = true;
         return false;
      }

      av_packet_rescale_ts(pkt, handle->audio.codec->time_base,
            handle->muxer.astream->time_base);

      pkt->stream_index = handle->muxer.astream->index;

      ret = av_interleaved_write_frame(handle->muxer.ctx, pkt);
      if (ret < 0)
      {
         char msg[AV_ERROR_MAX_STRING_SIZE];

         av_make_error_string(msg, AV_ERROR_MAX_STRING_SIZE, ret);
         RARCH_ERR("[FFmpeg] Cannot write audio packet to output file. Error code: %s.\n", msg);
         ffmpeg_write_failed(handle);
         return false;
      }

      av_packet_unref(pkt);
   }

   return true;
}

static bool ffmpeg_audio_resample(ffmpeg_t *handle,
      struct record_audio_data *aud)
{
   bool pair_input = handle->audio.resampler && handle->params.channels != 2;
   /* Integer path: s16 encoder with an integer resampler.  Resample
    * s16 -> s16 with no float detour.  The output buffer is fixed_conv
    * (reused from the float path's final-stage buffer). */
   if (handle->audio.resampler_int16)
   {
      struct resampler_data_int16 info;
      size_t needed_out = (size_t)(aud->frames * handle->audio.ratio) + 16;

      if (needed_out > handle->audio.fixed_conv_frames)
      {
         int16_t *new_fixed = (int16_t*)av_realloc(handle->audio.fixed_conv,
               needed_out * handle->params.channels * sizeof(int16_t));
         if (!new_fixed)
            return false;
         handle->audio.fixed_conv        = new_fixed;
         handle->audio.fixed_conv_frames = needed_out;
      }

      info.data_in       = (const int16_t*)aud->data;
      info.data_out      = handle->audio.fixed_conv;
      info.input_frames  = aud->frames;
      info.output_frames = 0;
      info.ratio         = handle->audio.ratio;

      sinc_resampler_int16_process(handle->audio.resampler_int16, &info);

      aud->data   = handle->audio.fixed_conv;
      aud->frames = info.output_frames;
      return true;
   }

   {
      size_t needed_out = (size_t)(aud->frames * handle->audio.ratio) + 16;
      if (!pair_input && aud->frames > handle->audio.float_conv_frames)
      {
         float *buf = (float*)av_realloc(handle->audio.float_conv,
               aud->frames * handle->params.channels * sizeof(float));
         if (!buf)
            return false;
         handle->audio.float_conv = buf;
         handle->audio.float_conv_frames = aud->frames;
      }
      if (handle->audio.resampler && handle->params.channels != 1
            && needed_out > handle->audio.resample_out_frames)
      {
         float *buf = (float*)av_realloc(handle->audio.resample_out,
               needed_out * handle->params.channels * sizeof(float));
         if (!buf)
            return false;
         handle->audio.resample_out = buf;
         handle->audio.resample_out_frames = needed_out;
      }
      if (!handle->audio.use_float && needed_out > handle->audio.fixed_conv_frames)
      {
         int16_t *buf = (int16_t*)av_realloc(handle->audio.fixed_conv,
               needed_out * handle->params.channels * sizeof(int16_t));
         if (!buf)
            return false;
         handle->audio.fixed_conv = buf;
         handle->audio.fixed_conv_frames = needed_out;
      }
   }

   if (!pair_input)
   {
      convert_s16_to_float(handle->audio.float_conv,
            (const int16_t*)aud->data, aud->frames
            * handle->params.channels, 1.0);
      aud->data = handle->audio.float_conv;
   }

   if (handle->audio.resampler)
   {
      struct resampler_data info = {0};
      const unsigned ch = handle->params.channels;

      if (ch == 2)
      {
         info.data_in      = (const float*)aud->data;
         info.data_out     = handle->audio.resample_out;
         info.input_frames = aud->frames;
         info.ratio        = handle->audio.ratio;
         handle->audio.resampler->process(handle->audio.resampler_data, &info);
      }
      else
      {
         /* Each pair has its own instance; duplicate an unpaired channel. */
         const int16_t *in = (const int16_t*)aud->data;
         unsigned npairs = (ch + 1) / 2, i, c0, c1;
         size_t f, out_frames = 0;
         size_t need_out = (size_t)(aud->frames * handle->audio.ratio) + 16;
         if (aud->frames > handle->audio.pair_frames)
         {
            float *ni = (float*)av_realloc(handle->audio.pair_in,
                  aud->frames * 2 * sizeof(float));
            float *no;
            if (!ni)
               return false;
            handle->audio.pair_in = ni;
            no = (float*)av_realloc(handle->audio.pair_out,
                  need_out * 2 * sizeof(float));
            if (!no)
               return false;
            handle->audio.pair_out = no;
            handle->audio.pair_frames = aud->frames;
         }
         for (i = 0; i < npairs; i++)
         {
            c0 = 2 * i;
            c1 = (2 * i + 1 < ch) ? 2 * i + 1 : 2 * i;
            for (f = 0; f < aud->frames; f++)
            {
               handle->audio.pair_in[2 * f]     = in[f * ch + c0] * (1.0f / 32768.0f);
               handle->audio.pair_in[2 * f + 1] = in[f * ch + c1] * (1.0f / 32768.0f);
            }
            memset(&info, 0, sizeof(info));
            info.data_in      = handle->audio.pair_in;
            info.data_out     = handle->audio.pair_out;
            info.input_frames = aud->frames;
            info.ratio        = handle->audio.ratio;
            handle->audio.resampler->process(
                  i == 0 ? handle->audio.resampler_data : handle->audio.resampler_pair[i - 1], &info);
            if (ch == 1)
            {
               /* Mono was duplicated into one pair. Compact its left lane
                * forward; each write is behind the next unread frame. */
               out_frames = MIN(info.output_frames, need_out);
               for (f = 1; f < out_frames; f++)
                  handle->audio.pair_out[f] = handle->audio.pair_out[2 * f];
               break;
            }
            if (info.output_frames > handle->audio.resample_out_frames)
               info.output_frames = handle->audio.resample_out_frames;
            for (f = 0; f < info.output_frames; f++)
            {
               handle->audio.resample_out[f * ch + c0] = handle->audio.pair_out[2 * f];
               if (c1 != c0)
                  handle->audio.resample_out[f * ch + c1] = handle->audio.pair_out[2 * f + 1];
            }
            out_frames = info.output_frames;
         }
         info.output_frames = out_frames;
      }

      aud->data         = ch == 1 ? handle->audio.pair_out : handle->audio.resample_out;
      aud->frames       = info.output_frames;

      if (!handle->audio.use_float)
      {
         convert_float_to_s16(handle->audio.fixed_conv,
               (const float*)aud->data,
               aud->frames * handle->params.channels);
         aud->data = handle->audio.fixed_conv;
      }
   }
   return true;
}

static bool ffmpeg_encode_buffered_audio(ffmpeg_t *handle)
{
   if (!encode_audio(handle, false))
      return false;
   handle->audio.frame_cnt += handle->audio.frames_in_buffer;
   handle->audio.frames_in_buffer = 0;
   if (ffmpeg_audio_next_buffer(&handle->audio))
      return true;
   handle->encode_failed = true;
   return false;
}

static bool ffmpeg_audio_resamples(const struct ff_audio_info *audio)
{
   return audio->resampler || audio->resampler_int16;
}

/* Resampled audio, or the queue's where there is no need to */
static bool ffmpeg_audio_store_blocks(ffmpeg_t *handle,
      const struct record_audio_data *aud)
{
   struct ff_audio_info *audio = &handle->audio;
   unsigned channels           = handle->params.channels;
   bool src_float              = audio->use_float
      && ffmpeg_audio_resamples(audio);
   size_t frame_bytes          = channels
      * (src_float ? sizeof(float) : sizeof(int16_t));
   size_t block                = (size_t)audio->codec->frame_size;
   size_t written              = 0;

   while (written < aud->frames)
   {
      size_t frames = MIN(aud->frames - written,
            block - audio->frames_in_buffer);
      ffmpeg_audio_store(audio, channels,
            (const uint8_t*)aud->data + written * frame_bytes, src_float,
            audio->frames_in_buffer * channels, frames * channels);
      written                 += frames;
      audio->frames_in_buffer += frames;
      if (audio->frames_in_buffer < block)
         break;
      if (!ffmpeg_encode_buffered_audio(handle))
         return false;
   }
   return true;
}

static bool ffmpeg_push_audio_thread(ffmpeg_t *handle,
      struct record_audio_data *aud)
{
   if (     ffmpeg_audio_resamples(&handle->audio)
         && !ffmpeg_audio_resample(handle, aud))
   {
      handle->encode_failed = true;
      return false;
   }
   return ffmpeg_audio_store_blocks(handle, aud);
}

/* Up to one block out of the queue, which it reads in place but for a
 * wrap the resampler can't take. The space is released before encoding
 * can block. */
static bool ffmpeg_audio_fifo_take(ffmpeg_t *handle, void **scratch,
      size_t frames, bool notify_space)
{
   const void *first, *second;
   size_t first_bytes;
   struct record_audio_data aud = {0};
   struct ff_audio_info *audio  = &handle->audio;
   unsigned channels            = handle->params.channels;
   size_t bytes                 = frames * channels * sizeof(int16_t);
   bool resamples               = ffmpeg_audio_resamples(audio);
   bool in_place                = !resamples && !audio->frames_in_buffer
      && frames <= (size_t)audio->codec->frame_size;
   bool resampled               = true;
   size_t got                   = retro_spsc_read_begin_pair(
         &handle->audio_fifo, &first, &first_bytes, &second, bytes);

   if (got != bytes)
   {
      retro_spsc_read_end(&handle->audio_fifo, 0);
      return false;
   }

   if (in_place)
   {
      size_t samples = first_bytes / sizeof(int16_t);
      ffmpeg_audio_store(audio, channels, first, false, 0, samples);
      if (second)
         ffmpeg_audio_store(audio, channels, second, false, samples,
               (bytes - first_bytes) / sizeof(int16_t));
      audio->frames_in_buffer = frames;
   }
   else
   {
      aud.frames     = frames;
      aud.data       = first;
      if (second || !resamples)
      {
         if (!*scratch && !(*scratch = av_malloc(bytes)))
         {
            retro_spsc_read_end(&handle->audio_fifo, 0);
            return false;
         }
         memcpy(*scratch, first, first_bytes);
         if (second)
            memcpy((uint8_t*)*scratch + first_bytes, second,
                  bytes - first_bytes);
         aud.data    = *scratch;
      }
      if (resamples)
         resampled   = ffmpeg_audio_resample(handle, &aud);
   }

   retro_spsc_read_end(&handle->audio_fifo, bytes);
   if (notify_space)
      retro_eventcount_notify(&handle->space);

   /* What fails here is in encode_failed, as for the video */
   if (in_place)
   {
      if (frames == (size_t)audio->codec->frame_size)
         ffmpeg_encode_buffered_audio(handle);
   }
   else if (!resampled)
      handle->encode_failed = true;
   else
      ffmpeg_audio_store_blocks(handle, &aud);
   return true;
}

static void ffmpeg_flush_audio(ffmpeg_t *handle)
{
   if (handle->audio.frames_in_buffer)
      ffmpeg_encode_buffered_audio(handle);

   encode_audio(handle, true);
}

/* Keep the descriptor queued while the scaler borrows its pixels.
 * Encoding and muxing use conv_frame, so release before either. */
static void ffmpeg_video_fifo_take(ffmpeg_t *handle, bool wake_producer)
{
   struct ff_video_attr attr;
   retro_spsc_peek(&handle->attr_fifo, &attr, sizeof(attr));
   ffmpeg_prepare_video_frame(handle, &attr.vid);
   if (attr.lease.done)
      attr.lease.done(attr.lease.owner, attr.lease.slot);
   retro_spsc_skip(&handle->attr_fifo, sizeof(attr));
   if (wake_producer)
      retro_eventcount_notify(&handle->space);
   if (!ffmpeg_encode_prepared_frame(handle, attr.pts_skip))
      handle->encode_failed = true;
}

static void ffmpeg_flush_buffers(ffmpeg_t *handle)
{
   void *audio_buf       = NULL;
   bool did_work         = false;
   size_t audio_buf_size = handle->config.audio_enable ?
      (handle->audio.codec->frame_size *
       handle->params.channels * sizeof(int16_t)) : 0;

   /* The worker has joined. No new PCM can arrive during this drain. */
   bool drain_audio = audio_buf_size != 0;
   size_t silence_bytes = MIN(audio_buf_size, handle->audio_silence_pending);
   if (silence_bytes > sizeof(ffmpeg_silence))
   {
      audio_buf = av_malloc(audio_buf_size);
      if (!audio_buf)
      {
         drain_audio = false;
         handle->encode_failed = true;
      }
   }
   /* Try pushing data in an interleaving pattern to
    * ease the work of the muxer a bit. */

   do
   {
      did_work = false;

      if (drain_audio && retro_spsc_read_avail(&handle->audio_fifo) >= audio_buf_size)
      {
         if (ffmpeg_audio_fifo_take(handle, &audio_buf, handle->audio.codec->frame_size, false))
            did_work = true;
         else
         {
            handle->encode_failed = true;
            drain_audio = false;
         }
      }

      if (retro_spsc_read_avail(&handle->attr_fifo)
            >= sizeof(struct ff_video_attr))
      {
         ffmpeg_video_fifo_take(handle, false);
         did_work = true;
      }
   }while (did_work);

   /* The real audio left in the queue was queued ahead of any silence
    * still owed: it goes first, held in the encoder's frame until the
    * silence completes it. */
   if (drain_audio)
   {
      size_t avail = retro_spsc_read_avail(&handle->audio_fifo);
      if (avail && !ffmpeg_audio_fifo_take(handle, &audio_buf,
               avail / (sizeof(int16_t) * handle->params.channels), false))
      {
         handle->encode_failed = true;
         drain_audio = false;
      }
   }

   /* Pay back silence still owed, so audio runs as long as video. */
   if (drain_audio && silence_bytes)
   {
      const void *silence = ffmpeg_silence;
      if (silence_bytes > sizeof(ffmpeg_silence))
      {
         memset(audio_buf, 0, silence_bytes);
         silence = audio_buf;
      }
      while (handle->audio_silence_pending)
      {
         struct record_audio_data aud = {0};
         size_t bytes = MIN(handle->audio_silence_pending, audio_buf_size);
         aud.frames = bytes / (sizeof(int16_t) * handle->params.channels);
         aud.data   = silence;
         ffmpeg_push_audio_thread(handle, &aud);
         handle->audio_silence_pending -= bytes;
      }
   }

   /* Flush out last audio: a short final frame, then the encoder. */
   if (drain_audio)
      ffmpeg_flush_audio(handle);

   /* Flush out last video. */
   encode_video(handle, NULL);

   av_free(audio_buf);
}

static bool ffmpeg_finalize(void *data)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   bool success     = true;
   if (!handle)
      return false;

   deinit_thread(handle);

   /* Flush out data still in buffers (internal, and FFmpeg internal). */
   ffmpeg_flush_buffers(handle);
   if (handle->encode_failed)
      success = false;

   deinit_thread_buf(handle);

   /* Write final data. */
   if (av_write_trailer(handle->muxer.ctx) < 0)
      success = false;
   if (handle->muxer.ctx->pb && handle->muxer.ctx->pb->error < 0)
      success = false;
   if (avio_closep(&handle->muxer.ctx->pb) < 0)
      success = false;

   return success;
}

static void ffmpeg_thread(void *data)
{
   ffmpeg_t *ff          = (ffmpeg_t*)data;
   size_t audio_buf_size = ff->config.audio_enable ?
      (ff->audio.codec->frame_size * ff->params.channels * sizeof(int16_t)) : 0;
   void *audio_buf       = NULL;
   size_t queued_audio   = 0;

#ifdef FFMPEG_HAVE_THREAD_NICE
   /* Also covers threads an encoder spawns lazily from here. */
   if (ff->allow_frame_drop)
      ffmpeg_lower_this_thread();
#endif

   while (retro_atomic_load_acquire_int(&ff->alive))
   {
      bool avail_video = false;
      bool avail_audio = false;

      if (retro_spsc_read_avail(&ff->attr_fifo) >= sizeof(struct ff_video_attr))
         avail_video = true;

      if (audio_buf_size)
      {
         /* Only this worker drains the FIFO until it joins. */
         if (queued_audio < audio_buf_size)
            queued_audio = retro_spsc_read_avail(&ff->audio_fifo);
         avail_audio = queued_audio >= audio_buf_size;
      }

      if (!avail_video && !avail_audio)
      {
         int key = retro_eventcount_prepare_wait(&ff->data);
         if (     !retro_atomic_load_acquire_int(&ff->alive)
               || retro_spsc_read_avail(&ff->attr_fifo)
                  >= sizeof(struct ff_video_attr)
               || (audio_buf_size &&
                  (queued_audio = retro_spsc_read_avail(&ff->audio_fifo)) >= audio_buf_size))
            retro_eventcount_cancel_wait(&ff->data);
         else
            retro_eventcount_commit_wait(&ff->data, key);
         continue;
      }

      if (avail_video)
         ffmpeg_video_fifo_take(ff, true);

      if (avail_audio)
      {
         if (ffmpeg_audio_fifo_take(ff, &audio_buf, ff->audio.codec->frame_size, true))
            queued_audio -= audio_buf_size;
         else
         {
            ff->encode_failed = true;
            retro_atomic_store_release_int(&ff->alive, 0);
            retro_eventcount_notify(&ff->space);
         }
      }
   }

   av_free(audio_buf);
}

static bool ffmpeg_ended(void *data)
{
   ffmpeg_t *handle = (ffmpeg_t*)data;
   return retro_atomic_load_acquire_int(&handle->output_failed)
      || !retro_atomic_load_acquire_int(&handle->alive);
}

const record_driver_t record_ffmpeg = {
   ffmpeg_new,
   ffmpeg_free,
   ffmpeg_push_video,
   ffmpeg_push_audio,
   ffmpeg_finalize,
   "ffmpeg", ffmpeg_push_audio_convert, ffmpeg_push_video_readback,
   ffmpeg_push_video_lend, ffmpeg_ended
};
