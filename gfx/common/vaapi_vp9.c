/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rvp9_color.h>
#include <formats/image_yuv_blit.h>

#include "vaapi_vp9_backend.h"

#if (!defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
#include <pthread.h>
#include <rthreads/retro_eventcount.h>

#ifndef VAAPI_VP9_NODE_PATH
#include "vaapi_drm_node.h"
#define VAAPI_VP9_NODE_PATH vaapi_drm_render_path
#endif
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VAAPI_VP9_ONLY and a
 * VAAPI_VP9_WITH_<piece> per piece wanted, of
 * SUBMIT, POOL, DECODER, OWNER, BACKEND. */

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_DECODER)
struct vaapi_vp9_decoder
{
   vaapi_hevc_export_t pending;
   vaapi_hevc_export_ops_t exports;
   vaapi_vp9_pool_t *pool;
   vaapi_frame_pool_t *frames;
   video_color_metadata_t container, colors[32];
   unsigned width, height, chroma_position;
   bool closed, failed;
};

static bool vaapi_vp9_decoder_acquire(void *owner, unsigned slot, uint64_t *ticket);
static bool vaapi_vp9_decoder_current(void *owner, unsigned slot, uint64_t ticket);
static bool vaapi_vp9_decoder_release(void *owner, unsigned slot, uint64_t ticket);
static const vaapi_export_owner_ops_t vaapi_vp9_decoder_ownership = {
      vaapi_vp9_decoder_acquire, vaapi_vp9_decoder_current,
      vaapi_vp9_decoder_release};
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_OWNER)
struct vaapi_vp9_owner
{
   vaapi_vp9_runtime_t runtime;
   vaapi_vp9_pool_t pool;
   rvp9_hw_ops_t decoder;
   vaapi_vp9_decoder_t *retired;
   VADisplay terminated_display;
   size_t max_input;
   bool published, closing, terminating;
};
#endif

#if (!defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
typedef struct vaapi_vp9_backend_session
{
   rvp9_hw_ops_t native;
   vaapi_vp9_owner_t *retired;
   vaapi_vp9_backend_t *backend;
   retro_eventcount_t wake;
   retro_atomic_int_t state, refs;
} vaapi_vp9_backend_session_t;
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_SUBMIT)

bool vaapi_vp9_submit_start(vaapi_vp9_submit_t *t,
      const vaapi_vp9_session_t *s, const vaapi_vp9_submit_ops_t *ops,
      const vaapi_vp9_params_t *p, const uint8_t *data, unsigned size)
{
   vaapi_vp9_submit_ops_t native;
   const void *parameters[3];
   unsigned sizes[3], i, j;
   static const VABufferType types[3] = {VAPictureParameterBufferType,
         VASliceParameterBufferType, VASliceDataBufferType};
   bool found = false;
   if (!t || t->active || !s || !s->ready || s->closing || !ops
         || !ops->create || !ops->destroy || !ops->begin || !ops->render
         || !ops->end || !ops->sync || !s->display
         || s->context == VA_INVALID_ID || s->slots < 10 || s->slots > 32
         || !p || !data || !size || p->target == VA_INVALID_SURFACE
         || p->picture.frame_width != s->width
         || p->picture.frame_height != s->height
         || p->picture.bit_depth != s->depth
         || !((s->profile == VAProfileVP9Profile0 && s->depth == 8
                  && p->picture.profile == 0)
               || (s->profile == VAProfileVP9Profile2 && s->depth == 10
                  && p->picture.profile == 2))
         || !p->picture.pic_fields.bits.subsampling_x
         || !p->picture.pic_fields.bits.subsampling_y
         || !p->picture.frame_header_length_in_bytes
         || p->picture.frame_header_length_in_bytes >= size
         || !p->picture.first_partition_size
         || p->picture.first_partition_size
               >= size - p->picture.frame_header_length_in_bytes
         || p->slice.slice_data_size != size || p->slice.slice_data_offset
         || p->slice.slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
      return false;
   for (i = 0; i < s->slots; i++)
      if (s->surfaces[i] == p->target)
         found = true;
   if (!found)
      return false;
   for (i = 0; i < 8; i++)
   {
      VASurfaceID ref = p->picture.reference_frames[i];
      if (ref == VA_INVALID_SURFACE)
         continue;
      if (ref == p->target)
         return false;
      found = false;
      for (j = 0; j < s->slots; j++)
         if (s->surfaces[j] == ref)
            found = true;
      if (!found)
         return false;
   }
   parameters[0] = &p->picture;
   parameters[1] = &p->slice;
   parameters[2] = data;
   sizes[0] = sizeof(p->picture);
   sizes[1] = sizeof(p->slice);
   sizes[2] = size;
   native = *ops;
   memset(t, 0, sizeof(*t));
   t->ops = native;
   t->display = s->display;
   t->surface = p->target;
   t->active = true;
   for (i = 0; i < 5; i++)
      t->buffers[i] = VA_INVALID_ID;
   for (i = 0; i < 3; i++)
   {
      t->error = t->ops.create(t->display, s->context, types[i], sizes[i], 1,
            (void *)parameters[i], &t->buffers[i]);
      t->count++;
      for (j = 0; j < i; j++)
         if (t->buffers[j] == t->buffers[i])
         {
            t->buffers[i] = VA_INVALID_ID;
            t->error = VA_STATUS_ERROR_OPERATION_FAILED;
            return false;
         }
      if (t->error != VA_STATUS_SUCCESS)
         return false;
      if (t->buffers[i] == VA_INVALID_ID)
      {
         t->error = VA_STATUS_ERROR_OPERATION_FAILED;
         return false;
      }
   }
   t->poisoned = true;
   t->error = t->ops.begin(t->display, s->context, t->surface);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->error = t->ops.render(t->display, s->context, t->buffers, 3);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->error = t->ops.end(t->display, s->context);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->submitted = true;
   t->poisoned = false;
   return true;
}
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_POOL)

