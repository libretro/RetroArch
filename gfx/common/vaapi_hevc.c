/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <formats/image_yuv_blit.h>

#include "vaapi_hevc_backend.h"
#include "vaapi_vp9_runtime.h"
#include "vaapi_av1_runtime.h"

#if (!defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_RUNTIME)) \
      && defined(__linux__) && !defined(__ANDROID__) && defined(NEED_DYNAMIC)       \
      && !defined(VAAPI_HEVC_RUNTIME_TEST)
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include "vaapi_drm_node.h"
#define VAAPI_HEVC_NATIVE_RUNTIME 1
#endif

#if (!defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_EXPORT)) \
      && defined(__linux__) && !defined(__ANDROID__)
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#endif

#if (!defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
#include <pthread.h>
#include <rthreads/retro_eventcount.h>

#ifndef VAAPI_HEVC_NODE_PATH
#include "vaapi_drm_node.h"
#define VAAPI_HEVC_NODE_PATH vaapi_drm_render_path
#endif
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VAAPI_HEVC_ONLY and a
 * VAAPI_HEVC_WITH_<piece> per piece wanted, of
 * SUBMIT, SESSION, RUNTIME, POOL, EXPORT, DECODER, OWNER, BACKEND. */

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_SESSION)
typedef union vaapi_hevc_query
{
   VAProfile profiles[256];
   VAEntrypoint entrypoints[256];
   VASurfaceAttrib surfaces[64];
} vaapi_hevc_query_t;
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_DECODER)
struct vaapi_hevc_decoder
{
   vaapi_hevc_export_t pending;
   vaapi_hevc_export_ops_t exports;
   vaapi_hevc_pool_t *pool;
   vaapi_frame_pool_t *frames;
   rh265_video_params_t params;
   video_color_metadata_t color;
   unsigned width, height, yuv;
   bool closed, failed;
};
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_OWNER)
struct vaapi_hevc_owner
{
   vaapi_hevc_runtime_t runtime;
   vaapi_hevc_pool_t pool;
   rh265_hw_ops_t decoder;
   vaapi_hevc_decoder_t *retired;
   vaapi_hevc_short_work_t *work;
   vaapi_hevc_long_work_t *long_work;
   VADisplay terminated_display;
   bool published, closing, terminating;
};
#endif

#if (!defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_BACKEND)) \
      && defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)
typedef struct vaapi_hevc_backend_session
{
   rh265_hw_ops_t native;
   vaapi_hevc_owner_t *retired;
   vaapi_hevc_backend_t *backend;
   retro_eventcount_t wake;
   retro_atomic_int_t state, refs;
} vaapi_hevc_backend_session_t;
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_SUBMIT)

static bool vaapi_hevc_submit_buffers(vaapi_hevc_submit_t *t,
      const vaapi_hevc_session_t *s, const vaapi_hevc_submit_ops_t *ops,
      const VAPictureParameterBufferHEVC *picture,
      const VAIQMatrixBufferHEVC *matrix, const void *slices, unsigned count,
      const uint8_t *data, unsigned size, const uint32_t *entries,
      unsigned num_entries)
{
   vaapi_hevc_submit_ops_t native;
   unsigned i, j, element, used_entries = 0;
   bool found = false;
   if (!t || t->active || !s || !s->ready || s->closing || !ops || !ops->create
         || !ops->destroy || !ops->begin || !ops->render || !ops->end
         || !ops->sync || !s->display || s->context == VA_INVALID_ID
         || !s->slots || s->slots > 32 || !picture || !slices || !count
         || count > 256 || !data || !size || num_entries > 65535
         || (num_entries && !entries)
         || (num_entries && s->slice_mode != VA_DEC_SLICE_MODE_NORMAL)
         || (s->slice_mode != VA_DEC_SLICE_MODE_BASE
               && s->slice_mode != VA_DEC_SLICE_MODE_NORMAL))
      return false;
   for (i = 0; i < s->slots; i++)
      if (s->surfaces[i] == picture->CurrPic.picture_id)
         found = true;
   if (!found || picture->CurrPic.picture_id == VA_INVALID_SURFACE)
      return false;
   if (picture->pic_width_in_luma_samples != s->width
         || picture->pic_height_in_luma_samples != s->height
         || picture->bit_depth_luma_minus8 + 8u != s->depth
         || picture->bit_depth_chroma_minus8 + 8u != s->depth
         || !!matrix != !!picture->pic_fields.bits.scaling_list_enabled_flag)
      return false;
   element = s->slice_mode == VA_DEC_SLICE_MODE_BASE
         ? sizeof(VASliceParameterBufferBase)
         : sizeof(VASliceParameterBufferHEVC);
   for (i = 0; i < count; i++)
   {
      VASliceParameterBufferBase base;
      memcpy(&base, (const uint8_t *)slices + i * element, sizeof(base));
      if (!base.slice_data_size || base.slice_data_offset > size
            || base.slice_data_size > size - base.slice_data_offset
            || base.slice_data_flag != VA_SLICE_DATA_FLAG_ALL)
         return false;
      if (s->slice_mode == VA_DEC_SLICE_MODE_NORMAL)
      {
         const VASliceParameterBufferHEVC *slice =
               &((const VASliceParameterBufferHEVC *)slices)[i];
         unsigned n   = slice->num_entry_point_offsets;
         size_t bytes = slice->slice_data_byte_offset;
         if (bytes > base.slice_data_size
               || slice->slice_data_num_emu_prevn_bytes
                     > base.slice_data_size - bytes)
            return false;
         bytes += slice->slice_data_num_emu_prevn_bytes;
         if (n > num_entries - used_entries
               || (n && slice->entry_offset_to_subset_array != used_entries))
            return false;
         for (j = 0; j < n; j++)
         {
            uint32_t entry = entries[used_entries + j];
            if (entry >= base.slice_data_size - bytes)
               return false;
            bytes += (size_t)entry + 1;
         }
         if (n && bytes >= base.slice_data_size)
            return false;
         used_entries += n;
      }
   }
   if (used_entries != num_entries)
      return false;
   native = *ops;
   memset(t, 0, sizeof(*t));
   t->ops     = native;
   t->display = s->display;
   t->surface = picture->CurrPic.picture_id;
   t->active  = true;
   for (i = 0; i < 5; i++)
      t->buffers[i] = VA_INVALID_ID;
#define VAAPI_HEVC_BUFFER(type, bytes, elements, pointer)                      \
   do                                                                          \
   {                                                                           \
      t->error = t->ops.create(t->display, s->context, type, bytes, elements,  \
            (void *)(pointer), &t->buffers[t->count]);                         \
      t->count++;                                                              \
      for (j = 0; j + 1 < t->count; j++)                                       \
         if (t->buffers[j] == t->buffers[t->count - 1])                        \
         {                                                                     \
            t->buffers[t->count - 1] = VA_INVALID_ID;                          \
            t->error                 = VA_STATUS_ERROR_OPERATION_FAILED;       \
            return false;                                                      \
         }                                                                     \
      if (t->error != VA_STATUS_SUCCESS)                                       \
         return false;                                                         \
      if (t->buffers[t->count - 1] == VA_INVALID_ID)                           \
      {                                                                        \
         t->error = VA_STATUS_ERROR_OPERATION_FAILED;                          \
         return false;                                                         \
      }                                                                        \
   } while (0)
   VAAPI_HEVC_BUFFER(
         VAPictureParameterBufferType, sizeof(*picture), 1, picture);
   if (matrix)
      VAAPI_HEVC_BUFFER(VAIQMatrixBufferType, sizeof(*matrix), 1, matrix);
   VAAPI_HEVC_BUFFER(VASliceParameterBufferType, element, count, slices);
   if (num_entries)
      VAAPI_HEVC_BUFFER(VASubsetsParameterBufferType,
            num_entries * sizeof(*entries), 1, entries);
   VAAPI_HEVC_BUFFER(VASliceDataBufferType, size, 1, data);
#undef VAAPI_HEVC_BUFFER
   t->poisoned = true;
   t->error    = t->ops.begin(t->display, s->context, t->surface);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->error = t->ops.render(t->display, s->context, t->buffers, (int)t->count);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->error = t->ops.end(t->display, s->context);
   if (t->error != VA_STATUS_SUCCESS)
      return false;
   t->submitted = true;
   t->poisoned  = false;
   return true;
}

bool vaapi_hevc_submit_start(vaapi_hevc_submit_t *t,
      const vaapi_hevc_session_t *s, const vaapi_hevc_submit_ops_t *ops,
      const VAPictureParameterBufferHEVC *picture,
      const VAIQMatrixBufferHEVC *matrix, const void *slices, unsigned count,
      const uint8_t *data, unsigned size)
{
   return vaapi_hevc_submit_buffers(
         t, s, ops, picture, matrix, slices, count, data, size, NULL, 0);
}

