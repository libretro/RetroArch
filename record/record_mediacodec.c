/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#include "record_mediacodec_encoder.h"
#endif
#if (!defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)) \
      && (defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST))
#include "../gfx/common/mediacodec_encoder_format.h"
#include <dynamic/dylib.h>
#ifdef RECORD_MEDIACODEC_TEST
#include "mediacodec_encode_test_types.h"
#else
#include <compat/android_native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#endif
#endif
#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_WORKER)
#include "record_mediacodec_worker.h"
#endif
#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_SURFACE)
#include "record_mediacodec_surface.h"
#endif
#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_FILE_EDIT)
#include "record_mediacodec_file.h"
#include "record_mp4_audio_edit.h"
#endif
#if (!defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_FILE_EDIT)) \
      && (defined(__ANDROID__) || defined(RECORD_MEDIACODEC_FILE_TEST))
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define record_mcfe_seek _lseeki64
#define record_mcfe_read _read
#define record_mcfe_write _write
#else
#include <unistd.h>
#ifdef __ANDROID__
#define record_mcfe_seek lseek64
#else
#define record_mcfe_seek lseek
#endif
#define record_mcfe_read read
#define record_mcfe_write write
#endif
#endif
#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_GPU_WORKER)
#include "record_mediacodec_gpu_worker.h"
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define RECORD_MEDIACODEC_ONLY and a
 * RECORD_MEDIACODEC_WITH_<piece> per piece wanted, of ENCODER, WORKER,
 * SURFACE, FILE_EDIT, GPU_WORKER. */

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST)
typedef AMediaCodec *(*record_mc_new_fn)(const char *);
typedef media_status_t (*record_mc_action_fn)(AMediaCodec *);
typedef media_status_t (*record_mc_configure_fn)(AMediaCodec *,
      const AMediaFormat *, ANativeWindow *, AMediaCrypto *, uint32_t);
typedef media_status_t (*record_mc_surface_fn)(AMediaCodec *, ANativeWindow **);
typedef void (*record_mc_window_free_fn)(ANativeWindow *);
typedef media_status_t (*record_mc_name_fn)(AMediaCodec *, char **);
typedef void (*record_mc_name_free_fn)(AMediaCodec *, char *);
typedef ssize_t (*record_mc_output_fn)(
      AMediaCodec *, AMediaCodecBufferInfo *, int64_t);
typedef uint8_t *(*record_mc_buffer_fn)(AMediaCodec *, size_t, size_t *);
typedef media_status_t (*record_mc_release_fn)(AMediaCodec *, size_t, bool);
typedef AMediaFormat *(*record_mc_format_fn)(AMediaCodec *);
typedef AMediaFormat *(*record_mc_format_new_fn)(void);
typedef media_status_t (*record_mc_format_free_fn)(AMediaFormat *);
typedef void (*record_mc_string_fn)(AMediaFormat *, const char *, const char *);
typedef void (*record_mc_integer_fn)(AMediaFormat *, const char *, int32_t);
typedef void (*record_mc_float_fn)(AMediaFormat *, const char *, float);
typedef void (*record_mc_set_buffer_fn)(
      AMediaFormat *, const char *, const void *, size_t);
typedef bool (*record_mc_get_buffer_fn)(
      AMediaFormat *, const char *, void **, size_t *);
typedef bool (*record_mc_get_integer_fn)(
      AMediaFormat *, const char *, int32_t *);
typedef ssize_t (*record_mc_input_fn)(AMediaCodec *, int64_t);
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST)
#if defined(__USE_FILE_OFFSET64) && !defined(__LP64__)
typedef int32_t record_mc_offset_t;
#endif
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST)
#if !(defined(__USE_FILE_OFFSET64) && !defined(__LP64__))
typedef off_t record_mc_offset_t;
#endif
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST)
typedef char record_mc_offset_abi[(sizeof(record_mc_offset_t) == sizeof(long))
            ? 1
            : -1];
typedef media_status_t (*record_mc_queue_fn)(
      AMediaCodec *, size_t, record_mc_offset_t, size_t, uint64_t, uint32_t);
struct record_mediacodec_encoder
{
   uint64_t next_sample, end_sample;
   dylib_t library, android_library;
   AMediaCodec *codec;
   AMediaFormat *config, *format;
   ANativeWindow *surface;
   record_mc_action_fn stop, delete_codec, finish;
   record_mc_window_free_fn window_free;
   record_mc_format_free_fn format_free;
   record_mc_output_fn output;
   record_mc_buffer_fn buffer;
   record_mc_release_fn release;
   record_mc_format_fn get_format;
   record_mc_get_integer_fn get_integer;
   record_mc_get_buffer_fn get_buffer;
   record_mc_input_fn input;
   record_mc_buffer_fn input_buffer;
   record_mc_queue_fn queue;
   record_mediacodec_packet_t packet;
   AMediaCodecBufferInfo waited_info; /* what a wait dequeued, for the pump */
   ssize_t waited_index;
   size_t index;
   unsigned rate, channels, width, height, color, range;
   int profile, base_profile;
   unsigned char hdr_static[25];
   bool started, failed, held, input_eos, output_eos;
   bool audio, seen_input, closing, stop_attempted, stopped, waited;
};
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_WORKER)
struct record_mediacodec_worker
{
   uint64_t audio_end_sample, coded_frames;
   int64_t end_us[2];
   record_mediacodec_encoder_t *encoder[2];
   record_audio_queue_t *pcm;
   record_mux_mediacodec_t *mux;
   record_aac_probe_t *probe;
   size_t consumed, prefix_sent;
   unsigned channels, rate;
   bool format[2], drained[2], ended[2];
   bool active, closing, video_eos, audio_eos, pcm_end;
   bool started, finished, failed;
};
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_SURFACE)
struct record_mediacodec_surface
{
   int64_t last_pts;
   record_mediacodec_surface_ops_t ops;
   EGLDisplay display, previous_display;
   EGLContext context, previous_context;
   EGLSurface surface, previous_draw, previous_read;
   bool active, posted, failed;
};
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_GPU_WORKER)
struct record_mediacodec_gpu_worker
{
   record_gpu_queue_t *queue;
   record_mediacodec_surface_t *surface;
   record_android_capture_gl_t *capture;
   record_android_capture_draw_t *draw;
   void (*close_fd)(void *context, int fd);
   void *context;
   uint32_t pending;
   unsigned count, next;
   bool failed, closed, ended, started, context_retired;
};
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_ENCODER)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_TEST)
/* The codec queue keeps its long-sized offset in large-file builds. */
#if defined(__USE_FILE_OFFSET64) && !defined(__LP64__)
#else
#endif
#if defined(__ANDROID__) && defined(__clang__) && __ANDROID_API__ >= 29
#define RECORD_MC_ABI(type, symbol)                                            \
   __extension__ typedef char symbol##_record_abi                              \
         [__builtin_types_compatible_p(type, __typeof__(&symbol)) ? 1 : -1]