bool vaapi_vp9_pool_init(vaapi_vp9_pool_t *p,
      const vaapi_vp9_session_t *s, const vaapi_vp9_submit_ops_t *ops,
      unsigned logical_slots)
{
   vaapi_vp9_submit_ops_t native;
   uint64_t generation;
   unsigned i, j;
   if (!p || p->active || !s || !s->ready || s->closing || !s->display
         || s->context == VA_INVALID_ID || logical_slots < 10
         || logical_slots > 32 || s->slots < logical_slots || s->slots > 32
         || !ops || !ops->create || !ops->destroy || !ops->begin
         || !ops->render || !ops->end || !ops->sync)
      return false;
   for (i = 0; i < s->slots; i++)
   {
      if (s->surfaces[i] == VA_INVALID_SURFACE)
         return false;
      for (j = 0; j < i; j++)
         if (s->surfaces[i] == s->surfaces[j])
            return false;
   }
   native = *ops;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   p->session = s;
   p->display = s->display;
   p->ops = native;
   p->logical_slots = logical_slots;
   for (i = 0; i < 32; i++)
      p->mapping[i] = -1;
   p->active = true;
   return true;
}

uint32_t vaapi_vp9_pool_held(const vaapi_vp9_pool_t *p)
{
   unsigned i;
   uint32_t held = 0;
   if (!p || !p->active)
      return 0;
   for (i = 0; i < p->session->slots; i++)
   {
      if (p->transactions[i].active || p->exports[i])
         held |= UINT32_C(1) << i;
      held |= p->reads[i];
   }
   return held;
}

