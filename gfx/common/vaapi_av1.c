/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <formats/image_yuv_blit.h>

#include "vaapi_av1_backend.h"

#if (!defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_BACKEND)) \
      && RARCH_VAAPI_AV1_PARAMS_AVAILABLE && defined(HAVE_THREADS) \
      && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
#include <pthread.h>
#include <rthreads/retro_eventcount.h>

#ifndef VAAPI_AV1_NODE_PATH
#include "vaapi_drm_node.h"
#define VAAPI_AV1_NODE_PATH vaapi_drm_render_path
#endif
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VAAPI_AV1_ONLY and a
 * VAAPI_AV1_WITH_<piece> per piece wanted, of
 * SUBMIT, POOL, DECODER, OWNER, BACKEND. */

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_DECODER)
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE
struct vaapi_av1_decoder
{
   vaapi_hevc_export_t pending;
   vaapi_hevc_export_ops_t exports;
   vaapi_av1_pool_t *pool;
   vaapi_frame_pool_t *frames;
   rav1_sequence_t sequence;
   rav1_grain_t grain[32];
   video_color_metadata_t color;
   unsigned widths[32], heights[32];
   bool closed, failed;
};

static bool vaapi_av1_decoder_acquire(void *owner, unsigned slot, uint64_t *ticket);
static bool vaapi_av1_decoder_current(void *owner, unsigned slot, uint64_t ticket);
static bool vaapi_av1_decoder_release(void *owner, unsigned slot, uint64_t ticket);
static const vaapi_export_owner_ops_t vaapi_av1_decoder_ownership = {
      vaapi_av1_decoder_acquire, vaapi_av1_decoder_current,
      vaapi_av1_decoder_release};
#endif
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_OWNER)
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE
struct vaapi_av1_owner
{
   vaapi_av1_runtime_t runtime;
   vaapi_av1_pool_t pool;
   rav1_hw_ops_t decoder;
   vaapi_av1_decoder_t *retired;
   VADisplay terminated_display;
   size_t max_input;
   bool published, closing, terminating;
};
#endif
#endif

#if (!defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_BACKEND)) \
      && RARCH_VAAPI_AV1_PARAMS_AVAILABLE && defined(HAVE_THREADS) \
      && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
typedef struct vaapi_av1_backend_session
{
   rav1_hw_ops_t native;
   vaapi_av1_owner_t *retired;
   vaapi_av1_backend_t *backend;
   retro_eventcount_t wake;
   retro_atomic_int_t state, refs;
} vaapi_av1_backend_session_t;
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_SUBMIT)