bool vaapi_hevc_submit_start_entries(vaapi_hevc_submit_t *t,
      const vaapi_hevc_session_t *s, const vaapi_hevc_submit_ops_t *ops,
      const VAPictureParameterBufferHEVC *picture,
      const VAIQMatrixBufferHEVC *matrix,
      const VASliceParameterBufferHEVC *slices, unsigned count,
      const uint8_t *data, unsigned size, const uint32_t *entries,
      unsigned num_entries)
{
   if (!s || s->slice_mode != VA_DEC_SLICE_MODE_NORMAL)
      return false;
   return vaapi_hevc_submit_buffers(t, s, ops, picture, matrix, slices, count,
         data, size, entries, num_entries);
}
int vaapi_hevc_submit_poll(vaapi_hevc_submit_t *t)
{
   if (!t || !t->active || !t->submitted || t->poisoned)
      return -1;
   if (t->complete)
      return t->completion == VA_STATUS_SUCCESS ? 0 : -1;
   t->error = t->ops.sync(t->display, t->surface, 0);
   if (t->error == VA_STATUS_ERROR_TIMEDOUT)
      return 1;
   if (t->error == VA_STATUS_SUCCESS
         || t->error == VA_STATUS_ERROR_DECODING_ERROR)
   {
      t->complete   = true;
      t->completion = t->error;
      return t->completion == VA_STATUS_SUCCESS ? 0 : -1;
   }
   t->poisoned = true;
   return -1;
}
bool vaapi_hevc_submit_retire(vaapi_hevc_submit_t *t)
{
   unsigned i;
   bool failed = false;
   if (!t || !t->active)
      return true;
   if (t->poisoned || (t->submitted && !t->complete))
      return false;
   for (i = 0; i < t->count; i++)
      if (t->buffers[i] != VA_INVALID_ID)
      {
         VAStatus status = t->ops.destroy(t->display, t->buffers[i]);
         if (status == VA_STATUS_SUCCESS)
            t->buffers[i] = VA_INVALID_ID;
         else
         {
            t->error = status;
            failed   = true;
         }
      }
   if (failed)
      return false;
   memset(t, 0, sizeof(*t));
   return true;
}
bool vaapi_hevc_submit_terminated(vaapi_hevc_submit_t *t, VADisplay display)
{
   if (!t || !t->active || !display || t->display != display)
      return false;
   memset(t, 0, sizeof(*t));
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_SESSION)
static bool vaapi_hevc_session_surfaces(vaapi_hevc_session_t *s)
{
   unsigned i, j;
   bool complete = true;
   for (i = 0; i < s->slots; i++)
   {
      if (s->surfaces[i] == VA_INVALID_SURFACE)
      {
         complete = false;
         continue;
      }
      for (j = 0; j < i; j++)
         if (s->surfaces[i] == s->surfaces[j])
         {
            s->surfaces[i] = VA_INVALID_SURFACE;
            complete       = false;
            break;
         }
   }
   return complete;
}

static bool vaapi_session_open(vaapi_hevc_session_t *s, VADisplay display,
      const vaapi_hevc_session_ops_t *ops, unsigned width, unsigned height,
      unsigned depth, unsigned slots, unsigned slice_mode, bool vp9, bool av1)
{
   vaapi_hevc_query_t *q;
   vaapi_hevc_session_ops_t native;
   VAConfigAttrib attrs[4];
   VASurfaceAttrib request[2];
   VAProfile profile = vp9
         ? (depth == 10 ? VAProfileVP9Profile2 : VAProfileVP9Profile0)
         : (depth == 10 ? VAProfileHEVCMain10 : VAProfileHEVCMain);
   unsigned format = depth == 10 ? VA_RT_FORMAT_YUV420_10 : VA_RT_FORMAT_YUV420;
   unsigned fourcc = depth == 10 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
   bool frame      = vp9 || av1;
   unsigned minimum_slots = av1 ? 9u : vp9 ? 10u : 2u;
   unsigned i, count, requests = 1, config_attrs = frame ? 1 : 2;
   unsigned width_attr = frame ? 1 : 2, height_attr = frame ? 2 : 3;
   int maximum, n;
   bool found;
   if (av1)
   {
#if VA_CHECK_VERSION(1, 8, 0)
      profile = VAProfileAV1Profile0;
#else
      return false;
#endif
   }
   if ((vp9 && av1) || !s || s->initialized || !display || !ops
         || !ops->max_profiles || !ops->profiles || !ops->max_entrypoints
         || !ops->entrypoints || !ops->attributes || !ops->create_config
         || !ops->destroy_config || !ops->surface_attributes
         || !ops->create_surfaces || !ops->destroy_surfaces
         || !ops->create_context || !ops->destroy_context
         || width < (frame ? 1u : 8u) || width > (av1 ? 65536u : 65535u)
         || height < (frame ? 1u : 8u) || height > (av1 ? 65536u : 65535u)
         || (!frame && ((width & 1) || (height & 1)))
         || (depth != 8 && depth != 10) || slots < minimum_slots || slots > 32
         || (slice_mode != VAAPI_HEVC_SLICE_AUTO
               && slice_mode != VA_DEC_SLICE_MODE_NORMAL
               && slice_mode != VA_DEC_SLICE_MODE_BASE))
      return false;
   native = *ops;
   memset(s, 0, sizeof(*s));
   s->ops         = native;
   s->display     = display;
   ops            = &s->ops;
   s->width       = width;
   s->height      = height;
   s->depth       = depth;
   s->profile     = profile;
   s->slots       = slots;
   s->slice_mode  = slice_mode;
   s->initialized = true;
   s->config      = VA_INVALID_ID;
   s->context     = VA_INVALID_ID;
   for (i = 0; i < 32; i++)
      s->surfaces[i] = VA_INVALID_SURFACE;
   s->error = VA_STATUS_ERROR_ALLOCATION_FAILED;
   q        = (vaapi_hevc_query_t *)calloc(1, sizeof(*q));
   if (!q)
      return false;
   s->error = VA_STATUS_ERROR_OPERATION_FAILED;
   maximum  = ops->max_profiles(display);
   if (maximum < 1 || maximum > 256)
      goto done;
   n        = maximum;
   s->error = ops->profiles(display, q->profiles, &n);
   if (s->error != VA_STATUS_SUCCESS || n < 0 || n > maximum)
      goto failed;
   found = false;
   for (i = 0; i < (unsigned)n; i++)
      if (q->profiles[i] == profile)
         found = true;
   if (!found)
   {
      s->error = VA_STATUS_ERROR_UNSUPPORTED_PROFILE;
      goto done;
   }
   maximum = ops->max_entrypoints(display);
   if (maximum < 1 || maximum > 256)
      goto failed;
   n        = maximum;
   s->error = ops->entrypoints(display, profile, q->entrypoints, &n);
   if (s->error != VA_STATUS_SUCCESS || n < 0 || n > maximum)
      goto failed;
   found = false;
   for (i = 0; i < (unsigned)n; i++)
      if (q->entrypoints[i] == VAEntrypointVLD)
         found = true;
   if (!found)
   {
      s->error = VA_STATUS_ERROR_UNSUPPORTED_ENTRYPOINT;
      goto done;
   }
   memset(attrs, 0, sizeof(attrs));
   attrs[0].type           = VAConfigAttribRTFormat;
   attrs[1].type           = VAConfigAttribDecSliceMode;
   attrs[width_attr].type  = VAConfigAttribMaxPictureWidth;
   attrs[height_attr].type = VAConfigAttribMaxPictureHeight;
   for (i = 0; i < 4; i++)
      attrs[i].value = VA_ATTRIB_NOT_SUPPORTED;
   s->error = ops->attributes(
         display, profile, VAEntrypointVLD, attrs, frame ? 3 : 4);
   if (s->error != VA_STATUS_SUCCESS)
      goto done;
   if (attrs[0].value == VA_ATTRIB_NOT_SUPPORTED || !(attrs[0].value & format))
   {
      s->error = VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
      goto done;
   }
   if (!frame && slice_mode == VAAPI_HEVC_SLICE_AUTO)
   {
      if (attrs[1].value == VA_ATTRIB_NOT_SUPPORTED
            || (attrs[1].value & VA_DEC_SLICE_MODE_NORMAL))
         slice_mode = VA_DEC_SLICE_MODE_NORMAL;
      else
         slice_mode = VA_DEC_SLICE_MODE_BASE;
      s->slice_mode = slice_mode;
   }
   if (!frame && attrs[1].value == VA_ATTRIB_NOT_SUPPORTED
         && slice_mode == VA_DEC_SLICE_MODE_NORMAL)
      config_attrs = 1;
   else if (!frame
         && (attrs[1].value == VA_ATTRIB_NOT_SUPPORTED
               || !(attrs[1].value & slice_mode)))
   {
      s->error = VA_STATUS_ERROR_ATTR_NOT_SUPPORTED;
      goto done;
   }
   if ((attrs[width_attr].value != VA_ATTRIB_NOT_SUPPORTED
             && width > attrs[width_attr].value)
         || (attrs[height_attr].value != VA_ATTRIB_NOT_SUPPORTED
               && height > attrs[height_attr].value))
   {
      s->error = VA_STATUS_ERROR_RESOLUTION_NOT_SUPPORTED;
      goto done;
   }
   attrs[0].value = format;
   if (!frame)
      attrs[1].value = slice_mode;
   s->error = ops->create_config(display, profile, VAEntrypointVLD, attrs,
         (int)config_attrs, &s->config);
   if (s->error != VA_STATUS_SUCCESS || s->config == VA_INVALID_ID)
      goto failed;
   count    = 0;
   s->error = ops->surface_attributes(display, s->config, NULL, &count);
   if (s->error != VA_STATUS_SUCCESS || !count || count > 64)
      goto failed;
   memset(q, 0, sizeof(*q));
   s->error = ops->surface_attributes(display, s->config, q->surfaces, &count);
   if (s->error != VA_STATUS_SUCCESS || count > 64)
      goto failed;
   memset(request, 0, sizeof(request));
   found = false;
   for (i = 0; i < count; i++)
   {
      const VASurfaceAttrib *a = &q->surfaces[i];
      if (!(a->flags & VA_SURFACE_ATTRIB_SETTABLE)
            || a->value.type != VAGenericValueTypeInteger)
         continue;
      if (a->type == VASurfaceAttribPixelFormat
            && (unsigned)a->value.value.i == fourcc)
         found = true;
      if (a->type == VASurfaceAttribUsageHint
            && (a->value.value.i & VA_SURFACE_ATTRIB_USAGE_HINT_DECODER))
      {
         request[1].type          = VASurfaceAttribUsageHint;
         request[1].flags         = VA_SURFACE_ATTRIB_SETTABLE;
         request[1].value.type    = VAGenericValueTypeInteger;
         request[1].value.value.i = VA_SURFACE_ATTRIB_USAGE_HINT_DECODER;
         requests                 = 2;
      }
   }
   if (!found)
   {
      s->error = VA_STATUS_ERROR_UNSUPPORTED_RT_FORMAT;
      goto done;
   }
   request[0].type          = VASurfaceAttribPixelFormat;
   request[0].flags         = VA_SURFACE_ATTRIB_SETTABLE;
   request[0].value.type    = VAGenericValueTypeInteger;
   request[0].value.value.i = (int)fourcc;
   s->error                 = ops->create_surfaces(
         display, format, width, height, s->surfaces, slots, request, requests);
   found = vaapi_hevc_session_surfaces(s);
   if (s->error != VA_STATUS_SUCCESS)
      goto done;
   if (!found)
      goto failed;
   s->error = ops->create_context(display, s->config, (int)width, (int)height,
         VA_PROGRESSIVE, s->surfaces, (int)slots, &s->context);
   if (s->error != VA_STATUS_SUCCESS || s->context == VA_INVALID_ID)
      goto failed;
   s->ready = true;
   goto done;
failed:
   if (s->error == VA_STATUS_SUCCESS)
      s->error = VA_STATUS_ERROR_OPERATION_FAILED;
done:
   free(q);
   return s->ready;
}
bool vaapi_hevc_session_open(vaapi_hevc_session_t *s, VADisplay display,
      const vaapi_hevc_session_ops_t *ops, unsigned width, unsigned height,
      unsigned depth, unsigned slots, unsigned slice_mode)
{
   return vaapi_session_open(s, display, ops, width, height, depth, slots,
         slice_mode, false, false);
}