RECORD_MC_ABI(record_mc_new_fn, AMediaCodec_createCodecByName);
RECORD_MC_ABI(record_mc_new_fn, AMediaCodec_createEncoderByType);
RECORD_MC_ABI(record_mc_action_fn, AMediaCodec_start);
RECORD_MC_ABI(record_mc_action_fn, AMediaCodec_stop);
RECORD_MC_ABI(record_mc_action_fn, AMediaCodec_delete);
RECORD_MC_ABI(record_mc_action_fn, AMediaCodec_signalEndOfInputStream);
RECORD_MC_ABI(record_mc_configure_fn, AMediaCodec_configure);
RECORD_MC_ABI(record_mc_surface_fn, AMediaCodec_createInputSurface);
RECORD_MC_ABI(record_mc_window_free_fn, ANativeWindow_release);
RECORD_MC_ABI(record_mc_name_fn, AMediaCodec_getName);
RECORD_MC_ABI(record_mc_name_free_fn, AMediaCodec_releaseName);
RECORD_MC_ABI(record_mc_output_fn, AMediaCodec_dequeueOutputBuffer);
RECORD_MC_ABI(record_mc_buffer_fn, AMediaCodec_getOutputBuffer);
RECORD_MC_ABI(record_mc_release_fn, AMediaCodec_releaseOutputBuffer);
RECORD_MC_ABI(record_mc_format_fn, AMediaCodec_getOutputFormat);
RECORD_MC_ABI(record_mc_format_new_fn, AMediaFormat_new);
RECORD_MC_ABI(record_mc_format_free_fn, AMediaFormat_delete);
RECORD_MC_ABI(record_mc_string_fn, AMediaFormat_setString);
RECORD_MC_ABI(record_mc_integer_fn, AMediaFormat_setInt32);
RECORD_MC_ABI(record_mc_float_fn, AMediaFormat_setFloat);
RECORD_MC_ABI(record_mc_get_integer_fn, AMediaFormat_getInt32);
RECORD_MC_ABI(record_mc_set_buffer_fn, AMediaFormat_setBuffer);
RECORD_MC_ABI(record_mc_get_buffer_fn, AMediaFormat_getBuffer);
RECORD_MC_ABI(record_mc_input_fn, AMediaCodec_dequeueInputBuffer);
RECORD_MC_ABI(record_mc_buffer_fn, AMediaCodec_getInputBuffer);
RECORD_MC_ABI(record_mc_queue_fn, AMediaCodec_queueInputBuffer);
#undef RECORD_MC_ABI
#endif
bool record_mediacodec_encoder_stop(record_mediacodec_encoder_t *s)
{
   if (!s)
      return false;
   if (s->stop_attempted)
      return s->stopped;
   s->stop_attempted = true;
   s->failed = true;
   s->held = false;
   s->waited = false;
   memset(&s->packet, 0, sizeof(s->packet));
   if (!s->started || s->stop(s->codec) != AMEDIA_OK)
      return false;
   s->started = false;
   s->stopped = true;
   return true;
}
void record_mediacodec_encoder_free(record_mediacodec_encoder_t *s)
{
   if (!s)
      return;
   if (s->codec)
   {
      if (s->started && !s->stop_attempted)
         s->stop(s->codec);
      s->delete_codec(s->codec);
   }
   if (s->surface)
      s->window_free(s->surface);
   if (s->format)
      s->format_free(s->format);
   if (s->config)
      s->format_free(s->config);
   if (s->android_library)
      dylib_close(s->android_library);
   if (s->library)
      dylib_close(s->library);
   free(s);
}
record_mediacodec_encoder_t *record_mediacodec_encoder_new(JNIEnv *env,
      const mediacodec_encoder_request_t *request, unsigned interval)
{
   record_mediacodec_encoder_t *s;
   char selected[256], *actual = NULL;
   record_mc_new_fn make;
   record_mc_configure_fn configure;
   record_mc_action_fn start;
   record_mc_surface_fn surface;
   record_mc_name_fn name;
   record_mc_name_free_fn name_free;
   record_mc_format_new_fn format_new;
   record_mc_string_fn set_string;
   record_mc_integer_fn set_integer;
   record_mc_float_fn set_float;
   record_mc_set_buffer_fn set_buffer;
   int matches;
   if (!mediacodec_encoder_color_valid(request) || interval > INT_MAX
         || mediacodec_inventory_select_encoder(
                  env, request, selected, sizeof(selected))
               != 1)
      return NULL;
   s = (record_mediacodec_encoder_t *)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->width = request->width;
   s->height = request->height;
   s->color = request->color;
   s->range = request->range;
   s->profile = request->profile;
   s->base_profile = !strcmp(request->mime, "video/x-vnd.on2.vp9") ? 4 : 2;
   memcpy(s->hdr_static, request->hdr_static, sizeof(s->hdr_static));
   s->library = dylib_load("libmediandk.so");
   s->android_library = dylib_load("libandroid.so");
   if (!s->library || !s->android_library)
      goto failed;
#define RECORD_MC_LOAD(target, type, symbol)                                   \
   do                                                                          \
   {                                                                           \
      target = (type)dylib_proc(s->library, symbol);                           \
      if (!target)                                                             \
         goto failed;                                                          \
   } while (0)
   RECORD_MC_LOAD(make, record_mc_new_fn, "AMediaCodec_createCodecByName");
   RECORD_MC_LOAD(configure, record_mc_configure_fn, "AMediaCodec_configure");
   RECORD_MC_LOAD(start, record_mc_action_fn, "AMediaCodec_start");
   RECORD_MC_LOAD(s->stop, record_mc_action_fn, "AMediaCodec_stop");
   RECORD_MC_LOAD(s->delete_codec, record_mc_action_fn, "AMediaCodec_delete");
   RECORD_MC_LOAD(
         s->finish, record_mc_action_fn, "AMediaCodec_signalEndOfInputStream");
   RECORD_MC_LOAD(
         surface, record_mc_surface_fn, "AMediaCodec_createInputSurface");
   RECORD_MC_LOAD(name, record_mc_name_fn, "AMediaCodec_getName");
   RECORD_MC_LOAD(name_free, record_mc_name_free_fn, "AMediaCodec_releaseName");
   RECORD_MC_LOAD(
         s->output, record_mc_output_fn, "AMediaCodec_dequeueOutputBuffer");
   RECORD_MC_LOAD(
         s->buffer, record_mc_buffer_fn, "AMediaCodec_getOutputBuffer");
   RECORD_MC_LOAD(
         s->release, record_mc_release_fn, "AMediaCodec_releaseOutputBuffer");
   RECORD_MC_LOAD(
         s->get_format, record_mc_format_fn, "AMediaCodec_getOutputFormat");
   RECORD_MC_LOAD(format_new, record_mc_format_new_fn, "AMediaFormat_new");
   RECORD_MC_LOAD(
         s->format_free, record_mc_format_free_fn, "AMediaFormat_delete");
   RECORD_MC_LOAD(set_string, record_mc_string_fn, "AMediaFormat_setString");
   RECORD_MC_LOAD(set_integer, record_mc_integer_fn, "AMediaFormat_setInt32");
   RECORD_MC_LOAD(set_float, record_mc_float_fn, "AMediaFormat_setFloat");
   RECORD_MC_LOAD(
         s->get_integer, record_mc_get_integer_fn, "AMediaFormat_getInt32");
   RECORD_MC_LOAD(
         s->get_buffer, record_mc_get_buffer_fn, "AMediaFormat_getBuffer");
   RECORD_MC_LOAD(
         set_buffer, record_mc_set_buffer_fn, "AMediaFormat_setBuffer");
#undef RECORD_MC_LOAD
   s->window_free = (record_mc_window_free_fn)dylib_proc(
         s->android_library, "ANativeWindow_release");
   if (!s->window_free)
      goto failed;
   s->codec = make(selected);
   if (!s->codec)
      goto failed;
   if (name(s->codec, &actual) != AMEDIA_OK || !actual)
   {
      if (actual)
         name_free(s->codec, actual);
      goto failed;
   }
   matches = !strcmp(selected, actual);
   name_free(s->codec, actual);
   if (!matches || !(s->config = format_new()))
      goto failed;
   set_string(s->config, "mime", request->mime);
   set_integer(s->config, "width", (int32_t)request->width);
   set_integer(s->config, "height", (int32_t)request->height);
   set_integer(s->config, "profile", request->profile);
   set_integer(s->config, "level", request->level);
   set_integer(s->config, "color-standard", request->color ? 6 : 1);
   set_integer(s->config, "color-transfer", request->color ? 6 : 3);
   set_integer(s->config, "color-range", (int32_t)request->range);
   if (request->color)
      set_buffer(s->config, "hdr-static-info", request->hdr_static, 25);
   set_integer(s->config, "bitrate", (int32_t)request->bitrate);
   set_integer(s->config, "color-format", 0x7f000789);
   set_integer(s->config, "i-frame-interval", (int32_t)interval);
   set_float(s->config, "frame-rate", (float)request->frame_rate);
   if (configure(
             s->codec, s->config, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE)
         != AMEDIA_OK)
      goto failed;
   if (surface(s->codec, &s->surface) != AMEDIA_OK || !s->surface)
      goto failed;
   s->started = true;
   if (start(s->codec) != AMEDIA_OK)
      goto failed;
   return s;
failed:
   record_mediacodec_encoder_free(s);
   return NULL;
}
record_mediacodec_encoder_t *record_mediacodec_encoder_audio_new(
      unsigned rate, unsigned channels, unsigned bitrate)
{
   record_mediacodec_encoder_t *s;
   record_mc_new_fn make;
   record_mc_configure_fn configure;
   record_mc_action_fn start;
   record_mc_format_new_fn format_new;
   record_mc_string_fn set_string;
   record_mc_integer_fn set_integer;
   if (!rate || rate > INT_MAX || !bitrate || bitrate > INT_MAX
         || (channels != 1 && channels != 2))
      return NULL;
   s = (record_mediacodec_encoder_t *)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->audio = true;
   s->rate = rate;
   s->channels = channels;
   s->library = dylib_load("libmediandk.so");
   if (!s->library)
      goto failed;
#define RECORD_AAC_LOAD(target, type, symbol)                                  \
   do                                                                          \
   {                                                                           \
      target = (type)dylib_proc(s->library, symbol);                           \
      if (!target)                                                             \
         goto failed;                                                          \
   } while (0)
   RECORD_AAC_LOAD(make, record_mc_new_fn, "AMediaCodec_createEncoderByType");
   RECORD_AAC_LOAD(configure, record_mc_configure_fn, "AMediaCodec_configure");
   RECORD_AAC_LOAD(start, record_mc_action_fn, "AMediaCodec_start");
   RECORD_AAC_LOAD(s->stop, record_mc_action_fn, "AMediaCodec_stop");
   RECORD_AAC_LOAD(s->delete_codec, record_mc_action_fn, "AMediaCodec_delete");
   RECORD_AAC_LOAD(
         s->output, record_mc_output_fn, "AMediaCodec_dequeueOutputBuffer");
   RECORD_AAC_LOAD(
         s->buffer, record_mc_buffer_fn, "AMediaCodec_getOutputBuffer");
   RECORD_AAC_LOAD(
         s->release, record_mc_release_fn, "AMediaCodec_releaseOutputBuffer");
   RECORD_AAC_LOAD(
         s->get_format, record_mc_format_fn, "AMediaCodec_getOutputFormat");
   RECORD_AAC_LOAD(format_new, record_mc_format_new_fn, "AMediaFormat_new");
   RECORD_AAC_LOAD(
         s->format_free, record_mc_format_free_fn, "AMediaFormat_delete");
   RECORD_AAC_LOAD(set_string, record_mc_string_fn, "AMediaFormat_setString");
   RECORD_AAC_LOAD(set_integer, record_mc_integer_fn, "AMediaFormat_setInt32");
   RECORD_AAC_LOAD(
         s->get_integer, record_mc_get_integer_fn, "AMediaFormat_getInt32");
   RECORD_AAC_LOAD(
         s->get_buffer, record_mc_get_buffer_fn, "AMediaFormat_getBuffer");
   RECORD_AAC_LOAD(
         s->input, record_mc_input_fn, "AMediaCodec_dequeueInputBuffer");
   RECORD_AAC_LOAD(
         s->input_buffer, record_mc_buffer_fn, "AMediaCodec_getInputBuffer");
   RECORD_AAC_LOAD(
         s->queue, record_mc_queue_fn, "AMediaCodec_queueInputBuffer");
#undef RECORD_AAC_LOAD
   s->codec = make("audio/mp4a-latm");
   if (!s->codec || !(s->config = format_new()))
      goto failed;
   set_string(s->config, "mime", "audio/mp4a-latm");
   set_integer(s->config, "sample-rate", (int32_t)rate);
   set_integer(s->config, "channel-count", (int32_t)channels);
   set_integer(s->config, "bitrate", (int32_t)bitrate);
   set_integer(s->config, "aac-profile", 2);
   set_integer(s->config, "pcm-encoding", 2);
   set_integer(s->config, "max-input-size", 16384);
   if (configure(
             s->codec, s->config, NULL, NULL, AMEDIACODEC_CONFIGURE_FLAG_ENCODE)
         != AMEDIA_OK)
      goto failed;
   s->started = true;
   if (start(s->codec) != AMEDIA_OK)
      goto failed;
   return s;
failed:
   record_mediacodec_encoder_free(s);
   return NULL;
}
static bool record_mc_sample_time(unsigned rate, uint64_t sample, int64_t *time)
{
   uint64_t maximum = ((uint64_t)-1) >> 1;
   uint64_t whole = sample / rate, fraction = (sample % rate) * 1000000 / rate;
   if (whole > maximum / 1000000 || fraction > maximum - whole * 1000000)
      return false;
   *time = (int64_t)(whole * 1000000 + fraction);
   return true;
}
static int record_mc_audio_input(record_mediacodec_encoder_t *s,
      const int16_t *samples, uint64_t count, uint64_t timestamp, bool eos,
      size_t *accepted)
{
   ssize_t index;
   uint8_t *data;
   size_t capacity = 0, frames, stride = s->channels * sizeof(int16_t);
   int64_t pts;
   if (!record_mc_sample_time(s->rate, timestamp, &pts))
      goto failed;
   index = s->input(s->codec, 0);
   if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
      return 0;
   if (index < 0)
      goto failed;
   frames = 0;
   if (!eos)
   {
      data = s->input_buffer(s->codec, (size_t)index, &capacity);
      frames = capacity / stride;
      if (frames > 4096)
         frames = 4096;
      if (frames > count)
         frames = (size_t)count;
      if (!data || !frames)
         goto failed;
      if (samples)
         memcpy(data, samples, frames * stride);
      else
         memset(data, 0, frames * stride);
   }
   if (s->queue(s->codec, (size_t)index, 0, frames * stride, (uint64_t)pts,
             eos ? AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM : 0)
         != AMEDIA_OK)
      goto failed;
   if (eos)
      s->input_eos = true;
   else
   {
      s->next_sample = timestamp + frames;
      s->seen_input = true;
      if (samples)
         *accepted = frames;
   }
   return 1;
failed:
   s->failed = true;
   return -1;
}
int record_mediacodec_encoder_audio_submit(record_mediacodec_encoder_t *s,
      const int16_t *samples, size_t frames, uint64_t timestamp,
      size_t *accepted)
{
   int64_t end;
   if (accepted)
      *accepted = 0;
   if (!s || !s->audio || s->failed)
      return -1;
   if (!accepted || !samples || !frames || s->closing
         || frames > (size_t)-1 / (s->channels * sizeof(int16_t))
         || (uint64_t)frames > (uint64_t)-1 - timestamp
         || !record_mc_sample_time(s->rate, timestamp + frames, &end)
         || (s->seen_input && timestamp < s->next_sample))
   {
      s->failed = true;
      return -1;
   }
   if (s->seen_input && timestamp > s->next_sample)
      return record_mc_audio_input(s, NULL, timestamp - s->next_sample,
            s->next_sample, false, accepted);
   return record_mc_audio_input(s, samples, frames, timestamp, false, accepted);
}
int record_mediacodec_encoder_audio_finish(
      record_mediacodec_encoder_t *s, uint64_t end_sample)
{
   int64_t end;
   size_t accepted = 0;
   int result;
   if (!s || !s->audio || s->failed)
      return -1;
   if (!record_mc_sample_time(s->rate, end_sample, &end)
         || (s->seen_input && end_sample < s->next_sample)
         || (s->closing && end_sample != s->end_sample))
   {
      s->failed = true;
      return -1;
   }
   s->closing = true;
   s->end_sample = end_sample;
   if (s->input_eos)
      return 1;
   if (end_sample > s->next_sample)
   {
      result = record_mc_audio_input(s, NULL, end_sample - s->next_sample,
            s->next_sample, false, &accepted);
      return result == 1 ? 2 : result;
   }
   return record_mc_audio_input(s, NULL, 0, end_sample, true, &accepted);
}
void *record_mediacodec_encoder_surface(record_mediacodec_encoder_t *s)
{
   return s && !s->failed && !s->input_eos ? s->surface : NULL;
}
void *record_mediacodec_encoder_format(record_mediacodec_encoder_t *s)
{
   return s && !s->failed ? s->format : NULL;
}
bool record_mediacodec_encoder_audio_config(record_mediacodec_encoder_t *s,
      const void **data, size_t *bytes)
{
   void *buffer = NULL;
   size_t size = 0;
   if (data)
      *data = NULL;
   if (bytes)
      *bytes = 0;
   if (!s || !data || !bytes || s->failed || !s->audio || !s->format
         || !s->get_buffer(s->format, "csd-0", &buffer, &size)
         || !buffer || !size)
      return false;
   *data = buffer;
   *bytes = size;
   return true;
}
bool record_mediacodec_encoder_finish(record_mediacodec_encoder_t *s)
{
   if (!s || s->failed || s->audio)
      return false;
   if (s->input_eos)
      return true;
   if (s->finish(s->codec) != AMEDIA_OK)
   {
      s->failed = true;
      return false;
   }
   s->input_eos = true;
   return true;
}
bool record_mediacodec_encoder_release(record_mediacodec_encoder_t *s)
{
   if (!s || s->failed || !s->held)
      return false;
   if (s->release(s->codec, s->index, false) != AMEDIA_OK)
   {
      s->failed = true;
      return false;
   }
   s->output_eos = !!(s->packet.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
   s->held = false;
   memset(&s->packet, 0, sizeof(s->packet));
   return true;
}
int record_mediacodec_encoder_pump(
      record_mediacodec_encoder_t *s, record_mediacodec_packet_t *packet)
{
   AMediaCodecBufferInfo info;
   ssize_t index;
   uint8_t *data;
   size_t capacity = 0;
   if (packet)
      memset(packet, 0, sizeof(*packet));
   if (!s || !packet || s->failed)
      return RECORD_MC_ERROR;
   if (s->held)
   {
      *packet = s->packet;
      return RECORD_MC_PACKET;
   }
   if (s->output_eos)
      return RECORD_MC_END;
   if (s->waited)
   {
      info      = s->waited_info;
      index     = s->waited_index;
      s->waited = false;
   }
   else
   {
      memset(&info, 0, sizeof(info));
      index = s->output(s->codec, &info, 0);
   }
   if (index == AMEDIACODEC_INFO_TRY_AGAIN_LATER)
      return RECORD_MC_BUSY;
   if (index == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED)
      return RECORD_MC_PROGRESS;
   if (index == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED)
   {
      AMediaFormat *format = s->get_format(s->codec);
      if (!format)
         goto failed;
      if (s->audio)
      {
         int32_t rate = 0, channels = 0;
         if (!s->get_integer(format, "sample-rate", &rate)
               || !s->get_integer(format, "channel-count", &channels)
               || rate != (int32_t)s->rate || channels != (int32_t)s->channels)
         {
            s->format_free(format);
            goto failed;
         }
      }
      else
      {
         static const char *const keys[] = {"width", "height", "profile",
               "color-standard", "color-transfer", "color-range"};
         int32_t expected[6], value;
         unsigned at;
         void *metadata = NULL;
         size_t size = 0;
         expected[0] = (int32_t)s->width;
         expected[1] = (int32_t)s->height;
         expected[2] = s->profile;
         expected[3] = s->color ? 6 : 1;
         expected[4] = s->color ? 6 : 3;
         expected[5] = (int32_t)s->range;
         for (at = 0; at < 6; at++)
         {
            if (!s->get_integer(format, keys[at], &value)
                  || (value != expected[at]
                        && !(at == 2 && s->color && value == s->base_profile)))
            {
               s->format_free(format);
               goto failed;
            }
         }
         if (s->color
               && (!s->get_buffer(format, "hdr-static-info", &metadata, &size)
                     || size != 25 || !metadata
                     || memcmp(metadata, s->hdr_static, 25)))
         {
            s->format_free(format);
            goto failed;
         }
      }
      if (s->format)
         s->format_free(s->format);
      s->format = format;
      return RECORD_MC_FORMAT;
   }
   if (index < 0)
      goto failed;
   s->index = (size_t)index;
   s->held = true;
   if (info.offset < 0 || info.size < 0 || (info.flags & ~7u)
         || (info.presentationTimeUs < 0
               && !(info.flags & AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG))
         || ((info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
               && !s->input_eos))
      goto failed;
   data = s->buffer(s->codec, s->index, &capacity);
   if ((size_t)info.offset > capacity
         || (size_t)info.size > capacity - (size_t)info.offset
         || (info.size && (!data || !s->format)))
      goto failed;
   s->packet.data = info.size ? data + info.offset : NULL;
   s->packet.size = (size_t)info.size;
   s->packet.pts_us = info.presentationTimeUs;
   s->packet.flags = info.flags;
   if (!info.size)
   {
      if (!record_mediacodec_encoder_release(s))
         return RECORD_MC_ERROR;
      return s->output_eos ? RECORD_MC_END : RECORD_MC_PROGRESS;
   }
   *packet = s->packet;
   return RECORD_MC_PACKET;
failed:
   s->failed = true;
   return RECORD_MC_ERROR;
}
bool record_mediacodec_encoder_wait(
      record_mediacodec_encoder_t *s, int64_t timeout_us)
{
   if (!s || s->failed || !s->started || s->held || s->waited || s->output_eos)
      return false;
   memset(&s->waited_info, 0, sizeof(s->waited_info));
   s->waited_index = s->output(s->codec, &s->waited_info, timeout_us);
   /* Nothing came within the bound: the next pump asks again */
   s->waited = s->waited_index != AMEDIACODEC_INFO_TRY_AGAIN_LATER;
   return true;
}
#else
record_mediacodec_encoder_t *record_mediacodec_encoder_audio_new(
      unsigned rate, unsigned channels, unsigned bitrate)
{
   (void)rate;
   (void)channels;
   (void)bitrate;
   return NULL;
}
int record_mediacodec_encoder_audio_submit(record_mediacodec_encoder_t *s,
      const int16_t *samples, size_t frames, uint64_t timestamp,
      size_t *accepted)
{
   (void)s;
   (void)samples;
   (void)frames;
   (void)timestamp;
   if (accepted)
      *accepted = 0;
   return -1;
}
int record_mediacodec_encoder_audio_finish(
      record_mediacodec_encoder_t *s, uint64_t end_sample)
{
   (void)s;
   (void)end_sample;
   return -1;
}
record_mediacodec_encoder_t *record_mediacodec_encoder_new(JNIEnv *env,
      const mediacodec_encoder_request_t *request, unsigned interval)
{
   (void)env;
   (void)request;
   (void)interval;
   return NULL;
}
void *record_mediacodec_encoder_surface(record_mediacodec_encoder_t *s)
{
   (void)s;
   return NULL;
}
void *record_mediacodec_encoder_format(record_mediacodec_encoder_t *s)
{
   (void)s;
   return NULL;
}
bool record_mediacodec_encoder_audio_config(record_mediacodec_encoder_t *s,
      const void **data, size_t *bytes)
{
   (void)s;
   if (data)
      *data = NULL;
   if (bytes)
      *bytes = 0;
   return false;
}
int record_mediacodec_encoder_pump(
      record_mediacodec_encoder_t *s, record_mediacodec_packet_t *packet)
{
   (void)s;
   if (packet)
      memset(packet, 0, sizeof(*packet));
   return RECORD_MC_ERROR;
}
bool record_mediacodec_encoder_wait(
      record_mediacodec_encoder_t *s, int64_t timeout_us)
{
   (void)s;
   (void)timeout_us;
   return false;
}
bool record_mediacodec_encoder_release(record_mediacodec_encoder_t *s)
{
   (void)s;
   return false;
}
bool record_mediacodec_encoder_finish(record_mediacodec_encoder_t *s)
{
   (void)s;
   return false;
}
bool record_mediacodec_encoder_stop(record_mediacodec_encoder_t *s)
{
   (void)s;
   return false;
}
void record_mediacodec_encoder_free(record_mediacodec_encoder_t *s)
{
   (void)s;
}
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_WORKER)

static bool record_mcw_samples_us(uint64_t frames, unsigned rate,
      int64_t *timestamp)
{
   uint64_t maximum = ((uint64_t)1 << 63) - 1;
   uint64_t seconds = frames / rate;
   uint64_t remainder = (frames % rate) * 1000000 / rate;
   if (seconds > maximum / 1000000
         || seconds * 1000000 > maximum - remainder)
      return false;
   *timestamp = (int64_t)(seconds * 1000000 + remainder);
   return true;
}

bool record_mediacodec_worker_calibrate(record_mediacodec_worker_t *w,
      record_aac_probe_t *probe)
{
   if (!w || !probe || !w->encoder[1] || w->probe || w->active
         || w->closing || w->failed)
      return false;
   w->probe = probe;
   return true;
}

bool record_mediacodec_worker_audio_edit(
      const record_mediacodec_worker_t *w, uint64_t *skip,
      uint64_t *frames, unsigned *roll)
{
   unsigned delay;
   if (!w || !skip || !frames || !roll || !w->finished || w->failed
         || !w->probe || !record_aac_probe_delay(w->probe, &delay))
      return false;
   *skip = RECORD_AAC_PROBE_FRAMES + (uint64_t)delay;
   *frames = w->audio_end_sample;
   *roll = delay ? (delay - 1) / 1024 + 1 : 1;
   return true;
}

record_mediacodec_worker_t *record_mediacodec_worker_new(
      record_mediacodec_encoder_t *video, record_mediacodec_encoder_t *audio,
      record_audio_queue_t *pcm, record_mux_mediacodec_t *mux,
      unsigned channels, unsigned rate)
{
   record_mediacodec_worker_t *w;
   if (!video || !mux || (!!audio != !!pcm)
         || (audio && (!channels || channels > 2 || !rate)))
      return NULL;
   w = (record_mediacodec_worker_t *)calloc(1, sizeof(*w));
   if (!w)
      return NULL;
   w->encoder[0] = video;
   w->encoder[1] = audio;
   w->pcm = pcm;
   w->mux = mux;
   w->channels = channels;
   w->rate = rate;
   w->drained[1] = w->ended[1] = !audio;
   return w;
}

bool record_mediacodec_worker_finish(record_mediacodec_worker_t *w,
      int64_t video_end_us, uint64_t audio_end_sample)
{
   if (!w || w->failed || video_end_us <= 0)
      return false;
   if (w->closing)
      return w->end_us[0] == video_end_us
            && w->audio_end_sample == audio_end_sample;
   if (w->encoder[1])
   {
      if ((!audio_end_sample && !w->probe)
            || (w->probe && audio_end_sample
                  > (uint64_t)-1 - RECORD_AAC_PROBE_FRAMES)
            || !record_mcw_samples_us(audio_end_sample, w->rate,
                  &w->end_us[1]))
         return false;
   }
   w->end_us[0] = video_end_us;
   w->audio_end_sample = audio_end_sample;
   w->closing = true;
   return true;
}

static int record_mcw_output(record_mediacodec_worker_t *w, unsigned at)
{
   record_mediacodec_packet_t packet;
   int result;
   if (w->drained[at])
      return 0;
   result = record_mediacodec_encoder_pump(w->encoder[at], &packet);
   switch (result)
   {
      case RECORD_MC_BUSY:
         return 0;
      case RECORD_MC_PROGRESS:
         return 1;
      case RECORD_MC_FORMAT:
         if (at && w->probe)
         {
            const void *config = NULL;
            size_t bytes = 0;
            if (!record_mediacodec_encoder_audio_config(w->encoder[at],
                      &config, &bytes)
                  || !record_aac_probe_config(w->probe, config, bytes))
               return -1;
         }
         if (w->format[at] || !record_mux_mediacodec_track(w->mux, at != 0,
                   record_mediacodec_encoder_format(w->encoder[at])))
            return -1;
         w->format[at] = true;
         return 1;
      case RECORD_MC_PACKET:
         if (!w->format[at])
            return -1;
         if (!w->started)
            return 0;
         if (at && w->probe && !(packet.flags & 2))
         {
            if (w->coded_frames > (uint64_t)-1 - 1024
                  || !record_mcw_samples_us(w->coded_frames, w->rate,
                        &packet.pts_us)
                  || !record_aac_probe_packet(w->probe, packet.data,
                        packet.size))
               return -1;
            w->coded_frames += 1024;
         }
         if (!record_mux_mediacodec_write(w->mux, at != 0, &packet)
               || !record_mediacodec_encoder_release(w->encoder[at]))
            return -1;
         return 1;
      case RECORD_MC_END:
         if (!w->format[at] || !w->closing
               || !(at ? w->audio_eos : w->video_eos))
            return -1;
         w->drained[at] = true;
         return 1;
      default:
         return -1;
   }
}

static int record_mcw_input(record_mediacodec_worker_t *w)
{
   const int16_t *samples = NULL;
   size_t frames = 0, accepted = 0;
   uint64_t timestamp = 0;
   int result;
   if (!w->encoder[1] || w->audio_eos)
      return 0;
   if (w->probe && w->prefix_sent < RECORD_AAC_PROBE_FRAMES)
   {
      samples = record_aac_probe_input(w->probe, w->prefix_sent, &frames);
      if (!samples || !frames
            || frames > RECORD_AAC_PROBE_FRAMES - w->prefix_sent)
         return -1;
      result = record_mediacodec_encoder_audio_submit(w->encoder[1],
            samples, frames, w->prefix_sent, &accepted);
      if (result < 0 || result > 1 || accepted > frames
            || (!result && accepted))
         return -1;
      w->prefix_sent += accepted;
      return result ? 1 : 0;
   }
   if (!w->pcm_end)
   {
      /* The codec may accept only part of this packet. Repeated peeks
       * keep the same PCM pinned until the final frame is accepted. */
      result = record_audio_queue_peek_lend(w->pcm, &samples, &frames, &timestamp);
      if (result == RECORD_AUDIO_BUSY)
         return 0;
      if (result == RECORD_AUDIO_END)
         w->pcm_end = true;
      else if (result == RECORD_AUDIO_OK)
      {
         if (w->consumed >= frames || frames > (size_t)-1 / w->channels
               || timestamp > (uint64_t)-1 - frames
               || (w->probe && timestamp + frames
                     > (uint64_t)-1 - RECORD_AAC_PROBE_FRAMES)
               || (w->closing && timestamp + frames > w->audio_end_sample))
            return -1;
         result = record_mediacodec_encoder_audio_submit(w->encoder[1],
               samples + w->consumed * w->channels, frames - w->consumed,
               timestamp + w->consumed
                     + (w->probe ? RECORD_AAC_PROBE_FRAMES : 0), &accepted);
         if (result < 0 || result > 1 || accepted > frames - w->consumed
               || (!result && accepted))
            return -1;
         w->consumed += accepted;
         if (w->consumed == frames)
         {
            if (!record_audio_queue_ack(w->pcm))
               return -1;
            w->consumed = 0;
         }
         return result ? 1 : 0;
      }
      else
         return -1;
   }
   if (!w->closing)
      return 0;
   result = record_mediacodec_encoder_audio_finish(
         w->encoder[1], w->audio_end_sample
               + (w->probe ? RECORD_AAC_PROBE_FRAMES : 0));
   if (result < 0 || result > 2)
      return -1;
   if (result == 1)
      w->audio_eos = true;
   return result ? 1 : 0;
}

int record_mediacodec_worker_step(record_mediacodec_worker_t *w)
{
   unsigned at;
   int result;
   bool progress = false;
   bool calibrated = true;
   if (!w || w->failed)
      return RECORD_MC_WORKER_ERROR;
   if (w->finished)
      return RECORD_MC_WORKER_END;
   w->active = true;
   if (w->closing && !w->video_eos)
   {
      if (!record_mediacodec_encoder_finish(w->encoder[0]))
         goto failed;
      w->video_eos = true;
      progress = true;
   }
   result = record_mcw_input(w);
   if (result < 0)
      goto failed;
   progress |= result != 0;
   for (at = 0; at < 2; at++)
   {
      result = record_mcw_output(w, at);
      if (result < 0)
         goto failed;
      progress |= result != 0;
   }
   if (w->probe)
   {
      result = record_aac_probe_step(w->probe);
      if (result < 0 || (!result && w->drained[1]))
         goto failed;
      calibrated = result == 2;
      progress |= result == 1;
      if (w->drained[1] && calibrated)
      {
         unsigned delay;
         uint64_t skip;
         if (!record_aac_probe_delay(w->probe, &delay))
            goto failed;
         skip = RECORD_AAC_PROBE_FRAMES + (uint64_t)delay;
         if ((w->audio_end_sample && (w->coded_frames < skip
                     || w->coded_frames - skip < w->audio_end_sample))
               || !record_mcw_samples_us(w->coded_frames, w->rate,
                     &w->end_us[1]))
            goto failed;
      }
   }
   if (!w->started)
   {
      result = record_mux_mediacodec_start(w->mux);
      if (result < 0)
         goto failed;
      if (result)
      {
         w->started = true;
         progress = true;
      }
   }
   for (at = 0; at < 2; at++)
      if (w->started && w->drained[at] && !w->ended[at]
            && (!at || calibrated))
      {
         if (!record_mux_mediacodec_end(w->mux, at != 0, w->end_us[at]))
            goto failed;
         w->ended[at] = true;
         progress = true;
      }
   if (w->ended[0] && w->ended[1])
   {
      result = record_mux_mediacodec_finish(w->mux);
      if (result < 0)
         goto failed;
      if (result)
      {
         w->finished = true;
         return RECORD_MC_WORKER_END;
      }
   }
   return progress ? RECORD_MC_WORKER_PROGRESS : RECORD_MC_WORKER_BUSY;
failed:
   w->failed = true;
   return RECORD_MC_WORKER_ERROR;
}

bool record_mediacodec_worker_wait(record_mediacodec_worker_t *w,
      int64_t timeout_us)
{
   return w && !w->failed && !w->finished && !w->ended[0]
      && record_mediacodec_encoder_wait(w->encoder[0], timeout_us);
}

void record_mediacodec_worker_abort(record_mediacodec_worker_t *w)
{
   if (w)
      w->failed = true;
}

bool record_mediacodec_worker_free(record_mediacodec_worker_t *w)
{
   if (w && w->active && !w->failed && !w->finished)
      return false;
   free(w);
   return true;
}
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_SURFACE)

