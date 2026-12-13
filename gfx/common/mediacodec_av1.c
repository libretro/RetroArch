/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include "mediacodec_av1_backend.h"
#if !defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_DECODER)
#include "mediacodec_av1_decoder.h"
#include "android_image_ndk.h"
#include "mediacodec_color.h"
#endif
#if (!defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
#include "mediacodec_frame_export.h"
#include "mediacodec_retire.h"
#include <formats/image.h>
#include <rthreads/retro_eventcount.h>
#include <pthread.h>
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define MEDIACODEC_AV1_ONLY and a
 * MEDIACODEC_AV1_WITH_<piece> per piece wanted, of
 * DECODER, BACKEND. */

#if !defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_DECODER)
struct mediacodec_av1_decoder
{
   uint64_t serial, tag;
   mediacodec_session_t *session;
   android_image_queue_t *images;
   uint8_t *config_obus;
   size_t config_size;
   mediacodec_av1_import_t importer;
   android_image_view_t image;
   rav1_sequence_t sequence;
   rav1_grain_t grain;
   video_color_metadata_t color;
   mediacodec_output_format_t format, display_format;
   unsigned slots, capacity, output_slot, output_width, output_height;
   bool failed, closed, eos, output_eos, rendered, pending_image, sequence_sent;
};
#endif

#if (!defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
typedef struct mediacodec_av1_backend_context
{
   mediacodec_av1_backend_t *backend;
   mediacodec_frame_exporter_t *exporter;
   mediacodec_av1_decoder_t *retired;
   retro_eventcount_t wake;
   retro_atomic_int_t state, refs;
} mediacodec_av1_backend_context_t;
#endif

#if !defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_DECODER)

static bool mediacodec_av1_discard(android_image_view_t *image)
{
   if (!image->ticket)
      return true;
   if (!android_image_queue_return(image->ticket, image->generation, -1))
      return false;
   memset(image, 0, sizeof(*image));
   return true;
}

static int mediacodec_av1_service(mediacodec_av1_decoder_t *d)
{
   android_image_view_t image;
   const mediacodec_output_format_t *format;
   int64_t pts;
   uint64_t tag;
   int status;
   if (d->failed)
      return -1;
   android_image_queue_poll(d->images);
   status = d->pending_image ? 0 : mediacodec_session_pump(d->session, &pts);
   if (status < 0)
      goto fail;
   if (status == 1)
   {
      d->pending_image = true;
      if (pts <= 0 || (uint64_t)pts > d->serial)
         goto fail;
      if ((uint64_t)pts == d->tag)
      {
         d->rendered = true;
         if (!d->display_format.serial)
            d->display_format = d->format;
      }
   }
   if (status == 3)
   {
      if (!d->eos)
         goto fail;
      d->output_eos = true;
   }
   if (status == 2)
   {
      format = mediacodec_session_format(d->session);
      if (!format || !format->width || !format->height
            || format->width > d->sequence.max_width
            || format->height > d->sequence.max_height
            || format->left >= format->right || format->top >= format->bottom
            || format->right > format->width || format->bottom > format->height)
         goto fail;
      d->format = *format;
   }
   status = android_image_queue_acquire(d->images, &image);
   if (status < 0)
      goto fail;
   if (!status)
      return 0;
   d->pending_image = false;
   tag = (uint64_t)image.timestamp_ns / 1000;
   if (image.timestamp_ns <= 0 || image.timestamp_ns % 1000 || tag > d->serial)
   {
      mediacodec_av1_discard(&image);
      goto fail;
   }
   if (tag != d->tag)
   {
      if (!mediacodec_av1_discard(&image))
         goto fail;
      return 0;
   }
   if (d->image.ticket || !d->format.serial)
   {
      mediacodec_av1_discard(&image);
      goto fail;
   }
   if (!d->display_format.serial)
      d->display_format = d->format;
   d->image = image;
   return 0;
fail:
   d->failed = true;
   return -1;
}