bool vaapi_vp9_session_open(vaapi_vp9_session_t *s, VADisplay display,
      const vaapi_vp9_session_ops_t *ops, unsigned width, unsigned height,
      unsigned depth, unsigned slots)
{
   return vaapi_session_open(
         s, display, ops, width, height, depth, slots, 0, true, false);
}

bool vaapi_av1_session_open(vaapi_av1_session_t *s, VADisplay display,
      const vaapi_av1_session_ops_t *ops, unsigned width, unsigned height,
      unsigned depth, unsigned slots)
{
   return vaapi_session_open(
         s, display, ops, width, height, depth, slots, 0, false, true);
}

bool vaapi_hevc_session_close(vaapi_hevc_session_t *s)
{
   unsigned i;
   bool failed = false;
   VAStatus result;
   if (!s || !s->initialized)
      return true;
   s->closing = true;
   s->ready   = false;
   if (s->context != VA_INVALID_ID)
   {
      result = s->ops.destroy_context(s->display, s->context);
      if (result != VA_STATUS_SUCCESS)
      {
         s->error = result;
         return false;
      }
      s->context = VA_INVALID_ID;
   }
   for (i = 0; i < s->slots; i++)
      if (s->surfaces[i] != VA_INVALID_SURFACE)
      {
         VASurfaceID surface = s->surfaces[i];
         result              = s->ops.destroy_surfaces(s->display, &surface, 1);
         if (result != VA_STATUS_SUCCESS)
         {
            s->error = result;
            failed   = true;
         }
         else
            s->surfaces[i] = VA_INVALID_SURFACE;
      }
   if (failed)
      return false;
   if (s->config != VA_INVALID_ID)
   {
      result = s->ops.destroy_config(s->display, s->config);
      if (result != VA_STATUS_SUCCESS)
      {
         s->error = result;
         return false;
      }
      s->config = VA_INVALID_ID;
   }
   memset(s, 0, sizeof(*s));
   return true;
}
bool vaapi_hevc_session_terminated(vaapi_hevc_session_t *s, VADisplay display)
{
   if (!s || !s->initialized || !s->closing || !display
         || s->display != display)
      return false;
   memset(s, 0, sizeof(*s));
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_RUNTIME)
#ifdef VAAPI_HEVC_NATIVE_RUNTIME
static int vaapi_hevc_open_node(
      const char *path, unsigned major_id, unsigned minor_id)
{
   struct stat status;
   int fd = open(path, O_RDWR | O_CLOEXEC);
   if (fd < 0)
      return -1;
   if (fstat(fd, &status) < 0 || !S_ISCHR(status.st_mode)
         || major(status.st_rdev) != major_id
         || minor(status.st_rdev) != minor_id)
   {
      close(fd);
      return -1;
   }
   return fd;
}
static void vaapi_hevc_close_node(int fd)
{
   close(fd);
}
#endif
static bool vaapi_runtime_open_with_io(vaapi_hevc_runtime_t *r,
      const char *path, unsigned major_id, unsigned minor_id, unsigned width,
      unsigned height, unsigned depth, unsigned slots, unsigned slice_mode,
      const vaapi_hevc_runtime_io_t *io, bool vp9, bool av1);
bool vaapi_hevc_runtime_open(vaapi_hevc_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots, unsigned slice_mode)
{
#ifdef VAAPI_HEVC_NATIVE_RUNTIME
   static const vaapi_hevc_runtime_io_t io = {vaapi_hevc_open_node,
         vaapi_hevc_close_node, vaapi_drm_fd_is_render_node, dylib_load,
         dylib_proc, dylib_close};
   return vaapi_hevc_runtime_open_with_io(r, path, major_id, minor_id, width,
         height, depth, slots, slice_mode, &io);
#else
   (void)r;
   (void)path;
   (void)major_id;
   (void)minor_id;
   (void)width;
   (void)height;
   (void)depth;
   (void)slots;
   (void)slice_mode;
   return false;
#endif
}