#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE
bool vaapi_av1_submit_start(vaapi_av1_submit_t *t, const vaapi_av1_session_t *s,
                            const vaapi_av1_submit_ops_t *ops,
                            const vaapi_av1_params_t *p,
                            const VASliceParameterBufferAV1 *slices,
                            const uint8_t *data, unsigned size)
{
   vaapi_av1_submit_ops_t native;
   const void *parameters[3];
   unsigned sizes[3], counts[3], i, j, previous = 0;
   static const VABufferType types[3] = {VAPictureParameterBufferType,
                                         VASliceParameterBufferType,
                                         VASliceDataBufferType};
   bool found = false, display_found = false;
   VASurfaceID display;
   if (!t || t->active || !s || !s->ready || s->closing || !ops ||
       !ops->create || !ops->destroy || !ops->begin || !ops->render ||
       !ops->end || !ops->sync || !s->display || s->context == VA_INVALID_ID ||
       s->slots < 9 || s->slots > 32 || !p || !slices || !data || !size ||
       p->target == VA_INVALID_SURFACE ||
       p->target != p->picture.current_frame ||
       s->profile != VAProfileAV1Profile0 || p->picture.profile ||
       (s->depth != 8 && s->depth != 10) ||
       p->picture.bit_depth_idx != (s->depth == 10 ? 1 : 0) ||
       (unsigned)p->picture.frame_width_minus1 + 1 > s->width ||
       (unsigned)p->picture.frame_height_minus1 + 1 > s->height ||
       !p->picture.seq_info_fields.fields.subsampling_x ||
       !p->picture.seq_info_fields.fields.subsampling_y ||
       p->picture.seq_info_fields.fields.mono_chrome ||
       (p->picture.film_grain_info.film_grain_info_fields.bits.apply_grain !=
        (unsigned)(p->picture.current_display_picture != VA_INVALID_SURFACE)) ||
       (p->picture.film_grain_info.film_grain_info_fields.bits.apply_grain &&
        !p->picture.seq_info_fields.fields.film_grain_params_present) ||
       p->picture.current_display_picture == p->target ||
       p->picture.pic_info_fields.bits.large_scale_tile ||
       p->picture.anchor_frames_num || p->picture.anchor_frames_list ||
       !p->picture.tile_cols || p->picture.tile_cols > 64 ||
       !p->picture.tile_rows || p->picture.tile_rows > 64 || !p->tile_count ||
       p->tile_count > 4096 ||
       p->tile_count != (unsigned)p->picture.tile_cols * p->picture.tile_rows ||
       p->picture.context_update_tile_id >= p->tile_count ||
       p->picture.primary_ref_frame > 7)
      return false;
   if (vaapi_av1_overlap(t, sizeof(*t), s, sizeof(*s)) ||
       vaapi_av1_overlap(t, sizeof(*t), p, sizeof(*p)) ||
       vaapi_av1_overlap(t, sizeof(*t), slices,
                         p->tile_count * sizeof(*slices)) ||
       vaapi_av1_overlap(t, sizeof(*t), data, size))
      return false;
   for (i = 0; i < p->tile_count; i++)
   {
      if (!slices[i].slice_data_size || slices[i].slice_data_offset >= size ||
          slices[i].slice_data_size > size - slices[i].slice_data_offset ||
          slices[i].slice_data_flag != VA_SLICE_DATA_FLAG_ALL ||
          slices[i].tile_row != i / p->picture.tile_cols ||
          slices[i].tile_column != i % p->picture.tile_cols ||
          (!i && !slices[i].slice_data_offset) ||
          slices[i].slice_data_offset < previous)
         return false;
      previous = slices[i].slice_data_offset + slices[i].slice_data_size;
   }
   if (previous != size)
      return false;
   if (p->picture.pic_info_fields.bits.frame_type == RAV1_FRAME_INTER ||
       p->picture.pic_info_fields.bits.frame_type == RAV1_FRAME_SWITCH)
      for (i = 0; i < 7; i++)
         if (p->picture.ref_frame_idx[i] > 7 ||
             p->picture.ref_frame_map[p->picture.ref_frame_idx[i]] ==
                VA_INVALID_SURFACE)
            return false;
   display = p->picture.current_display_picture;
   for (i = 0; i < s->slots; i++)
   {
      if (s->surfaces[i] == p->target)
         found = true;
      if (s->surfaces[i] == display)
         display_found = true;
   }
   if (!found || (display != VA_INVALID_SURFACE && !display_found))
      return false;
   for (i = 0; i < 8; i++)
   {
      VASurfaceID ref = p->picture.ref_frame_map[i];
      if (ref == VA_INVALID_SURFACE)
         continue;
      if (ref == p->target || ref == display)
         return false;
      found = false;
      for (j = 0; j < s->slots; j++)
         if (s->surfaces[j] == ref)
            found = true;
      if (!found)
         return false;
   }
   parameters[0] = &p->picture;
   parameters[1] = slices;
   parameters[2] = data;
   sizes[0] = sizeof(p->picture);
   sizes[1] = sizeof(*slices);
   sizes[2] = size;
   counts[0] = counts[2] = 1;
   counts[1] = p->tile_count;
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
      t->error =
         t->ops.create(t->display, s->context, types[i], sizes[i], counts[i],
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
   if (display != VA_INVALID_SURFACE)
      t->surface = display;
   t->submitted = true;
   t->poisoned = false;
   return true;
}
#endif
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_POOL)
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE

static bool vaapi_av1_pool_init_mode(vaapi_av1_pool_t *p,
      const vaapi_av1_session_t *s, const vaapi_av1_submit_ops_t *ops,
      unsigned logical_slots, bool grain)
{
   vaapi_av1_submit_ops_t native;
   uint64_t generation;
   unsigned i, j;
   if (!p || p->active || !s || !s->ready || s->closing || !s->display
         || s->context == VA_INVALID_ID || logical_slots < 9
         || logical_slots > 32 || s->slots < logical_slots || s->slots > 32
         || (grain && s->slots < 18)
         || !ops || vaapi_av1_overlap(p, sizeof(*p), s, sizeof(*s))
         || vaapi_av1_overlap(p, sizeof(*p), ops, sizeof(*ops))
         || !ops->create || !ops->destroy || !ops->begin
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
   p->grain = grain;
   for (i = 0; i < 32; i++)
   {
      p->mapping[i] = -1;
      p->outputs[i] = i;
   }
   p->active = true;
   return true;
}

bool vaapi_av1_pool_init(vaapi_av1_pool_t *p,
      const vaapi_av1_session_t *s, const vaapi_av1_submit_ops_t *ops,
      unsigned logical_slots)
{
   return vaapi_av1_pool_init_mode(p, s, ops, logical_slots, false);
}

bool vaapi_av1_pool_init_grain(vaapi_av1_pool_t *p,
      const vaapi_av1_session_t *s, const vaapi_av1_submit_ops_t *ops,
      unsigned logical_slots)
{
   return vaapi_av1_pool_init_mode(p, s, ops, logical_slots, true);
}

uint32_t vaapi_av1_pool_held(const vaapi_av1_pool_t *p)
{
   unsigned i;
   uint32_t held = 0;
   if (!p || !p->active)
      return 0;
   for (i = 0; i < p->session->slots; i++)
   {
      if (p->transactions[i].active || p->exports[i])
         held |= UINT32_C(1) << i;
      held |= p->reads[i] | p->writes[i];
   }
   return held;
}

int vaapi_av1_pool_decode(vaapi_av1_pool_t *p,
      const rav1_sequence_t *sequence, const rav1_hw_picture_t *picture,
      const uint8_t *data, size_t size)
{
   VASurfaceID view[32];
   vaapi_av1_submit_t *transaction;
   uint32_t held, reads = 0, bit;
   unsigned i, physical, output;
   bool accepted;
   if (!p || !p->active || p->broken || !sequence || !picture || !data || !size
         || size > UINT_MAX || picture->slot < 0
         || (unsigned)picture->slot >= p->logical_slots
         || picture->header.show_existing
         || (picture->grain.params.apply && !p->grain)
         || p->next_generation == (uint64_t)-1
         || sequence->max_width != p->session->width
         || sequence->max_height != p->session->height
         || sequence->bit_depth != p->session->depth
         || vaapi_av1_overlap(p, sizeof(*p), sequence, sizeof(*sequence))
         || vaapi_av1_overlap(p, sizeof(*p), picture, sizeof(*picture))
         || vaapi_av1_overlap(p, sizeof(*p), data, size))
      return -1;
   for (i = 0; i < 8; i++)
   {
      int slot = picture->reference_slots[i];
      int mapped;
      if (slot == -1)
         continue;
      if (slot < 0 || (unsigned)slot >= p->logical_slots
            || slot == picture->slot)
         return -1;
      mapped = p->mapping[slot];
      if (mapped < 0 || !(p->valid & (UINT32_C(1) << mapped)))
         return -1;
      reads |= (UINT32_C(1) << mapped)
            | (UINT32_C(1) << p->outputs[mapped]);
   }
   held = vaapi_av1_pool_held(p) | reads;
   for (physical = 0; physical < p->session->slots; physical++)
      if (!(held & (UINT32_C(1) << physical)))
         break;
   if (physical == p->session->slots)
      return 1;
   output = physical;
   if (picture->grain.params.apply)
   {
      for (output = physical + 1; output < p->session->slots; output++)
         if (!(held & (UINT32_C(1) << output)))
            break;
      if (output == p->session->slots)
         return 1;
   }
   bit = (UINT32_C(1) << physical) | (UINT32_C(1) << output);
   for (i = 0; i < p->logical_slots; i++)
   {
      int mapped = p->mapping[i];
      view[i] = mapped >= 0 &&
            !(bit & ((UINT32_C(1) << mapped) |
                     (UINT32_C(1) << p->outputs[mapped])))
            && (p->valid & (UINT32_C(1) << mapped))
            ? p->session->surfaces[mapped] : VA_INVALID_SURFACE;
   }
   view[picture->slot] = p->session->surfaces[physical];
   if (!vaapi_av1_picture_display(&p->params, p->slices, 4096, data, size,
         sequence, picture, view, p->logical_slots, output != physical
            ? p->session->surfaces[output] : VA_INVALID_SURFACE))
      return -1;
   transaction = &p->transactions[physical];
   accepted = vaapi_av1_submit_start(transaction, p->session, &p->ops,
         &p->params, p->slices, data, (unsigned)size);
   if (transaction->active)
   {
      p->reads[physical] = reads;
      p->writes[physical] = bit;
      p->valid &= ~bit;
      p->ready &= ~bit;
      for (i = 0; i < p->logical_slots; i++)
      {
         int mapped = p->mapping[i];
         if (mapped >= 0 && (bit & ((UINT32_C(1) << mapped) |
                                    (UINT32_C(1) << p->outputs[mapped]))))
            p->mapping[i] = -1;
      }
   }
   if (!accepted)
   {
      if (transaction->active)
         p->broken = true;
      return -1;
   }
   p->mapping[picture->slot] = (int)physical;
   p->outputs[physical] = output;
   p->generation[physical] = p->generation[output] = ++p->next_generation;
   p->valid |= bit;
   return 0;
}

int vaapi_av1_pool_poll(vaapi_av1_pool_t *p, unsigned slot)
{
   vaapi_av1_submit_t *t;
   uint32_t bit;
   int status;
   unsigned i;
   if (!p || !p->active || slot >= p->session->slots)
      return -1;
   bit = UINT32_C(1) << slot;
   t = &p->transactions[slot];
   if (!t->active)
   {
      for (i = 0; i < p->session->slots; i++)
         if (p->writes[i] & bit)
         {
            slot = i;
            t = &p->transactions[slot];
            break;
         }
      if (!t->active)
         return p->ready & bit ? 0 : -1;
   }
   bit = p->writes[slot];
   if (!t->submitted)
   {
      if (vaapi_av1_submit_retire(t))
         p->reads[slot] = p->writes[slot] = 0;
      return -1;
   }
   status = vaapi_av1_submit_poll(t);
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
      if (vaapi_av1_submit_retire(t))
         p->writes[slot] = 0;
   }
   return status;
}