static int mediacodec_av1_decode(void *opaque, const uint8_t *packet,
      size_t size, const rav1_sequence_t *sequence,
      const rav1_hw_picture_t *picture)
{
   mediacodec_av1_decoder_t *d = (mediacodec_av1_decoder_t *)opaque;
   bool show;
   int status;
   if (!d || !packet || !size || !picture || d->closed || d->eos
         || size > d->capacity || picture->slot < 0
         || (unsigned)picture->slot >= d->slots
         || d->serial >= ((~(uint64_t)0) >> 1) / 1000)
      return -1;
   if (!sequence || memcmp(sequence, &d->sequence, sizeof(*sequence))
         || !picture->setup.size.upscaled_width || !picture->setup.size.height
         || picture->setup.size.upscaled_width > sequence->max_width
         || picture->setup.size.height > sequence->max_height)
      return -1;
   show = picture->header.show_frame || picture->header.show_existing;
   if (mediacodec_av1_service(d) < 0)
      return -1;
   if (!d->sequence_sent)
   {
      /* Frame-only submissions still need an in-band sequence. */
      status = mediacodec_session_submit(
            d->session, d->config_obus, d->config_size, 0, false);
      if (status < 0)
      {
         d->failed = true;
         return -1;
      }
      if (!status)
         return 1;
      d->sequence_sent = true;
   }
   status = mediacodec_session_submit(
         d->session, packet, size, (int64_t)(d->serial + 1), false);
   if (status < 0)
   {
      d->failed = true;
      return -1;
   }
   if (!status)
      return 1;
   if (show && !mediacodec_av1_discard(&d->image))
   {
      d->failed = true;
      return -1;
   }
   d->serial++;
   if (show)
   {
      d->tag = d->serial;
      d->output_slot = (unsigned)picture->slot;
      d->rendered = false;
      memset(&d->display_format, 0, sizeof(d->display_format));
   }
   if (show)
   {
      d->output_width = picture->setup.size.upscaled_width;
      d->output_height = picture->setup.size.height;
      d->grain = picture->grain.params;
   }
   return 0;
}

static int mediacodec_av1_output(void *opaque, unsigned slot,
      const rav1_grain_t *grain, video_hw_frame_t *out)
{
   mediacodec_av1_decoder_t *d = (mediacodec_av1_decoder_t *)opaque;
   int status;
   if (!d || !out || !grain || d->closed || !d->tag || slot != d->output_slot
         || memcmp(grain, &d->grain, sizeof(*grain)))
      return -1;
   if (mediacodec_av1_service(d) < 0)
      return -1;
   if (!d->image.ticket)
   {
      if (d->output_eos && !d->rendered)
      {
         d->failed = true;
         return -1;
      }
      return 1;
   }
   if (d->image.right - d->image.left != d->output_width
         || d->image.bottom - d->image.top != d->output_height
         || d->display_format.right - d->display_format.left != d->output_width
         || d->display_format.bottom - d->display_format.top
               != d->output_height)
   {
      d->failed = true;
      return -1;
   }
   status = d->importer.export_image(d->importer.context, &d->image,
         &d->display_format, &d->sequence, &d->color, out);
   if (!status)
   {
      memset(&d->image, 0, sizeof(d->image));
      d->tag = 0;
   }
   if (status < 0)
      d->failed = true;
   return status;
}

static int mediacodec_av1_decoder_drain(void *opaque)
{
   mediacodec_av1_decoder_t *d = (mediacodec_av1_decoder_t *)opaque;
   int status;
   if (!d || d->closed || mediacodec_av1_service(d) < 0)
      return -1;
   if (d->eos)
      return 0;
   status = mediacodec_session_submit(d->session, NULL, 0, 0, true);
   if (status < 0)
   {
      d->failed = true;
      return -1;
   }
   if (!status)
      return 1;
   d->eos = true;
   return 0;
}