static bool vaapi_runtime_open_with_io(vaapi_hevc_runtime_t *r,
      const char *path, unsigned major_id, unsigned minor_id, unsigned width,
      unsigned height, unsigned depth, unsigned slots, unsigned slice_mode,
      const vaapi_hevc_runtime_io_t *io, bool vp9, bool av1)
{
   vaapi_hevc_runtime_io_t native;
   bool frame             = vp9 || av1;
   unsigned minimum_slots = av1 ? 9u : vp9 ? 10u : 2u;
#if !VA_CHECK_VERSION(1, 8, 0)
   if (av1)
      return false;
#endif
   if ((vp9 && av1) || !r || r->active || !path || !*path || !io
         || !io->open_node || !io->close_node || !io->render_node || !io->load
         || !io->symbol
         || !io->unload || width < (frame ? 1u : 8u)
         || width > (av1 ? 65536u : 65535u) || height < (frame ? 1u : 8u)
         || height > (av1 ? 65536u : 65535u)
         || (!frame && ((width & 1) || (height & 1)))
         || (depth != 8 && depth != 10) || slots < minimum_slots || slots > 32
         || (!frame && slice_mode != VAAPI_HEVC_SLICE_AUTO
               && slice_mode != VA_DEC_SLICE_MODE_NORMAL
               && slice_mode != VA_DEC_SLICE_MODE_BASE))
      return false;
   native = *io;
   memset(r, 0, sizeof(*r));
   r->io     = native;
   r->fd     = -1;
   r->active = true;
   r->error  = VA_STATUS_ERROR_INVALID_DISPLAY;
   r->fd     = r->io.open_node(path, major_id, minor_id);
   if (r->fd < 0)
      return false;
   r->error = VA_STATUS_ERROR_UNIMPLEMENTED;
   r->va    = r->io.load("libva.so.2");
   if (!r->va)
      return false;
   r->va_drm = r->io.load("libva-drm.so.2");
   if (!r->va_drm)
      return false;
#define VAAPI_HEVC_LOAD(member, library, name)                                 \
   do                                                                          \
   {                                                                           \
      function_t symbol = r->io.symbol(r->library, name);                      \
      if (!symbol || sizeof(symbol) != sizeof(r->member))                      \
         return false;                                                         \
      memcpy(&r->member, &symbol, sizeof(symbol));                             \
   } while (0)
   VAAPI_HEVC_LOAD(get_display, va_drm, "vaGetDisplayDRM");
   VAAPI_HEVC_LOAD(initialize, va, "vaInitialize");
   VAAPI_HEVC_LOAD(terminate, va, "vaTerminate");
   VAAPI_HEVC_LOAD(session.ops.max_profiles, va, "vaMaxNumProfiles");
   VAAPI_HEVC_LOAD(session.ops.profiles, va, "vaQueryConfigProfiles");
   VAAPI_HEVC_LOAD(session.ops.max_entrypoints, va, "vaMaxNumEntrypoints");
   VAAPI_HEVC_LOAD(session.ops.entrypoints, va, "vaQueryConfigEntrypoints");
   VAAPI_HEVC_LOAD(session.ops.attributes, va, "vaGetConfigAttributes");
   VAAPI_HEVC_LOAD(session.ops.create_config, va, "vaCreateConfig");
   VAAPI_HEVC_LOAD(session.ops.destroy_config, va, "vaDestroyConfig");
   VAAPI_HEVC_LOAD(
         session.ops.surface_attributes, va, "vaQuerySurfaceAttributes");
   VAAPI_HEVC_LOAD(session.ops.create_surfaces, va, "vaCreateSurfaces");
   VAAPI_HEVC_LOAD(session.ops.destroy_surfaces, va, "vaDestroySurfaces");
   VAAPI_HEVC_LOAD(session.ops.create_context, va, "vaCreateContext");
   VAAPI_HEVC_LOAD(session.ops.destroy_context, va, "vaDestroyContext");
   VAAPI_HEVC_LOAD(submit.create, va, "vaCreateBuffer");
   VAAPI_HEVC_LOAD(submit.destroy, va, "vaDestroyBuffer");
   VAAPI_HEVC_LOAD(submit.begin, va, "vaBeginPicture");
   VAAPI_HEVC_LOAD(submit.render, va, "vaRenderPicture");
   VAAPI_HEVC_LOAD(submit.end, va, "vaEndPicture");
   VAAPI_HEVC_LOAD(submit.sync, va, "vaSyncSurface2");
#undef VAAPI_HEVC_LOAD
   r->error = VA_STATUS_ERROR_INVALID_DISPLAY;
   if (!r->io.render_node(r->fd))
      return false;
   r->display = r->get_display(r->fd);
   if (!r->display)
      return false;
   r->error = r->initialize(r->display, &r->major_version, &r->minor_version);
   if (r->error != VA_STATUS_SUCCESS)
      return false;
   if (r->major_version != VA_MAJOR_VERSION || r->minor_version < 0)
   {
      r->error = VA_STATUS_ERROR_UNIMPLEMENTED;
      return false;
   }
   if (!(av1 ? vaapi_av1_session_open(&r->session, r->display, &r->session.ops,
                     width, height, depth, slots)
                   : vp9 ? vaapi_vp9_session_open(&r->session, r->display,
                                 &r->session.ops, width, height, depth, slots)
                         : vaapi_hevc_session_open(&r->session, r->display,
                                 &r->session.ops, width, height, depth, slots,
                                 slice_mode)))
   {
      r->error = r->session.error;
      return false;
   }
   r->ready = true;
   return true;
}
bool vaapi_hevc_runtime_open_with_io(vaapi_hevc_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots, unsigned slice_mode,
      const vaapi_hevc_runtime_io_t *io)
{
   return vaapi_runtime_open_with_io(r, path, major_id, minor_id, width, height,
         depth, slots, slice_mode, io, false, false);
}

bool vaapi_vp9_runtime_open_with_io(vaapi_vp9_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots, const vaapi_vp9_runtime_io_t *io)
{
   return vaapi_runtime_open_with_io(r, path, major_id, minor_id, width, height,
         depth, slots, 0, io, true, false);
}

bool vaapi_vp9_runtime_open(vaapi_vp9_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots)
{
#ifdef VAAPI_HEVC_NATIVE_RUNTIME
   static const vaapi_vp9_runtime_io_t io = {vaapi_hevc_open_node,
         vaapi_hevc_close_node, vaapi_drm_fd_is_render_node, dylib_load,
         dylib_proc, dylib_close};
   return vaapi_vp9_runtime_open_with_io(
         r, path, major_id, minor_id, width, height, depth, slots, &io);
#else
   (void)r;
   (void)path;
   (void)major_id;
   (void)minor_id;
   (void)width;
   (void)height;
   (void)depth;
   (void)slots;
   return false;
#endif
}

bool vaapi_av1_runtime_open_with_io(vaapi_av1_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots, const vaapi_av1_runtime_io_t *io)
{
   return vaapi_runtime_open_with_io(r, path, major_id, minor_id, width, height,
         depth, slots, 0, io, false, true);
}

bool vaapi_av1_runtime_open(vaapi_av1_runtime_t *r, const char *path,
      unsigned major_id, unsigned minor_id, unsigned width, unsigned height,
      unsigned depth, unsigned slots)
{
#ifdef VAAPI_HEVC_NATIVE_RUNTIME
   static const vaapi_av1_runtime_io_t io = {vaapi_hevc_open_node,
         vaapi_hevc_close_node, vaapi_drm_fd_is_render_node, dylib_load,
         dylib_proc, dylib_close};
   return vaapi_av1_runtime_open_with_io(
         r, path, major_id, minor_id, width, height, depth, slots, &io);
#else
   (void)r;
   (void)path;
   (void)major_id;
   (void)minor_id;
   (void)width;
   (void)height;
   (void)depth;
   (void)slots;
   return false;
#endif
}

bool vaapi_hevc_runtime_close(vaapi_hevc_runtime_t *r)
{
   if (!r || !r->active)
      return true;
   r->ready   = false;
   r->closing = true;
   if (r->display)
   {
      if (!r->terminating)
      {
         vaapi_hevc_session_close(&r->session);
         r->terminating = true;
      }
      if (!r->terminated)
      {
         r->error = r->terminate(r->display);
         if (r->error != VA_STATUS_SUCCESS)
            return false;
         r->terminated = true;
      }
      if (r->session.initialized
            && !vaapi_hevc_session_terminated(&r->session, r->display))
      {
         r->error = VA_STATUS_ERROR_OPERATION_FAILED;
         return false;
      }
      r->display = NULL;
   }
   if (r->va_drm)
      r->io.unload(r->va_drm);
   if (r->va)
      r->io.unload(r->va);
   if (r->fd >= 0)
      r->io.close_node(r->fd);
   memset(r, 0, sizeof(*r));
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_POOL)

static bool vaapi_hevc_pool_init_work(vaapi_hevc_pool_t *p,
      const vaapi_hevc_session_t *session, const vaapi_hevc_submit_ops_t *ops,
      vaapi_hevc_short_work_t *work, rh265_video *source,
      vaapi_hevc_long_work_t *long_work)
{
   vaapi_hevc_submit_ops_t native;
   uint64_t generation;
   if (!p || p->active || !session || !session->ready || session->closing
         || !session->display || session->context == VA_INVALID_ID
         || !session->slots || session->slots > 32 || !ops || !ops->create
         || !ops->destroy || !ops->begin || !ops->render || !ops->end
         || !ops->sync)
      return false;
   if (session->slice_mode == VA_DEC_SLICE_MODE_BASE)
   {
      if (!work || !work->data || !work->capacity || long_work || source)
         return false;
   }
   else if (session->slice_mode == VA_DEC_SLICE_MODE_NORMAL)
   {
      if (work || !source || !long_work || !long_work->data
            || !long_work->capacity)
         return false;
   }
   else
      return false;
   native     = *ops;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   p->ops             = native;
   p->session         = session;
   p->display         = session->display;
   p->work            = work;
   p->long_work       = long_work;
   p->source          = source;
   p->active          = true;
   return true;
}

bool vaapi_hevc_pool_init(vaapi_hevc_pool_t *p,
      const vaapi_hevc_session_t *session, const vaapi_hevc_submit_ops_t *ops,
      vaapi_hevc_short_work_t *work)
{
   return vaapi_hevc_pool_init_work(p, session, ops, work, NULL, NULL);
}

bool vaapi_hevc_pool_init_long(vaapi_hevc_pool_t *p,
      const vaapi_hevc_session_t *session, const vaapi_hevc_submit_ops_t *ops,
      rh265_video *source, vaapi_hevc_long_work_t *work)
{
   return vaapi_hevc_pool_init_work(p, session, ops, NULL, source, work);
}