bool vaapi_av1_pool_acquire(vaapi_av1_pool_t *p, unsigned slot, uint64_t *ticket)
{
   if (!p || !p->active || p->broken || !ticket || slot >= p->session->slots
         || !(p->ready & (UINT32_C(1) << slot)) || !p->generation[slot]
         || p->exports[slot] == UINT_MAX)
      return false;
   p->exports[slot]++;
   *ticket = p->generation[slot];
   return true;
}

bool vaapi_av1_pool_current(const vaapi_av1_pool_t *p,
      unsigned slot, uint64_t ticket)
{
   return p && p->active && slot < p->session->slots && ticket
         && p->exports[slot] && p->generation[slot] == ticket;
}

bool vaapi_av1_pool_release(vaapi_av1_pool_t *p, unsigned slot, uint64_t ticket)
{
   if (!vaapi_av1_pool_current(p, slot, ticket))
      return false;
   p->exports[slot]--;
   return true;
}

bool vaapi_av1_pool_close(vaapi_av1_pool_t *p)
{
   uint64_t generation;
   if (!p || !p->active)
      return true;
   if (p->broken || vaapi_av1_pool_held(p))
      return false;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   return true;
}

bool vaapi_av1_pool_terminated(vaapi_av1_pool_t *p, VADisplay display)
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
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_DECODER)
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE

static bool vaapi_av1_decoder_merge(unsigned *value, unsigned coded)
{
   if (coded == 2)
      return true;
   if (!coded || coded > 255 || (*value && *value != 2 && *value != coded))
      return false;
   *value = coded;
   return true;
}

static bool vaapi_av1_decoder_color(const rav1_sequence_t *sequence,
      const video_color_metadata_t *container, video_color_metadata_t *out)
{
   unsigned range;
   if (!vaapi_av1_sequence_valid(sequence))
      return false;
   memset(out, 0, sizeof(*out));
   if (container)
      *out = *container;
   range = sequence->color_range ? 2 : 1;
   if (out->range > 2 || (out->range && out->range != range)
         || !vaapi_av1_decoder_merge(&out->primaries, sequence->color_primaries)
         || !vaapi_av1_decoder_merge(&out->transfer, sequence->transfer_characteristics)
         || !vaapi_av1_decoder_merge(&out->matrix, sequence->matrix_coefficients))
      return false;
   if (out->matrix && out->matrix != 2 && out->matrix != 1
         && out->matrix != 5 && out->matrix != 6 && out->matrix != 9)
      return false;
   out->range = range;
   return true;
}

int vaapi_av1_decoder_poll(vaapi_av1_decoder_t *decoder)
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
            int status = vaapi_av1_pool_poll(decoder->pool, i);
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

static int vaapi_av1_decoder_decode(void *opaque,
      const uint8_t *packet, size_t size, const rav1_sequence_t *sequence,
      const rav1_hw_picture_t *picture)
{
   vaapi_av1_decoder_t *decoder = (vaapi_av1_decoder_t *)opaque;
   int result, physical;
   if (!decoder || decoder->closed || !picture
         || !sequence || memcmp(sequence, &decoder->sequence, sizeof(*sequence))
         || vaapi_av1_decoder_poll(decoder) < 0)
      return -1;
   result = vaapi_av1_pool_decode(decoder->pool, sequence, picture, packet, size);
   if (result < 0)
      decoder->failed = true;
   else if (!result)
   {
      physical = decoder->pool->mapping[picture->slot];
      /* Parser storage is reused before repeat output. */
      decoder->grain[physical] = picture->grain.params;
      physical = (int)decoder->pool->outputs[physical];
      decoder->widths[physical] = picture->setup.size.upscaled_width;
      decoder->heights[physical] = picture->setup.size.height;
   }
   return result;
}