int mediacodec_av1_decoder_finish(void *opaque, bool discard)
{
   mediacodec_av1_decoder_t *d = (mediacodec_av1_decoder_t *)opaque;
   int status;
   if (!d || d->closed)
      return -1;
   if (discard)
   {
      if (!mediacodec_av1_discard(&d->image))
         return -1;
      d->tag = 0;
   }
   status = mediacodec_av1_decoder_drain(d);
   if (status)
      return status;
   if (d->output_eos && d->tag && !d->rendered && !d->image.ticket)
   {
      d->failed = true;
      return -1;
   }
   return d->output_eos && !d->tag ? 0 : 1;
}

int mediacodec_av1_decoder_retire_fd(const mediacodec_av1_decoder_t *d)
{
   return d ? android_image_queue_retire_fd(d->images) : -1;
}
bool mediacodec_av1_decoder_retire_poll(mediacodec_av1_decoder_t *d)
{
   if (!d)
      return true;
   if (!d->closed || !mediacodec_av1_discard(&d->image))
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
   if (!d->importer.release(d->importer.context))
      return false;
   free(d->config_obus);
   free(d);
   return true;
}

void mediacodec_av1_decoder_close(rav1_hw_ops_t *ops)
{
   mediacodec_av1_decoder_t *d;
   if (!ops || ops->decode != mediacodec_av1_decode || !ops->decoder)
      return;
   d = (mediacodec_av1_decoder_t *)ops->decoder;
   memset(ops, 0, sizeof(*ops));
   d->closed = true;
   android_image_queue_close(d->images);
   d->importer.enqueue(d->importer.context, d);
}

bool mediacodec_av1_decoder_open(JNIEnv *env, const uint8_t *av1c,
      size_t av1c_size, const video_color_metadata_t *color, unsigned slots,
      unsigned max_input, const mediacodec_av1_import_t *importer,
      rav1_hw_ops_t *ops)
{
   mediacodec_av1_decoder_t *d;
   mediacodec_config_t config;
   rav1_config_t record;
   void *window = NULL;
   if (!ops)
      return false;
   memset(ops, 0, sizeof(*ops));
   if (!env || !av1c || av1c_size > 1024u * 1024u || slots < 9 || slots > 32
         || !max_input || max_input > 64u * 1024u * 1024u || !importer
         || !importer->export_image || !importer->enqueue || !importer->release
         || !rav1_config_parse(&record, av1c, av1c_size))
      return false;
   d = (mediacodec_av1_decoder_t *)calloc(1, sizeof(*d));
   if (!d)
      return false;
   if (!rav1_config_sequence(&d->sequence, &record) || d->sequence.profile
         || d->sequence.monochrome || d->sequence.subsampling_x != 1
         || d->sequence.subsampling_y != 1
         || (d->sequence.bit_depth != 8 && d->sequence.bit_depth != 10)
         || !d->sequence.max_width || d->sequence.max_width > 16384
         || !d->sequence.max_height || d->sequence.max_height > 16384
         || d->sequence.operating_point_count != 1
         || d->sequence.operating_points[0].idc)
      goto fail;
   if (!mediacodec_av1_color(&d->sequence, color, &d->color))
      goto fail;
   if (record.obus_size > max_input)
      goto fail;
   d->config_obus = (uint8_t *)malloc(record.obus_size);
   if (!d->config_obus)
      goto fail;
   memcpy(d->config_obus, record.obus, record.obus_size);
   d->config_size = record.obus_size;
   d->slots = slots;
   d->capacity = max_input;
   memset(&config, 0, sizeof(config));
   if (!mediacodec_color_configure(&d->color, &config))
      goto fail;
   if ((d->color.transfer == 16 || d->color.transfer == 18)
         && d->sequence.bit_depth != 10)
      goto fail;
   config.mime = "video/av01";
   config.width = d->sequence.max_width;
   config.height = d->sequence.max_height;
   config.max_input = max_input;
   config.profile = d->sequence.bit_depth == 10 ? 2 : 1;
   if (d->color.transfer == 16)
      config.profile = 4096;
   config.csd[0] = av1c;
   config.csd_size[0] = av1c_size;
   d->images
         = android_image_ndk_new(config.width, config.height, slots, &window);
   if (!d->images)
      goto fail;
   d->session = mediacodec_session_new(env, &config, window);
   if (!d->session)
      goto fail;
   d->importer = *importer;
   ops->decoder = d;
   ops->decode = mediacodec_av1_decode;
   ops->output = mediacodec_av1_output;
   return true;
fail:
   if (d->images)
   {
      android_image_queue_close(d->images);
      android_image_queue_free(d->images);
   }
   free(d->config_obus);
   free(d);
   return false;
}
#endif