uint32_t vaapi_hevc_pool_held(const vaapi_hevc_pool_t *p)
{
   unsigned i;
   uint32_t held;
   if (!p || !p->active)
      return 0;
   held = p->exports;
   for (i = 0; i < p->session->slots; i++)
   {
      if (p->transactions[i].active)
         held |= UINT32_C(1) << i;
      held |= p->reads[i];
   }
   return held;
}
int vaapi_hevc_pool_decode(vaapi_hevc_pool_t *p,
      const rh265_video_params_t *params, const rh265_access_unit_t *au,
      const rh265_hw_picture_t *picture, const rh265_nal_t *slices)
{
   unsigned i;
   uint32_t bit, reads = 0;
   vaapi_hevc_submit_t *t;
   bool accepted;
   if (!p || !p->active || p->broken || !picture
         || picture->slot >= p->session->slots || picture->num_refs > 15
         || !picture->serial || p->last_serial == (uint64_t)-1
         || picture->serial != p->last_serial + 1
         || p->next_generation == (uint64_t)-1)
      return -1;
   bit = UINT32_C(1) << picture->slot;
   if (vaapi_hevc_pool_held(p) & bit)
      return 1;
   for (i = 0; i < picture->num_refs; i++)
   {
      unsigned slot = picture->refs[i].slot;
      uint32_t ref;
      if (slot >= p->session->slots || slot == picture->slot)
         return -1;
      ref = UINT32_C(1) << slot;
      if (!(p->valid & ref) || (reads & ref)
            || p->poc[slot] != picture->refs[i].poc)
         return -1;
      reads |= ref;
   }
   t = &p->transactions[picture->slot];
   if (p->session->slice_mode == VA_DEC_SLICE_MODE_NORMAL)
      accepted = vaapi_hevc_long_submit(t, p->session, &p->ops, p->source,
            params, au, picture, slices, p->long_work);
   else
      accepted = vaapi_hevc_short_submit(
            t, p->session, &p->ops, params, au, picture, slices, p->work);
   if (t->active)
   {
      p->reads[picture->slot] = reads;
      p->valid &= ~bit;
      p->ready &= ~bit;
   }
   if (!accepted)
   {
      if (t->active)
         p->broken = true;
      return -1;
   }
   p->valid |= bit;
   p->generation[picture->slot] = ++p->next_generation;
   p->poc[picture->slot]        = picture->poc;
   p->last_serial               = picture->serial;
   return 0;
}

int vaapi_hevc_pool_poll(vaapi_hevc_pool_t *p, unsigned slot)
{
   vaapi_hevc_submit_t *t;
   uint32_t bit;
   int status;
   if (!p || !p->active || slot >= p->session->slots)
      return -1;
   bit = UINT32_C(1) << slot;
   t   = &p->transactions[slot];
   if (!t->active)
      return (p->ready & bit) ? 0 : -1;
   if (!t->submitted)
   {
      if (vaapi_hevc_submit_retire(t))
         p->reads[slot] = 0;
      return -1;
   }
   status = vaapi_hevc_submit_poll(t);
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
      vaapi_hevc_submit_retire(t);
   }
   return status;
}
bool vaapi_hevc_pool_close(vaapi_hevc_pool_t *p)
{
   uint64_t generation;
   if (!p || !p->active)
      return true;
   if (vaapi_hevc_pool_held(p) || p->broken)
      return false;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   return true;
}
bool vaapi_hevc_pool_terminated(vaapi_hevc_pool_t *p, VADisplay display)
{
   uint64_t generation;
   if (!p || !p->active || !display || p->display != display || p->exports)
      return false;
   generation = p->next_generation;
   memset(p, 0, sizeof(*p));
   p->next_generation = generation;
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_EXPORT)
#if defined(__linux__) && !defined(__ANDROID__)

static bool vaapi_hevc_fd_identity(int fd, uint64_t *device, uint64_t *inode)
{
   struct stat st;
   struct statfs fs;
   /* Older anonymous-inode DMA-BUF exports have no unique buffer identity. */
   if (fstatfs(fd, &fs) != 0 || fs.f_type != 0x444d4142 || fstat(fd, &st) != 0
         || !st.st_ino)
      return false;
   *device = (uint64_t)st.st_dev;
   *inode  = (uint64_t)st.st_ino;
   return true;
}

static bool vaapi_hevc_fd_cloexec(int fd)
{
   int flags = fcntl(fd, F_GETFD);
   return flags >= 0 && fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

static void vaapi_hevc_fd_close(int fd)
{
   close(fd);
}
#endif
bool vaapi_hevc_export_bind(
      vaapi_hevc_export_ops_t *ops, const vaapi_hevc_runtime_t *runtime)
{
#if defined(__linux__) && !defined(__ANDROID__)
   vaapi_hevc_export_ops_t native;
   function_t symbol;
   if (!ops || !runtime || !runtime->ready || runtime->closing || !runtime->va
         || !runtime->io.symbol)
      return false;
   symbol = runtime->io.symbol(runtime->va, "vaExportSurfaceHandle");
   if (!symbol || sizeof(symbol) != sizeof(native.surface))
      return false;
   memcpy(&native.surface, &symbol, sizeof(symbol));
   native.cloexec  = vaapi_hevc_fd_cloexec;
   native.close    = vaapi_hevc_fd_close;
   native.identity = vaapi_hevc_fd_identity;
   *ops            = native;
   return true;
#else
   (void)ops;
   (void)runtime;
   return false;
#endif
}

static bool vaapi_hevc_export_valid(const vaapi_hevc_export_t *e)
{
   const VADRMPRIMESurfaceDescriptor *d = &e->descriptor;
   const vaapi_hevc_session_t *s =
         e->native_session ? e->native_session : e->pool->session;
   unsigned i, j, k, used = 0;
   if ((s->depth != 8 && s->depth != 10) || !d->width || !d->height
         || (d->width & 1) || (d->height & 1)
         || d->fourcc != (s->depth == 10 ? VA_FOURCC_P010 : VA_FOURCC_NV12)
         || d->width != s->width || d->height != s->height || !d->num_objects
         || d->num_objects > 4 || d->num_layers != 2)
      return false;
   for (i = 0; i < 4; i++)
   {
      if (i >= d->num_objects)
      {
         if (d->objects[i].fd >= 0)
            return false;
         continue;
      }
      if (d->objects[i].fd < 0 || !d->objects[i].size
            || d->objects[i].drm_format_modifier == (uint64_t)-1
            || d->objects[i].drm_format_modifier
                  == (((uint64_t)0x00ffffffu << 32) | 0xffffffffu))
         return false;
      for (j = 0; j < i; j++)
         if (d->objects[i].fd == d->objects[j].fd)
            return false;
   }
   for (i = 0; i < 2; i++)
   {
      uint32_t format = s->depth == 10 ? (i ? VA_FOURCC('G', 'R', '3', '2')
                                            : VA_FOURCC('R', '1', '6', ' '))
                                       : (i ? VA_FOURCC('G', 'R', '8', '8')
                                            : VA_FOURCC('R', '8', ' ', ' '));
      if (d->layers[i].drm_format != format || !d->layers[i].num_planes
            || d->layers[i].num_planes > 4)
         return false;
      for (j = 0; j < d->layers[i].num_planes; j++)
      {
         uint32_t index  = d->layers[i].object_index[j],
                  offset = d->layers[i].offset[j],
                  pitch  = d->layers[i].pitch[j];
         if (index >= d->num_objects || !pitch
               || offset >= d->objects[index].size)
            return false;
         used |= 1u << index;
         for (k = 0; k < j; k++)
            if (index == d->layers[i].object_index[k]
                  && offset == d->layers[i].offset[k])
               return false;
         if (!d->objects[index].drm_format_modifier)
         {
            uint64_t rows = i ? ((uint64_t)d->height + 1) / 2 : d->height;
            uint64_t row  = (uint64_t)d->width * (s->depth == 10 ? 2 : 1);
            if (d->layers[i].num_planes != 1 || pitch < row
                  || (rows - 1) * pitch + row > d->objects[index].size - offset)
               return false;
         }
      }
   }
   return used == ((1u << d->num_objects) - 1);
}

bool vaapi_export_open(vaapi_hevc_export_t *e, void *owner,
      const vaapi_hevc_session_t *session,
      const vaapi_export_owner_ops_t *ownership, unsigned slot,
      const vaapi_hevc_export_ops_t *ops)
{
   vaapi_hevc_export_ops_t native;
   vaapi_export_owner_ops_t owner_ops;
   uint64_t ticket;
   unsigned i;
   if (!e || e->active || !owner || !session || !session->display
         || slot >= session->slots || !ownership || !ownership->acquire
         || !ownership->current || !ownership->release || !ops || !ops->surface
         || !ops->cloexec || !ops->close || !ops->identity)
      return false;
   native    = *ops;
   owner_ops = *ownership;
   if (!owner_ops.acquire(owner, slot, &ticket))
      return false;
   memset(e, 0, sizeof(*e));
   e->native_owner   = owner;
   e->native_session = session;
   e->ownership      = owner_ops;
   e->slot           = slot;
   e->ticket         = ticket;
   e->ops            = native;
   e->active         = true;
   for (i = 0; i < 4; i++)
      e->descriptor.objects[i].fd = -1;
   if (e->ops.surface(session->display, session->surfaces[slot],
             VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
             VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
             &e->descriptor)
               != VA_STATUS_SUCCESS
         || !vaapi_hevc_export_valid(e))
      goto failed;
   for (i = 0; i < e->descriptor.num_objects; i++)
      if (!e->ops.cloexec(e->descriptor.objects[i].fd)
            || !e->ops.identity(e->descriptor.objects[i].fd,
                  &e->object_device[i], &e->object_inode[i])
            || !e->object_inode[i])
         goto failed;
   e->ready = true;
   return true;
failed:
   vaapi_hevc_export_close(e);
   return false;
}

static bool vaapi_export_hevc_acquire(
      void *owner, unsigned slot, uint64_t *ticket)
{
   return vaapi_hevc_pool_acquire((vaapi_hevc_pool_t *)owner, slot, ticket);
}
static bool vaapi_export_hevc_current(
      void *owner, unsigned slot, uint64_t ticket)
{
   const vaapi_hevc_pool_t *pool = (const vaapi_hevc_pool_t *)owner;
   return pool && pool->active && !pool->broken && slot < 32 && ticket
         && (pool->exports & (UINT32_C(1) << slot))
         && pool->generation[slot] == ticket;
}
static bool vaapi_export_hevc_release(
      void *owner, unsigned slot, uint64_t ticket)
{
   return vaapi_hevc_pool_release((vaapi_hevc_pool_t *)owner, slot, ticket);
}
bool vaapi_hevc_export_open(vaapi_hevc_export_t *e, vaapi_hevc_pool_t *pool,
      unsigned slot, const vaapi_hevc_export_ops_t *ops)
{
   static const vaapi_export_owner_ops_t ownership = {vaapi_export_hevc_acquire,
         vaapi_export_hevc_current, vaapi_export_hevc_release};
   bool result;
   if (!pool)
      return false;
   result = vaapi_export_open(e, pool, pool->session, &ownership, slot, ops);
   if (e && e->active && e->native_owner == pool)
      e->pool = pool;
   return result;
}

int vaapi_hevc_export_take(vaapi_hevc_export_t *e, unsigned object)
{
   int fd;
   if (!e || !e->ready || object >= e->descriptor.num_objects)
      return -1;
   fd                               = e->descriptor.objects[object].fd;
   e->descriptor.objects[object].fd = -1;
   return fd;
}

bool vaapi_hevc_export_close(vaapi_hevc_export_t *e)
{
   unsigned i, j;
   if (!e || !e->active)
      return true;
   e->ready = false;
   for (i = 0; i < 4; i++)
      if (e->descriptor.objects[i].fd >= 0)
      {
         int fd = e->descriptor.objects[i].fd;
         for (j = i; j < 4; j++)
            if (e->descriptor.objects[j].fd == fd)
               e->descriptor.objects[j].fd = -1;
         e->ops.close(fd);
      }
   if (e->native_owner)
   {
      if (!e->ownership.release
            || !e->ownership.release(e->native_owner, e->slot, e->ticket))
         return false;
   }
   else if (!vaapi_hevc_pool_release(e->pool, e->slot, e->ticket))
      return false;
   memset(e, 0, sizeof(*e));
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_DECODER)

int vaapi_hevc_decoder_poll(vaapi_hevc_decoder_t *decoder)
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
            int status = vaapi_hevc_pool_poll(decoder->pool, i);
            if (status < 0)
            {
               decoder->failed = true;
               result          = -1;
            }
            else if (status > 0 && result > 0)
               result = 0;
         }
   if (decoder->failed)
      return -1;
   return result;
}