static bool vaapi_av1_decoder_acquire(void *owner, unsigned slot, uint64_t *ticket)
{
   return vaapi_av1_pool_acquire((vaapi_av1_pool_t *)owner, slot, ticket);
}
static bool vaapi_av1_decoder_current(void *owner, unsigned slot, uint64_t ticket)
{
   return vaapi_av1_pool_current((vaapi_av1_pool_t *)owner, slot, ticket);
}
static bool vaapi_av1_decoder_release(void *owner, unsigned slot, uint64_t ticket)
{
   return vaapi_av1_pool_release((vaapi_av1_pool_t *)owner, slot, ticket);
}

static bool vaapi_av1_decoder_grain(const rav1_grain_t *a,
      const rav1_grain_t *b)
{
   unsigned plane, count;
   if (a->apply != b->apply)
      return false;
   if (!a->apply)
      return true;
   if (!vaapi_av1_grain_valid(a) || a->seed != b->seed ||
       a->chroma_scaling_from_luma != b->chroma_scaling_from_luma ||
       a->scaling_shift != b->scaling_shift || a->ar_coeff_lag != b->ar_coeff_lag ||
       a->ar_coeff_shift != b->ar_coeff_shift || a->scale_shift != b->scale_shift ||
       a->overlap != b->overlap ||
       a->clip_to_restricted_range != b->clip_to_restricted_range ||
       memcmp(a->num_points, b->num_points, sizeof(a->num_points)))
      return false;
   for (plane = 0; plane < 3; plane++)
   {
      if (memcmp(a->point_value[plane], b->point_value[plane], a->num_points[plane]) ||
          memcmp(a->point_scaling[plane], b->point_scaling[plane], a->num_points[plane]))
         return false;
      count = 2 * a->ar_coeff_lag * (a->ar_coeff_lag + 1) +
         (plane && a->num_points[0]);
      if ((a->num_points[plane] || (plane && a->chroma_scaling_from_luma)) &&
          memcmp(a->ar_coeffs[plane], b->ar_coeffs[plane], count))
         return false;
      if (plane && a->num_points[plane] &&
          (a->chroma_mult[plane - 1] != b->chroma_mult[plane - 1] ||
           a->chroma_luma_mult[plane - 1] != b->chroma_luma_mult[plane - 1] ||
           a->chroma_offset[plane - 1] != b->chroma_offset[plane - 1]))
         return false;
   }
   return true;
}

static int vaapi_av1_decoder_output(void *opaque, unsigned slot,
      const rav1_grain_t *grain, video_hw_frame_t *out)
{
   vaapi_av1_decoder_t *decoder = (vaapi_av1_decoder_t *)opaque;
   const video_color_metadata_t *color;
   unsigned physical, yuv = 0;
   int mapped;
   if (!decoder || decoder->closed || !grain || !out
         || !decoder->pool->active
         || slot >= decoder->pool->logical_slots)
      return -1;
   mapped = decoder->pool->mapping[slot];
   if (mapped < 0 || !vaapi_av1_decoder_grain(grain, &decoder->grain[mapped])
         || vaapi_av1_decoder_poll(decoder) < 0)
      return -1;
   physical = decoder->pool->outputs[mapped];
   if (decoder->pending.active && decoder->pending.slot != physical)
      return 1;
   if (!decoder->pending.active)
   {
      if (!(decoder->pool->ready & (UINT32_C(1) << physical)))
         return decoder->pool->transactions[mapped].active ? 1 : -1;
      if (!vaapi_export_open(&decoder->pending, decoder->pool,
                decoder->pool->session, &vaapi_av1_decoder_ownership,
                physical, &decoder->exports))
      {
         decoder->failed = true;
         return -1;
      }
   }
   color = &decoder->color;
   if (color->matrix == 1)
      yuv |= IMAGE_YUV_FLAG_BT709;
   if (color->range == 2)
      yuv |= IMAGE_YUV_FLAG_FULL_RANGE;
   return vaapi_frame_export_position(decoder->frames, &decoder->pending,
         0, 0, decoder->widths[physical], decoder->heights[physical], yuv,
         decoder->sequence.chroma_sample_position, color, out);
}