#if !defined(MEDIACODEC_AV1_ONLY) || defined(MEDIACODEC_AV1_WITH_BACKEND)
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)

static void mediacodec_av1_backend_context_free(
      mediacodec_av1_backend_context_t *c)
{
   mediacodec_av1_backend_t *backend = c->backend;
   if (c->exporter)
      mediacodec_frame_exporter_free(c->exporter);
   retro_eventcount_free(&c->wake);
   free(c);
   retro_atomic_fetch_sub_int(&backend->active, 1);
}

static void mediacodec_av1_backend_context_unref(
      mediacodec_av1_backend_context_t *c)
{
   if (retro_atomic_fetch_sub_int(&c->refs, 1) == 1)
      mediacodec_av1_backend_context_free(c);
}

static void mediacodec_av1_backend_retain(void *opaque)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   retro_atomic_fetch_add_int(&c->refs, 1);
}
static void mediacodec_av1_backend_notify_unref(void *opaque)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   if (retro_atomic_load_acquire_int(&c->state))
      retro_eventcount_notify(&c->wake);
   mediacodec_av1_backend_context_unref(c);
}
static void mediacodec_av1_backend_publish(
      mediacodec_av1_backend_context_t *c, int state)
{
   retro_atomic_store_release_int(&c->state, state);
   retro_eventcount_notify(&c->wake);
   /* The publisher keeps its reference until notification has returned. */
   mediacodec_av1_backend_context_unref(c);
}

static bool mediacodec_av1_backend_release(void *opaque)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   if (c->exporter && !mediacodec_frame_exporter_free(c->exporter))
      return false;
   c->exporter = NULL;
   return true;
}

static int mediacodec_av1_backend_export(void *opaque,
      const android_image_view_t *image,
      const mediacodec_output_format_t *format, const rav1_sequence_t *sequence,
      const video_color_metadata_t *color, video_hw_frame_t *frame)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   return mediacodec_av1_frame_export(
         c->exporter, image, format, sequence, color, frame);
}

static void mediacodec_av1_backend_enqueue(
      void *opaque, mediacodec_av1_decoder_t *decoder)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   c->retired = decoder;
   mediacodec_av1_backend_publish(c, 1);
}

static void *mediacodec_av1_backend_retire(void *opaque)
{
   mediacodec_av1_backend_context_t *c
         = (mediacodec_av1_backend_context_t *)opaque;
   mediacodec_av1_decoder_t *decoder;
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
         if (mediacodec_av1_decoder_retire_poll(decoder))
         {
            retro_eventcount_cancel_wait(&c->wake);
            break;
         }
         fd = mediacodec_av1_decoder_retire_fd(decoder);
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
   mediacodec_av1_backend_context_unref(c);
   return NULL;
}

