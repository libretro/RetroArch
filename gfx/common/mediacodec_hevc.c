/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rh265.h>

#include "mediacodec_hevc_backend.h"
#if !defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_DECODER)
#include "android_image_ndk.h"
#endif
#if (!defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
#include "mediacodec_frame_export.h"
#include "mediacodec_retire.h"
#include <formats/image.h>
#include <rthreads/retro_eventcount.h>
#include <pthread.h>
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define MEDIACODEC_HEVC_ONLY and a
 * MEDIACODEC_HEVC_WITH_<piece> per piece wanted, of
 * DECODER, BACKEND. */

#if !defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_DECODER)
struct mediacodec_hevc_decoder
{
   mediacodec_session_t *session;
   android_image_queue_t *images;
   mediacodec_hevc_import_t importer;
   rh265_video_params_t params;
   rh265_video_color_t color;
   mediacodec_output_format_t format;
   android_image_view_t image[32];
   uint64_t tag[32], last_tag;
   uint8_t *packet;
   unsigned slots, capacity;
   uint32_t rendered;
   int failed, eos, output_eos, closed, pending_image;
};
#endif

#if (!defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
typedef struct mediacodec_hevc_backend_context
{
   mediacodec_hevc_backend_t *backend;
   mediacodec_frame_exporter_t *exporter;
   retro_eventcount_t wake;
   retro_atomic_int_t state, refs;
   mediacodec_hevc_decoder_t *retired;
} mediacodec_hevc_backend_context_t;
#endif

#if !defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_DECODER)
#define MEDIACODEC_PACKET_MAX (64u * 1024u * 1024u)
static int mediacodec_hevc_packet_overlap(
      const void *a, size_t na, const void *b, size_t nb)
{
   uintptr_t x = (uintptr_t)a, y = (uintptr_t)b;
   if (na > (uintptr_t)-1 - x || nb > (uintptr_t)-1 - y)
      return 1;
   return x < y + nb && y < x + na;
}
static int mediacodec_hevc_packet_pack(const rh265_nal_t *nals, unsigned count,
      int parameter_sets, int type, int temporal, size_t coded, uint8_t *out,
      size_t capacity, size_t *needed)
{
   size_t total = 0, bytes = 0, offset = 0;
   unsigned i;
   if (!needed)
      return -1;
   *needed = 0;
   if (!nals || !count || (!out && capacity))
      return -1;
   for (i = 0; i < count; i++)
   {
      const rh265_nal_t *nal = &nals[i];
      unsigned nal_type;
      if (!nal->data || nal->size < 3 || nal->size > MEDIACODEC_PACKET_MAX - 4
            || (parameter_sets && nal->size > 65536))
         return -1;
      nal_type = (nal->data[0] >> 1) & 63;
      if ((nal->data[0] & 0x81) || (nal->data[1] >> 3) || !(nal->data[1] & 7))
         return -1;
      if (parameter_sets)
      {
         if (nal_type != 32 + i || (nal->data[1] & 7) != 1)
            return -1;
      }
      else if (!(nal_type <= 9 || (nal_type >= 16 && nal_type <= 21))
            || (int)nal_type != type || (int)(nal->data[1] & 7) - 1 != temporal)
         return -1;
      if (total > MEDIACODEC_PACKET_MAX - 4 - nal->size)
         return -1;
      total += 4 + nal->size;
      bytes += nal->size;
   }
   if (!parameter_sets && bytes != coded)
      return -1;
   if (!out || capacity < total)
   {
      *needed = total;
      return 0;
   }
   /* Each accepted NAL contributes at least seven bytes to the 64 MiB
    * bound, so descriptor byte multiplication also fits 32-bit size_t. */
   if (mediacodec_hevc_packet_overlap(
             out, total, nals, (size_t)count * sizeof(*nals)))
      return -1;
   for (i = 0; i < count; i++)
      if (mediacodec_hevc_packet_overlap(
                out, total, nals[i].data, nals[i].size))
         return -1;
   for (i = 0; i < count; i++)
   {
      out[offset++] = 0;
      out[offset++] = 0;
      out[offset++] = 0;
      out[offset++] = 1;
      memcpy(out + offset, nals[i].data, nals[i].size);
      offset += nals[i].size;
   }
   *needed = total;
   return 1;
}
/* Android HEVC csd-0 is VPS/SPS/PPS with Annex-B start codes. These functions
 * consume validated, escaped NALs borrowed from the existing rh265 parser;
 * they do not replace syntax validation or establish hardware eligibility.
 * 1 copied; 0 valid but storage needed; -1 invalid/overlapping input.
 * needed receives exact bytes for 0/1, zero for -1. NULL/0 measures only.
 * Payload output stays untouched on failure/BUSY. needed is independent
 * caller storage, never aliased with input metadata or payload output.
 * No allocation; a caller may provision/reuse bounded staging off frame paths.
 */