static int vaapi_hevc_decoder_available(
      void *opaque, unsigned *capacity, uint32_t *slots)
{
   vaapi_hevc_decoder_t *decoder = (vaapi_hevc_decoder_t *)opaque;
   unsigned count;
   if (!decoder || !capacity || !slots || decoder->closed
         || !decoder->pool->active
         || vaapi_hevc_decoder_poll(decoder) < 0)
      return -1;
   count = decoder->pool->session->slots;
   *capacity = count;
   *slots = (count == 32 ? ~(uint32_t)0 : (UINT32_C(1) << count) - 1)
      & ~vaapi_hevc_pool_held(decoder->pool);
   return 0;
}

static int vaapi_hevc_decoder_decode(void *opaque,
      const rh265_video_params_t *params, const rh265_access_unit_t *au,
      const rh265_nal_t *slices, const rh265_hw_picture_t *picture)
{
   vaapi_hevc_decoder_t *decoder = (vaapi_hevc_decoder_t *)opaque;
   int result;
   if (!decoder || decoder->closed || !params
         || memcmp(params, &decoder->params, sizeof(*params))
         || vaapi_hevc_decoder_poll(decoder) < 0)
      return -1;
   result = vaapi_hevc_pool_decode(decoder->pool, params, au, picture, slices);
   if (result < 0)
      decoder->failed = true;
   return result;
}

static int vaapi_hevc_decoder_output(
      void *opaque, unsigned slot, video_hw_frame_t *out)
{
   vaapi_hevc_decoder_t *decoder = (vaapi_hevc_decoder_t *)opaque;
   if (!decoder || decoder->closed || !out || !decoder->pool->active
         || slot >= decoder->pool->session->slots
         || vaapi_hevc_decoder_poll(decoder) < 0)
      return -1;
   if (decoder->pending.active && decoder->pending.slot != slot)
      return 1;
   if (!decoder->pending.active)
   {
      if (!(decoder->pool->ready & (UINT32_C(1) << slot)))
         return decoder->pool->transactions[slot].active ? 1 : -1;
      if (decoder->pool->exports & (UINT32_C(1) << slot))
         return 1;
      if (!vaapi_hevc_export_open(
                &decoder->pending, decoder->pool, slot, &decoder->exports))
      {
         decoder->failed = true;
         return -1;
      }
   }
   return vaapi_frame_export(decoder->frames, &decoder->pending,
         (unsigned)decoder->params.crop_left,
         (unsigned)decoder->params.crop_top, decoder->width, decoder->height,
         decoder->yuv, &decoder->color, out);
}

static int vaapi_hevc_decoder_drain(void *opaque)
{
   vaapi_hevc_decoder_t *decoder = (vaapi_hevc_decoder_t *)opaque;
   if (!decoder || decoder->closed)
      return -1;
   return vaapi_hevc_decoder_poll(decoder) < 0 ? -1 : 0;
}

bool vaapi_hevc_decoder_open(vaapi_hevc_pool_t *pool,
      const rh265_video_params_t *params, const video_color_metadata_t *color,
      unsigned yuv, const vaapi_hevc_export_ops_t *exports, rh265_hw_ops_t *ops)
{
   vaapi_hevc_decoder_t *decoder;
   const vaapi_hevc_session_t *session;
   if (!pool || !pool->active || pool->broken || !params || !color || !ops
         || ops->decoder || !exports || !exports->surface || !exports->cloexec
         || !exports->close || !exports->identity
         || (yuv & ~(IMAGE_YUV_FLAG_FULL_RANGE | IMAGE_YUV_FLAG_BT709)))
      return false;
   session = pool->session;
   if (!session || !session->ready || session->closing
         || (session->slice_mode != VA_DEC_SLICE_MODE_BASE
               && (session->slice_mode != VA_DEC_SLICE_MODE_NORMAL
                     || !pool->source || !pool->long_work))
         || !session->slots || session->slots > 32 || params->width <= 0
         || params->height <= 0 || (unsigned)params->width != session->width
         || (unsigned)params->height != session->height
         || (unsigned)params->bit_depth != session->depth
         || (params->bit_depth != 8 && params->bit_depth != 10)
         || params->chroma_format_idc != 1 || params->pcm_enabled
         || params->tiles_enabled
         || params->crop_left < 0 || params->crop_right < 0
         || params->crop_top < 0 || params->crop_bottom < 0
         || ((params->crop_left | params->crop_top) & 1)
         || params->crop_left >= params->width
         || params->crop_right >= params->width - params->crop_left
         || params->crop_top >= params->height
         || params->crop_bottom >= params->height - params->crop_top)
      return false;
   decoder = (vaapi_hevc_decoder_t *)calloc(1, sizeof(*decoder));
   if (!decoder)
      return false;
   decoder->frames = vaapi_frame_pool_new(session->slots);
   if (!decoder->frames)
   {
      free(decoder);
      return false;
   }
   decoder->pool    = pool;
   decoder->params  = *params;
   decoder->color   = *color;
   decoder->yuv     = yuv;
   decoder->exports = *exports;
   decoder->width =
         (unsigned)(params->width - params->crop_left - params->crop_right);
   decoder->height =
         (unsigned)(params->height - params->crop_top - params->crop_bottom);
   memset(ops, 0, sizeof(*ops));
   ops->decoder = decoder;
   ops->decode  = vaapi_hevc_decoder_decode;
   ops->output  = vaapi_hevc_decoder_output;
   ops->drain   = vaapi_hevc_decoder_drain;
   ops->available = vaapi_hevc_decoder_available;
   return true;
}

vaapi_hevc_decoder_t *vaapi_hevc_decoder_detach(rh265_hw_ops_t *ops)
{
   vaapi_hevc_decoder_t *decoder;
   if (!ops || ops->decode != vaapi_hevc_decoder_decode
         || ops->output != vaapi_hevc_decoder_output || !ops->decoder)
      return NULL;
   decoder               = (vaapi_hevc_decoder_t *)ops->decoder;
   decoder->closed       = true;
   decoder->pool->source = NULL;
   vaapi_frame_pool_close(decoder->frames);
   memset(ops, 0, sizeof(*ops));
   return decoder;
}

