/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (image_transfer.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/*
 * What it implements: shared still-image and animation dispatch to
 * compiled backends, as detailed in the capability table below.
 *
 * What it does not implement: capabilities missing from an individual
 * backend; unsupported calls return that interface's failure or empty
 * result.
 */

#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include <boolean.h>

#ifdef HAVE_RPNG
#include <formats/rpng.h>
#endif
#ifdef HAVE_RJPEG
#include <formats/rjpeg.h>
#endif
#ifdef HAVE_RTGA
#include <formats/rtga.h>
#endif
#ifdef HAVE_RGIF
#include <formats/rgif.h>
#endif
#ifdef HAVE_RBMP
#include <formats/rbmp.h>
#endif
#ifdef HAVE_RWEBP
#include <formats/rwebp.h>
#endif

#ifdef HAVE_RWEBM
#include <formats/rwebm_video.h>
#endif
#ifdef HAVE_RMP4
#include <formats/rmp4_video.h>
#endif
#ifdef HAVE_RDDS
#include <formats/rdds.h>
#endif

#include <formats/image.h>
#include "image_transfer_rows.h"
#ifdef HAVE_RAVI
#include <formats/ravi.h>
#include <formats/rmpeg4_video.h>
#include <formats/image_yuv_blit.h>

typedef struct
{
   ravi_movie start, cursor;
   ravi_file *file;
   const ravi_index *table;
   unsigned packet_index, target;
   rmpeg4_video_t *decoder;
   const uint8_t *packet;
   size_t remaining;
   uint32_t *pixels;
   unsigned index, frames;
   bool argb, completed;
} avi_stream_t;

void *ravi_video_open(const char *path, size_t *charge)
{
   avi_stream_t *s = (avi_stream_t*)calloc(1, sizeof(*s));
   if (!s) return NULL;
   s->file = ravi_file_open(path, &s->table);
   if (!s->file || !(s->decoder = rmpeg4_video_init()))
   {
      ravi_file_close(s->file);
      free(s);
      return NULL;
   }
   s->start = s->table->movie;
   s->frames = s->table->videos;
   /* The audio reader holds its own copy while the mixer drains. */
   *charge = s->table->allocated + s->table->largest_packet
         + s->table->audios * sizeof(ravi_entry);
   return s;
}

uint32_t ravi_video_audio_bytes_per_second(void *stream)
{
   return ((avi_stream_t*)stream)->start.audio_bps;
}

struct data_transfer *ravi_video_audio(void *stream, const char *path)
{
   avi_stream_t *s = (avi_stream_t*)stream;
   return ravi_audio_window(s->table, path);
}

static avi_stream_t *avi_stream_open(const uint8_t *buf, size_t len)
{
   ravi_movie movie;
   avi_stream_t *s;
   const uint8_t *data;
   size_t n;
   enum ravi_packet_type type;
   if (!ravi_open(&movie, buf, len) || movie.rate < movie.scale ||
       movie.rate > 240ULL * movie.scale)
      return NULL;
   s = (avi_stream_t*)calloc(1, sizeof(*s));
   if (!s) return NULL;
   s->start = s->cursor = movie;
   while ((type = ravi_next(&movie, &data, &n)) != RAVI_END)
   {
      if (type == RAVI_ERROR) break;
      if (type == RAVI_VIDEO) s->frames++;
   }
   if (type == RAVI_END && s->frames)
      s->decoder = rmpeg4_video_init();
   if (!s->decoder)
   {
      free(s);
      return NULL;
   }
   return s;
}

static int64_t avi_time(const avi_stream_t *s, unsigned index)
{
   uint64_t ticks = (uint64_t)index * s->start.scale;
   return (ticks / s->start.rate) * 1000000000 +
      (ticks % s->start.rate) * 1000000000 / s->start.rate;
}

static const uint32_t *avi_next_frame(avi_stream_t *s, int *duration)
{
   rmpeg4_video_frame_t frame;
   unsigned w = s->start.width, h = s->start.height;
   if (!s->pixels)
      s->pixels = (uint32_t*)calloc((size_t)w * h, sizeof(uint32_t));
   if (!s->pixels || s->completed) return NULL;
   for (;;)
   {
      size_t used = 0;
      int ready;
      if (!s->remaining)
      {
         enum ravi_packet_type type = s->file
               ? ravi_file_video(s->file, s->packet_index++, &s->packet, &s->remaining)
               : ravi_next(&s->cursor, &s->packet, &s->remaining);
         if (type == RAVI_AUDIO)
         {
            s->remaining = 0;
            continue;
         }
         if (type != RAVI_VIDEO)
         {
            if (type == RAVI_END && rmpeg4_video_flush(s->decoder, &frame)) break;
            s->completed = type == RAVI_END;
            return NULL;
         }
         if (!s->remaining) goto repeat_frame;
      }
      ready = rmpeg4_video_decode(s->decoder, s->packet, s->remaining, &used, &frame);
      s->packet += used;
      s->remaining -= used;
      if (ready) break;
      if (!used) return NULL;
   }
   if (frame.width != w || frame.height != h) return NULL;
   image_yuv_420_to_rgb32(s->pixels, w, frame.y, frame.y_stride,
         frame.cb, frame.c_stride, frame.cr, frame.c_stride, 1, w, h,
         s->argb ? 0 : IMAGE_YUV_FLAG_RGBA);
repeat_frame:
   if (duration)
      *duration = (int)(avi_time(s, s->index + 1) / 1000000 -
            avi_time(s, s->index) / 1000000);
   s->index++;
   return s->pixels;
}
#endif


/* Per-type dispatch for the still/animation decode front end.  Every
 * entry point below is a switch over enum image_type_enum that forwards
 * to one of the r<fmt> backends, so a caller can drive any supported
 * format through one API and read an unsupported combination off the
 * return value instead of testing the type itself.
 *
 * Each backend sits behind its own HAVE_R<FMT> build guard.  With the
 * guard off, image_transfer_new() returns NULL for that type and the
 * rest of the entry points degrade to the unsupported answer (NULL /
 * false / 0 / no-op), so no caller needs a compile-time type list.
 *
 * Y = forwarded to the backend, . = returns the unsupported answer,
 * s = constant stub (see the notes below):
 *
 *                                   PNG JPG BMP TGA WBP DDS WBM MP4 GIF
 *   new / free / set_buf_ptr        Y   Y   Y   Y   Y   Y   Y   Y   Y
 *   start                           Y   Y   s   s   s   s   s   s   s
 *   is_valid                        Y   Y   s   s   s   s   s   s   s
 *   process                         Y   Y   Y   Y   Y   Y   Y   Y   Y
 *   process slices (returns NEXT)   Y   Y   Y   Y   Y   Y   Y   Y   .
 *   iterate                         Y   Y   .   .   .   .   .   .   .
 *   need_more                       Y   Y   .   .   .   .   .   .   .
 *   set_avail                       Y   Y   Y   Y   .   .   Y   Y   Y
 *   get_gpu_layout                  .   .   .   .   .   Y   .   .   .
 *   set_want_10bit / is_10bit       Y   .   .   .   .   .   Y   Y   .
 *   detach_anim_stream              .   .   .   .   .   .   Y   Y   .
 *   anim_* (whole buffer)           .   .   .   .   Y   .   .   .   .
 *   anim_stream_new                 Y   .   .   .   Y   .   Y   Y   Y
 *   anim_stream_new_avail           Y   .   .   .   Y   .   Y   Y   Y
 *   anim_stream_free / _get_info /
 *     _next / _rewind / _set_argb   Y   .   .   .   Y   .   Y   Y   Y
 *   anim_stream_set_avail           Y   .   .   .   Y   .   Y   Y   Y
 *   anim_stream_media_floor /
 *     _consumed                     Y   .   .   .   Y   .   Y   Y   Y
 *   anim_stream_complete_scan       .   .   .   .   .   .   Y   .   .
 *
 * The gaps, in the order a caller runs into them:
 *
 * - start / is_valid are header probes.  Only PNG and JPEG parse a
 *   header incrementally and can therefore fail before decoding; the
 *   other backends validate inside their one-shot process step, so the
 *   stubs answer true and let process() report the failure.  Each stub
 *   is behind its format's HAVE_ guard like every other case, so a
 *   type compiled out answers false here as well.
 *
 * - there are two independent slicing mechanisms here, and the matrix
 *   rows for them do not line up.  iterate() is the incremental
 *   *parse* loop - walking chunk or marker structure before any pixels
 *   exist - and only PNG and JPEG have one; need_more() tells an
 *   iterate() that stalled at the resident-byte wall apart from one
 *   that finished.  Decode-phase slicing is the separate business of
 *   process() returning IMAGE_PROCESS_NEXT until the surface is
 *   complete. Every type except GIF uses that decode-phase slicing;
 *   GIF decodes its first still image in one process() call. A false
 *   from iterate() only means there is no incremental parse interface.
 *
 * - set_avail (the still-image byte wall) is honoured by PNG and JPEG,
 *   where it surfaces as need_more(), and by TGA, WEBM and MP4, where
 *   it surfaces as IMAGE_PROCESS_WAIT out of process(), and by BMP the
 *   same way. GIF waits the same way, but for the whole file: it
 *   decodes its first image in one process() call once it is all in.  WEBP and DDS have no partial-buffer decode and must be
 *   handed fully resident data: a WEBP still is a VP8 keyframe, which
 *   cannot be decoded in part at all.
 *
 * - 10-bit output is a property of the source, not of this layer: PNG
 *   (from 16-bit-per-channel RGB) and the two video types (from 10-bit
 *   HDR) can pack XRGB2101010.  JPEG is 8-bit by construction; BMP,
 *   TGA, WEBP and DDS are not wired for it.
 *
 * - get_gpu_layout is DDS only, and only for part of it - see
 *   rdds_get_gpu_layout() for the payloads it declines and hands back
 *   to the CPU decode path.
 *
 * - animation splits two ways.  Animated WEBP is the only type with
 *   the whole-buffer anim_* handle (decode everything, then index
 *   frames); APNG, GIF, animated WEBP, WEBM and MP4 all have the streaming
 *   form, and all five have the partial open (anim_stream_new_avail),
 *   the byte wall (anim_stream_set_avail) and the byte cursor
 *   (media_floor / consumed), so all five can be windowed.  APNG and
 *   WEBP index frames and can also name the next frame's byte span
 *   (next_span) for a feeder; GIF also supplies next_span. WEBM names a
 *   blocked complete element, and MP4 names its next packet. Only WEBM
 *   and MP4 can be adopted
 *   from a still whose read is still in flight (detach_anim_stream).
 *   complete_scan() is WEBM only because
 *   only its timestamp pre-scan can be truncated by the wall.
 *
 * Deliberately not dispatched here:
 *
 * - Encoding.  rpng_save_image_*() and rbmp_save_image() are called
 *   directly by their users; there is no image_transfer_save().
 *
 * - Type sniffing.  image_texture_get_type() derives the enum from the
 *   path extension; nothing here inspects magic bytes.
 *
 * - The pre-decode readiness probes (rpng_header_ready,
 *   rjpeg_header_ready, rwebp_still_ready, rpng_is_apng).  They take a
 *   raw buffer rather than a handle, so tasks/task_image.c calls them
 *   before there is anything to dispatch on.
 *
 * - Format-specific side channels with no cross-type meaning, such as
 *   rpng_get_hdr_metadata() and the player-grade MP4 controls
 *   (rmp4_video_stream_seek_ms / _skip / _render / _span_ms), which
 *   exist for the WEBM core - it holds the concrete stream type and
 *   does not need this layer.
 */

void image_transfer_free(void *data, enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         rtga_free((rtga_t*)data);
#endif
         break;
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_free((rgif_t*)data);
#endif
         break;
      case IMAGE_TYPE_PNG:
         {
#ifdef HAVE_RPNG
            rpng_t *rpng = (rpng_t*)data;
            if (rpng)
               rpng_free(rpng);
#endif
         }
         break;
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         rjpeg_free((rjpeg_t*)data);
#endif
         break;
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         rbmp_free((rbmp_t*)data);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_free((rwebp_t*)data);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_free((rwebm_video_t*)data);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_free((rmp4_video_t*)data);
#endif
         break;
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         rdds_free((rdds_t*)data);
#endif
         break;
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }
}