static int mediacodec_hevc_csd(const rh265_nal_t sets[3], uint8_t *output,
      size_t capacity, size_t *needed)
{
   return mediacodec_hevc_packet_pack(
         sets, 3, 1, 0, 0, 0, output, capacity, needed);
}
static int mediacodec_hevc_packet(const rh265_access_unit_t *au,
      const rh265_nal_t *slices, unsigned count, uint8_t *output,
      size_t capacity, size_t *needed)
{
   if (needed)
      *needed = 0;
   if (!au || !au->num_slices || au->num_slices > count)
      return -1;
   return mediacodec_hevc_packet_pack(slices, au->num_slices, 0,
         au->first.nal_type, au->first.temporal_id, au->coded_bytes, output,
         capacity, needed);
}
#endif

#if !defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_DECODER)
static bool mediacodec_hevc_decoder_discard(android_image_view_t *v)
{
   if (!v->ticket)
      return true;
   if (!android_image_queue_return(v->ticket, v->generation, -1))
      return false;
   memset(v, 0, sizeof(*v));
   return true;
}
/* Exactly one codec output action and one reader acquire per invocation. */
static int mediacodec_hevc_decoder_service(mediacodec_hevc_decoder_t *d)
{
   android_image_view_t image;
   const mediacodec_output_format_t *format;
   int64_t pts;
   uint64_t tag;
   unsigned i;
   int status;
   if (d->failed)
      return -1;
   android_image_queue_poll(d->images);
   status = d->pending_image ? 0 : mediacodec_session_pump(d->session, &pts);
   if (status < 0)
      goto fail;
   if (status == 1)
   {
      d->pending_image = 1;
      if (pts <= 0 || (uint64_t)pts > d->last_tag)
         goto fail;
      for (i = 0; i < d->slots; i++)
         if (d->tag[i] == (uint64_t)pts)
         {
            d->rendered |= (uint32_t)1 << i;
            break;
         }
   }
   if (status == 3)
   {
      if (!d->eos)
         goto fail;
      d->output_eos = 1;
   }
   if (status == 2)
   {
      format = mediacodec_session_format(d->session);
      if (!format || format->width != (unsigned)d->params.width
            || format->height != (unsigned)d->params.height
            || format->left != (unsigned)d->params.crop_left
            || format->top != (unsigned)d->params.crop_top
            || format->right
                  != (unsigned)(d->params.width - d->params.crop_right)
            || format->bottom
                  != (unsigned)(d->params.height - d->params.crop_bottom))
         goto fail;
      d->format = *format;
   }
   status = android_image_queue_acquire(d->images, &image);
   if (status < 0)
      goto fail;
   if (!status)
      return 0;
   d->pending_image = 0;
   tag = (uint64_t)image.timestamp_ns / 1000;
   if (!tag || image.timestamp_ns % 1000 || tag > d->last_tag)
   {
      mediacodec_hevc_decoder_discard(&image);
      goto fail;
   }
   for (i = 0; i < d->slots; i++)
      if (d->tag[i] == tag)
         break;
   /* A discarded parser output may arrive after its reference slot was reused.
    */
   if (i == d->slots)
   {
      if (!mediacodec_hevc_decoder_discard(&image))
         goto fail;
      return 0;
   }
   if (d->image[i].ticket || !d->format.serial)
   {
      mediacodec_hevc_decoder_discard(&image);
      goto fail;
   }
   d->image[i] = image;
   return 0;
fail:
   d->failed = 1;
   return -1;
}
static int mediacodec_hevc_decoder_decode(void *opaque,
      const rh265_video_params_t *params, const rh265_access_unit_t *au,
      const rh265_nal_t *slices, const rh265_hw_picture_t *picture)
{
   mediacodec_hevc_decoder_t *d = (mediacodec_hevc_decoder_t *)opaque;
   size_t bytes;
   unsigned i;
   int status;
   if (!d || !params || !au || !slices || !picture || d->closed || d->eos
         || picture->slot >= d->slots || !picture->serial
         || picture->serial > ((~(uint64_t)0) >> 1) / 1000
         || memcmp(params, &d->params, sizeof(*params)))
      return -1;
   if (mediacodec_hevc_decoder_service(d) < 0)
      return -1;
   if (mediacodec_hevc_packet(
             au, slices, au->num_slices, d->packet, d->capacity, &bytes)
         != 1)
      return -1;
   status = mediacodec_session_submit(
         d->session, d->packet, bytes, (int64_t)picture->serial, false);
   if (status < 0)
   {
      d->failed = 1;
      return -1;
   }
   if (!status)
      return 1;
   /* Codec-owned references do not need acquired Surface images. Drop prior
    * display outputs canceled by an IRAP/DPB transaction, including late
    * arrivals. */
   for (i = 0; i < d->slots; i++)
      if (!(picture->keep_outputs & ((uint32_t)1 << i)))
      {
         if (!mediacodec_hevc_decoder_discard(&d->image[i]))
         {
            d->failed = 1;
            return -1;
         }
         d->tag[i] = 0;
      }
   if (!mediacodec_hevc_decoder_discard(&d->image[picture->slot]))
   {
      d->failed = 1;
      return -1;
   }
   d->rendered &= picture->keep_outputs & ~((uint32_t)1 << picture->slot);
   d->tag[picture->slot] = picture->output ? picture->serial : 0;
   d->last_tag = picture->serial;
   return 0;
}
static int mediacodec_hevc_decoder_output(
      void *opaque, unsigned slot, video_hw_frame_t *out)
{
   mediacodec_hevc_decoder_t *d = (mediacodec_hevc_decoder_t *)opaque;
   int status;
   if (!d || !out || slot >= d->slots || d->closed)
      return -1;
   if (mediacodec_hevc_decoder_service(d) < 0)
      return -1;
   if (!d->image[slot].ticket)
   {
      if (d->output_eos && d->tag[slot]
            && !(d->rendered & ((uint32_t)1 << slot)))
      {
         d->failed = 1;
         return -1;
      }
      return 1;
   }
   status = d->importer.export_image(
         d->importer.context, &d->image[slot], &d->format, &d->color, out);
   if (!status)
   {
      memset(&d->image[slot], 0, sizeof(d->image[slot]));
      d->tag[slot] = 0;
      d->rendered &= ~((uint32_t)1 << slot);
   }
   if (status < 0)
      d->failed = 1;
   return status;
}
static int mediacodec_hevc_decoder_drain(void *opaque)
{
   mediacodec_hevc_decoder_t *d = (mediacodec_hevc_decoder_t *)opaque;
   int status;
   if (!d || d->closed || mediacodec_hevc_decoder_service(d) < 0)
      return -1;
   if (d->eos)
      return 0;
   status = mediacodec_session_submit(d->session, NULL, 0, 0, true);
   if (status < 0)
   {
      d->failed = 1;
      return -1;
   }
   if (!status)
      return 1;
   d->eos = 1;
   return 0;
}
int mediacodec_hevc_decoder_retire_fd(const mediacodec_hevc_decoder_t *d)
{
   return d ? android_image_queue_retire_fd(d->images) : -1;
}
bool mediacodec_hevc_decoder_retire_poll(mediacodec_hevc_decoder_t *d)
{
   unsigned i;
   if (!d)
      return true;
   if (!d->closed)
      return false;
   for (i = 0; i < d->slots; i++)
      if (!mediacodec_hevc_decoder_discard(&d->image[i]))
         return false;
   if (d->images)
   {
      android_image_queue_poll(d->images);
      if (!android_image_queue_idle(d->images))
         return false;
      if (d->session)
      {
         mediacodec_session_free(d->session);
         d->session = NULL;
      }
      if (!android_image_queue_free(d->images))
         return false;
      d->images = NULL;
   }
   /* Ticket return is published before the renderer finishes clearing its
    * frame-pool slot. Image idleness alone does not prove context retirement.
    */
   if (!d->importer.release(d->importer.context))
      return false;
   free(d->packet);
   free(d);
   return true;
}
void mediacodec_hevc_decoder_close(rh265_hw_ops_t *ops)
{
   mediacodec_hevc_decoder_t *d;
   if (!ops || !(d = (mediacodec_hevc_decoder_t *)ops->decoder))
      return;
   memset(ops, 0, sizeof(*ops));
   d->closed = 1;
   android_image_queue_close(d->images);
   d->importer.enqueue(d->importer.context, d);
}
/* MediaCodec can retain compressed input past the SPS display reorder bound.
 * Reserve a fixed submission window without enlarging reference lists. */