/* Normalize the admitted sequence OBU into Android av1C during cold setup. */
static uint8_t *mediacodec_av1_backend_config(
      const rav1_sequence_t *sequence, const rav1_obu_t *source, size_t *size)
{
   rav1_sequence_t parsed;
   rav1_obu_t obu;
   uint8_t *config;
   size_t offset = 0, length, used = 5;
   *size = 0;
   if (source->size > 1024u * 1024u
         || rav1_obu_next(&obu, source->data, source->size, &offset, true) != 1
         || offset != source->size || obu.type != 1 || obu.temporal_id
         || obu.spatial_id || obu.payload_size > 1024u * 1024u - 16
         || !rav1_sequence_parse(&parsed, obu.payload, obu.payload_size)
         || memcmp(&parsed, sequence, sizeof(parsed)))
      return NULL;
   config = (uint8_t *)malloc(obu.payload_size + 16);
   if (!config)
      return NULL;
   config[0] = 0x81;
   config[1] = (uint8_t)((sequence->profile << 5)
         | sequence->operating_points[0].level);
   config[2] = (uint8_t)((sequence->operating_points[0].tier << 7)
         | (sequence->bit_depth == 10 ? 0x40 : 0)
         | (sequence->subsampling_x << 3) | (sequence->subsampling_y << 2)
         | sequence->chroma_sample_position);
   /* Sample presentation delay cannot be inferred from frame display delay. */
   config[3] = 0;
   config[4] = 0x0a;
   length = obu.payload_size;
   do
   {
      config[used++] = (uint8_t)((length & 127) | (length > 127 ? 128 : 0));
      length >>= 7;
   } while (length);
   memcpy(config + used, obu.payload, obu.payload_size);
   *size = used + obu.payload_size;
   return config;
}

static bool mediacodec_av1_backend_open(void *opaque,
      const rav1_sequence_t *sequence, const rav1_obu_t *sequence_obu,
      const video_color_metadata_t *color, unsigned slots, rav1_hw_ops_t *ops)
{
   mediacodec_av1_backend_t *backend = (mediacodec_av1_backend_t *)opaque;
   mediacodec_av1_backend_context_t *c;
   mediacodec_av1_import_t importer;
   pthread_t thread;
   pthread_attr_t attr;
   JNIEnv *env;
   int active;
   uint8_t *config;
   size_t config_size;
   if (!ops)
      return false;
   memset(ops, 0, sizeof(*ops));
   if (!backend || !backend->environment || !sequence || !sequence_obu
         || slots < 9 || slots > 32 || sequence->profile || sequence->monochrome
         || sequence->subsampling_x != 1 || sequence->subsampling_y != 1
         || (sequence->bit_depth != 8 && sequence->bit_depth != 10))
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
   c = (mediacodec_av1_backend_context_t *)calloc(1, sizeof(*c));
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
         sequence->bit_depth == 10 ? IMAGE_PIXFMT_P010 : IMAGE_PIXFMT_NV12);
   if (!c->exporter || !mediacodec_frame_exporter_set_retire_notifier(
             c->exporter, c, mediacodec_av1_backend_retain,
             mediacodec_av1_backend_notify_unref))
   {
      mediacodec_av1_backend_context_free(c);
      return false;
   }
   if (pthread_attr_init(&attr))
   {
      mediacodec_av1_backend_context_free(c);
      return false;
   }
   if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
   {
      pthread_attr_destroy(&attr);
      mediacodec_av1_backend_context_free(c);
      return false;
   }
   active = pthread_create(&thread, &attr, mediacodec_av1_backend_retire, c);
   pthread_attr_destroy(&attr);
   if (active)
   {
      mediacodec_av1_backend_context_free(c);
      return false;
   }
   memset(&importer, 0, sizeof(importer));
   importer.context = c;
   importer.export_image = mediacodec_av1_backend_export;
   importer.release = mediacodec_av1_backend_release;
   importer.enqueue = mediacodec_av1_backend_enqueue;
   config = mediacodec_av1_backend_config(sequence, sequence_obu, &config_size);
   if (!config
         || !mediacodec_av1_decoder_open(env, config, config_size, color, slots,
               backend->max_input, &importer, ops))
   {
      free(config);
      mediacodec_av1_backend_publish(c, 2);
      return false;
   }
   free(config);
   return true;
}

#endif

bool mediacodec_av1_backend_init(mediacodec_av1_backend_t *backend,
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
   backend->offer.open_config = mediacodec_av1_backend_open;
   backend->offer.drain = mediacodec_av1_decoder_finish;
   backend->offer.packet_decoder = true;
   backend->offer.close = mediacodec_av1_decoder_close;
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

unsigned mediacodec_av1_backend_active(mediacodec_av1_backend_t *backend)
{
   return backend ? (unsigned)retro_atomic_load_acquire_int(&backend->active)
                  : 0;
}
#endif