int vaapi_vp9_pool_decode(vaapi_vp9_pool_t *p,
      const rvp9_hw_picture_t *picture, const uint8_t *data, size_t size)
{
   VASurfaceID view[32];
   vaapi_vp9_params_t params;
   vaapi_vp9_submit_t *transaction;
   uint32_t held, reads = 0, protect = 0, bit;
   unsigned i, physical;
   bool accepted;
   if (!p || !p->active || p->broken || !picture || !data || !size
         || size > UINT_MAX || picture->slot < 0
         || (unsigned)picture->slot >= p->logical_slots
         || picture->header.show_existing_frame
         || p->next_generation == (uint64_t)-1)
      return -1;
   for (i = 0; i < 9; i++)
   {
      int slot = i < 8 ? picture->reference_slots[i] : picture->previous_slot;
      int mapped;
      if (slot == -1)
         continue;
      if (slot < 0 || (unsigned)slot >= p->logical_slots
            || slot == picture->slot)
         return -1;
      mapped = p->mapping[slot];
      if (mapped < 0 || !(p->valid & (UINT32_C(1) << mapped)))
         return -1;
      protect |= UINT32_C(1) << mapped;
      if (i < 8 || picture->use_prev_frame_mvs)
         reads |= UINT32_C(1) << mapped;
   }
   held = vaapi_vp9_pool_held(p) | protect;
   for (physical = 0; physical < p->session->slots; physical++)
      if (!(held & (UINT32_C(1) << physical)))
         break;
   if (physical == p->session->slots)
      return 1;
   for (i = 0; i < p->logical_slots; i++)
   {
      int mapped = p->mapping[i];
      view[i] = mapped >= 0 && mapped != (int)physical
            && (p->valid & (UINT32_C(1) << mapped))
            ? p->session->surfaces[mapped] : VA_INVALID_SURFACE;
   }
   view[picture->slot] = p->session->surfaces[physical];
   if (!vaapi_vp9_picture(&params, picture, size, view, p->logical_slots))
      return -1;
   transaction = &p->transactions[physical];
   accepted = vaapi_vp9_submit_start(transaction, p->session, &p->ops,
         &params, data, (unsigned)size);
   bit = UINT32_C(1) << physical;
   if (transaction->active)
   {
      p->reads[physical] = reads;
      p->valid &= ~bit;
      p->ready &= ~bit;
      for (i = 0; i < p->logical_slots; i++)
         if (p->mapping[i] == (int)physical)
            p->mapping[i] = -1;
   }
   if (!accepted)
   {
      if (transaction->active)
         p->broken = true;
      return -1;
   }
   p->mapping[picture->slot] = (int)physical;
   p->generation[physical] = ++p->next_generation;
   p->valid |= bit;
   return 0;
}

int vaapi_vp9_pool_poll(vaapi_vp9_pool_t *p, unsigned slot)
{
   vaapi_vp9_submit_t *t;
   uint32_t bit;
   int status;
   if (!p || !p->active || slot >= p->session->slots)
      return -1;
   bit = UINT32_C(1) << slot;
   t = &p->transactions[slot];
   if (!t->active)
      return p->ready & bit ? 0 : -1;
   if (!t->submitted)
   {
      if (vaapi_vp9_submit_retire(t))
         p->reads[slot] = 0;
      return -1;
   }
   status = vaapi_vp9_submit_poll(t);
   if (status == 1)
      return 1;
   if (status < 0)
   {
      p->broken = true;
      p->valid &= ~bit;
      p->ready &= ~bit;
   }
   else
      p->ready |= bit;
   if (t->complete)
   {
      p->reads[slot] = 0;
      vaapi_vp9_submit_retire(t);
   }
   return status;
}

bool vaapi_vp9_pool_acquire(vaapi_vp9_pool_t *p, unsigned slot, uint64_t *ticket)
{
   if (!p || !p->active || p->broken || !ticket || slot >= p->session->slots
         || !(p->ready & (UINT32_C(1) << slot)) || !p->generation[slot]
         || p->exports[slot] == UINT_MAX)
      return false;
   p->exports[slot]++;
   *ticket = p->generation[slot];
   return true;
}

bool vaapi_vp9_pool_current(const vaapi_vp9_pool_t *p,
      unsigned slot, uint64_t ticket)
{
   return p && p->active && slot < p->session->slots && ticket
         && p->exports[slot] && p->generation[slot] == ticket;
}

bool vaapi_vp9_pool_release(vaapi_vp9_pool_t *p, unsigned slot, uint64_t ticket)
{
   if (!vaapi_vp9_pool_current(p, slot, ticket))
      return false;
   p->exports[slot]--;
   return true;
}

bool vaapi_vp9_pool_close(vaapi_vp9_pool_t *p)
{
   uint64_t generation;
   if (!p || !p->active)
      return true;
   if (p->broken || vaapi_vp9_pool_held(p))
      return false;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   return true;
}

bool vaapi_vp9_pool_terminated(vaapi_vp9_pool_t *p, VADisplay display)
{
   uint64_t generation;
   unsigned i;
   if (!p || !p->active || !display || p->display != display)
      return false;
   for (i = 0; i < p->session->slots; i++)
      if (p->exports[i])
         return false;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   return true;
}
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_DECODER)