static bool record_mcs_extension(const char *list, const char *name)
{
   const char *at = list;
   size_t length = strlen(name);
   if (!list)
      return false;
   while ((at = strstr(at, name)) != NULL)
   {
      if ((at == list || at[-1] == ' ') && (!at[length] || at[length] == ' '))
         return true;
      at += length;
   }
   return false;
}

bool record_mediacodec_surface_free(record_mediacodec_surface_t *s)
{
   if (!s)
      return true;
   if (s->active)
      return false;
   s->failed = true;
   if (s->context != EGL_NO_CONTEXT)
   {
      if (!s->ops.destroy_context(s->display, s->context))
         return false;
      s->context = EGL_NO_CONTEXT;
   }
   if (s->surface != EGL_NO_SURFACE)
   {
      if (!s->ops.destroy_surface(s->display, s->surface))
         return false;
      s->surface = EGL_NO_SURFACE;
   }
   free(s);
   return true;
}

bool record_mediacodec_surface_new(const record_mediacodec_surface_ops_t *ops,
      EGLDisplay display, EGLConfig config, EGLContext share,
      EGLNativeWindowType window, unsigned width, unsigned height, bool pq,
      record_mediacodec_surface_t **output)
{
   static const EGLint tokens[]
         = {EGL_RECORDABLE_ANDROID, EGL_SURFACE_TYPE, EGL_RENDERABLE_TYPE,
               EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE, EGL_ALPHA_SIZE};
   EGLint values[7];
   EGLint context_attrs[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
   EGLint surface_attrs[] = {EGL_NONE, EGL_NONE, EGL_NONE};
   const char *extensions;
   const char *version;
   bool core15;
   record_mediacodec_surface_t *s;
   EGLint size;
   unsigned i;
   if (!output)
      return false;
   *output = NULL;
   if (!ops || !ops->query_string || !ops->config_attrib || !ops->create_context
         || !ops->create_surface || !ops->destroy_context
         || !ops->destroy_surface || !ops->query_surface || !ops->query_api
         || !ops->current_context || !ops->current_display
         || !ops->current_surface || !ops->make_current
         || !ops->presentation_time || !ops->swap || display == EGL_NO_DISPLAY
         || !config || !window || !width || !height || width > 16384
         || height > 16384 || ops->query_api() != EGL_OPENGL_ES_API)
      return false;
   extensions = ops->query_string(display, EGL_EXTENSIONS);
   version = ops->query_string(display, EGL_VERSION);
   core15 = version && !strncmp(version, "1.5", 3)
         && (!version[3] || version[3] == ' ');
   if (!record_mcs_extension(extensions, "EGL_ANDROID_recordable")
         || !record_mcs_extension(extensions, "EGL_ANDROID_presentation_time")
         || (!core15
               && !record_mcs_extension(extensions, "EGL_KHR_create_context"))
         || (pq
               && ((!core15
                         && !record_mcs_extension(
                               extensions, "EGL_KHR_gl_colorspace"))
                     || !record_mcs_extension(
                           extensions, "EGL_EXT_gl_colorspace_bt2020_pq"))))
      return false;
   for (i = 0; i < 7; i++)
      if (!ops->config_attrib(display, config, tokens[i], &values[i]))
         return false;
   if (values[0] != EGL_TRUE || !(values[1] & EGL_WINDOW_BIT)
         || !(values[2] & EGL_OPENGL_ES3_BIT_KHR) || values[3] != (pq ? 10 : 8)
         || values[4] != values[3] || values[5] != values[3]
         || (values[6] != 0 && values[6] != (pq ? 2 : 8)))
      return false;
   s = (record_mediacodec_surface_t *)calloc(1, sizeof(*s));
   if (!s)
      return false;
   *output = s;
   s->ops = *ops;
   s->display = display;
   s->context = ops->create_context(display, config, share, context_attrs);
   if (s->context == EGL_NO_CONTEXT)
      goto failed;
   if (pq)
   {
      surface_attrs[0] = EGL_GL_COLORSPACE_KHR;
      surface_attrs[1] = EGL_GL_COLORSPACE_BT2020_PQ_EXT;
   }
   s->surface = ops->create_surface(display, config, window, surface_attrs);
   if (s->surface == EGL_NO_SURFACE)
      goto failed;
   if (!ops->query_surface(display, s->surface, EGL_WIDTH, &size)
         || size != (EGLint)width
         || !ops->query_surface(display, s->surface, EGL_HEIGHT, &size)
         || size != (EGLint)height)
      goto failed;
   return true;
failed:
   if (record_mediacodec_surface_free(s))
      *output = NULL;
   return false;
}

static bool record_mcs_begin(record_mediacodec_surface_t *s, bool retire)
{
   if (!s || s->context == EGL_NO_CONTEXT || s->surface == EGL_NO_SURFACE
         || (!retire && s->failed) || s->ops.query_api() != EGL_OPENGL_ES_API)
      return false;
   if (retire)
      s->failed = true;
   if (s->active)
      return retire && s->ops.current_context() == s->context
            && s->ops.current_display() == s->display;
   if (s->ops.current_context() == s->context)
      return false;
   s->previous_context = s->ops.current_context();
   s->previous_display = s->ops.current_display();
   s->previous_draw = s->ops.current_surface(EGL_DRAW);
   s->previous_read = s->ops.current_surface(EGL_READ);
   if (!s->ops.make_current(s->display, s->surface, s->surface, s->context))
   {
      s->failed = true;
      return false;
   }
   s->active = true;
   return true;
}

bool record_mediacodec_surface_begin(record_mediacodec_surface_t *s)
{
   return record_mcs_begin(s, false);
}
bool record_mediacodec_surface_begin_retirement(record_mediacodec_surface_t *s)
{
   return record_mcs_begin(s, true);
}

bool record_mediacodec_surface_leave(record_mediacodec_surface_t *s)
{
   EGLDisplay display;
   if (!s)
      return false;
   if (!s->active)
      return true;
   display = s->previous_display;
   if (display == EGL_NO_DISPLAY)
      display = s->display;
   if (!s->ops.make_current(
             display, s->previous_draw, s->previous_read, s->previous_context))
   {
      s->failed = true;
      return false;
   }
   s->active = false;
   return true;
}

bool record_mediacodec_surface_present(
      record_mediacodec_surface_t *s, int64_t timestamp_us)
{
   bool ok;
   if (!s || !s->active || s->failed)
      return false;
   ok = timestamp_us >= 0
         && (uint64_t)timestamp_us <= (((uint64_t)1 << 63) - 1) / 1000
         && (!s->posted || timestamp_us > s->last_pts);
   if (ok)
      ok = s->ops.presentation_time(
                 s->display, s->surface, (EGLnsecsANDROID)(timestamp_us * 1000))
            && s->ops.swap(s->display, s->surface);
   if (ok)
   {
      s->posted = true;
      s->last_pts = timestamp_us;
   }
   else
      s->failed = true;
   return record_mediacodec_surface_leave(s) && ok;
}
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_FILE_EDIT)
#if defined(__ANDROID__) || defined(RECORD_MEDIACODEC_FILE_TEST)