bool vaapi_hevc_decoder_retire(vaapi_hevc_decoder_t *decoder)
{
   if (!decoder)
      return true;
   if (!decoder->closed)
      return false;
   vaapi_hevc_decoder_poll(decoder);
   if (decoder->pending.active && !vaapi_hevc_export_close(&decoder->pending))
      return false;
   if (!vaapi_frame_pool_free(decoder->frames))
      return false;
   free(decoder);
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_OWNER)

static int vaapi_hevc_owner_available(
      void *opaque, unsigned *capacity, uint32_t *slots)
{
   vaapi_hevc_owner_t *owner = (vaapi_hevc_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.available)
      return -1;
   return owner->decoder.available(owner->decoder.decoder, capacity, slots);
}

static int vaapi_hevc_owner_decode(void *opaque,
      const rh265_video_params_t *params, const rh265_access_unit_t *au,
      const rh265_nal_t *slices, const rh265_hw_picture_t *picture)
{
   vaapi_hevc_owner_t *owner = (vaapi_hevc_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.decode)
      return -1;
   return owner->decoder.decode(
         owner->decoder.decoder, params, au, slices, picture);
}

static int vaapi_hevc_owner_output(
      void *opaque, unsigned slot, video_hw_frame_t *frame)
{
   vaapi_hevc_owner_t *owner = (vaapi_hevc_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.output)
      return -1;
   return owner->decoder.output(owner->decoder.decoder, slot, frame);
}

static int vaapi_hevc_owner_drain(void *opaque)
{
   vaapi_hevc_owner_t *owner = (vaapi_hevc_owner_t *)opaque;
   if (!owner || owner->closing || !owner->decoder.drain)
      return -1;
   return owner->decoder.drain(owner->decoder.decoder);
}

static bool vaapi_hevc_owner_open_common(vaapi_hevc_owner_t **out,
      const char *path, unsigned major_id, unsigned minor_id,
      const rh265_video_params_t *params, const video_color_metadata_t *color,
      unsigned yuv, unsigned slots, size_t max_input,
      const vaapi_hevc_runtime_io_t *io, const vaapi_hevc_export_ops_t *exports,
      rh265_hw_ops_t *ops, const rh265_video *source)
{
   vaapi_hevc_owner_t *owner;
   vaapi_hevc_export_ops_t native_exports;
   unsigned slice_mode =
         source ? VAAPI_HEVC_SLICE_AUTO : VA_DEC_SLICE_MODE_BASE;
   bool opened;
   if (!out || *out || !ops || ops->decoder || !path || !*path || !params
         || !color
         || (yuv & ~(IMAGE_YUV_FLAG_FULL_RANGE | IMAGE_YUV_FLAG_BT709))
         || slots < 2 || slots > 32 || max_input < 128
         || max_input > 64u * 1024u * 1024u || params->width < 8
         || params->height < 8 || params->width > 65535
         || params->height > 65535 || ((params->width | params->height) & 1)
         || (params->bit_depth != 8 && params->bit_depth != 10)
         || params->chroma_format_idc != 1 || params->pcm_enabled
         || params->tiles_enabled)
      return false;
   owner = (vaapi_hevc_owner_t *)calloc(1, sizeof(*owner));
   if (!owner)
      return false;
   *out        = owner;
   owner->work = (vaapi_hevc_short_work_t *)calloc(1, sizeof(*owner->work));
   if (!owner->work)
      return false;
   owner->work->data = (uint8_t *)malloc(max_input);
   if (!owner->work->data)
      return false;
   owner->work->capacity = max_input;
   if (source)
   {
      owner->long_work =
            (vaapi_hevc_long_work_t *)calloc(1, sizeof(*owner->long_work));
      if (!owner->long_work)
         return false;
      owner->long_work->data     = owner->work->data;
      owner->long_work->capacity = max_input;
   }
   if (io)
      opened = vaapi_hevc_runtime_open_with_io(&owner->runtime, path, major_id,
            minor_id, (unsigned)params->width, (unsigned)params->height,
            (unsigned)params->bit_depth, slots, slice_mode, io);
   else
      opened = vaapi_hevc_runtime_open(&owner->runtime, path, major_id,
            minor_id, (unsigned)params->width, (unsigned)params->height,
            (unsigned)params->bit_depth, slots, slice_mode);
   if (!opened)
      return false;
   if (owner->runtime.session.slice_mode == VA_DEC_SLICE_MODE_NORMAL)
      /* The factory borrows a mutable decoder through a const view. Queries
       * change only its parser scratch on the same decoder owner thread. */
      opened = vaapi_hevc_pool_init_long(&owner->pool, &owner->runtime.session,
            &owner->runtime.submit, (rh265_video *)source, owner->long_work);
   else
      opened = vaapi_hevc_pool_init(&owner->pool, &owner->runtime.session,
            &owner->runtime.submit, owner->work);
   if (!opened)
      return false;
   if (exports)
      native_exports = *exports;
   else if (!vaapi_hevc_export_bind(&native_exports, &owner->runtime))
      return false;
   if (!vaapi_hevc_decoder_open(&owner->pool, params, color, yuv,
             &native_exports, &owner->decoder))
      return false;
   memset(ops, 0, sizeof(*ops));
   ops->decoder     = owner;
   ops->decode      = vaapi_hevc_owner_decode;
   ops->output      = vaapi_hevc_owner_output;
   ops->drain       = vaapi_hevc_owner_drain;
   ops->available = vaapi_hevc_owner_available;
   owner->published = true;
   return true;
}

bool vaapi_hevc_owner_open_with_io(vaapi_hevc_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rh265_video_params_t *params,
      const video_color_metadata_t *color, unsigned yuv, unsigned slots,
      size_t max_input, const vaapi_hevc_runtime_io_t *io,
      const vaapi_hevc_export_ops_t *exports, rh265_hw_ops_t *ops)
{
   return vaapi_hevc_owner_open_common(out, path, major_id, minor_id, params,
         color, yuv, slots, max_input, io, exports, ops, NULL);
}

bool vaapi_hevc_owner_open_source_with_io(vaapi_hevc_owner_t **out,
      const rh265_video *source, const char *path, unsigned major_id,
      unsigned minor_id, const rh265_video_params_t *params,
      const video_color_metadata_t *color, unsigned yuv, unsigned slots,
      size_t max_input, const vaapi_hevc_runtime_io_t *io,
      const vaapi_hevc_export_ops_t *exports, rh265_hw_ops_t *ops)
{
   if (!source)
      return false;
   return vaapi_hevc_owner_open_common(out, path, major_id, minor_id, params,
         color, yuv, slots, max_input, io, exports, ops, source);
}

bool vaapi_hevc_owner_open_source(vaapi_hevc_owner_t **out,
      const rh265_video *source, const char *path, unsigned major_id,
      unsigned minor_id, const rh265_video_params_t *params,
      const video_color_metadata_t *color, unsigned yuv, unsigned slots,
      size_t max_input, rh265_hw_ops_t *ops)
{
   return vaapi_hevc_owner_open_source_with_io(out, source, path, major_id,
         minor_id, params, color, yuv, slots, max_input, NULL, NULL, ops);
}

bool vaapi_hevc_owner_open(vaapi_hevc_owner_t **out, const char *path,
      unsigned major_id, unsigned minor_id, const rh265_video_params_t *params,
      const video_color_metadata_t *color, unsigned yuv, unsigned slots,
      size_t max_input, rh265_hw_ops_t *ops)
{
   return vaapi_hevc_owner_open_with_io(out, path, major_id, minor_id, params,
         color, yuv, slots, max_input, NULL, NULL, ops);
}

vaapi_hevc_owner_t *vaapi_hevc_owner_detach(rh265_hw_ops_t *ops)
{
   vaapi_hevc_owner_t *owner;
   if (!ops || ops->decode != vaapi_hevc_owner_decode
         || ops->output != vaapi_hevc_owner_output || !ops->decoder)
      return NULL;
   owner          = (vaapi_hevc_owner_t *)ops->decoder;
   owner->closing = true;
   owner->retired = vaapi_hevc_decoder_detach(&owner->decoder);
   memset(ops, 0, sizeof(*ops));
   return owner;
}

bool vaapi_hevc_owner_retire(vaapi_hevc_owner_t *owner)
{
   if (!owner)
      return true;
   if (owner->published && !owner->closing)
      return false;
   owner->closing     = true;
   owner->pool.source = NULL;
   if (!owner->terminating)
   {
      unsigned i;
      bool polled = false;
      if (owner->decoder.decoder)
         owner->retired = vaapi_hevc_decoder_detach(&owner->decoder);
      if (owner->retired)
      {
         if (!vaapi_hevc_decoder_retire(owner->retired))
            return false;
         owner->retired = NULL;
         polled         = true;
      }
      if (owner->pool.exports)
         return false;
      if (owner->pool.active && !owner->pool.broken)
      {
         bool pending = false;
         for (i = 0; i < owner->pool.session->slots; i++)
            if (owner->pool.transactions[i].active)
            {
               int status = polled ? 1 : vaapi_hevc_pool_poll(&owner->pool, i);
               if (status > 0)
                  pending = true;
               else if (status < 0)
                  owner->pool.broken = true;
            }
         if (!owner->pool.broken
               && (pending || !vaapi_hevc_pool_close(&owner->pool)))
            return false;
      }
      owner->terminated_display = owner->runtime.display;
      owner->terminating        = true;
   }
   if (!vaapi_hevc_runtime_close(&owner->runtime))
      return false;
   if (owner->pool.active
         && !vaapi_hevc_pool_terminated(
               &owner->pool, owner->terminated_display))
      return false;
   if (owner->work)
   {
      free(owner->work->data);
      free(owner->work);
   }
   free(owner->long_work);
   free(owner);
   return true;
}
#endif