int vaapi_vp9_decoder_poll(vaapi_vp9_decoder_t *decoder)
{
   unsigned i;
   int result = 1;
   if (!decoder)
      return -1;
   vaapi_frame_collect(decoder->frames);
   if (decoder->pending.active && !decoder->pending.ready
         && !vaapi_hevc_export_close(&decoder->pending))
      result = -1;
   if (decoder->pool->active)
      for (i = 0; i < decoder->pool->session->slots; i++)
         if (decoder->pool->transactions[i].active)
         {
            int status = vaapi_vp9_pool_poll(decoder->pool, i);
            if (status < 0)
            {
               decoder->failed = true;
               result = -1;
            }
            else if (status > 0 && result > 0)
               result = 0;
         }
   return decoder->failed ? -1 : result;
}

static int vaapi_vp9_decoder_decode(void *opaque,
      const uint8_t *packet, size_t size, const rvp9_hw_picture_t *picture)
{
   vaapi_vp9_decoder_t *decoder = (vaapi_vp9_decoder_t *)opaque;
   video_color_metadata_t color;
   int result, physical;
   if (!decoder || decoder->closed || !picture
         || !rvp9_color_resolve(&picture->header, &decoder->container, &color)
         || vaapi_vp9_decoder_poll(decoder) < 0)
      return -1;
   result = vaapi_vp9_pool_decode(decoder->pool, picture, packet, size);
   if (result < 0)
      decoder->failed = true;
   else if (!result)
   {
      physical = decoder->pool->mapping[picture->slot];
      decoder->colors[physical] = color;
   }
   return result;
}

static bool vaapi_vp9_decoder_acquire(void *owner, unsigned slot, uint64_t *ticket)
{
   return vaapi_vp9_pool_acquire((vaapi_vp9_pool_t *)owner, slot, ticket);
}
static bool vaapi_vp9_decoder_current(void *owner, unsigned slot, uint64_t ticket)
{
   return vaapi_vp9_pool_current((vaapi_vp9_pool_t *)owner, slot, ticket);
}
static bool vaapi_vp9_decoder_release(void *owner, unsigned slot, uint64_t ticket)
{
   return vaapi_vp9_pool_release((vaapi_vp9_pool_t *)owner, slot, ticket);
}

static int vaapi_vp9_decoder_output(void *opaque, unsigned slot,
      video_hw_frame_t *out)
{
   vaapi_vp9_decoder_t *decoder = (vaapi_vp9_decoder_t *)opaque;
   const video_color_metadata_t *color;
   unsigned physical, yuv = 0;
   int mapped;
   if (!decoder || decoder->closed || !out || !decoder->pool->active
         || slot >= decoder->pool->logical_slots
         || vaapi_vp9_decoder_poll(decoder) < 0)
      return -1;
   mapped = decoder->pool->mapping[slot];
   if (mapped < 0)
      return -1;
   physical = (unsigned)mapped;
   if (decoder->pending.active && decoder->pending.slot != physical)
      return 1;
   if (!decoder->pending.active)
   {
      if (!(decoder->pool->ready & (UINT32_C(1) << physical)))
         return decoder->pool->transactions[physical].active ? 1 : -1;
      if (!vaapi_export_open(&decoder->pending, decoder->pool,
                decoder->pool->session, &vaapi_vp9_decoder_ownership,
                physical, &decoder->exports))
      {
         decoder->failed = true;
         return -1;
      }
   }
   color = &decoder->colors[physical];
   if (color->matrix == 1)
      yuv |= IMAGE_YUV_FLAG_BT709;
   if (color->range == 2)
      yuv |= IMAGE_YUV_FLAG_FULL_RANGE;
   return vaapi_frame_export_position(decoder->frames, &decoder->pending,
         0, 0, decoder->width, decoder->height, yuv,
         decoder->chroma_position, color, out);
}