#define MEDIACODEC_HEVC_INPUT_DELAY 4
static int mediacodec_hevc_decoder_available(void *opaque,
      unsigned *capacity, uint32_t *writable)
{
   mediacodec_hevc_decoder_t *d = (mediacodec_hevc_decoder_t *)opaque;
   if (!d || d->closed || d->failed || !capacity || !writable)
      return -1;
   *capacity = d->slots;
   *writable = (~(uint32_t)0) >> (32 - d->slots);
   return 0;
}
bool mediacodec_hevc_decoder_open(JNIEnv *env, const rh265_video *source,
      const rh265_video_params_t *params, unsigned slots, unsigned max_input,
      const mediacodec_hevc_import_t *importer, rh265_hw_ops_t *ops)
{
   mediacodec_hevc_decoder_t *d;
   mediacodec_config_t config;
   rh265_nal_t sets[3];
   uint8_t *csd;
   size_t bytes;
   void *window = NULL;
   if (!ops)
      return false;
   memset(ops, 0, sizeof(*ops));
   if (!env || !source || !params || !slots || slots > 32 - MEDIACODEC_HEVC_INPUT_DELAY
         || !max_input
         || max_input > 64u * 1024u * 1024u || params->width <= 0
         || params->height <= 0 || params->chroma_format_idc != 1
         || (params->bit_depth != 8 && params->bit_depth != 10)
         || params->pps_id < 0 || !importer || !importer->export_image
         || !importer->enqueue || !importer->release)
      return false;
   if (rh265_video_get_parameter_sets(source, (unsigned)params->pps_id, sets)
         || mediacodec_hevc_csd(sets, NULL, 0, &bytes) != 0 || !bytes)
      return false;
   csd = (uint8_t *)malloc(bytes);
   if (!csd)
      return false;
   if (mediacodec_hevc_csd(sets, csd, bytes, &bytes) != 1)
   {
      free(csd);
      return false;
   }
   d = (mediacodec_hevc_decoder_t *)calloc(1, sizeof(*d));
   if (!d)
   {
      free(csd);
      return false;
   }
   d->params = *params;
   slots += MEDIACODEC_HEVC_INPUT_DELAY;
   d->slots = slots;
   d->capacity = max_input;
   d->packet = (uint8_t *)malloc(max_input);
   if (!d->packet
         || rh265_video_get_color(source, (unsigned)params->pps_id, &d->color))
      goto fail;
   d->images = android_image_ndk_new(
         (unsigned)params->width, (unsigned)params->height, slots, &window);
   if (!d->images)
      goto fail;
   memset(&config, 0, sizeof(config));
   config.mime = "video/hevc";
   config.width = (unsigned)params->width;
   config.height = (unsigned)params->height;
   config.max_input = max_input;
   config.profile = params->bit_depth == 10 ? 2 : 1;
   config.csd[0] = csd;
   config.csd_size[0] = bytes;
   d->session = mediacodec_session_new(env, &config, window);
   if (!d->session)
      goto fail;
   d->importer = *importer;
   free(csd);
   ops->decoder = d;
   ops->decode = mediacodec_hevc_decoder_decode;
   ops->output = mediacodec_hevc_decoder_output;
   ops->drain = mediacodec_hevc_decoder_drain;
   ops->available = mediacodec_hevc_decoder_available;
   ops->input_delay = MEDIACODEC_HEVC_INPUT_DELAY;
   return true;
fail:
   if (d->images)
   {
      android_image_queue_close(d->images);
      android_image_queue_free(d->images);
   }
   free(d->packet);
   free(d);
   free(csd);
   return false;
}
#endif