void *image_transfer_new(enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         return rjpeg_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         return rtga_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_new();
#else
         break;
#endif
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         return rbmp_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_alloc();
#else
         break;
#endif
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         return rdds_alloc();
#else
         break;
#endif
      default:
         break;
   }

   return NULL;
}

void *image_transfer_set_rows(void *data, enum image_type_enum type,
      bool (*size)(void *user, unsigned width, unsigned height),
      void (*done)(void *user, unsigned y, const uint8_t *px),
      void *user)
{
   union image_transfer_rows *hooks;
   if (!data || !(hooks = (union image_transfer_rows*)malloc(sizeof(*hooks))))
      return NULL;
   if (image_transfer_bind_rows(hooks, data, type, size, done, user))
      return hooks;
   free(hooks);
   return NULL;
}

bool image_transfer_start(void *data, enum image_type_enum type)
{

   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         if (!rpng_start((rpng_t*)data))
            break;
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         if (!rjpeg_start((rjpeg_t*)data))
            break;
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }

   return false;
}

bool image_transfer_is_valid(
      void *data,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_is_valid((rpng_t*)data);
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         return rjpeg_is_valid((rjpeg_t*)data);
#else
         break;
#endif
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }

   return false;
}

void image_transfer_set_buffer_ptr(
      void *data,
      enum image_type_enum type,
      void *ptr,
      size_t len)
{
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_set_buf_ptr((rpng_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         rjpeg_set_buf_ptr((rjpeg_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         rtga_set_buf_ptr((rtga_t*)data, (uint8_t*)ptr);
#endif
         break;
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_set_buf_ptr((rgif_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         rbmp_set_buf_ptr((rbmp_t*)data, (uint8_t*)ptr);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_set_buf_ptr((rwebp_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_set_buf_ptr((rwebm_video_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_set_buf_ptr((rmp4_video_t*)data, (uint8_t*)ptr, len);
#endif
         break;
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         rdds_set_buf_ptr((rdds_t*)data, (uint8_t*)ptr);
#endif
         break;
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }
}

int image_transfer_process(
      void *data,
      enum image_type_enum type,
      uint32_t **buf, size_t len,
      unsigned *width, unsigned *height,
      bool supports_rgba)
{
   int ret = 0;

   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         ret = rpng_process_image(
               (rpng_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         ret = rjpeg_process_image((rjpeg_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         ret = rtga_process_image((rtga_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         ret = rgif_process_image((rgif_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         ret = rbmp_process_image((rbmp_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         ret = rwebp_process_image((rwebp_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         ret = rwebm_video_process_image((rwebm_video_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         ret = rmp4_video_process_image((rmp4_video_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         ret = rdds_process_image((rdds_t*)data,
               (void**)buf, len, width, height, supports_rgba);
         break;
#else
         break;
#endif
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }

   return ret;
}

bool image_transfer_get_gpu_layout(
      void *data,
      enum image_type_enum type,
      size_t len,
      struct image_gpu_layout *out)
{
   switch (type)
   {
      case IMAGE_TYPE_DDS:
#ifdef HAVE_RDDS
         return rdds_get_gpu_layout((rdds_t*)data, len, out);
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

/* Ask a decoder to emit packed XRGB2101010 instead of 8-bit RGBA.
 * Honoured by PNG (16-bit-per-channel RGB sources) and by the two video
 * types (10-bit HDR sources); a no-op for every other type, and for an
 * 8-bit source of an honouring type. */
void image_transfer_set_want_10bit(void *data, enum image_type_enum type,
      int want)
{
   switch (type)
   {
#ifdef HAVE_RPNG
      case IMAGE_TYPE_PNG:
         rpng_set_want_10bit((rpng_t*)data, want);
         break;
#endif
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         rwebm_video_set_want_10bit((rwebm_video_t*)data, want);
         break;
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         rmp4_video_set_want_10bit((rmp4_video_t*)data, want);
         break;
#endif
      default:
         break;
   }
}


/* Ask a video still for linear scRGB half floats from an HDR (PQ or
 * HLG) source, 8 bytes a pixel in the frame process hands out; a no-op
 * for every other type, and for an SDR source of these. */
void image_transfer_set_want_fp16(void *data, enum image_type_enum type,
      bool want)
{
   switch (type)
   {
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         rwebm_video_set_want_fp16((rwebm_video_t*)data, want);
         break;
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         rmp4_video_set_want_fp16((rmp4_video_t*)data, want);
         break;
#endif
      default:
         break;
   }
}

/* Whether the last processed frame came out as half floats. */
bool image_transfer_is_fp16(void *data, enum image_type_enum type)
{
   switch (type)
   {
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         return rwebm_video_is_fp16((const rwebm_video_t*)data);
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         return rmp4_video_is_fp16((const rmp4_video_t*)data);
#endif
      default:
         break;
   }
   return false;
}

/* Report whether the last processed frame was actually written as
 * packed XRGB2101010 rather than 8-bit RGBA, i.e. 10-bit was requested
 * and the source could supply it.  False for every type that cannot
 * produce it - see image_transfer_set_want_10bit above. */
bool image_transfer_is_10bit(void *data, enum image_type_enum type)
{
   switch (type)
   {
#ifdef HAVE_RPNG
      case IMAGE_TYPE_PNG:
         return rpng_is_10bit((const rpng_t*)data);
#endif
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         return rwebm_video_is_10bit((const rwebm_video_t*)data);
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         return rmp4_video_is_10bit((const rmp4_video_t*)data);
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_need_more(void *data, enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_need_more((const rpng_t*)data);
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         return rjpeg_need_more((const rjpeg_t*)data);
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_iterate(void *data, enum image_type_enum type)
{

   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         if (!rpng_iterate_image((rpng_t*)data))
            break;
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         if (!rjpeg_iterate_image((rjpeg_t*)data))
            break;
         return true;
#else
         break;
#endif
      /* One-shot decoders: nothing to iterate, the whole image is
       * produced by image_transfer_process(). */
      case IMAGE_TYPE_TGA:
      case IMAGE_TYPE_BMP:
      case IMAGE_TYPE_WEBP:
      case IMAGE_TYPE_DDS:
      case IMAGE_TYPE_WEBM:
      case IMAGE_TYPE_MP4:
      case IMAGE_TYPE_GIF:
      case IMAGE_TYPE_AVI: /* Animation stream only. */
      case IMAGE_TYPE_PDF: /* File-backed document pages are rendered by rpdf. */
      case IMAGE_TYPE_NONE:
         break;
   }

   return false;
}

void image_transfer_set_rgba(void *data, enum image_type_enum type,
      bool rgba)
{
   switch (type)
   {
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         rjpeg_set_out_rgba((rjpeg_t*)data, rgba);
#endif
         break;
      default:
         /* Only the JPEG decoder emits final pixels during the
          * transfer phase; the others take the order at process
          * time. */
         break;
   }
}

void image_transfer_set_avail(void *data, enum image_type_enum type,
      size_t avail)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_set_avail((rwebp_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_set_avail((rpng_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_JPEG:
#ifdef HAVE_RJPEG
         rjpeg_set_avail((rjpeg_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_TGA:
#ifdef HAVE_RTGA
         rtga_set_avail((rtga_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_set_avail((rgif_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_BMP:
#ifdef HAVE_RBMP
         rbmp_set_avail((rbmp_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_set_avail((rwebm_video_t*)data, avail);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_set_avail((rmp4_video_t*)data, avail);
#endif
         break;
      default:
         break;
   }
}

void image_transfer_anim_stream_set_avail(void *stream,
      enum image_type_enum type, size_t avail)
{
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_anim_set_avail((rgif_anim_t*)stream, avail);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_apng_stream_set_avail((rpng_apng_stream_t*)stream, avail);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_set_avail((rwebp_anim_stream_t*)stream, avail);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_set_avail((rwebm_video_stream_t*)stream,
               avail);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_set_avail((rmp4_video_stream_t*)stream,
               avail);
#endif
         break;
      default:
         break;
   }
}

size_t image_transfer_anim_stream_media_floor(void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_media_floor((const rgif_anim_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_media_floor(
               (const rpng_apng_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_media_floor(
               (const rwebp_anim_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_media_floor(
               (rwebm_video_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_media_floor(
               (rmp4_video_stream_t*)stream);
#else
         break;
#endif
      default:
         break;
   }
   return 0;
}

int64_t image_transfer_anim_stream_duration_ns(void *stream,
      enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      return avi_time(s, s->frames);
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_duration_ns(
               (rwebm_video_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_duration_ns(
               (rmp4_video_stream_t*)stream);
#else
         break;
#endif
      default:
         break;
   }
   return 0;
}

size_t image_transfer_anim_stream_consumed(void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_consumed((const rgif_anim_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_consumed(
               (const rpng_apng_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_consumed(
               (const rwebp_anim_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_consumed(
               (rwebm_video_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_consumed(
               (rmp4_video_stream_t*)stream);
#else
         break;
#endif
      default:
         break;
   }
   return 0;
}

size_t image_transfer_anim_stream_feed_frontier(void *stream, enum image_type_enum type)
{
#ifdef HAVE_RPNG
   if (type == IMAGE_TYPE_PNG)
      return rpng_apng_stream_feed_frontier((rpng_apng_stream_t*)stream);
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_feed_frontier((rwebm_video_stream_t*)stream);
#endif
   return image_transfer_anim_stream_consumed(stream, type);
}

void image_transfer_anim_stream_pin_span(void *stream, enum image_type_enum type,
      size_t *lo, size_t *hi)
{
   if (lo) *lo = 0;
   if (hi) *hi = 0;
   if (!lo || !hi) return;
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      rwebm_video_stream_pin_span((rwebm_video_stream_t*)stream, lo, hi);
#endif
   (void)stream; (void)type;
}

int image_transfer_anim_stream_seek_span(void *stream,
      enum image_type_enum type, size_t *lo, size_t *hi)
{
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_seek_span((rwebm_video_stream_t*)stream, lo, hi);
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_seek_span((rmp4_video_stream_t*)stream, lo, hi);
#endif
   (void)stream; (void)type; (void)lo; (void)hi;
   return 0;
}

void image_transfer_anim_stream_next_span(void *stream,
      enum image_type_enum type, size_t *lo, size_t *hi)
{
   if (lo)
      *lo = 0;
   if (hi)
      *hi = 0;
   switch (type)
   {
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_read_span((rmp4_video_stream_t*)stream, lo, hi);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_read_span((rwebm_video_stream_t*)stream, lo, hi);
#endif
         break;
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_anim_next_span((const rgif_anim_t*)stream, lo, hi);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_apng_stream_next_span((const rpng_apng_stream_t*)stream,
               lo, hi);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_next_span((const rwebp_anim_stream_t*)stream,
               lo, hi);
#endif
         break;
      default:
         break;
   }
}

void image_transfer_anim_stream_complete_scan(void *stream,
      enum image_type_enum type, const void *buf, size_t len){
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_complete_scan((rwebm_video_stream_t*)stream,
               (const uint8_t*)buf, len);
#endif
         break;
      case IMAGE_TYPE_MP4:
         /* The MP4 pre-scan reads the moov sample tables, which need
          * no media bytes: it is never truncated by the wall. */
         break;
      default:
         break;
   }
}

void *image_transfer_anim_stream_h265(void *stream, enum image_type_enum type)
{
#ifdef HAVE_RWEBM
   if (stream && type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_h265((rwebm_video_stream_t*)stream);
#endif
#ifdef HAVE_RMP4
   if (stream && type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_h265((rmp4_video_stream_t*)stream);
#endif
   (void)stream; (void)type;
   return NULL;
}

void *image_transfer_anim_stream_h264(void *stream, enum image_type_enum type)
{
#ifdef HAVE_RWEBM
   if (stream && type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_h264((rwebm_video_stream_t*)stream);
#endif
#ifdef HAVE_RMP4
   if (stream && type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_h264((rmp4_video_stream_t*)stream);
#endif
   (void)stream; (void)type;
   return NULL;
}

void image_transfer_anim_stream_set_catchup(void *stream,
      enum image_type_enum type, int behind)
{
   if (!stream)
      return;
   switch (type)
   {
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         rmp4_video_stream_set_catchup((rmp4_video_stream_t*)stream, behind);
         break;
#endif
      default:
         /* WEBM (VP8/VP9), APNG, WEBP: every frame here is a
          * reference for the next, so there is nothing to drop. */
         (void)behind;
         break;
   }
}

bool image_transfer_anim_stream_set_hw(void *stream,
      enum image_type_enum type, bool enable)
{
   if (!stream)
      return false;
   switch (type)
   {
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         return rwebm_video_stream_set_hw((rwebm_video_stream_t*)stream,
               enable ? 1 : 0) != 0;
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         return rmp4_video_stream_set_hw((rmp4_video_stream_t*)stream,
               enable ? 1 : 0) != 0;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_stop_hw(void *stream, enum image_type_enum type)
{
   if (!stream)
      return false;
   switch (type)
   {
#ifdef HAVE_RWEBM
   case IMAGE_TYPE_WEBM:
      rwebm_video_stream_stop_hw((rwebm_video_stream_t *)stream);
      return !rwebm_video_stream_set_hw((rwebm_video_stream_t *)stream, 0);
#endif
#ifdef HAVE_RMP4
   case IMAGE_TYPE_MP4:
      rmp4_video_stream_stop_hw((rmp4_video_stream_t *)stream);
      return !rmp4_video_stream_set_hw((rmp4_video_stream_t *)stream, 0);
#endif
   default:
      break;
   }
   return false;
}

bool image_transfer_anim_stream_hw_frame(void *stream,
      enum image_type_enum type, video_hw_frame_t *out)
{
   if (!stream)
      return false;
   switch (type)
   {
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         return rwebm_video_stream_hw_frame((rwebm_video_stream_t*)stream, out) != 0;
#endif
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         return rmp4_video_stream_hw_frame((rmp4_video_stream_t*)stream,
               out) != 0;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_set_output_stride(void *stream,
      enum image_type_enum type, uint32_t *out, unsigned stride)
{
   switch (type)
   {
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_set_output_stride(
               (rpng_apng_stream_t*)stream, out, stride);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_set_output_stride(
               (rwebp_anim_stream_t*)stream, out, stride);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_set_output_stride(
               (rwebm_video_stream_t*)stream, out, stride) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_set_output_stride(
               (rmp4_video_stream_t*)stream, out, stride) != 0;
#else
         break;
#endif
      default:
         /* Other animations compose on a persistent canvas. */
         break;
   }
   return false;
}

/* Only the video streams decode planes; APNG and WEBP compose RGB. */
bool image_transfer_anim_stream_can_planar(const void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_can_planar(
               (const rwebm_video_stream_t*)stream) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_can_planar(
               (const rmp4_video_stream_t*)stream) != 0;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_set_planar(void *stream,
      enum image_type_enum type, bool planar)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_set_planar(
               (rwebm_video_stream_t*)stream, planar) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_set_planar(
               (rmp4_video_stream_t*)stream, planar) != 0;
#else
         break;
#endif
      default:
         break;
   }
   return !planar;
}

bool image_transfer_anim_stream_borrow_planar(
      void *stream, enum image_type_enum type, bool strided)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_set_planar(
               (rwebm_video_stream_t*)stream, strided ? 2 : 3) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_set_planar(
               (rmp4_video_stream_t*)stream, strided ? 2 : 3) != 0;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_retain_pixels(void *stream,
      enum image_type_enum type, void **owner, void (**release)(void*))
{
   (void)stream; (void)type;
   if (!owner || !release) return false;
#ifdef HAVE_RWEBP
   if (type == IMAGE_TYPE_WEBP)
   {
      void *pixels = rwebp_anim_stream_take_pixels((rwebp_anim_stream_t*)stream);
      if (!pixels) return false;
      *owner = pixels;
      *release = free;
      return true;
   }
#endif
   return false;
}

bool image_transfer_anim_stream_retain_planar(const void *stream,
      enum image_type_enum type, void **owner, void (**release)(void*))
{
   (void)stream; (void)type; (void)owner; (void)release;
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_retain_planar(
            (const rwebm_video_stream_t*)stream, owner, release);
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_retain_planar(
            (const rmp4_video_stream_t*)stream, owner, release);
#endif
   return false;
}

const struct texture_planar *image_transfer_anim_stream_borrowed_planar(
      const void *stream, enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_borrowed_planar(
               (const rwebm_video_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_borrowed_planar(
               (const rmp4_video_stream_t*)stream);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

unsigned image_transfer_anim_stream_planar_yuv(const void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_planar_yuv(
               (const rwebm_video_stream_t*)stream);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_planar_yuv(
               (const rmp4_video_stream_t*)stream);
#else
         break;
#endif
      default:
         break;
   }
   return 0;
}

bool image_transfer_anim_stream_set_output(void *stream,
      enum image_type_enum type, uint32_t *out)
{
   return image_transfer_anim_stream_set_output_stride(stream, type, out, 0);
}

/* The video streams give an HDR source as linear scRGB half floats
 * into the caller's frame; nothing else has a source that is HDR. */
void image_transfer_anim_stream_set_want_fp16(void *stream,
      enum image_type_enum type, bool want)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_set_want_fp16((rwebm_video_stream_t*)stream,
               want);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_set_want_fp16((rmp4_video_stream_t*)stream,
               want);
#endif
         break;
      default:
         break;
   }
}

bool image_transfer_anim_stream_is_fp16(const void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_is_fp16(
               (const rwebm_video_stream_t*)stream) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_is_fp16(
               (const rmp4_video_stream_t*)stream) != 0;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_is_hdr(const void *stream,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_is_hdr(
               (const rwebm_video_stream_t*)stream) != 0;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_is_hdr(
               (const rmp4_video_stream_t*)stream) != 0;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_set_blit_pool(void *stream,
      enum image_type_enum type, void *pool, unsigned bands)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_set_blit_pool((rwebm_video_stream_t*)stream,
               pool, bands);
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_set_blit_pool((rmp4_video_stream_t*)stream,
               pool, bands);
         return true;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

bool image_transfer_anim_stream_set_argb(void *stream,
      enum image_type_enum type, int argb)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      ((avi_stream_t*)stream)->argb = argb != 0;
      return true;
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_set_argb((rgif_anim_t*)stream, argb);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_set_argb((rpng_apng_stream_t*)stream, argb);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_set_argb((rwebp_anim_stream_t*)stream, argb);
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_set_argb((rwebm_video_stream_t*)stream, argb);
         return true;
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_set_argb((rmp4_video_stream_t*)stream, argb);
         return true;
#else
         break;
#endif
      default:
         break;
   }
   return false;
}

void *image_transfer_detach_anim_stream(void *data,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_detach_stream((rwebm_video_t*)data);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_detach_stream((rmp4_video_t*)data);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

/* ===== Animation ===== *
 * Animated WEBP is the only type with the whole-buffer form directly
 * below; APNG, GIF, animated WEBP, WEBM and MP4 all have the streaming form
 * further down.  Both sets return NULL / false / 0 for every other
 * image type, so callers may attempt animation unconditionally and
 * fall back to the still-image path. */

void *image_transfer_anim_new(void *buf, size_t len,
      enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_decode((const uint8_t*)buf, len);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

void image_transfer_anim_free(void *anim, enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_free((rwebp_anim_t*)anim);
#endif
         break;
      default:
         break;
   }
}

int image_transfer_anim_num_frames(void *anim, enum image_type_enum type)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_num_frames((const rwebp_anim_t*)anim);
#else
         break;
#endif
      default:
         break;
   }
   return 0;
}

void image_transfer_anim_get_info(void *anim, enum image_type_enum type,
      unsigned *width, unsigned *height, int *loop_count)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_get_info((const rwebp_anim_t*)anim,
               width, height, loop_count);
#endif
         break;
      default:
         break;
   }
}

const uint32_t *image_transfer_anim_get_frame(void *anim,
      enum image_type_enum type, int index, int *duration_ms)
{
   switch (type)
   {
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_get_frame((const rwebp_anim_t*)anim,
               index, duration_ms);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

/* ---- Streaming animation ---- */

void *image_transfer_anim_stream_new(void *buf, size_t len,
      enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      return avi_stream_open((const uint8_t*)buf, len);
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_open_avail((const uint8_t*)buf, len, len, NULL);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         /* APNG: returns NULL for a still PNG, which the caller reads
          * as "not animated" and keeps its static path. */
         return rpng_apng_stream_open((const uint8_t*)buf, len);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_open((const uint8_t*)buf, len);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_open((const uint8_t*)buf, len);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_open((const uint8_t*)buf, len);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

void *image_transfer_anim_stream_new_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      if (need_more) *need_more = avail < len;
      if (need_lo) *need_lo = 0;
      if (need_hi) *need_hi = len;
      return avail < len ? NULL : avi_stream_open((const uint8_t*)buf, len);
   }
#endif
   if (need_more)
      *need_more = 0;
   if (need_lo)
      *need_lo = 0;
   if (need_hi)
      *need_hi = 0;
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_open_avail((const uint8_t*)buf, len, avail, need_more);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_open_avail((const uint8_t*)buf, len,
               avail, need_more);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_open_avail((const uint8_t*)buf, len,
               avail, need_more);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_open_avail((const uint8_t*)buf, len,
               avail, need_more, need_lo, need_hi);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_open_avail((const uint8_t*)buf, len,
               avail, need_more);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

static void *image_transfer_anim_stream_new_hw_internal(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi, bool deferred)
{
   int more = 0;
   void *stream = image_transfer_anim_stream_new_avail(buf, len, avail,
         type, &more, need_lo, need_hi);
   (void)deferred;
   if (need_more)
      *need_more = more;
   if (stream || more)
      return stream;
#if defined(HAVE_RMP4) && defined(HAVE_RAV1)
   if (type == IMAGE_TYPE_MP4)
   {
      rmp4_video_stream_t *mp4 = rmp4_video_stream_open_hw_avail(
            (const uint8_t*)buf, len, avail, need_more, need_lo, need_hi);
      if (mp4 && !deferred && !rmp4_video_stream_set_hw(mp4, 1))
      {
         rmp4_video_stream_close(mp4);
         return NULL;
      }
      return mp4;
   }
#endif
#if defined(HAVE_RWEBM) && defined(HAVE_RAV1)
   if (type == IMAGE_TYPE_WEBM)
   {
      rwebm_video_stream_t *webm = rwebm_video_stream_open_hw_avail(
            (const uint8_t*)buf, len, avail, need_more);
      if (webm && !deferred && !rwebm_video_stream_set_hw(webm, 1))
      {
         rwebm_video_stream_close(webm);
         return NULL;
      }
      return webm;
   }
#endif
   return NULL;
}

void *image_transfer_anim_stream_new_hw_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi)
{
   return image_transfer_anim_stream_new_hw_internal(buf, len, avail, type,
         need_more, need_lo, need_hi, false);
}

void *image_transfer_anim_stream_new_hw_deferred_avail(void *buf, size_t len,
      size_t avail, enum image_type_enum type, int *need_more,
      size_t *need_lo, size_t *need_hi)
{
   return image_transfer_anim_stream_new_hw_internal(buf, len, avail, type,
         need_more, need_lo, need_hi, true);
}

bool image_transfer_anim_stream_waiting(const void *stream,
      enum image_type_enum type)
{
#ifdef HAVE_RPNG
   if (type == IMAGE_TYPE_PNG)
      return rpng_apng_stream_waiting((const rpng_apng_stream_t*)stream);
#endif
#ifdef HAVE_RWEBP
   if (type == IMAGE_TYPE_WEBP)
      return rwebp_anim_stream_waiting((const rwebp_anim_stream_t*)stream);
#endif
#ifdef HAVE_RGIF
   if (type == IMAGE_TYPE_GIF)
      return rgif_anim_waiting((const rgif_anim_t*)stream);
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_waiting((const rwebm_video_stream_t*)stream) != 0;
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_waiting((const rmp4_video_stream_t*)stream) != 0;
#endif
   (void)stream;
   (void)type;
   return false;
}

void image_transfer_anim_stream_free(void *stream,
      enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      if (!s) return;
      ravi_file_close(s->file);
      rmpeg4_video_free(s->decoder);
      free(s->pixels);
      free(s);
      return;
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_anim_close((rgif_anim_t*)stream);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_apng_stream_close((rpng_apng_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_close((rwebp_anim_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_close((rwebm_video_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_close((rmp4_video_stream_t*)stream);
#endif
         break;
      default:
         break;
   }
}

void image_transfer_anim_stream_get_info(void *stream,
      enum image_type_enum type,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      if (width) *width = s->start.width;
      if (height) *height = s->start.height;
      if (num_frames) *num_frames = (int)s->frames;
      if (loop_count) *loop_count = 1;
      return;
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_anim_get_info((const rgif_anim_t*)stream, width, height, num_frames, loop_count);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_apng_stream_get_info((const rpng_apng_stream_t*)stream,
               width, height, num_frames, loop_count);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_get_info((const rwebp_anim_stream_t*)stream,
               width, height, num_frames, loop_count);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_get_info((const rwebm_video_stream_t*)stream,
               width, height, num_frames, loop_count);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_get_info((const rmp4_video_stream_t*)stream,
               width, height, num_frames, loop_count);
#endif
         break;
      default:
         break;
   }
}

const uint32_t *image_transfer_anim_stream_next(void *stream,
      enum image_type_enum type, int *duration_ms)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      return avi_next_frame((avi_stream_t*)stream, duration_ms);
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         return rgif_anim_next((rgif_anim_t*)stream, duration_ms);
#else
         break;
#endif
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         return rpng_apng_stream_next((rpng_apng_stream_t*)stream,
               duration_ms);
#else
         break;
#endif
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         return rwebp_anim_stream_next((rwebp_anim_stream_t*)stream,
               duration_ms);
#else
         break;
#endif
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         return rwebm_video_stream_next((rwebm_video_stream_t*)stream,
               duration_ms);
#else
         break;
#endif
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         return rmp4_video_stream_next((rmp4_video_stream_t*)stream,
               duration_ms);
#else
         break;
#endif
      default:
         break;
   }
   return NULL;
}

int64_t image_transfer_anim_stream_start_ns(void *stream, enum image_type_enum type)
{
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_start_ns((rwebm_video_stream_t*)stream);
#endif
   (void)stream; (void)type;
   return 0;
}

int64_t image_transfer_anim_stream_frame_time_ns(void *stream, enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      return avi_time(s, s->index ? s->index - 1 : 0);
   }
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_frame_time_ns((rwebm_video_stream_t*)stream);
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_frame_time_ns((rmp4_video_stream_t*)stream);
#endif
   (void)stream; (void)type;
   return -1;
}

bool image_transfer_anim_stream_audio_track(const void *stream,
      enum image_type_enum type, unsigned ordinal, video_audio_track_t *out)
{
   if (!out) return false;
   memset(out, 0, sizeof(*out));
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_audio_track((const rmp4_video_stream_t*)stream,
            ordinal, out);
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_audio_track((const rwebm_video_stream_t*)stream,
            ordinal, out);
#endif
   (void)stream; (void)type; (void)ordinal;
   return false;
}

bool image_transfer_anim_stream_seekable(void *stream, enum image_type_enum type)
{
   if (!stream) return false;
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI) return ((avi_stream_t*)stream)->file != NULL;
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4) return true;
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_seekable((rwebm_video_stream_t*)stream) != 0;
#endif
   (void)type;
   return false;
}

bool image_transfer_anim_stream_seek_begin(void *stream,
      enum image_type_enum type, int64_t target_us)
{
#if defined(HAVE_RMP4) || defined(HAVE_RWEBM) || defined(HAVE_RAVI)
   const int64_t maximum = (int64_t)((~(uint64_t)0) >> 1);
   if (target_us < 0) target_us = 0;
   if (target_us > maximum / 1000) target_us = maximum / 1000;
#endif
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      unsigned lo = 0, hi;
      if (!s || !s->file) return false;
      hi = s->frames;
      while (hi - lo > 1)
      {
         unsigned mid = lo + (hi - lo) / 2;
         if (avi_time(s, mid) / 1000 <= target_us) lo = mid;
         else hi = mid;
      }
      s->target = lo;
      while (lo && !s->table->video[lo].key) lo--;
      /* Some files carry their VOL only in the first packet. */
      if (lo && !rmpeg4_video_has_vol(s->decoder) && !avi_next_frame(s, NULL))
         return false;
      rmpeg4_video_reset(s->decoder);
      s->index = s->packet_index = lo;
      s->remaining = 0;
      s->completed = false;
      return true;
   }
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_seek_movie_begin_ns((rmp4_video_stream_t*)stream,
            target_us * 1000) != 0;
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_seek_movie_begin_ns((rwebm_video_stream_t*)stream,
            target_us * 1000) != 0;
#endif
   (void)stream; (void)type; (void)target_us;
   return false;
}

int image_transfer_anim_stream_seek_step(void *stream,
      enum image_type_enum type, int64_t *position_us)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      if (!s || !s->file) return -1;
      if (s->index < s->target)
         return avi_next_frame(s, NULL) ? 0 : -1;
      if (position_us) *position_us = avi_time(s, s->index) / 1000;
      return 1;
   }
#endif
#ifdef HAVE_RMP4
   if (type == IMAGE_TYPE_MP4)
      return rmp4_video_stream_seek_movie_step((rmp4_video_stream_t*)stream, position_us);
#endif
#ifdef HAVE_RWEBM
   if (type == IMAGE_TYPE_WEBM)
      return rwebm_video_stream_seek_movie_step((rwebm_video_stream_t*)stream, position_us);
#endif
   (void)stream; (void)type;
   if (position_us) *position_us = 0;
   return -1;
}

bool image_transfer_anim_stream_completed(const void *stream,
      enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      return stream && ((const avi_stream_t*)stream)->completed;
   }
#endif
   if (!stream) return false;
   switch (type)
   {
#ifdef HAVE_RMP4
      case IMAGE_TYPE_MP4:
         return rmp4_video_stream_completed((const rmp4_video_stream_t*)stream) != 0;
#endif
#ifdef HAVE_RWEBM
      case IMAGE_TYPE_WEBM:
         return rwebm_video_stream_completed((const rwebm_video_stream_t*)stream) != 0;
#endif
      default:
         break;
   }
   return false;
}

void image_transfer_anim_stream_rewind(void *stream,
      enum image_type_enum type)
{
#ifdef HAVE_RAVI
   if (type == IMAGE_TYPE_AVI)
   {
      avi_stream_t *s = (avi_stream_t*)stream;
      rmpeg4_video_reset(s->decoder);
      s->cursor = s->start;
      s->packet_index = s->target = 0;
      s->remaining = s->index = 0;
      s->completed = false;
      return;
   }
#endif
   switch (type)
   {
      case IMAGE_TYPE_GIF:
#ifdef HAVE_RGIF
         rgif_anim_rewind((rgif_anim_t*)stream);
#endif
         break;
      case IMAGE_TYPE_PNG:
#ifdef HAVE_RPNG
         rpng_apng_stream_rewind((rpng_apng_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_WEBP:
#ifdef HAVE_RWEBP
         rwebp_anim_stream_rewind((rwebp_anim_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_WEBM:
#ifdef HAVE_RWEBM
         rwebm_video_stream_rewind((rwebm_video_stream_t*)stream);
#endif
         break;
      case IMAGE_TYPE_MP4:
#ifdef HAVE_RMP4
         rmp4_video_stream_rewind((rmp4_video_stream_t*)stream);
#endif
         break;
      default:
         break;
   }
}