bool vaapi_vp9_decoder_open_position(vaapi_vp9_pool_t *pool,
      const rvp9_hdr *header, const video_color_metadata_t *color,
      unsigned chroma_position, const vaapi_hevc_export_ops_t *exports,
      rvp9_hw_ops_t *ops)
{
   vaapi_vp9_decoder_t *decoder;
   video_color_metadata_t resolved;
   const vaapi_vp9_session_t *session;
   if (!pool || !pool->active || pool->broken || !ops || ops->decoder
         || chroma_position < 1 || chroma_position > 2
         || !exports || !exports->surface || !exports->cloexec
         || !exports->close || !exports->identity
         || !rvp9_color_resolve(header, color, &resolved))
      return false;
   session = pool->session;
   if (!session || !session->ready || session->closing || header->w <= 0
         || header->h <= 0 || (unsigned)header->w != session->width
         || (unsigned)header->h != session->height
         || (unsigned)header->bit_depth != session->depth
         || ((header->w | header->h) & 1))
      return false;
   decoder = (vaapi_vp9_decoder_t *)calloc(1, sizeof(*decoder));
   if (!decoder)
      return false;
   decoder->frames = vaapi_frame_pool_new(session->slots);
   if (!decoder->frames)
   {
      free(decoder);
      return false;
   }
   decoder->pool = pool;
   decoder->exports = *exports;
   if (color)
      decoder->container = *color;
   decoder->width = session->width;
   decoder->height = session->height;
   decoder->chroma_position = chroma_position;
   memset(ops, 0, sizeof(*ops));
   ops->decoder = decoder;
   ops->decode = vaapi_vp9_decoder_decode;
   ops->output = vaapi_vp9_decoder_output;
   return true;
}

bool vaapi_vp9_decoder_open(vaapi_vp9_pool_t *pool,
      const rvp9_hdr *header, const video_color_metadata_t *color,
      const vaapi_hevc_export_ops_t *exports, rvp9_hw_ops_t *ops)
{
   return vaapi_vp9_decoder_open_position(pool, header, color, 2, exports, ops);
}

vaapi_vp9_decoder_t *vaapi_vp9_decoder_detach(rvp9_hw_ops_t *ops)
{
   vaapi_vp9_decoder_t *decoder;
   if (!ops || ops->decode != vaapi_vp9_decoder_decode
         || ops->output != vaapi_vp9_decoder_output || !ops->decoder)
      return NULL;
   decoder = (vaapi_vp9_decoder_t *)ops->decoder;
   decoder->closed = true;
   vaapi_frame_pool_close(decoder->frames);
   memset(ops, 0, sizeof(*ops));
   return decoder;
}

bool vaapi_vp9_decoder_retire(vaapi_vp9_decoder_t *decoder)
{
   if (!decoder)
      return true;
   if (!decoder->closed)
      return false;
   vaapi_vp9_decoder_poll(decoder);
   if (decoder->pending.active && !vaapi_hevc_export_close(&decoder->pending))
      return false;
   if (!vaapi_frame_pool_free(decoder->frames))
      return false;
   free(decoder);
   return true;
}
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_OWNER)

static int vaapi_vp9_owner_decode(void *opaque, const uint8_t *packet,
      size_t size, const rvp9_hw_picture_t *picture)
{
   vaapi_vp9_owner_t *owner = (vaapi_vp9_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.decode
         || size > owner->max_input)
      return -1;
   return owner->decoder.decode(owner->decoder.decoder, packet, size, picture);
}

static int vaapi_vp9_owner_output(void *opaque, unsigned slot,
      video_hw_frame_t *frame)
{
   vaapi_vp9_owner_t *owner = (vaapi_vp9_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.output)
      return -1;
   return owner->decoder.output(owner->decoder.decoder, slot, frame);
}