bool vaapi_av1_decoder_open(vaapi_av1_pool_t *pool,
      const rav1_sequence_t *sequence, const video_color_metadata_t *color,
      const vaapi_hevc_export_ops_t *exports,
      rav1_hw_ops_t *ops)
{
   vaapi_av1_decoder_t *decoder;
   video_color_metadata_t resolved;
   const vaapi_av1_session_t *session;
   if (!pool || !pool->active || pool->broken || !ops || ops->decoder
         || (sequence && sequence->film_grain_params_present && !pool->grain)
         || !exports || !exports->surface || !exports->cloexec
         || !exports->close || !exports->identity
         || !vaapi_av1_decoder_color(sequence, color, &resolved))
      return false;
   session = pool->session;
   if (!session || !session->ready || session->closing
         || sequence->max_width != session->width
         || sequence->max_height != session->height
         || sequence->bit_depth != session->depth
         || ((session->width | session->height) & 1))
      return false;
   decoder = (vaapi_av1_decoder_t *)calloc(1, sizeof(*decoder));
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
   decoder->color = resolved;
   decoder->sequence = *sequence;
   memset(ops, 0, sizeof(*ops));
   ops->decoder = decoder;
   ops->decode = vaapi_av1_decoder_decode;
   ops->output = vaapi_av1_decoder_output;
   return true;
}

vaapi_av1_decoder_t *vaapi_av1_decoder_detach(rav1_hw_ops_t *ops)
{
   vaapi_av1_decoder_t *decoder;
   if (!ops || ops->decode != vaapi_av1_decoder_decode
         || ops->output != vaapi_av1_decoder_output || !ops->decoder)
      return NULL;
   decoder = (vaapi_av1_decoder_t *)ops->decoder;
   decoder->closed = true;
   vaapi_frame_pool_close(decoder->frames);
   memset(ops, 0, sizeof(*ops));
   return decoder;
}

bool vaapi_av1_decoder_retire(vaapi_av1_decoder_t *decoder)
{
   if (!decoder)
      return true;
   if (!decoder->closed)
      return false;
   vaapi_av1_decoder_poll(decoder);
   if (decoder->pending.active && !vaapi_hevc_export_close(&decoder->pending))
      return false;
   if (!vaapi_frame_pool_free(decoder->frames))
      return false;
   free(decoder);
   return true;
}

#endif
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_OWNER)
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE

static int vaapi_av1_owner_decode(void *opaque, const uint8_t *packet,
      size_t size, const rav1_sequence_t *sequence,
      const rav1_hw_picture_t *picture)
{
   vaapi_av1_owner_t *owner = (vaapi_av1_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.decode
         || size > owner->max_input)
      return -1;
   return owner->decoder.decode(owner->decoder.decoder, packet, size, sequence, picture);
}

static int vaapi_av1_owner_output(void *opaque, unsigned slot,
      const rav1_grain_t *grain, video_hw_frame_t *frame)
{
   vaapi_av1_owner_t *owner = (vaapi_av1_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.output)
      return -1;
   return owner->decoder.output(owner->decoder.decoder, slot, grain, frame);
}

bool vaapi_av1_owner_open_with_io(vaapi_av1_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rav1_sequence_t *sequence,
      const video_color_metadata_t *color,
      unsigned slots, size_t max_input,
      const vaapi_av1_runtime_io_t *io, const vaapi_hevc_export_ops_t *exports,
      rav1_hw_ops_t *ops)
{
   vaapi_av1_owner_t *owner;
   vaapi_hevc_export_ops_t native_exports;
   unsigned physical;
   bool opened;
   if (!out || *out || !ops || ops->decoder || !path || !*path
         || slots < 9 || slots > 32 || max_input < 128
         || max_input > 64u * 1024u * 1024u
         || !vaapi_av1_sequence_valid(sequence)
         || sequence->max_width > 65535 || sequence->max_height > 65535
         || ((sequence->max_width | sequence->max_height) & 1))
      return false;
   owner = (vaapi_av1_owner_t *)calloc(1, sizeof(*owner));
   if (!owner)
      return false;
   *out = owner;
   owner->max_input = max_input;
   physical = slots > 29 ? 32 : slots + 3;
   /* Eight reference pairs, a target pair and three retained displays. */
   if (sequence->film_grain_params_present && physical < 21)
      physical = 21;
   if (io)
      opened = vaapi_av1_runtime_open_with_io(&owner->runtime, path, major_id,
            minor_id, sequence->max_width, sequence->max_height,
            sequence->bit_depth, physical, io);
   else
      opened = vaapi_av1_runtime_open(&owner->runtime, path, major_id, minor_id,
            sequence->max_width, sequence->max_height,
            sequence->bit_depth, physical);
   if (!opened || !(sequence->film_grain_params_present
         ? vaapi_av1_pool_init_grain(&owner->pool, &owner->runtime.session,
               &owner->runtime.submit, slots)
         : vaapi_av1_pool_init(&owner->pool, &owner->runtime.session,
               &owner->runtime.submit, slots)))
      return false;
   if (exports)
      native_exports = *exports;
   else if (!vaapi_hevc_export_bind(&native_exports, &owner->runtime))
      return false;
   if (!vaapi_av1_decoder_open(&owner->pool, sequence, color,
             &native_exports, &owner->decoder))
      return false;
   memset(ops, 0, sizeof(*ops));
   ops->decoder = owner;
   ops->decode = vaapi_av1_owner_decode;
   ops->output = vaapi_av1_owner_output;
   owner->published = true;
   return true;
}