static uint64_t record_mcfe_uint(const unsigned char *p, unsigned bytes)
{
   uint64_t value = 0;
   unsigned i;
   for (i = 0; i < bytes; i++)
      value = (value << 8) | p[i];
   return value;
}

static bool record_mcfe_transfer(int fd, unsigned char *buffer,
      size_t bytes, bool writing)
{
   while (bytes)
   {
      int64_t count = writing ? record_mcfe_write(fd, buffer, (unsigned)bytes)
                            : record_mcfe_read(fd, buffer, (unsigned)bytes);
      if (count <= 0 || (uint64_t)count > bytes)
         return false;
      buffer += (size_t)count;
      bytes -= (size_t)count;
   }
   return true;
}

bool record_mediacodec_file_audio_edit(record_mediacodec_file_t *file,
      uint64_t skip, uint64_t frames, unsigned roll, int *error)
{
   unsigned char header[16];
   unsigned char *source = NULL, *output = NULL;
   uint64_t at = 0, size;
   int64_t end;
   size_t written = 0;
   unsigned boxes, head;
   int fd = record_mediacodec_file_descriptor(file);
   int saved = EINVAL;
   bool complete = false;
   if (error)
      *error = 0;
   if (fd < 0 || !skip || !roll)
      goto done;
   end = record_mcfe_seek(fd, 0, SEEK_END);
   if (end < 8)
      goto done;
   for (boxes = 0; boxes < 4096 && at < (uint64_t)end; boxes++)
   {
      head = 8;
      if ((uint64_t)end - at < 8
            || record_mcfe_seek(fd, (int64_t)at, SEEK_SET) != (int64_t)at
            || !record_mcfe_transfer(fd, header, 8, false))
         goto done;
      size = record_mcfe_uint(header, 4);
      if (size == 1)
      {
         if ((uint64_t)end - at < 16
               || !record_mcfe_transfer(fd, header + 8, 8, false))
            goto done;
         head = 16;
         size = record_mcfe_uint(header + 8, 8);
      }
      if (size < head || size > (uint64_t)end - at)
         goto done;
      if (!memcmp(header + 4, "moov", 4))
         break;
      at += size;
   }
   if (boxes == 4096 || at == (uint64_t)end
         || size != (uint64_t)end - at || size > 64 * 1024 * 1024)
      goto done;
   source = (unsigned char *)malloc((size_t)size);
   if (!source)
   {
      saved = ENOMEM;
      goto done;
   }
   if (record_mcfe_seek(fd, (int64_t)at, SEEK_SET) != (int64_t)at
         || !record_mcfe_transfer(fd, source, (size_t)size, false)
         || !record_mp4_audio_edit(source, (size_t)size, skip, frames,
               roll, NULL, 0, &written)
         || written < size || written > 64 * 1024 * 1024
         || (uint64_t)written > (((uint64_t)1 << 63) - 1) - at)
      goto done;
   output = (unsigned char *)malloc(written);
   if (!output)
   {
      saved = ENOMEM;
      goto done;
   }
   if (!record_mp4_audio_edit(source, (size_t)size, skip, frames,
            roll, output, written, &written))
      goto done;
   saved = EIO;
   if (record_mcfe_seek(fd, (int64_t)at, SEEK_SET) != (int64_t)at
         || !record_mcfe_transfer(fd, output, written, true))
      goto done;
   complete = true;
done:
   free(output);
   free(source);
   if (error)
      *error = complete ? 0 : saved;
   return complete;
}
#else
bool record_mediacodec_file_audio_edit(record_mediacodec_file_t *file,
      uint64_t skip, uint64_t frames, unsigned roll, int *error)
{
   (void)file;
   (void)skip;
   (void)frames;
   (void)roll;
   if (error)
      *error = ENOSYS;
   return false;
}
#endif
#endif