bool vaapi_vp9_owner_open_with_io(vaapi_vp9_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rvp9_hdr *header,
      const video_color_metadata_t *color, unsigned chroma_position,
      unsigned slots, size_t max_input,
      const vaapi_vp9_runtime_io_t *io, const vaapi_hevc_export_ops_t *exports,
      rvp9_hw_ops_t *ops)
{
   vaapi_vp9_owner_t *owner;
   vaapi_hevc_export_ops_t native_exports;
   video_color_metadata_t resolved;
   unsigned physical;
   bool opened;
   if (!out || *out || !ops || ops->decoder || !path || !*path
         || chroma_position < 1 || chroma_position > 2
         || slots < 10 || slots > 32 || max_input < 128
         || max_input > 64u * 1024u * 1024u
         || !rvp9_color_resolve(header, color, &resolved)
         || header->w < 1 || header->w > 65535 || header->h < 1
         || header->h > 65535 || ((header->w | header->h) & 1))
      return false;
   owner = (vaapi_vp9_owner_t *)calloc(1, sizeof(*owner));
   if (!owner)
      return false;
   *out = owner;
   owner->max_input = max_input;
   physical = slots > 30 ? 32 : slots + 2;
   if (io)
      opened = vaapi_vp9_runtime_open_with_io(&owner->runtime, path, major_id,
            minor_id, (unsigned)header->w, (unsigned)header->h,
            (unsigned)header->bit_depth, physical, io);
   else
      opened = vaapi_vp9_runtime_open(&owner->runtime, path, major_id, minor_id,
            (unsigned)header->w, (unsigned)header->h,
            (unsigned)header->bit_depth, physical);
   if (!opened || !vaapi_vp9_pool_init(&owner->pool, &owner->runtime.session,
             &owner->runtime.submit, slots))
      return false;
   if (exports)
      native_exports = *exports;
   else if (!vaapi_hevc_export_bind(&native_exports, &owner->runtime))
      return false;
   if (!vaapi_vp9_decoder_open_position(&owner->pool, header, color,
             chroma_position, &native_exports, &owner->decoder))
      return false;
   memset(ops, 0, sizeof(*ops));
   ops->decoder = owner;
   ops->decode = vaapi_vp9_owner_decode;
   ops->output = vaapi_vp9_owner_output;
   owner->published = true;
   return true;
}

bool vaapi_vp9_owner_open(vaapi_vp9_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rvp9_hdr *header,
      const video_color_metadata_t *color, unsigned chroma_position,
      unsigned slots, size_t max_input,
      rvp9_hw_ops_t *ops)
{
   return vaapi_vp9_owner_open_with_io(out, path, major_id, minor_id, header,
         color, chroma_position, slots, max_input, NULL, NULL, ops);
}

vaapi_vp9_owner_t *vaapi_vp9_owner_detach(rvp9_hw_ops_t *ops)
{
   vaapi_vp9_owner_t *owner;
   if (!ops || ops->decode != vaapi_vp9_owner_decode
         || ops->output != vaapi_vp9_owner_output || !ops->decoder)
      return NULL;
   owner = (vaapi_vp9_owner_t *)ops->decoder;
   owner->closing = true;
   owner->retired = vaapi_vp9_decoder_detach(&owner->decoder);
   memset(ops, 0, sizeof(*ops));
   return owner;
}

bool vaapi_vp9_owner_retire(vaapi_vp9_owner_t *owner)
{
   if (!owner)
      return true;
   if (owner->published && !owner->closing)
      return false;
   owner->closing = true;
   if (!owner->terminating)
   {
      unsigned i;
      bool polled = false;
      if (owner->decoder.decoder)
         owner->retired = vaapi_vp9_decoder_detach(&owner->decoder);
      if (owner->retired)
      {
         if (!vaapi_vp9_decoder_retire(owner->retired))
            return false;
         owner->retired = NULL;
         polled = true;
      }
      if (owner->pool.active)
      {
         bool pending = false;
         for (i = 0; i < owner->pool.session->slots; i++)
         {
            if (owner->pool.exports[i])
               return false;
            if (!owner->pool.broken && owner->pool.transactions[i].active)
            {
               int status = polled ? 1 : vaapi_vp9_pool_poll(&owner->pool, i);
               if (status > 0)
                  pending = true;
               else if (status < 0)
                  owner->pool.broken = true;
            }
         }
         if (!owner->pool.broken
               && (pending || !vaapi_vp9_pool_close(&owner->pool)))
            return false;
      }
      owner->terminated_display = owner->runtime.display;
      owner->terminating = true;
   }
   if (!vaapi_vp9_runtime_close(&owner->runtime))
      return false;
   if (owner->pool.active && !vaapi_vp9_pool_terminated(
             &owner->pool, owner->terminated_display))
      return false;
   free(owner);
   return true;
}
#endif

#if !defined(VAAPI_VP9_ONLY) || defined(VAAPI_VP9_WITH_BACKEND)

#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)

static void vaapi_vp9_backend_unref(vaapi_vp9_backend_session_t *session)
{
   vaapi_vp9_backend_t *backend;
   if (retro_atomic_fetch_sub_int(&session->refs, 1) != 1)
      return;
   backend = session->backend;
   retro_eventcount_free(&session->wake);
   free(session);
   retro_atomic_fetch_sub_int(&backend->active, 1);
}