bool vaapi_av1_owner_open(vaapi_av1_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rav1_sequence_t *sequence,
      const video_color_metadata_t *color,
      unsigned slots, size_t max_input,
      rav1_hw_ops_t *ops)
{
   return vaapi_av1_owner_open_with_io(out, path, major_id, minor_id, sequence,
         color, slots, max_input, NULL, NULL, ops);
}

vaapi_av1_owner_t *vaapi_av1_owner_detach(rav1_hw_ops_t *ops)
{
   vaapi_av1_owner_t *owner;
   if (!ops || ops->decode != vaapi_av1_owner_decode
         || ops->output != vaapi_av1_owner_output || !ops->decoder)
      return NULL;
   owner = (vaapi_av1_owner_t *)ops->decoder;
   owner->closing = true;
   owner->retired = vaapi_av1_decoder_detach(&owner->decoder);
   memset(ops, 0, sizeof(*ops));
   return owner;
}

bool vaapi_av1_owner_retire(vaapi_av1_owner_t *owner)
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
         owner->retired = vaapi_av1_decoder_detach(&owner->decoder);
      if (owner->retired)
      {
         if (!vaapi_av1_decoder_retire(owner->retired))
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
               int status = polled ? 1 : vaapi_av1_pool_poll(&owner->pool, i);
               if (status > 0)
                  pending = true;
               else if (status < 0)
                  owner->pool.broken = true;
            }
         }
         if (!owner->pool.broken
               && (pending || !vaapi_av1_pool_close(&owner->pool)))
            return false;
      }
      owner->terminated_display = owner->runtime.display;
      owner->terminating = true;
   }
   if (!vaapi_av1_runtime_close(&owner->runtime))
      return false;
   if (owner->pool.active && !vaapi_av1_pool_terminated(
             &owner->pool, owner->terminated_display))
      return false;
   free(owner);
   return true;
}

#endif
#endif

#if !defined(VAAPI_AV1_ONLY) || defined(VAAPI_AV1_WITH_BACKEND)

#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE && defined(HAVE_THREADS) \
      && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)

static void vaapi_av1_backend_unref(vaapi_av1_backend_session_t *session)
{
   vaapi_av1_backend_t *backend;
   if (retro_atomic_fetch_sub_int(&session->refs, 1) != 1)
      return;
   backend = session->backend;
   retro_eventcount_free(&session->wake);
   free(session);
   retro_atomic_fetch_sub_int(&backend->active, 1);
}

static void vaapi_av1_backend_release(vaapi_av1_backend_session_t *session)
{
   retro_atomic_store_release_int(&session->state, 1);
   retro_eventcount_notify(&session->wake);
   vaapi_av1_backend_unref(session);
}

static void *vaapi_av1_backend_retire(void *opaque)
{
   vaapi_av1_backend_session_t *session =
         (vaapi_av1_backend_session_t *)opaque;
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
   while (!vaapi_av1_owner_retire(session->retired))
   {
      key = retro_eventcount_prepare_wait(&session->wake);
      retro_eventcount_commit_wait_timeout(&session->wake, key, 10000);
   }
   vaapi_av1_backend_unref(session);
   return NULL;
}

static int vaapi_av1_backend_decode(void *opaque, const uint8_t *packet,
      size_t size, const rav1_sequence_t *sequence,
      const rav1_hw_picture_t *picture)
{
   vaapi_av1_backend_session_t *session = (vaapi_av1_backend_session_t *)opaque;
   return session->native.decode(session->native.decoder, packet, size, sequence, picture);
}

static int vaapi_av1_backend_output(void *opaque, unsigned slot,
      const rav1_grain_t *grain, video_hw_frame_t *frame)
{
   vaapi_av1_backend_session_t *session = (vaapi_av1_backend_session_t *)opaque;
   return session->native.output(session->native.decoder, slot, grain, frame);
}