#if !defined(MEDIACODEC_HEVC_ONLY) || defined(MEDIACODEC_HEVC_WITH_BACKEND)
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
static void mediacodec_hevc_backend_context_free(
      mediacodec_hevc_backend_context_t *c)
{
   mediacodec_hevc_backend_t *backend = c->backend;
   if (c->exporter)
      mediacodec_frame_exporter_free(c->exporter);
   retro_eventcount_free(&c->wake);
   free(c);
   retro_atomic_fetch_sub_int(&backend->active, 1);
}
static void mediacodec_hevc_backend_context_unref(
      mediacodec_hevc_backend_context_t *c)
{
   if (retro_atomic_fetch_sub_int(&c->refs, 1) == 1)
      mediacodec_hevc_backend_context_free(c);
}
static void mediacodec_hevc_backend_retain(void *opaque)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   retro_atomic_fetch_add_int(&c->refs, 1);
}
static void mediacodec_hevc_backend_notify_unref(void *opaque)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   if (retro_atomic_load_acquire_int(&c->state))
      retro_eventcount_notify(&c->wake);
   mediacodec_hevc_backend_context_unref(c);
}
static void mediacodec_hevc_backend_publish(
      mediacodec_hevc_backend_context_t *c, int state)
{
   retro_atomic_store_release_int(&c->state, state);
   retro_eventcount_notify(&c->wake);
   /* The publisher keeps its reference until notification has returned. */
   mediacodec_hevc_backend_context_unref(c);
}
static bool mediacodec_hevc_backend_release(void *opaque)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   if (c->exporter && !mediacodec_frame_exporter_free(c->exporter))
      return false;
   c->exporter = NULL;
   return true;
}
static int mediacodec_hevc_backend_export(void *opaque,
      const android_image_view_t *image,
      const mediacodec_output_format_t *format,
      const rh265_video_color_t *color, video_hw_frame_t *frame)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   return mediacodec_hevc_frame_export(
         c->exporter, image, format, color, frame);
}
static void mediacodec_hevc_backend_enqueue(
      void *opaque, mediacodec_hevc_decoder_t *decoder)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   c->retired = decoder;
   mediacodec_hevc_backend_publish(c, 1);
}
static void *mediacodec_hevc_backend_retire(void *opaque)
{
   mediacodec_hevc_backend_context_t *c
         = (mediacodec_hevc_backend_context_t *)opaque;
   mediacodec_hevc_decoder_t *decoder;
   int key;
   while (!retro_atomic_load_acquire_int(&c->state))
   {
      key = retro_eventcount_prepare_wait(&c->wake);
      if (retro_atomic_load_acquire_int(&c->state))
      {
         retro_eventcount_cancel_wait(&c->wake);
         break;
      }
      retro_eventcount_commit_wait(&c->wake, key);
   }
   decoder = c->retired;
   if (decoder)
      for (;;)
      {
         int fd;
         key = retro_eventcount_prepare_wait(&c->wake);
         if (mediacodec_hevc_decoder_retire_poll(decoder))
         {
            retro_eventcount_cancel_wait(&c->wake);
            break;
         }
         fd = mediacodec_hevc_decoder_retire_fd(decoder);
         if (fd >= 0)
         {
            retro_eventcount_cancel_wait(&c->wake);
            /* An unprovable fence retains the bounded owner. */
            if (!mediacodec_retire_fence(fd))
               return NULL;
         }
         else
            retro_eventcount_commit_wait(&c->wake, key);
      }
   mediacodec_hevc_backend_context_unref(c);
   return NULL;
}
static bool mediacodec_hevc_backend_open(void *opaque,
      const rh265_video *source, const rh265_video_params_t *params,
      unsigned slots, rh265_hw_ops_t *ops)
{
   mediacodec_hevc_backend_t *backend = (mediacodec_hevc_backend_t *)opaque;
   mediacodec_hevc_backend_context_t *c;
   mediacodec_hevc_import_t importer;
   pthread_t thread;
   pthread_attr_t attr;
   JNIEnv *env;
   int active;
   if (!ops)
      return false;
   memset(ops, 0, sizeof(*ops));
   if (!backend || !backend->environment || !source || !params || !slots
         || slots > 32 || params->chroma_format_idc != 1
         || (params->bit_depth != 8 && params->bit_depth != 10))
      return false;
   for (;;)
   {
      active = retro_atomic_load_acquire_int(&backend->active);
      if (active < 0 || (unsigned)active >= backend->max_sessions)
         return false;
      if (retro_atomic_cas_int(&backend->active, active, active + 1))
         break;
   }
   env = backend->environment(backend->user);
   if (!env)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   c = (mediacodec_hevc_backend_context_t *)calloc(1, sizeof(*c));
   if (!c)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   c->backend = backend;
   if (!retro_eventcount_init(&c->wake))
   {
      free(c);
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   retro_atomic_int_init(&c->state, 0);
   retro_atomic_int_init(&c->refs, 2);
   c->exporter = mediacodec_frame_exporter_new(slots,
         params->bit_depth == 10 ? IMAGE_PIXFMT_P010 : IMAGE_PIXFMT_NV12);
   if (!c->exporter || !mediacodec_frame_exporter_set_retire_notifier(
             c->exporter, c, mediacodec_hevc_backend_retain,
             mediacodec_hevc_backend_notify_unref))
   {
      mediacodec_hevc_backend_context_free(c);
      return false;
   }
   if (pthread_attr_init(&attr))
   {
      mediacodec_hevc_backend_context_free(c);
      return false;
   }
   if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
   {
      pthread_attr_destroy(&attr);
      mediacodec_hevc_backend_context_free(c);
      return false;
   }
   active = pthread_create(&thread, &attr, mediacodec_hevc_backend_retire, c);
   pthread_attr_destroy(&attr);
   if (active)
   {
      mediacodec_hevc_backend_context_free(c);
      return false;
   }
   memset(&importer, 0, sizeof(importer));
   importer.context = c;
   importer.export_image = mediacodec_hevc_backend_export;
   importer.release = mediacodec_hevc_backend_release;
   importer.enqueue = mediacodec_hevc_backend_enqueue;
   if (!mediacodec_hevc_decoder_open(
             env, source, params, slots, backend->max_input, &importer, ops))
   {
      mediacodec_hevc_backend_publish(c, 2);
      return false;
   }
   return true;
}
#endif

bool mediacodec_hevc_backend_init(mediacodec_hevc_backend_t *backend,
      JNIEnv *(*environment)(void *), void *user, unsigned max_input,
      unsigned max_sessions)
{
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
   if (!backend || !environment || !max_input || max_input > 64u * 1024u * 1024u
         || !max_sessions || max_sessions > 8)
      return false;
   memset(backend, 0, sizeof(*backend));
   backend->user = user;
   backend->environment = environment;
   backend->max_input = max_input;
   backend->max_sessions = max_sessions;
   retro_atomic_int_init(&backend->active, 0);
   backend->offer.user = backend;
   backend->offer.open = mediacodec_hevc_backend_open;
   backend->offer.close = mediacodec_hevc_decoder_close;
   return true;
#else
   (void)backend;
   (void)environment;
   (void)user;
   (void)max_input;
   (void)max_sessions;
   return false;
#endif
}
unsigned mediacodec_hevc_backend_active(mediacodec_hevc_backend_t *backend)
{
   return backend ? (unsigned)retro_atomic_load_acquire_int(&backend->active)
                  : 0;
}
#endif