static void vaapi_vp9_backend_release(vaapi_vp9_backend_session_t *session)
{
   retro_atomic_store_release_int(&session->state, 1);
   retro_eventcount_notify(&session->wake);
   vaapi_vp9_backend_unref(session);
}

static void *vaapi_vp9_backend_retire(void *opaque)
{
   vaapi_vp9_backend_session_t *session =
         (vaapi_vp9_backend_session_t *)opaque;
   int key;
   for (;;)
   {
      key = retro_eventcount_prepare_wait(&session->wake);
      if (retro_atomic_load_acquire_int(&session->state))
      {
         retro_eventcount_cancel_wait(&session->wake);
         break;
      }
      retro_eventcount_commit_wait(&session->wake, key);
   }
   /* This is the cold retirement executor, never a frame/UI caller. */
   while (!vaapi_vp9_owner_retire(session->retired))
   {
      key = retro_eventcount_prepare_wait(&session->wake);
      retro_eventcount_commit_wait_timeout(&session->wake, key, 10000);
   }
   vaapi_vp9_backend_unref(session);
   return NULL;
}

static int vaapi_vp9_backend_decode(void *opaque, const uint8_t *packet,
      size_t size, const rvp9_hw_picture_t *picture)
{
   vaapi_vp9_backend_session_t *session = (vaapi_vp9_backend_session_t *)opaque;
   return session->native.decode(session->native.decoder, packet, size, picture);
}

static int vaapi_vp9_backend_output(void *opaque, unsigned slot,
      video_hw_frame_t *frame)
{
   vaapi_vp9_backend_session_t *session = (vaapi_vp9_backend_session_t *)opaque;
   return session->native.output(session->native.decoder, slot, frame);
}

static void vaapi_vp9_backend_close(rvp9_hw_ops_t *ops)
{
   vaapi_vp9_backend_session_t *session;
   if (!ops || ops->decode != vaapi_vp9_backend_decode || !ops->decoder)
      return;
   session          = (vaapi_vp9_backend_session_t *)ops->decoder;
   session->retired = vaapi_vp9_owner_detach(&session->native);
   memset(ops, 0, sizeof(*ops));
   vaapi_vp9_backend_release(session);
}