static void vaapi_av1_backend_close(rav1_hw_ops_t *ops)
{
   vaapi_av1_backend_session_t *session;
   if (!ops || ops->decode != vaapi_av1_backend_decode || !ops->decoder)
      return;
   session          = (vaapi_av1_backend_session_t *)ops->decoder;
   session->retired = vaapi_av1_owner_detach(&session->native);
   memset(ops, 0, sizeof(*ops));
   vaapi_av1_backend_release(session);
}

static bool vaapi_av1_backend_open_config(void *opaque,
      const rav1_sequence_t *sequence, const rav1_obu_t *sequence_obu,
      const video_color_metadata_t *container, unsigned slots, rav1_hw_ops_t *ops)
{
   vaapi_av1_backend_t *backend = (vaapi_av1_backend_t *)opaque;
   vaapi_av1_backend_session_t *session;
   pthread_attr_t attr;
   pthread_t thread;
   char path[1024];
   unsigned major_id, minor_id;
   int epoch, active, result;
   (void)sequence_obu;
   if (!ops || ops->decoder || !backend || slots < 9 || slots > 32
         || !vaapi_av1_sequence_valid(sequence))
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
   if (!VAAPI_AV1_NODE_PATH(major_id, minor_id, path, sizeof(path))
         || retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   session = (vaapi_av1_backend_session_t *)calloc(1, sizeof(*session));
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
      vaapi_av1_backend_unref(session);
      return false;
   }
   if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
   {
      pthread_attr_destroy(&attr);
      vaapi_av1_backend_unref(session);
      return false;
   }
   retro_atomic_store_release_int(&session->refs, 2);
   result = pthread_create(&thread, &attr, vaapi_av1_backend_retire, session);
   pthread_attr_destroy(&attr);
   if (result)
   {
      retro_atomic_store_release_int(&session->refs, 1);
      vaapi_av1_backend_unref(session);
      return false;
   }
   if (!vaapi_av1_owner_open(&session->retired, path, major_id, minor_id,
             sequence, container, slots, backend->max_input,
             &session->native))
   {
      vaapi_av1_backend_release(session);
      return false;
   }
   if (retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      session->retired = vaapi_av1_owner_detach(&session->native);
      vaapi_av1_backend_release(session);
      return false;
   }
   memset(ops, 0, sizeof(*ops));
   ops->decoder = session;
   ops->decode  = vaapi_av1_backend_decode;
   ops->output  = vaapi_av1_backend_output;
   return true;
}
static bool vaapi_av1_backend_open(void *opaque, const rav1_sequence_t *sequence,
      unsigned slots, rav1_hw_ops_t *ops)
{
   return vaapi_av1_backend_open_config(opaque, sequence, NULL, NULL, slots, ops);
}

#endif

bool vaapi_av1_backend_init(
      vaapi_av1_backend_t *backend, size_t max_input, unsigned max_sessions)
{
#if RARCH_VAAPI_AV1_PARAMS_AVAILABLE && defined(HAVE_THREADS) \
      && defined(RETRO_ATOMIC_LOCK_FREE)                   \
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
   backend->offer.open  = vaapi_av1_backend_open;
   backend->offer.close = vaapi_av1_backend_close;
   backend->offer.open_config = vaapi_av1_backend_open_config;
   return true;
#else
   (void)backend;
   (void)max_input;
   (void)max_sessions;
   return false;
#endif
}

bool vaapi_av1_backend_publish(vaapi_av1_backend_t *backend, void *owner,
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
      rav1_unset_hw_backend(&backend->offer);
      return false;
   }
   if (epoch & 1)
      epoch++;
   retro_atomic_store_release_int(&backend->epoch, epoch);
   retro_atomic_store_release_int(&backend->major_id, (int)major_id);
   retro_atomic_store_release_int(&backend->minor_id, (int)minor_id);
   backend->owner = owner;
   retro_atomic_store_release_int(&backend->epoch, epoch + 1);
   rav1_set_hw_backend(&backend->offer);
   return true;
}

bool vaapi_av1_backend_withdraw(vaapi_av1_backend_t *backend, void *owner)
{
   int epoch;
   if (!backend || !backend->offer.open || !owner || backend->owner != owner)
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   retro_atomic_store_release_int(
         &backend->epoch, epoch == INT_MAX ? -1 : epoch + 1);
   backend->owner = NULL;
   rav1_unset_hw_backend(&backend->offer);
   return true;
}
#endif