#if !defined(RECORD_MEDIACODEC_ONLY) || defined(RECORD_MEDIACODEC_WITH_GPU_WORKER)
record_mediacodec_gpu_worker_t *record_mediacodec_gpu_worker_new(
      record_gpu_queue_t *queue, record_mediacodec_surface_t *surface,
      record_android_capture_gl_t *capture, record_android_capture_draw_t *draw,
      unsigned count, void (*close_fd)(void *context, int fd), void *context)
{
   record_mediacodec_gpu_worker_t *w;
   if (!queue || !surface || !capture || !draw || !count || count > 16
         || !close_fd)
      return NULL;
   w = (record_mediacodec_gpu_worker_t *)calloc(1, sizeof(*w));
   if (!w)
      return NULL;
   w->queue = queue;
   w->surface = surface;
   w->capture = capture;
   w->draw = draw;
   w->count = count;
   w->close_fd = close_fd;
   w->context = context;
   return w;
}
static bool record_mcg_release(record_mediacodec_gpu_worker_t *w, unsigned slot)
{
   if (!record_gpu_queue_release(w->queue, slot))
      return false;
   w->pending &= ~((uint32_t)1 << slot);
   return true;
}
static int record_mcg_poll(record_mediacodec_gpu_worker_t *w)
{
   unsigned i, slot;
   int result;
   for (i = 0; i < w->count; i++)
   {
      slot = (w->next + i) % w->count;
      if (!(w->pending & ((uint32_t)1 << slot)))
         continue;
      w->next = (slot + 1) % w->count;
      if (w->context_retired)
         return record_mcg_release(w, slot) ? 1 : -1;
      if (!(w->failed ? record_mediacodec_surface_begin_retirement(w->surface)
                      : record_mediacodec_surface_begin(w->surface)))
         return -1;
      result = w->failed ? record_android_capture_gl_recover_step(w->capture)
                         : record_android_capture_gl_poll(w->capture, slot);
      if (!record_mediacodec_surface_leave(w->surface))
         return -1;
      if (result == 1)
         return record_mcg_release(w, slot) ? 1 : -1;
      return result;
   }
   return 0;
}
static void record_mcg_close(record_mediacodec_gpu_worker_t *w, uint64_t value)
{
   if (value && value - 1 <= INT_MAX)
      w->close_fd(w->context, (int)(value - 1));
}
static int record_mcg_service(record_mediacodec_gpu_worker_t *w, bool retire)
{
   record_gpu_frame_t frame;
   GLuint texture = 0;
   bool drew, fenced;
   int result, fd, progress;
   if (!w || (w->failed && !retire))
      return -1;
   if (w->ended)
      return 2;
   w->started = true;
   if (retire)
   {
      w->failed = true;
      if (!w->context_retired && !record_mediacodec_surface_leave(w->surface))
         return -1;
   }
   progress = record_mcg_poll(w);
   if (progress < 0)
      goto failed;
   result = w->closed ? RECORD_GPU_QUEUE_END
                      : record_gpu_queue_take(w->queue, &frame);
   if (result == RECORD_GPU_QUEUE_END)
   {
      w->closed = true;
      if (!w->pending)
      {
         w->ended = true;
         return 2;
      }
      return progress;
   }
   if (result == RECORD_GPU_QUEUE_BUSY)
      return progress;
   if (result != RECORD_GPU_QUEUE_OK)
      goto failed;
   if (frame.slot < 16)
      w->pending |= (uint32_t)1 << frame.slot;
   if (retire)
   {
      record_mcg_close(w, frame.ready_value);
      if (!record_mcg_release(w, frame.slot))
         goto failed;
      return 1;
   }
   if (frame.slot >= w->count || frame.keyframe
         || frame.ready_value > (uint64_t)INT_MAX + 1
         || frame.timestamp > (((uint64_t)1 << 63) - 1) / 1000)
      goto refused;
   fd = frame.ready_value ? (int)(frame.ready_value - 1) : -1;
   if (!record_mediacodec_surface_begin(w->surface))
      goto refused;
   if (!record_android_capture_gl_begin(w->capture, frame.slot, &fd, &texture))
   {
      if (fd >= 0)
         w->close_fd(w->context, fd);
      record_mcg_release(w, frame.slot);
      record_mediacodec_surface_leave(w->surface);
      goto failed;
   }
   w->pending |= (uint32_t)1 << frame.slot;
   drew = record_android_capture_draw_frame(w->draw, texture);
   fenced = record_android_capture_gl_end(w->capture, frame.slot);
   if (!drew || !fenced)
   {
      record_mediacodec_surface_leave(w->surface);
      goto failed;
   }
   if (!record_mediacodec_surface_present(w->surface, (int64_t)frame.timestamp))
      goto failed;
   return 1;
refused:
   record_mcg_close(w, frame.ready_value);
   record_mcg_release(w, frame.slot);
failed:
   w->failed = true;
   return -1;
}
int record_mediacodec_gpu_worker_step(record_mediacodec_gpu_worker_t *w)
{
   return record_mcg_service(w, false);
}
int record_mediacodec_gpu_worker_retire_step(record_mediacodec_gpu_worker_t *w)
{
   return record_mcg_service(w, true);
}
bool record_mediacodec_gpu_worker_wait(
      record_mediacodec_gpu_worker_t *w, uint64_t timeout_ns)
{
   unsigned i, slot;
   bool waited;
   if (!w || w->failed || w->context_retired || w->ended)
      return false;
   for (i = 0; i < w->count; i++)
   {
      slot = (w->next + i) % w->count;
      if (!(w->pending & ((uint32_t)1 << slot)))
         continue;
      if (!record_mediacodec_surface_begin(w->surface))
         return false;
      waited = record_android_capture_gl_wait(w->capture, slot, timeout_ns);
      return record_mediacodec_surface_leave(w->surface) && waited;
   }
   return false;
}
bool record_mediacodec_gpu_worker_idle(
      const record_mediacodec_gpu_worker_t *w)
{
   return w && !w->failed && !w->pending;
}
void record_mediacodec_gpu_worker_after_context_retired(
      record_mediacodec_gpu_worker_t *w)
{
   if (!w)
      return;
   w->failed = w->context_retired = true;
   record_android_capture_gl_after_context_retired(w->capture);
}
bool record_mediacodec_gpu_worker_free(record_mediacodec_gpu_worker_t *w)
{
   if (!w)
      return true;
   if (w->pending || (w->started && !w->ended))
      return false;
   free(w);
   return true;
}
#endif