#if !defined(VAAPI_HEVC_ONLY) || defined(VAAPI_HEVC_WITH_BACKEND)

#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)                   \
      && defined(RETRO_ATOMIC_HAS_PTR)

static void vaapi_hevc_backend_unref(vaapi_hevc_backend_session_t *session)
{
   vaapi_hevc_backend_t *backend;
   if (retro_atomic_fetch_sub_int(&session->refs, 1) != 1)
      return;
   backend = session->backend;
   retro_eventcount_free(&session->wake);
   free(session);
   retro_atomic_fetch_sub_int(&backend->active, 1);
}

static void vaapi_hevc_backend_release(vaapi_hevc_backend_session_t *session)
{
   retro_atomic_store_release_int(&session->state, 1);
   retro_eventcount_notify(&session->wake);
   vaapi_hevc_backend_unref(session);
}

static void *vaapi_hevc_backend_retire(void *opaque)
{
   vaapi_hevc_backend_session_t *session =
         (vaapi_hevc_backend_session_t *)opaque;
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
   while (!vaapi_hevc_owner_retire(session->retired))
   {
      key = retro_eventcount_prepare_wait(&session->wake);
      retro_eventcount_commit_wait_timeout(&session->wake, key, 10000);
   }
   vaapi_hevc_backend_unref(session);
   return NULL;
}

static int vaapi_hevc_backend_available(
      void *opaque, unsigned *capacity, uint32_t *slots)
{
   vaapi_hevc_backend_session_t *session =
         (vaapi_hevc_backend_session_t *)opaque;
   if (!session || !session->native.available)
      return -1;
   return session->native.available(session->native.decoder, capacity, slots);
}

static int vaapi_hevc_backend_decode(void *opaque,
      const rh265_video_params_t *params, const rh265_access_unit_t *au,
      const rh265_nal_t *slices, const rh265_hw_picture_t *picture)
{
   vaapi_hevc_backend_session_t *session =
         (vaapi_hevc_backend_session_t *)opaque;
   return session->native.decode(
         session->native.decoder, params, au, slices, picture);
}

static int vaapi_hevc_backend_output(
      void *opaque, unsigned slot, video_hw_frame_t *frame)
{
   vaapi_hevc_backend_session_t *session =
         (vaapi_hevc_backend_session_t *)opaque;
   return session->native.output(session->native.decoder, slot, frame);
}

static int vaapi_hevc_backend_drain(void *opaque)
{
   vaapi_hevc_backend_session_t *session =
         (vaapi_hevc_backend_session_t *)opaque;
   return session->native.drain(session->native.decoder);
}

static void vaapi_hevc_backend_close(rh265_hw_ops_t *ops)
{
   vaapi_hevc_backend_session_t *session;
   if (!ops || ops->decode != vaapi_hevc_backend_decode || !ops->decoder)
      return;
   session          = (vaapi_hevc_backend_session_t *)ops->decoder;
   session->retired = vaapi_hevc_owner_detach(&session->native);
   memset(ops, 0, sizeof(*ops));
   vaapi_hevc_backend_release(session);
}

static bool vaapi_hevc_backend_open(void *opaque, const rh265_video *source,
      const rh265_video_params_t *params, unsigned slots, rh265_hw_ops_t *ops)
{
   vaapi_hevc_backend_t *backend = (vaapi_hevc_backend_t *)opaque;
   vaapi_hevc_backend_session_t *session;
   rh265_video_color_t coded;
   video_color_metadata_t color;
   pthread_attr_t attr;
   pthread_t thread;
   char path[1024];
   unsigned major_id, minor_id, yuv, extra, capacity;
   int epoch, active, result;
   if (!ops || ops->decoder || !backend || !source || !params || slots < 2
         || slots > 32 || params->pps_id < 0
         || (params->bit_depth != 8 && params->bit_depth != 10)
         || params->chroma_format_idc != 1)
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   if (epoch <= 0 || !(epoch & 1))
      return false;
   major_id = (unsigned)retro_atomic_load_acquire_int(&backend->major_id);
   minor_id = (unsigned)retro_atomic_load_acquire_int(&backend->minor_id);
   if (retro_atomic_load_acquire_int(&backend->epoch) != epoch
         || rh265_video_get_color(source, (unsigned)params->pps_id, &coded))
      return false;
   if (params->max_num_reorder_pics < 0 || params->max_num_reorder_pics > 31
         || params->max_num_reorder_pics > params->max_dec_pic_buffering)
      return false;
   /* Cached and prefetched leases can outlive reordered decode reads. */
   extra = (unsigned)params->max_num_reorder_pics + 2;
   capacity = extra > 32 - slots ? 32 : slots + extra;
   memset(&color, 0, sizeof(color));
   color.primaries = coded.primaries;
   color.transfer  = coded.transfer;
   color.matrix    = coded.matrix;
   color.range     = coded.full_range ? 2 : 1;
   yuv             = coded.full_range ? IMAGE_YUV_FLAG_FULL_RANGE : 0;
   if (coded.matrix == 1)
      yuv |= IMAGE_YUV_FLAG_BT709;
   for (;;)
   {
      active = retro_atomic_load_acquire_int(&backend->active);
      if (active < 0 || (unsigned)active >= backend->max_sessions)
         return false;
      if (retro_atomic_cas_int(&backend->active, active, active + 1))
         break;
   }
   if (!VAAPI_HEVC_NODE_PATH(major_id, minor_id, path, sizeof(path))
         || retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      retro_atomic_fetch_sub_int(&backend->active, 1);
      return false;
   }
   session = (vaapi_hevc_backend_session_t *)calloc(1, sizeof(*session));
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
      vaapi_hevc_backend_unref(session);
      return false;
   }
   if (pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED))
   {
      pthread_attr_destroy(&attr);
      vaapi_hevc_backend_unref(session);
      return false;
   }
   retro_atomic_store_release_int(&session->refs, 2);
   result = pthread_create(&thread, &attr, vaapi_hevc_backend_retire, session);
   pthread_attr_destroy(&attr);
   if (result)
   {
      retro_atomic_store_release_int(&session->refs, 1);
      vaapi_hevc_backend_unref(session);
      return false;
   }
   if (!vaapi_hevc_owner_open_source(&session->retired, source, path, major_id,
             minor_id, params, &color, yuv, capacity, backend->max_input,
             &session->native))
   {
      vaapi_hevc_backend_release(session);
      return false;
   }
   if (retro_atomic_load_acquire_int(&backend->epoch) != epoch)
   {
      session->retired = vaapi_hevc_owner_detach(&session->native);
      vaapi_hevc_backend_release(session);
      return false;
   }
   memset(ops, 0, sizeof(*ops));
   ops->decoder = session;
   ops->decode  = vaapi_hevc_backend_decode;
   ops->output  = vaapi_hevc_backend_output;
   ops->drain   = vaapi_hevc_backend_drain;
   ops->available = vaapi_hevc_backend_available;
   return true;
}
#endif

bool vaapi_hevc_backend_init(
      vaapi_hevc_backend_t *backend, size_t max_input, unsigned max_sessions)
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
   backend->offer.open  = vaapi_hevc_backend_open;
   backend->offer.close = vaapi_hevc_backend_close;
   return true;
#else
   (void)backend;
   (void)max_input;
   (void)max_sessions;
   return false;
#endif
}

bool vaapi_hevc_backend_publish(vaapi_hevc_backend_t *backend, void *owner,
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
      rh265_unset_hw_backend(&backend->offer);
      return false;
   }
   if (epoch & 1)
      epoch++;
   retro_atomic_store_release_int(&backend->epoch, epoch);
   retro_atomic_store_release_int(&backend->major_id, (int)major_id);
   retro_atomic_store_release_int(&backend->minor_id, (int)minor_id);
   backend->owner = owner;
   retro_atomic_store_release_int(&backend->epoch, epoch + 1);
   rh265_set_hw_backend(&backend->offer);
   return true;
}

bool vaapi_hevc_backend_withdraw(vaapi_hevc_backend_t *backend, void *owner)
{
   int epoch;
   if (!backend || !backend->offer.open || !owner || backend->owner != owner)
      return false;
   epoch = retro_atomic_load_acquire_int(&backend->epoch);
   retro_atomic_store_release_int(
         &backend->epoch, epoch == INT_MAX ? -1 : epoch + 1);
   backend->owner = NULL;
   rh265_unset_hw_backend(&backend->offer);
   return true;
}
#endif