static bool vaapi_vp9_backend_open_config(void *opaque,
      const rvp9_hdr *header, const video_color_metadata_t *container,
      const rvp9_config_t *config, unsigned slots, rvp9_hw_ops_t *ops)
{
   vaapi_vp9_backend_t *backend = (vaapi_vp9_backend_t *)opaque;
   vaapi_vp9_backend_session_t *session;
   video_color_metadata_t constraints, resolved;
   pthread_attr_t attr;
   pthread_t thread;
   char path[1024];
   unsigned major_id, minor_id, position = 2;
   int epoch, active, result;
   if (!ops || ops->decoder || !backend || !header || slots < 10 || slots > 32
         || header->show_existing_frame)
      return false;
   if (config)
   {
      if (config->profile != header->profile
            || config->bit_depth != header->bit_depth || config->chroma > 1
            || !rvp9_config_apply_color(config, container, &constraints))
         return false;
      container = &constraints;
      position = config->chroma ? 2 : 1;
   }
   if (!rvp9_color_resolve(header, container, &resolved))
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   if (epoch <= 0 || !(epoch & 1))
      return false;
   major_id = (unsigned)retro_atomic_load_acquire_int(&backend->major_id);
   minor_id = (unsigned)retro_atomic_load_acquire_int(&backend->minor_id);
   if (retro_atomic_load_acquire_int(&backend->epoch) != epoch)
      return false;
   for (;;)
   {
      active = retro_atomic_load_acquire_int(&backend->active);
      if (active < 0 || (unsigned)active >= backend->max_sessions)
         return false;
      if (retro_atomic_cas_int(&backend->active, active, active + 1))
         break;
   }
   if (!VAAPI_VP9_NODE_PATH(major_id, minor_id, path, sizeof(path))
         || retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   session = (vaapi_vp9_backend_session_t *)calloc(1, sizeof(*session));
   if (!session)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   session->backend = backend;
   if (!retro_eventcount_init(&session->wake))
   {
      free(session);
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   retro_atomic_int_init(&session->state, 0);
   retro_atomic_int_init(&session->refs, 1);
   if (pthread_attr_init(&attr))
   {
      vaapi_vp9_backend_unref(session);
      return false;
   }
   if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
   {
      pthread_attr_destroy(&attr);
      vaapi_vp9_backend_unref(session);
      return false;
   }
   retro_atomic_store_release_int(&session->refs, 2);
   result = pthread_create(&thread, &attr, vaapi_vp9_backend_retire, session);
   pthread_attr_destroy(&attr);
   if (result)
   {
      retro_atomic_store_release_int(&session->refs, 1);
      vaapi_vp9_backend_unref(session);
      return false;
   }
   if (!vaapi_vp9_owner_open(&session->retired, path, major_id, minor_id,
             header, container, position, slots, backend->max_input,
             &session->native))
   {
      vaapi_vp9_backend_release(session);
      return false;
   }
   if (retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      session->retired = vaapi_vp9_owner_detach(&session->native);
      vaapi_vp9_backend_release(session);
      return false;
   }
   memset(ops, 0, sizeof(*ops));
   ops->decoder = session;
   ops->decode  = vaapi_vp9_backend_decode;
   ops->output  = vaapi_vp9_backend_output;
   return true;
}
static bool vaapi_vp9_backend_open_color(void *opaque, const rvp9_hdr *header,
      const video_color_metadata_t *color, unsigned slots, rvp9_hw_ops_t *ops)
{
   return vaapi_vp9_backend_open_config(opaque, header, color, NULL, slots, ops);
}

static bool vaapi_vp9_backend_open(void *opaque, const rvp9_hdr *header,
      unsigned slots, rvp9_hw_ops_t *ops)
{
   return vaapi_vp9_backend_open_config(opaque, header, NULL, NULL, slots, ops);
}

#endif

bool vaapi_vp9_backend_init(
      vaapi_vp9_backend_t *backend, size_t max_input, unsigned max_sessions)
{
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
   if (!backend || max_input < 128 || max_input > 64u * 1024u * 1024u
         || !max_sessions || max_sessions > 8)
      return false;
   memset(backend, 0, sizeof(*backend));
   backend->max_input    = max_input;
   backend->max_sessions = max_sessions;
   retro_atomic_int_init(&backend->epoch, 0);
   retro_atomic_int_init(&backend->major_id, 0);
   retro_atomic_int_init(&backend->minor_id, 0);
   retro_atomic_int_init(&backend->active, 0);
   backend->offer.user  = backend;
   backend->offer.open  = vaapi_vp9_backend_open;
   backend->offer.close = vaapi_vp9_backend_close;
   backend->offer.open_color = vaapi_vp9_backend_open_color;
   backend->offer.open_config = vaapi_vp9_backend_open_config;
   return true;
#else
   (void)backend;
   (void)max_input;
   (void)max_sessions;
   return false;
#endif
}

bool vaapi_vp9_backend_publish(vaapi_vp9_backend_t *backend, void *owner,
      unsigned major_id, unsigned minor_id)
{
   int epoch;
   if (!backend || !backend->offer.open || !owner || major_id > INT_MAX
         || minor_id > INT_MAX)
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   if (epoch < 0)
      return false;
   if (epoch >= INT_MAX - 2)
   {
      retro_atomic_store_release_int(&backend->epoch, -1);
      backend->owner = NULL;
      rvp9_unset_hw_backend(&backend->offer);
      return false;
   }
   if (epoch & 1)
      epoch++;
   retro_atomic_store_release_int(&backend->epoch, epoch);
   retro_atomic_store_release_int(&backend->major_id, (int)major_id);
   retro_atomic_store_release_int(&backend->minor_id, (int)minor_id);
   backend->owner = owner;
   retro_atomic_store_release_int(&backend->epoch, epoch + 1);
   rvp9_set_hw_backend(&backend->offer);
   return true;
}

bool vaapi_vp9_backend_withdraw(vaapi_vp9_backend_t *backend, void *owner)
{
   int epoch;
   if (!backend || !backend->offer.open || !owner || backend->owner != owner)
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   retro_atomic_store_release_int(
         &backend->epoch, epoch == INT_MAX ? -1 : epoch + 1);
   backend->owner = NULL;
   rvp9_unset_hw_backend(&backend->offer);
   return true;
}
#endif

