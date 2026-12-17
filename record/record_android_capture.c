/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_CONFIG)
#include "record_android_capture_config.h"
#endif
#if (!defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_CONFIG)) \
      && (defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_CONFIG_TEST))
#include "../gfx/video_driver.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define record_acconfig_close _close
#else
#include <unistd.h>
#define record_acconfig_close close
#endif
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_REQUEST)
#include "record_android_capture_request.h"
#include "record_android_capture_egl.h"
#endif
#if (!defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_REQUEST)) \
      && (defined(HAVE_THREADS))
#include "../gfx/video_driver.h"
#include "../gfx/video_thread_wrapper.h"
#include <rthreads/rthreads.h>
#include <stdlib.h>
#include <string.h>
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_IMAGES)
#include "record_android_capture_images.h"
#endif
#if (!defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_IMAGES)) \
      && (defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_TEST))
#include <stdlib.h>
#include <string.h>
#include <dynamic/dylib.h>
#ifdef RECORD_ANDROID_CAPTURE_TEST
#include "record_android_capture_test_types.h"
#else
#if !defined(__cplusplus)                                                      \
      && (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 199901L)            \
      && !defined(inline)
#define inline __inline__
#define RECORD_AC_UNDEF_INLINE
#endif
#include <android/hardware_buffer.h>
#ifdef RECORD_AC_UNDEF_INLINE
#undef inline
#undef RECORD_AC_UNDEF_INLINE
#endif
#endif
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_SUBMIT)
#include "record_android_capture_submit.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_PIPE)
#include "record_android_capture_pipe.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_POOL)
#include "record_android_capture_pool.h"
#include "record_android_capture_device.h"
#include "../gfx/video_defines.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_OPS)
#include "record_android_capture_ops.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_EGL)
#include "record_android_capture_egl.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_GL)
#include "record_android_capture_gl.h"
#endif
#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_DRAW)
#include "record_android_capture_draw.h"
#include "shaders/capture_gl.h"
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define RECORD_ANDROID_CAPTURE_ONLY and a
 * RECORD_ANDROID_CAPTURE_WITH_<piece> per piece wanted, of CONFIG,
 * REQUEST, IMAGES, SUBMIT, PIPE, POOL, OPS, EGL, GL, DRAW. */

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_CONFIG)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_CONFIG_TEST)
struct record_android_capture_config
{
   record_android_capture_pool_config_t pool;
   VkPhysicalDeviceMemoryProperties memory;
   PFN_vkQueueSubmit submit;
};
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_REQUEST)
#ifdef HAVE_THREADS
struct record_android_capture_request
{
   record_android_capture_pool_config_t config;
   VkPhysicalDeviceMemoryProperties memory;
   record_android_capture_renderer_t binding;
   video_thread_async_load_t node;
   video_thread_async_job_t job;
   record_dispatch_mediacodec_t *io;
   record_android_capture_pool_t *pool;
   record_android_capture_egl_t *egl;
   int64_t end_us, close_end;
   enum record_android_capture_operation operation;
   unsigned duration;
   int result;
   bool busy, ready, closing, failed, had_pool, menu_source;
};
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_IMAGES)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_TEST)
typedef int (*record_ac_allocate_fn)(
      const AHardwareBuffer_Desc *, AHardwareBuffer **);
typedef void (*record_ac_describe_fn)(
      const AHardwareBuffer *, AHardwareBuffer_Desc *);
typedef void (*record_ac_release_fn)(AHardwareBuffer *);
typedef struct record_ac_image
{
   VkImage image;
   VkDeviceMemory memory;
   AHardwareBuffer *buffer;
} record_ac_image_t;
struct record_android_capture_images
{
   record_ac_image_t slots[16];
   record_android_capture_image_ops_t ops;
   VkDevice device;
   dylib_t library;
   record_ac_release_fn release;
   unsigned count;
};
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_SUBMIT)
struct record_android_capture_submit
{
   record_android_capture_submit_ops_t ops;
   VkDevice device;
   VkQueue queue;
   VkImage image;
   VkCommandPool pool;
   VkCommandBuffer command;
   VkFence fence;
   VkSemaphore done;
   void *owner;
   void (*release_source)(void *, bool);
   VkFormat format;
   unsigned width, height, family;
   int ready_fd;
   bool initialized, inflight, waiting, exported, taken, broken, gpu_retired;
   bool recorded, committed, completion_pending;
};
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_PIPE)
struct record_android_capture_pipe
{
   record_gpu_dispatch_mediacodec_t *gpu;
   record_android_capture_submit_t *entries[RECORD_GPU_QUEUE_SLOTS];
   void (*close_fd)(void *, int);
   void *context;
   record_gpu_frame_t frame;
   uint64_t last_pts, last_end;
   int64_t end_us;
   unsigned count, slot, cursor;
   uint32_t active, copied;
   int fd;
   bool reserved, pending, have_frame, cancelled, closed, retired, recorded;
};
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_POOL)
struct record_android_capture_pool
{
   record_android_capture_device_t device_owner;
   record_android_capture_images_t *images;
   record_android_capture_submit_t *entries[RECORD_GPU_QUEUE_SLOTS];
   record_gpu_dispatch_mediacodec_t *gpu;
   record_android_capture_pipe_t *pipe;
   int64_t end_us;
   uint64_t renderer_last_offer, renderer_end;
   unsigned count, dims, mode, renderer_duration, renderer_leases;
   bool closed, preparing, prepared, destroyed, fail_on_drop;
   bool renderer_bound, renderer_offer, renderer_recorded, renderer_stopping;
};
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_EGL)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_EGL_TEST)
struct record_android_capture_egl
{
   record_gpu_mediacodec_config_t gpu;
   dylib_t egl, gles;
   record_egl_get_proc_address_t address;
   record_egl_terminate_t terminate;
   bool initialized, failed;
};
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_GL)
typedef struct record_capture_gl_slot
{
   EGLImageKHR image;
   EGLSyncKHR ready;
   GLsync done;
   GLuint texture;
   bool reading, ended;
} record_capture_gl_slot_t;
struct record_android_capture_gl
{
   record_android_capture_gl_ops_t ops;
   record_capture_gl_slot_t slots[16];
   GLsync recovery;
   EGLDisplay display;
   unsigned count;
   bool failed, recovered;
};
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_DRAW)
struct record_android_capture_draw
{
   record_android_capture_draw_ops_t ops;
   GLuint program, array;
   GLint image, mode_location, flip_location;
   unsigned width, height, mode;
   bool flip, failed;
};
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_CONFIG)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_CONFIG_TEST)

static VkResult record_acconfig_submit(void *context, VkQueue queue,
      uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
   record_android_capture_config_t *c
         = (record_android_capture_config_t *)context;
   if (!c || queue != c->pool.queue || count != 1 || !submits)
      return VK_ERROR_INITIALIZATION_FAILED;
   return c->submit(queue, count, submits, fence);
}

static void record_acconfig_close_fd(void *context, int fd)
{
   (void)context;
   if (fd >= 0)
      record_acconfig_close(fd);
}

record_android_capture_config_t *record_android_capture_config_new(
      const struct video_device_info *device, unsigned width, unsigned height,
      unsigned count, unsigned mode, bool flip_y)
{
   record_android_capture_config_t *c;
   PFN_vkGetInstanceProcAddr instance_proc;
   PFN_vkGetDeviceProcAddr device_proc;
   PFN_vkGetPhysicalDeviceMemoryProperties memory;
   unsigned i;
   if (!device || device->api != VIDEO_DEVICE_VULKAN || !device->instance
         || !device->physical_device || !device->device || !device->queue
         || !device->queue_lock || !device->get_instance_proc_addr
         || !(device->recording_caps & VIDEO_DEVICE_CAP_ANDROID_CAPTURE_INTEROP)
         || device->queue_family >= VK_QUEUE_FAMILY_FOREIGN_EXT || !width
         || !height || width > 16384 || height > 16384 || !count
         || count > RECORD_GPU_QUEUE_SLOTS || mode > 2)
      return NULL;
   instance_proc = (PFN_vkGetInstanceProcAddr)device->get_instance_proc_addr;
   device_proc = (PFN_vkGetDeviceProcAddr)instance_proc(
         (VkInstance)device->instance, "vkGetDeviceProcAddr");
   memory = (PFN_vkGetPhysicalDeviceMemoryProperties)instance_proc(
         (VkInstance)device->instance, "vkGetPhysicalDeviceMemoryProperties");
   if (!device_proc || !memory)
      return NULL;
   c = (record_android_capture_config_t *)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->pool.physical = (VkPhysicalDevice)device->physical_device;
   c->pool.device = (VkDevice)device->device;
   c->pool.queue = (VkQueue)device->queue;
   c->pool.family = device->queue_family;
   c->pool.memory = &c->memory;
   c->pool.gpu.width = width;
   c->pool.gpu.height = height;
   c->pool.gpu.count = count;
   c->pool.gpu.mode = mode;
   c->pool.gpu.flip_y = flip_y;
   c->pool.images.query
         = (PFN_vkGetPhysicalDeviceImageFormatProperties2)instance_proc(
               (VkInstance)device->instance,
               "vkGetPhysicalDeviceImageFormatProperties2");
   if (!c->pool.images.query)
      c->pool.images.query
            = (PFN_vkGetPhysicalDeviceImageFormatProperties2)instance_proc(
                  (VkInstance)device->instance,
                  "vkGetPhysicalDeviceImageFormatProperties2KHR");
   if (!c->pool.images.query)
      goto failed;
#define RECORD_ACCONFIG_LOAD(target, type, name)                               \
   do                                                                          \
   {                                                                           \
      target = (type)device_proc(c->pool.device, name);                        \
      if (!target)                                                             \
         goto failed;                                                          \
   } while (0)
   RECORD_ACCONFIG_LOAD(c->pool.images.properties,
         PFN_vkGetAndroidHardwareBufferPropertiesANDROID,
         "vkGetAndroidHardwareBufferPropertiesANDROID");
   RECORD_ACCONFIG_LOAD(
         c->pool.images.create, PFN_vkCreateImage, "vkCreateImage");
   RECORD_ACCONFIG_LOAD(
         c->pool.images.destroy, PFN_vkDestroyImage, "vkDestroyImage");
   RECORD_ACCONFIG_LOAD(
         c->pool.images.allocate, PFN_vkAllocateMemory, "vkAllocateMemory");
   RECORD_ACCONFIG_LOAD(
         c->pool.images.free_memory, PFN_vkFreeMemory, "vkFreeMemory");
   RECORD_ACCONFIG_LOAD(
         c->pool.images.bind, PFN_vkBindImageMemory, "vkBindImageMemory");
   RECORD_ACCONFIG_LOAD(c->pool.submit.create_pool, PFN_vkCreateCommandPool,
         "vkCreateCommandPool");
   RECORD_ACCONFIG_LOAD(c->pool.submit.destroy_pool, PFN_vkDestroyCommandPool,
         "vkDestroyCommandPool");
   RECORD_ACCONFIG_LOAD(c->pool.submit.allocate_commands,
         PFN_vkAllocateCommandBuffers, "vkAllocateCommandBuffers");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.create_fence, PFN_vkCreateFence, "vkCreateFence");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.destroy_fence, PFN_vkDestroyFence, "vkDestroyFence");
   RECORD_ACCONFIG_LOAD(c->pool.submit.create_semaphore, PFN_vkCreateSemaphore,
         "vkCreateSemaphore");
   RECORD_ACCONFIG_LOAD(c->pool.submit.destroy_semaphore,
         PFN_vkDestroySemaphore, "vkDestroySemaphore");
   RECORD_ACCONFIG_LOAD(c->pool.submit.reset_command, PFN_vkResetCommandBuffer,
         "vkResetCommandBuffer");
   RECORD_ACCONFIG_LOAD(c->pool.submit.begin, PFN_vkBeginCommandBuffer,
         "vkBeginCommandBuffer");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.end, PFN_vkEndCommandBuffer, "vkEndCommandBuffer");
   RECORD_ACCONFIG_LOAD(c->pool.submit.barrier, PFN_vkCmdPipelineBarrier,
         "vkCmdPipelineBarrier");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.copy, PFN_vkCmdCopyImage, "vkCmdCopyImage");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.reset_fences, PFN_vkResetFences, "vkResetFences");
   RECORD_ACCONFIG_LOAD(
         c->pool.submit.fence_status, PFN_vkGetFenceStatus, "vkGetFenceStatus");
   RECORD_ACCONFIG_LOAD(c->pool.submit.export_fd, PFN_vkGetSemaphoreFdKHR,
         "vkGetSemaphoreFdKHR");
   RECORD_ACCONFIG_LOAD(c->submit, PFN_vkQueueSubmit, "vkQueueSubmit");
#undef RECORD_ACCONFIG_LOAD
   memory(c->pool.physical, &c->memory);
   if (!c->memory.memoryTypeCount
         || c->memory.memoryTypeCount > VK_MAX_MEMORY_TYPES
         || !c->memory.memoryHeapCount
         || c->memory.memoryHeapCount > VK_MAX_MEMORY_HEAPS)
      goto failed;
   for (i = 0; i < c->memory.memoryTypeCount; i++)
      if (c->memory.memoryTypes[i].heapIndex >= c->memory.memoryHeapCount)
         goto failed;
   c->pool.submit.submit = record_acconfig_submit;
   c->pool.submit.close_fd = record_acconfig_close_fd;
   c->pool.submit.context = c;
   return c;
failed:
   free(c);
   return NULL;
}

const record_android_capture_pool_config_t *record_android_capture_config_pool(
      const record_android_capture_config_t *c)
{
   return c ? &c->pool : NULL;
}

void record_android_capture_config_free(record_android_capture_config_t *c)
{
   free(c);
}
#else
record_android_capture_config_t *record_android_capture_config_new(
      const struct video_device_info *device, unsigned width, unsigned height,
      unsigned count, unsigned mode, bool flip_y)
{
   (void)device;
   (void)width;
   (void)height;
   (void)count;
   (void)mode;
   (void)flip_y;
   return NULL;
}
const record_android_capture_pool_config_t *record_android_capture_config_pool(
      const record_android_capture_config_t *c)
{
   (void)c;
   return NULL;
}
void record_android_capture_config_free(record_android_capture_config_t *c)
{
   (void)c;
}
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_REQUEST)
#ifdef HAVE_THREADS

static bool record_acrequest_in_flight(record_android_capture_request_t *r)
{
   video_driver_state_t *video = video_state_get_ptr();
   return video_driver_thread_wrapper_active()
         && video_thread_record_gpu_in_flight(video->data, &r->binding);
}

static int record_acrequest_create(record_android_capture_request_t *r)
{
   enum record_dispatch_mediacodec_state state;
   if (r->failed)
      return -1;
   if (!r->pool)
   {
      state = record_dispatch_mediacodec_status(r->io, NULL, NULL, NULL);
      if (state == RECORD_MC_DISPATCH_STARTING)
         return 0;
      if (state != RECORD_MC_DISPATCH_READY)
         return -1;
      if (!record_android_capture_egl_new(r->config.gpu.mode, &r->egl)
            || !record_android_capture_egl_configure(r->egl, &r->config.gpu))
      {
         r->failed = true;
         return -1;
      }
      if (!record_android_capture_pool_new(r->io, &r->config, &r->pool))
      {
         r->had_pool = r->pool != NULL;
         r->failed = true;
         return -1;
      }
      r->had_pool = true;
      if (!record_android_capture_pool_bind_renderer(
                r->pool, r->duration, &r->binding))
      {
         r->failed = true;
         return -1;
      }
      if (r->menu_source)
         r->binding.flags |= RECORD_ANDROID_CAPTURE_MENU;
   }
   state = record_android_capture_pool_status(r->pool, NULL, NULL);
   return state == RECORD_MC_DISPATCH_READY     ? 1
         : state == RECORD_MC_DISPATCH_STARTING ? 0
                                                : -1;
}

/* Cold render owner. Every native queue operation uses the current driver's
 * existing serialization. No borrowed lock is retained in the request. */
static uintptr_t record_acrequest_run(
      void *driver_data, const video_poke_interface_t *poke, void *user)
{
   record_android_capture_request_t *r
         = (record_android_capture_request_t *)user;
   video_device_info_t device;
   slock_t *lock = NULL;
   bool current, destroyed = false;
   int result = 0;
   memset(&device, 0, sizeof(device));
   current = driver_data && poke && poke->get_device
         && poke->get_device(driver_data, &device)
         && device.api == VIDEO_DEVICE_VULKAN
         && device.device == (void *)r->config.device
         && device.physical_device == (void *)r->config.physical
         && device.queue == (void *)r->config.queue
         && device.queue_family == r->config.family && device.queue_lock;
   if (r->operation == RECORD_ANDROID_CAPTURE_CREATE)
      result = current ? record_acrequest_create(r) : -1;
   else
   {
      if (r->pool)
      {
         record_android_capture_pool_device_state(r->pool, &destroyed);
         /* A stale device/lock is never queried. Common teardown must first
          * publish actual device death; unproven owners remain retained. */
         if (!current && !destroyed)
            goto complete;
         if (current && device.queue_lock)
         {
            if (!slock_try_lock((slock_t *)device.queue_lock))
               goto complete;
            lock = (slock_t *)device.queue_lock;
         }
         if (r->operation == RECORD_ANDROID_CAPTURE_CANCEL
               || r->operation == RECORD_ANDROID_CAPTURE_PREPARE_DEVICE
               || r->operation == RECORD_ANDROID_CAPTURE_QUIESCE_DEVICE)
            record_android_capture_pool_cancel(r->pool);
         if (r->operation == RECORD_ANDROID_CAPTURE_QUIESCE_DEVICE)
         {
            /* Every pool is registered before native allocation. The common
             * teardown must reach its existing drain for ambiguous work; a
             * failed nonblocking child proof must not deadlock that drain.
             * Cancellation stops publication, but proves no GPU completion. */
            record_android_capture_pool_finish(r->pool, r->end_us);
            result = 1;
            goto unlock;
         }
         if (r->operation >= RECORD_ANDROID_CAPTURE_FINISH
               && !record_android_capture_pool_finish(r->pool, r->end_us)
               && !(record_dispatch_mediacodec_cancelled(r->io)
                     && record_android_capture_pool_closed(r->pool)))
         {
            record_android_capture_pool_step(r->pool);
            goto unlock;
         }
         if (r->operation == RECORD_ANDROID_CAPTURE_PREPARE_DEVICE)
            result = record_android_capture_pool_prepare_device_destroy(
                           r->pool, false)
                  ? 1
                  : 0;
         else
         {
            result = record_android_capture_pool_step(r->pool);
            if (r->operation == RECORD_ANDROID_CAPTURE_COLLECT && result == 1)
            {
               if (record_android_capture_pool_free(r->pool))
               {
                  r->pool = NULL;
                  memset(&r->binding, 0, sizeof(r->binding));
               }
               else
                  result = 0;
            }
         }
      unlock:
         if (lock)
            slock_unlock(lock);
      }
      else
         result = 1;
      if (r->operation == RECORD_ANDROID_CAPTURE_COLLECT && !r->pool && r->egl)
      {
         if (record_android_capture_egl_free(r->egl))
            r->egl = NULL;
         else
            result = -1;
      }
   }
complete:
   r->result = result;
   /* Nonzero distinguishes executed work from the wrapper's teardown reply;
    * operation success/pending/failure is stored separately. */
   return 1;
}

static void record_acrequest_done(void *user, uintptr_t executed)
{
   record_android_capture_request_t *r
         = (record_android_capture_request_t *)user;
   r->busy = false;
   if (!executed)
   {
      r->result = -1;
      r->ready = false;
      r->failed = true;
   }
   else if (r->operation == RECORD_ANDROID_CAPTURE_CREATE)
   {
      r->ready = r->result == 1;
      if (r->result < 0)
         r->failed = true;
   }
}

record_android_capture_request_t *record_android_capture_request_new(
      record_dispatch_mediacodec_t *io,
      const record_android_capture_pool_config_t *config, unsigned duration,
      bool allow_drop, bool menu_source)
{
   record_android_capture_request_t *r;
   if (!io || !config || !config->device || !config->physical || !config->queue
         || !config->memory || !config->gpu.width || !config->gpu.height
         || !config->gpu.count || config->gpu.count > RECORD_GPU_QUEUE_SLOTS
         || config->gpu.mode > 2 || !duration || duration > 1000000)
      return NULL;
   r = (record_android_capture_request_t *)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->config = *config;
   r->config.fail_on_drop = !allow_drop;
   r->memory = *config->memory;
   r->config.memory = &r->memory;
   r->io = io;
   r->duration = duration;
   r->menu_source = menu_source;
   r->job.run = record_acrequest_run;
   r->job.user = r;
   r->node.kind = VIDEO_THREAD_ASYNC_JOB;
   r->node.user = r;
   r->node.done = record_acrequest_done;
   return r;
}

bool record_android_capture_request_post(record_android_capture_request_t *r,
      enum record_android_capture_operation operation, int64_t end_us)
{
   video_driver_state_t *video = video_state_get_ptr();
   if (!r || r->busy
         || (unsigned)operation > RECORD_ANDROID_CAPTURE_QUIESCE_DEVICE
         || end_us < 0
         || (r->closing && operation == RECORD_ANDROID_CAPTURE_CREATE))
      return false;
   if (operation >= RECORD_ANDROID_CAPTURE_FINISH)
   {
      if (r->closing && r->close_end != end_us)
         return false;
      r->closing = true;
      r->close_end = end_us;
      r->ready = false;
      if (record_acrequest_in_flight(r))
         return false;
   }
   r->operation = operation;
   r->end_us = end_us;
   r->result = 0;
   r->node.img = &r->job;
   r->busy = true;
   if (video_driver_thread_wrapper_active())
   {
      if (video_thread_async_post(&r->node))
         return true;
      r->busy = false;
      r->ready = false;
      r->failed = true;
      r->result = -1;
      return false;
   }
   record_acrequest_done(r, record_acrequest_run(video->data, video->poke, r));
   return true;
}

int record_android_capture_request_result(
      const record_android_capture_request_t *r)
{
   return !r ? -1 : r->busy ? 0 : r->result;
}

const record_android_capture_renderer_t *record_android_capture_request_binding(
      const record_android_capture_request_t *r)
{
   return r && r->ready && !r->closing ? &r->binding : NULL;
}

bool record_android_capture_request_free(record_android_capture_request_t *r)
{
   if (!r)
      return true;
   if (r->busy || r->pool || r->egl || record_acrequest_in_flight(r))
      return false;
   if (!r->had_pool)
   {
      enum record_dispatch_mediacodec_state state
            = record_dispatch_mediacodec_status(r->io, NULL, NULL, NULL);
      if (state != RECORD_MC_DISPATCH_DONE
            && state != RECORD_MC_DISPATCH_FAILED)
      {
         bool closed;
         /* Do not close I/O's GPU side through an unrelated live claim.
          * A prior completed startup can instead finish on its I/O owner. */
         if (!record_dispatch_mediacodec_gpu_claim(r->io))
            return false;
         closed = record_dispatch_mediacodec_gpu_retired(r->io, 0)
               && record_dispatch_mediacodec_gpu_released(r->io);
         record_dispatch_mediacodec_gpu_release_claim(r->io);
         if (!closed)
            return false;
      }
   }
   free(r);
   return true;
}
#else
record_android_capture_request_t *record_android_capture_request_new(
      record_dispatch_mediacodec_t *io,
      const record_android_capture_pool_config_t *config, unsigned duration,
      bool allow_drop, bool menu_source)
{
   (void)io;
   (void)config;
   (void)duration;
   (void)allow_drop;
   (void)menu_source;
   return NULL;
}
bool record_android_capture_request_post(record_android_capture_request_t *r,
      enum record_android_capture_operation operation, int64_t end_us)
{
   (void)r;
   (void)operation;
   (void)end_us;
   return false;
}
int record_android_capture_request_result(
      const record_android_capture_request_t *r)
{
   (void)r;
   return -1;
}
const record_android_capture_renderer_t *record_android_capture_request_binding(
      const record_android_capture_request_t *r)
{
   (void)r;
   return NULL;
}
bool record_android_capture_request_free(record_android_capture_request_t *r)
{
   return r == NULL;
}
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_IMAGES)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_TEST)

#if defined(__ANDROID__) && defined(__clang__) && __ANDROID_API__ >= 26
#define RECORD_AC_ABI(type, symbol)                                            \
   __extension__ typedef char symbol##_record_capture_abi                      \
         [__builtin_types_compatible_p(type, __typeof__(&symbol)) ? 1 : -1]
RECORD_AC_ABI(record_ac_allocate_fn, AHardwareBuffer_allocate);
RECORD_AC_ABI(record_ac_describe_fn, AHardwareBuffer_describe);
RECORD_AC_ABI(record_ac_release_fn, AHardwareBuffer_release);
#undef RECORD_AC_ABI
#endif

void record_android_capture_images_prepare_device_destroy(
      record_android_capture_images_t *c)
{
   unsigned i;
   if (!c)
      return;
   for (i = 0; i < c->count; i++)
   {
      record_ac_image_t *s = &c->slots[i];
      if (s->image)
         c->ops.destroy(c->device, s->image, NULL);
      if (s->memory)
         c->ops.free_memory(c->device, s->memory, NULL);
      s->image = VK_NULL_HANDLE;
      s->memory = VK_NULL_HANDLE;
   }
}

void record_android_capture_images_free(record_android_capture_images_t *c)
{
   unsigned i;
   if (!c)
      return;
   record_android_capture_images_prepare_device_destroy(c);
   for (i = 0; i < c->count; i++)
   {
      record_ac_image_t *s = &c->slots[i];
      if (s->buffer)
         c->release(s->buffer);
   }
   if (c->library)
      dylib_close(c->library);
   free(c);
}

static bool record_ac_import(record_android_capture_images_t *c,
      record_ac_image_t *s, unsigned width, unsigned height, VkFormat format,
      const VkPhysicalDeviceMemoryProperties *memory)
{
   VkAndroidHardwareBufferPropertiesANDROID properties;
   VkAndroidHardwareBufferFormatPropertiesANDROID native_format;
   VkExternalMemoryImageCreateInfo external;
   VkImageCreateInfo image;
   VkImportAndroidHardwareBufferInfoANDROID import;
   VkMemoryDedicatedAllocateInfo dedicated;
   VkMemoryAllocateInfo allocation;
   unsigned i;
   memset(&properties, 0, sizeof(properties));
   memset(&native_format, 0, sizeof(native_format));
   properties.sType
         = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
   properties.pNext = &native_format;
   native_format.sType
         = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
   if (c->ops.properties(c->device, s->buffer, &properties) != VK_SUCCESS
         || !properties.allocationSize || native_format.format != format)
      return false;
   for (i = 0; i < memory->memoryTypeCount; i++)
      if ((properties.memoryTypeBits & ((uint32_t)1 << i))
            && !(memory->memoryTypes[i].propertyFlags
                  & VK_MEMORY_PROPERTY_PROTECTED_BIT))
         break;
   if (i == memory->memoryTypeCount)
      return false;
   memset(&external, 0, sizeof(external));
   external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
   external.handleTypes
         = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
   memset(&image, 0, sizeof(image));
   image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image.pNext = &external;
   image.imageType = VK_IMAGE_TYPE_2D;
   image.format = format;
   image.extent.width = width;
   image.extent.height = height;
   image.extent.depth = 1;
   image.mipLevels = image.arrayLayers = 1;
   image.samples = VK_SAMPLE_COUNT_1_BIT;
   image.tiling = VK_IMAGE_TILING_OPTIMAL;
   image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (c->ops.create(c->device, &image, NULL, &s->image) != VK_SUCCESS)
      return false;
   memset(&import, 0, sizeof(import));
   import.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
   import.buffer = s->buffer;
   memset(&dedicated, 0, sizeof(dedicated));
   dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
   dedicated.pNext = &import;
   dedicated.image = s->image;
   memset(&allocation, 0, sizeof(allocation));
   allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   allocation.pNext = &dedicated;
   allocation.allocationSize = properties.allocationSize;
   allocation.memoryTypeIndex = i;
   return c->ops.allocate(c->device, &allocation, NULL, &s->memory)
         == VK_SUCCESS
         && c->ops.bind(c->device, s->image, s->memory, 0) == VK_SUCCESS;
}

record_android_capture_images_t *record_android_capture_images_new(
      VkPhysicalDevice gpu, VkDevice device,
      const record_android_capture_image_ops_t *ops,
      const VkPhysicalDeviceMemoryProperties *memory, unsigned count,
      unsigned width, unsigned height, VkFormat format)
{
   VkPhysicalDeviceExternalImageFormatInfo external;
   VkPhysicalDeviceImageFormatInfo2 input;
   VkExternalImageFormatProperties external_properties;
   VkAndroidHardwareBufferUsageANDROID usage;
   VkImageFormatProperties2 output;
   AHardwareBuffer_Desc desc, actual;
   record_android_capture_images_t *c;
   record_ac_allocate_fn allocate;
   record_ac_describe_fn describe;
   uint32_t native_format;
   unsigned i, j;
   if (!gpu || !device || !ops || !ops->query || !ops->properties
         || !ops->create || !ops->destroy || !ops->allocate || !ops->free_memory
         || !ops->bind || !memory || !memory->memoryTypeCount
         || memory->memoryTypeCount > 32 || !count || count > 16 || !width
         || !height || width > 16384 || height > 16384)
      return NULL;
   switch (format)
   {
      case VK_FORMAT_R8G8B8A8_UNORM:
         native_format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
         break;
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
         native_format = AHARDWAREBUFFER_FORMAT_R10G10B10A2_UNORM;
         break;
      case VK_FORMAT_R16G16B16A16_SFLOAT:
         native_format = AHARDWAREBUFFER_FORMAT_R16G16B16A16_FLOAT;
         break;
      default:
         return NULL;
   }
   memset(&external, 0, sizeof(external));
   external.sType
         = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
   external.handleType
         = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
   memset(&input, 0, sizeof(input));
   input.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
   input.pNext = &external;
   input.format = format;
   input.type = VK_IMAGE_TYPE_2D;
   input.tiling = VK_IMAGE_TILING_OPTIMAL;
   input.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
   memset(&external_properties, 0, sizeof(external_properties));
   external_properties.sType
         = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
   external_properties.pNext = &usage;
   memset(&usage, 0, sizeof(usage));
   usage.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_USAGE_ANDROID;
   memset(&output, 0, sizeof(output));
   output.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
   output.pNext = &external_properties;
   /* Known RGB formats use the physical image query, not external-format flags.
    */
   if (ops->query(gpu, &input, &output) != VK_SUCCESS
         || !(external_properties.externalMemoryProperties
                     .externalMemoryFeatures
               & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
         || !(external_properties.externalMemoryProperties.compatibleHandleTypes
               & external.handleType)
         || output.imageFormatProperties.maxExtent.width < width
         || output.imageFormatProperties.maxExtent.height < height
         || !output.imageFormatProperties.maxExtent.depth
         || !output.imageFormatProperties.maxMipLevels
         || !output.imageFormatProperties.maxArrayLayers
         || !(output.imageFormatProperties.sampleCounts & VK_SAMPLE_COUNT_1_BIT)
         || !(usage.androidHardwareBufferUsage
               & AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE)
         || (usage.androidHardwareBufferUsage
               & AHARDWAREBUFFER_USAGE_PROTECTED_CONTENT))
      return NULL;
   c = (record_android_capture_images_t *)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->device = device;
   c->ops = *ops;
   c->count = count;
   c->library = dylib_load("libandroid.so");
   if (!c->library)
      goto failed;
   allocate = (record_ac_allocate_fn)dylib_proc(
         c->library, "AHardwareBuffer_allocate");
   describe = (record_ac_describe_fn)dylib_proc(
         c->library, "AHardwareBuffer_describe");
   c->release = (record_ac_release_fn)dylib_proc(
         c->library, "AHardwareBuffer_release");
   if (!allocate || !describe || !c->release)
      goto failed;
   memset(&desc, 0, sizeof(desc));
   desc.width = width;
   desc.height = height;
   desc.layers = 1;
   desc.format = native_format;
   desc.usage = usage.androidHardwareBufferUsage;
   for (i = 0; i < count; i++)
   {
      record_ac_image_t *s = &c->slots[i];
      if (allocate(&desc, &s->buffer) || !s->buffer)
         goto failed;
      for (j = 0; j < i; j++)
         if (c->slots[j].buffer == s->buffer)
            goto failed;
      memset(&actual, 0, sizeof(actual));
      describe(s->buffer, &actual);
      if (actual.width != width || actual.height != height || actual.layers != 1
            || actual.format != native_format
            || (actual.usage & desc.usage) != desc.usage
            || (actual.usage & AHARDWAREBUFFER_USAGE_PROTECTED_CONTENT)
            || !record_ac_import(c, s, width, height, format, memory))
         goto failed;
   }
   return c;
failed:
   record_android_capture_images_free(c);
   return NULL;
}

VkImage record_android_capture_images_image(
      const record_android_capture_images_t *c, unsigned slot)
{
   return c && slot < c->count ? c->slots[slot].image : VK_NULL_HANDLE;
}
struct AHardwareBuffer *record_android_capture_images_buffer(
      const record_android_capture_images_t *c, unsigned slot)
{
   return c && slot < c->count ? c->slots[slot].buffer : NULL;
}
#else
record_android_capture_images_t *record_android_capture_images_new(
      VkPhysicalDevice gpu, VkDevice device,
      const record_android_capture_image_ops_t *ops,
      const VkPhysicalDeviceMemoryProperties *memory, unsigned count,
      unsigned width, unsigned height, VkFormat format)
{
   (void)gpu;
   (void)device;
   (void)ops;
   (void)memory;
   (void)count;
   (void)width;
   (void)height;
   (void)format;
   return NULL;
}
VkImage record_android_capture_images_image(
      const record_android_capture_images_t *c, unsigned slot)
{
   (void)c;
   (void)slot;
   return VK_NULL_HANDLE;
}
struct AHardwareBuffer *record_android_capture_images_buffer(
      const record_android_capture_images_t *c, unsigned slot)
{
   (void)c;
   (void)slot;
   return NULL;
}
void record_android_capture_images_free(record_android_capture_images_t *c)
{
   (void)c;
}
void record_android_capture_images_prepare_device_destroy(
      record_android_capture_images_t *c)
{
   (void)c;
}
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_SUBMIT)

static void record_acs_destroy_gpu(record_android_capture_submit_t *e)
{
   if (e->done)
      e->ops.destroy_semaphore(e->device, e->done, NULL);
   if (e->fence)
      e->ops.destroy_fence(e->device, e->fence, NULL);
   if (e->pool)
      e->ops.destroy_pool(e->device, e->pool, NULL);
   e->pool = VK_NULL_HANDLE;
   e->command = VK_NULL_HANDLE;
   e->fence = VK_NULL_HANDLE;
   e->done = VK_NULL_HANDLE;
   e->gpu_retired = true;
}

bool record_android_capture_submit_free(record_android_capture_submit_t *e)
{
   if (!e)
      return true;
   if (e->inflight || e->waiting || e->owner || e->ready_fd >= 0)
      return false;
   record_acs_destroy_gpu(e);
   free(e);
   return true;
}

record_android_capture_submit_t *record_android_capture_submit_new(
      VkDevice device, VkQueue queue, unsigned family, VkImage image,
      VkFormat format, unsigned width, unsigned height,
      const record_android_capture_submit_ops_t *ops)
{
   record_android_capture_submit_t *e;
   VkCommandPoolCreateInfo pool;
   VkCommandBufferAllocateInfo commands;
   VkFenceCreateInfo fence;
   VkSemaphoreCreateInfo semaphore;
   VkExportSemaphoreCreateInfo export;
   if (!device || !queue || !image || family >= VK_QUEUE_FAMILY_FOREIGN_EXT
         || !width || !height || width > 16384 || height > 16384
         || (format != VK_FORMAT_R8G8B8A8_UNORM
               && format != VK_FORMAT_A2B10G10R10_UNORM_PACK32
               && format != VK_FORMAT_R16G16B16A16_SFLOAT)
         || !ops || !ops->create_pool || !ops->destroy_pool
         || !ops->allocate_commands || !ops->create_fence || !ops->destroy_fence
         || !ops->create_semaphore || !ops->destroy_semaphore
         || !ops->reset_command || !ops->begin || !ops->end || !ops->barrier
         || !ops->copy || !ops->reset_fences || !ops->fence_status
         || !ops->export_fd || !ops->submit || !ops->close_fd)
      return NULL;
   e = (record_android_capture_submit_t *)calloc(1, sizeof(*e));
   if (!e)
      return NULL;
   e->ops = *ops;
   e->device = device;
   e->queue = queue;
   e->image = image;
   e->format = format;
   e->width = width;
   e->height = height;
   e->family = family;
   e->ready_fd = -1;
   memset(&pool, 0, sizeof(pool));
   pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool.queueFamilyIndex = family;
   if (ops->create_pool(device, &pool, NULL, &e->pool) != VK_SUCCESS)
      goto failed;
   memset(&commands, 0, sizeof(commands));
   commands.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   commands.commandPool = e->pool;
   commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   commands.commandBufferCount = 1;
   if (ops->allocate_commands(device, &commands, &e->command) != VK_SUCCESS)
      goto failed;
   memset(&fence, 0, sizeof(fence));
   fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   if (ops->create_fence(device, &fence, NULL, &e->fence) != VK_SUCCESS)
      goto failed;
   memset(&export, 0, sizeof(export));
   export.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
   export.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   memset(&semaphore, 0, sizeof(semaphore));
   semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
   semaphore.pNext = &export;
   if (ops->create_semaphore(device, &semaphore, NULL, &e->done) != VK_SUCCESS)
      goto failed;
   return e;
failed:
   record_android_capture_submit_free(e);
   return NULL;
}

static VkAccessFlags record_acs_access(VkImageLayout layout)
{
   switch (layout)
   {
      case VK_IMAGE_LAYOUT_GENERAL:
         return VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
         return VK_ACCESS_SHADER_READ_BIT;
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
         return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
               | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
         return VK_ACCESS_TRANSFER_READ_BIT;
      default:
         return 0;
   }
}

static bool record_acs_export(record_android_capture_submit_t *e)
{
   VkSemaphoreGetFdInfoKHR info;
   VkResult result;
   int fd = -1;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
   info.semaphore = e->done;
   info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   result = e->ops.export_fd(e->device, &info, &fd);
   if (result != VK_SUCCESS)
   {
      if (fd >= 0)
         e->ops.close_fd(e->ops.context, fd);
      return false;
   }
   e->exported = true;
   if (fd < -1)
   {
      e->broken = true;
      return false;
   }
   e->ready_fd = fd;
   return true;
}

static bool record_acs_source_valid(record_android_capture_submit_t *e,
      const record_android_capture_source_t *s)
{
   return !(!e || e->broken || !s || !s->image || s->image == e->image
         || !s->owner || !s->release || s->ready == e->done
         || (s->format != e->format
               && !(e->format == VK_FORMAT_R8G8B8A8_UNORM
                     && s->format == VK_FORMAT_R8G8B8A8_SRGB))
         || !record_acs_access(s->layout) || s->width > 16384
         || s->height > 16384 || s->x > s->width || s->y > s->height
         || e->width > s->width - s->x || e->height > s->height - s->y);
}

static void record_acs_copy(record_android_capture_submit_t *e,
      const record_android_capture_source_t *s, VkCommandBuffer command)
{
   VkImageMemoryBarrier before[2], after[2];
   VkImageCopy region;
   unsigned i;
   memset(before, 0, sizeof(before));
   for (i = 0; i < 2; i++)
   {
      before[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      before[i].subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      before[i].subresourceRange.levelCount
            = before[i].subresourceRange.layerCount = 1;
   }
   before[0].image = s->image;
   before[0].oldLayout = s->layout;
   before[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   before[0].srcQueueFamilyIndex = before[0].dstQueueFamilyIndex
         = VK_QUEUE_FAMILY_IGNORED;
   before[0].srcAccessMask = record_acs_access(s->layout);
   before[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   before[1].image = e->image;
   before[1].oldLayout
         = e->initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED;
   before[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   before[1].srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
   before[1].dstQueueFamilyIndex = e->family;
   before[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   e->ops.barrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, before);
   memset(&region, 0, sizeof(region));
   region.srcSubresource.aspectMask = region.dstSubresource.aspectMask
         = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.layerCount = region.dstSubresource.layerCount = 1;
   region.srcOffset.x = (int32_t)s->x;
   region.srcOffset.y = (int32_t)s->y;
   region.extent.width = e->width;
   region.extent.height = e->height;
   region.extent.depth = 1;
   e->ops.copy(command, s->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         e->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
   memcpy(after, before, sizeof(after));
   after[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   after[0].newLayout = s->layout;
   after[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   after[0].dstAccessMask = record_acs_access(s->layout);
   after[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
   after[1].newLayout = VK_IMAGE_LAYOUT_GENERAL;
   after[1].srcQueueFamilyIndex = e->family;
   after[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
   after[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   after[1].dstAccessMask = 0;
   e->ops.barrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, after);
}

int record_android_capture_submit_push(record_android_capture_submit_t *e,
      const record_android_capture_source_t *s)
{
   VkCommandBufferBeginInfo begin;
   VkSubmitInfo submit;
   VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   VkResult result;
   if (!record_acs_source_valid(e, s))
      return -1;
   if (e->waiting || e->inflight || e->owner)
      return 0;
   if (e->ops.reset_command(e->command, 0) != VK_SUCCESS)
      goto failed;
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   if (e->ops.begin(e->command, &begin) != VK_SUCCESS)
      goto failed;
   record_acs_copy(e, s, e->command);
   if (e->ops.end(e->command) != VK_SUCCESS
         || e->ops.reset_fences(e->device, 1, &e->fence) != VK_SUCCESS)
      goto failed;
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &e->command;
   submit.waitSemaphoreCount = s->ready ? 1 : 0;
   submit.pWaitSemaphores = s->ready ? &s->ready : NULL;
   submit.pWaitDstStageMask = s->ready ? &stage : NULL;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores = &e->done;
   e->owner = s->owner;
   e->release_source = s->release;
   e->waiting = e->inflight = true;
   result = e->ops.submit(e->ops.context, e->queue, 1, &submit, e->fence);
   if (result == VK_TIMEOUT)
   {
      e->owner = NULL;
      e->waiting = e->inflight = false;
      return 0;
   }
   e->initialized = true;
   if (result != VK_SUCCESS && result != VK_NOT_READY)
   {
      e->broken = true;
      return -2;
   }
   if (result == VK_SUCCESS)
      record_acs_export(e);
   return e->broken ? -2 : 1;
failed:
   e->broken = true;
   return -1;
}

int record_android_capture_submit_record(record_android_capture_submit_t *e,
      const record_android_capture_source_t *s, VkCommandBuffer command)
{
   VkCommandBufferBeginInfo begin;
   if (!record_acs_source_valid(e, s) || !command || command == e->command
         || s->ready)
      return -1;
   if (e->waiting || e->inflight || e->owner)
      return 0;
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   if (e->ops.reset_command(e->command, 0) != VK_SUCCESS
         || e->ops.begin(e->command, &begin) != VK_SUCCESS
         || e->ops.end(e->command) != VK_SUCCESS
         || e->ops.reset_fences(e->device, 1, &e->fence) != VK_SUCCESS)
   {
      e->broken = true;
      return -1;
   }
   record_acs_copy(e, s, command);
   e->owner = s->owner;
   e->release_source = s->release;
   e->recorded = e->waiting = true;
   return 1;
}

static int record_acs_complete_recorded(record_android_capture_submit_t *e)
{
   VkSubmitInfo submit;
   VkResult result;
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &e->command;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores = &e->done;
   result = e->ops.submit(e->ops.context, e->queue, 1, &submit, e->fence);
   if (result == VK_TIMEOUT)
      return 0;
   e->completion_pending = false;
   e->inflight = true;
   if (result != VK_SUCCESS && result != VK_NOT_READY)
   {
      e->broken = true;
      return -1;
   }
   if (result == VK_SUCCESS && !e->broken)
   {
      record_acs_export(e);
      if (e->broken)
         return -1;
   }
   return 1;
}

int record_android_capture_submit_commit(record_android_capture_submit_t *e)
{
   if (!e || e->gpu_retired || !e->recorded || e->committed)
      return -1;
   e->initialized = e->committed = e->completion_pending = true;
   return record_acs_complete_recorded(e);
}

bool record_android_capture_submit_abort_recorded(
      record_android_capture_submit_t *e)
{
   if (!e || e->gpu_retired || !e->recorded || e->committed)
      return false;
   e->release_source(e->owner, false);
   e->owner = NULL;
   e->recorded = e->waiting = false;
   return true;
}

static int record_acs_retire(record_android_capture_submit_t *e)
{
   VkResult result;
   if (e->gpu_retired)
      return e->owner || e->inflight || e->completion_pending ? -1 : 1;
   if (e->recorded && !e->committed)
      return 0;
   if (e->completion_pending)
   {
      int completion = record_acs_complete_recorded(e);
      if (completion <= 0)
         return completion;
   }
   if (!e->inflight)
      return 1;
   result = e->ops.fence_status(e->device, e->fence);
   if (result == VK_NOT_READY)
      return 0;
   if (result != VK_SUCCESS)
   {
      e->broken = true;
      return -1;
   }
   e->inflight = false;
   e->release_source(e->owner, false);
   e->owner = NULL;
   return 1;
}

int record_android_capture_submit_poll(record_android_capture_submit_t *e)
{
   int result;
   if (!e)
      return -1;
   result = record_acs_retire(e);
   if (result <= 0)
      return e->broken ? -1 : result;
   if (e->broken)
      return -1;
   if (e->waiting && !e->exported && !record_acs_export(e))
   {
      e->broken = true;
      return -1;
   }
   return 1;
}

int record_android_capture_submit_take_ready(
      record_android_capture_submit_t *e, int *owned_fd)
{
   if (owned_fd)
      *owned_fd = -1;
   if (!e || !owned_fd || e->broken)
      return -1;
   if (!e->waiting || !e->exported || e->taken)
      return 0;
   *owned_fd = e->ready_fd;
   e->ready_fd = -1;
   e->taken = true;
   return 1;
}

bool record_android_capture_submit_release(record_android_capture_submit_t *e)
{
   if (!e || e->broken || !e->waiting || !e->taken || e->inflight || e->owner)
      return false;
   e->waiting = e->exported = e->taken = false;
   e->recorded = e->committed = e->completion_pending = false;
   return true;
}

int record_android_capture_submit_discard(record_android_capture_submit_t *e)
{
   int result;
   if (!e)
      return -1;
   e->broken = true;
   result = record_acs_retire(e);
   if (result <= 0)
      return result;
   if (e->ready_fd >= 0)
      e->ops.close_fd(e->ops.context, e->ready_fd);
   e->ready_fd = -1;
   e->waiting = e->exported = e->taken = false;
   e->recorded = e->committed = e->completion_pending = false;
   return 1;
}

bool record_android_capture_submit_prepare_device_destroy(
      record_android_capture_submit_t *e, bool queue_quiesced)
{
   VkResult result;
   if (!e || e->gpu_retired)
      return true;
   e->broken = true;
   if (e->recorded && (!e->committed || e->completion_pending)
         && !queue_quiesced)
      return false;
   if (e->inflight && !queue_quiesced)
   {
      result = e->ops.fence_status(e->device, e->fence);
      if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
         return false;
   }
   record_acs_destroy_gpu(e);
   return true;
}

bool record_android_capture_submit_after_device_destroy(
      record_android_capture_submit_t *e)
{
   if (!e)
      return true;
   if (!e->gpu_retired)
      return false;
   if (e->owner)
      e->release_source(e->owner, true);
   if (e->ready_fd >= 0)
      e->ops.close_fd(e->ops.context, e->ready_fd);
   e->owner = NULL;
   e->ready_fd = -1;
   e->waiting = e->inflight = e->exported = e->taken = false;
   e->recorded = e->committed = e->completion_pending = false;
   e->broken = true;
   e->device = VK_NULL_HANDLE;
   return true;
}
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_PIPE)

record_android_capture_pipe_t *record_android_capture_pipe_new(
      record_gpu_dispatch_mediacodec_t *gpu,
      record_android_capture_submit_t *const *entries, unsigned count,
      void (*close_fd)(void *, int), void *context)
{
   record_android_capture_pipe_t *p;
   unsigned i, j;
   if (!gpu || !entries || !count || count > RECORD_GPU_QUEUE_SLOTS
         || !close_fd)
      return NULL;
   for (i = 0; i < count; i++)
   {
      if (!entries[i])
         return NULL;
      for (j = 0; j < i; j++)
         if (entries[i] == entries[j])
            return NULL;
   }
   p = (record_android_capture_pipe_t *)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   p->gpu = gpu;
   p->count = count;
   p->close_fd = close_fd;
   p->context = context;
   p->fd = -1;
   for (i = 0; i < count; i++)
      p->entries[i] = entries[i];
   return p;
}

void record_android_capture_pipe_cancel(record_android_capture_pipe_t *p)
{
   if (!p)
      return;
   p->cancelled = true;
   record_gpu_dispatch_mediacodec_cancel(p->gpu);
   if (p->fd >= 0)
      p->close_fd(p->context, p->fd);
   p->fd = -1;
   p->pending = false;
   if (p->reserved && record_gpu_dispatch_mediacodec_cancel_slot(p->gpu))
      p->reserved = false;
}

static int record_acpipe_push(record_android_capture_pipe_t *p,
      const record_android_capture_source_t *source, uint64_t pts,
      uint64_t duration, VkCommandBuffer command)
{
   uint64_t maximum = (((uint64_t)1 << 63) - 1) / 1000;
   int result;
   if (!p || !source || p->cancelled || p->closed || !duration || pts > maximum
         || duration > maximum - pts || (p->have_frame && pts <= p->last_pts))
      return -1;
   if (p->pending || p->recorded)
      return 0;
   if (!p->reserved)
   {
      result = record_gpu_dispatch_mediacodec_acquire(p->gpu, &p->slot);
      if (result != RECORD_GPU_QUEUE_OK)
         return result == RECORD_GPU_QUEUE_BUSY ? 0 : -1;
      p->reserved = true;
      if (p->slot >= p->count)
      {
         record_android_capture_pipe_cancel(p);
         return -1;
      }
   }
   if (p->active & ((uint32_t)1 << p->slot))
   {
      result = record_android_capture_submit_poll(p->entries[p->slot]);
      if (result == 0)
         return 0;
      if (result < 0
            || !record_android_capture_submit_release(p->entries[p->slot]))
      {
         record_android_capture_pipe_cancel(p);
         return -1;
      }
      p->active &= ~((uint32_t)1 << p->slot);
      p->copied &= ~((uint32_t)1 << p->slot);
   }
   result = command
         ? record_android_capture_submit_record(
                 p->entries[p->slot], source, command)
         : record_android_capture_submit_push(p->entries[p->slot], source);
   if (result == 1 || result == -2)
   {
      p->active |= (uint32_t)1 << p->slot;
      p->last_pts = pts;
      p->last_end = pts + duration;
      p->have_frame = true;
      p->frame.timestamp = pts;
      p->frame.duration = duration;
      p->frame.slot = p->slot;
      p->pending = true;
      p->recorded = command != VK_NULL_HANDLE;
   }
   if (result < 0)
      record_android_capture_pipe_cancel(p);
   return result;
}

int record_android_capture_pipe_push(record_android_capture_pipe_t *p,
      const record_android_capture_source_t *source, uint64_t pts,
      uint64_t duration)
{
   return record_acpipe_push(p, source, pts, duration, VK_NULL_HANDLE);
}

int record_android_capture_pipe_record(record_android_capture_pipe_t *p,
      const record_android_capture_source_t *source, uint64_t pts,
      uint64_t duration, VkCommandBuffer command)
{
   if (!command)
      return -1;
   return record_acpipe_push(p, source, pts, duration, command);
}

int record_android_capture_pipe_commit(record_android_capture_pipe_t *p)
{
   int result;
   if (!p || !p->recorded)
      return -1;
   result = record_android_capture_submit_commit(p->entries[p->slot]);
   p->recorded = false;
   if (result < 0)
      record_android_capture_pipe_cancel(p);
   return result;
}

bool record_android_capture_pipe_abort_recorded(
      record_android_capture_pipe_t *p)
{
   if (!p || !p->recorded
         || !record_android_capture_submit_abort_recorded(p->entries[p->slot]))
      return false;
   p->active &= ~((uint32_t)1 << p->slot);
   p->copied &= ~((uint32_t)1 << p->slot);
   p->pending = p->recorded = false;
   return true;
}

int record_android_capture_pipe_step(record_android_capture_pipe_t *p)
{
   enum record_dispatch_mediacodec_state state;
   int result;
   unsigned slot;
   if (!p)
      return -1;
   if (p->retired)
      return 1;
   state = record_gpu_dispatch_mediacodec_status(p->gpu, NULL, NULL);
   if ((!p->closed && state == RECORD_MC_DISPATCH_DRAINING)
         || state == RECORD_MC_DISPATCH_FAILED)
      record_android_capture_pipe_cancel(p);
   if (p->pending && !p->cancelled)
   {
      if (p->recorded)
         return 0;
      if (p->fd < 0 && !p->frame.ready_value)
      {
         result = record_android_capture_submit_take_ready(
               p->entries[p->slot], &p->fd);
         if (result == 0)
         {
            result = record_android_capture_submit_poll(p->entries[p->slot]);
            if (result == 0)
               return 0;
            if (result > 0)
               result = record_android_capture_submit_take_ready(
                     p->entries[p->slot], &p->fd);
         }
         if (result != 1 || p->fd == INT_MAX)
         {
            record_android_capture_pipe_cancel(p);
            return -1;
         }
         p->frame.ready_value = (uint64_t)(p->fd + 1);
      }
      if (!record_gpu_dispatch_mediacodec_submit(p->gpu, &p->frame))
      {
         record_android_capture_pipe_cancel(p);
         return -1;
      }
      p->fd = -1;
      p->frame.ready_value = 0;
      p->pending = p->reserved = false;
      return 0;
   }
   if (!p->closed
         || (state != RECORD_MC_DISPATCH_DONE
               && state != RECORD_MC_DISPATCH_FAILED))
   {
      if (!p->cancelled)
         for (slot = 0; slot < p->count; slot++)
         {
            p->cursor = (p->cursor + 1) % p->count;
            if (!(p->active & ~p->copied & ((uint32_t)1 << p->cursor)))
               continue;
            result = record_android_capture_submit_poll(p->entries[p->cursor]);
            if (result < 0)
            {
               record_android_capture_pipe_cancel(p);
               return -1;
            }
            if (result == 1)
               p->copied |= (uint32_t)1 << p->cursor;
            break;
         }
      return 0;
   }
   for (slot = 0; slot < p->count; slot++)
   {
      p->cursor = (p->cursor + 1) % p->count;
      if (!(p->active & ((uint32_t)1 << p->cursor)))
         continue;
      result = record_android_capture_submit_discard(p->entries[p->cursor]);
      if (result != 1)
         return result;
      p->active &= ~((uint32_t)1 << p->cursor);
      if (p->slot == p->cursor)
         p->recorded = false;
      break;
   }
   p->retired = p->active == 0;
   return p->retired ? 1 : 0;
}

bool record_android_capture_pipe_finish(
      record_android_capture_pipe_t *p, int64_t end_us)
{
   if (!p || end_us < 0 || (uint64_t)end_us < p->last_end)
      return false;
   if (p->closed)
      return p->end_us == end_us;
   if (p->pending)
      return false;
   if (p->reserved)
   {
      if (!record_gpu_dispatch_mediacodec_cancel_slot(p->gpu))
         return false;
      p->reserved = false;
   }
   if (!record_gpu_dispatch_mediacodec_finish(p->gpu, end_us))
      return false;
   p->end_us = end_us;
   p->closed = true;
   return true;
}

bool record_android_capture_pipe_sources_retired(
      const record_android_capture_pipe_t *p)
{
   return !p || !(p->active & ~p->copied);
}

bool record_android_capture_pipe_free(record_android_capture_pipe_t *p)
{
   if (!p)
      return true;
   if (!p->retired || !p->closed || p->reserved || p->pending)
      return false;
   free(p);
   return true;
}
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_POOL)

static bool record_acpool_terminal(const record_android_capture_pool_t *p)
{
   enum record_dispatch_mediacodec_state state;
   if (!p->gpu)
      return true;
   state = record_gpu_dispatch_mediacodec_status(p->gpu, NULL, NULL);
   return state == RECORD_MC_DISPATCH_DONE
         || state == RECORD_MC_DISPATCH_FAILED;
}

bool record_android_capture_pool_free(record_android_capture_pool_t *p)
{
   unsigned i;
   if (!p)
      return true;
   if (!p->closed
         || (p->preparing && (!p->destroyed || !record_acpool_terminal(p))))
      return false;
   if (p->pipe)
   {
      if (record_android_capture_pipe_step(p->pipe) != 1
            || !record_android_capture_pipe_free(p->pipe))
         return false;
      p->pipe = NULL;
   }
   if (!record_acpool_terminal(p))
      return false;
   if (p->gpu)
   {
      if (!record_gpu_dispatch_mediacodec_free(p->gpu))
         return false;
      p->gpu = NULL;
   }
   for (i = 0; i < p->count; i++)
   {
      if (!record_android_capture_submit_free(p->entries[i]))
         return false;
      p->entries[i] = NULL;
   }
   if (p->renderer_leases)
      return false;
   record_android_capture_images_free(p->images);
   record_android_capture_device_detach(&p->device_owner);
   free(p);
   return true;
}

bool record_android_capture_pool_closed(
      const record_android_capture_pool_t *p)
{
   return p && p->closed;
}

bool record_android_capture_pool_finish(
      record_android_capture_pool_t *p, int64_t end_us)
{
   if (!p || end_us < 0)
      return false;
   if (p->closed)
      return p->end_us == end_us;
   if (p->pipe)
   {
      if (!record_android_capture_pipe_finish(p->pipe, end_us))
         return false;
   }
   else if (p->gpu && !record_gpu_dispatch_mediacodec_finish(p->gpu, end_us))
      return false;
   p->end_us = end_us;
   p->closed = true;
   return true;
}

void record_android_capture_pool_cancel(record_android_capture_pool_t *p)
{
   if (!p)
      return;
   p->renderer_stopping = true;
   if (p->pipe)
      record_android_capture_pipe_cancel(p->pipe);
   else if (p->gpu)
      record_gpu_dispatch_mediacodec_cancel(p->gpu);
}

static bool record_acpool_device_prepare(void *context, bool queue_quiesced)
{
   record_android_capture_pool_t *p = (record_android_capture_pool_t *)context;
   p->preparing = true;
   record_android_capture_pool_cancel(p);
   if (!p->closed && !record_android_capture_pool_finish(p,
            (int64_t)p->renderer_end))
      return false;
   return record_android_capture_pool_prepare_device_destroy(p, queue_quiesced);
}

static void record_acpool_device_destroyed(void *context)
{
   record_android_capture_pool_after_device_destroy(
         (record_android_capture_pool_t *)context);
}

bool record_android_capture_pool_new(record_dispatch_mediacodec_t *io,
      const record_android_capture_pool_config_t *c,
      record_android_capture_pool_t **out)
{
   record_android_capture_pool_t *p;
   record_gpu_mediacodec_config_t gpu;
   VkFormat format;
   unsigned i;
   if (!out)
      return false;
   *out = NULL;
   if (!io || !c || !c->physical || !c->device || !c->queue || !c->memory
         || !c->submit.close_fd || !c->gpu.count
         || c->gpu.count > RECORD_GPU_QUEUE_SLOTS || c->gpu.mode > 2)
      return false;
   p = (record_android_capture_pool_t *)calloc(1, sizeof(*p));
   if (!p)
      return false;
   p->device_owner.context = p;
   p->device_owner.device = c->device;
   p->device_owner.prepare = record_acpool_device_prepare;
   p->device_owner.destroyed = record_acpool_device_destroyed;
   if (!record_android_capture_device_attach(&p->device_owner))
   {
      free(p);
      return false;
   }
   p->count = c->gpu.count;
   p->fail_on_drop = c->fail_on_drop;
   p->dims = VIDEO_SCALE_PACK(c->gpu.width, c->gpu.height);
   p->mode = c->gpu.mode;
   format = c->gpu.mode == 2 ? VK_FORMAT_R16G16B16A16_SFLOAT
         : c->gpu.mode == 1  ? VK_FORMAT_A2B10G10R10_UNORM_PACK32
                             : VK_FORMAT_R8G8B8A8_UNORM;
   p->images = record_android_capture_images_new(c->physical, c->device,
         &c->images, c->memory, p->count, c->gpu.width, c->gpu.height, format);
   if (!p->images)
      goto failed;
   gpu = c->gpu;
   for (i = 0; i < p->count; i++)
   {
      gpu.buffers[i] = record_android_capture_images_buffer(p->images, i);
      p->entries[i] = record_android_capture_submit_new(c->device, c->queue,
            c->family, record_android_capture_images_image(p->images, i),
            format, gpu.width, gpu.height, &c->submit);
      if (!gpu.buffers[i] || !p->entries[i])
         goto failed;
   }
   p->gpu = record_gpu_dispatch_mediacodec_new(io, &gpu);
   if (!p->gpu)
      goto failed;
   p->pipe = record_android_capture_pipe_new(
         p->gpu, p->entries, p->count, c->submit.close_fd, c->submit.context);
   if (!p->pipe)
      goto failed;
   *out = p;
   return true;
failed:
   record_android_capture_pool_cancel(p);
   record_android_capture_pool_finish(p, 0);
   if (!record_android_capture_pool_free(p))
      *out = p;
   return false;
}

int record_android_capture_pool_push(record_android_capture_pool_t *p,
      const record_android_capture_source_t *source, uint64_t pts,
      uint64_t duration)
{
   int result;
   if (!p || p->closed || p->preparing || !p->pipe)
      return -1;
   result = record_android_capture_pipe_push(p->pipe, source, pts, duration);
   if (result == 1 || result == -2)
      p->renderer_end = pts + duration;
   return result;
}

int record_android_capture_pool_record(record_android_capture_pool_t *p,
      const record_android_capture_source_t *source, uint64_t pts,
      uint64_t duration, VkCommandBuffer command)
{
   int result;
   if (!p || p->closed || p->preparing || !p->pipe)
      return -1;
   result = record_android_capture_pipe_record(
         p->pipe, source, pts, duration, command);
   if (result == 1 || result == -2)
      p->renderer_end = pts + duration;
   return result;
}

int record_android_capture_pool_commit(record_android_capture_pool_t *p)
{
   if (!p || p->preparing || !p->pipe)
      return -1;
   return record_android_capture_pipe_commit(p->pipe);
}

bool record_android_capture_pool_abort_recorded(
      record_android_capture_pool_t *p)
{
   return p && !p->preparing && p->pipe
         && record_android_capture_pipe_abort_recorded(p->pipe);
}

int record_android_capture_pool_step(record_android_capture_pool_t *p)
{
   if (!p)
      return -1;
   if (p->preparing && (!p->destroyed || !record_acpool_terminal(p)))
      return 0;
   return p->pipe                    ? record_android_capture_pipe_step(p->pipe)
         : record_acpool_terminal(p) ? 1
                                     : 0;
}

enum record_dispatch_mediacodec_state record_android_capture_pool_status(
      const record_android_capture_pool_t *p, int *error, int *system_error)
{
   return record_gpu_dispatch_mediacodec_status(
         p ? p->gpu : NULL, error, system_error);
}

bool record_android_capture_pool_sources_retired(
      const record_android_capture_pool_t *p)
{
   return !p || record_android_capture_pipe_sources_retired(p->pipe);
}

bool record_android_capture_pool_prepare_device_destroy(
      record_android_capture_pool_t *p, bool queue_quiesced)
{
   unsigned i;
   if (!p || p->prepared)
      return true;
   if (!p->closed)
      return false;
   p->preparing = true;
   for (i = 0; i < p->count; i++)
      if (!record_android_capture_submit_prepare_device_destroy(
                p->entries[i], queue_quiesced))
         return false;
   record_android_capture_images_prepare_device_destroy(p->images);
   p->prepared = true;
   return true;
}

bool record_android_capture_pool_after_device_destroy(
      record_android_capture_pool_t *p)
{
   unsigned i;
   if (!p)
      return true;
   if (!p->prepared)
      return false;
   for (i = 0; i < p->count; i++)
      if (!record_android_capture_submit_after_device_destroy(p->entries[i]))
         return false;
   p->destroyed = true;
   return true;
}

bool record_android_capture_pool_device_state(
      const record_android_capture_pool_t *p, bool *destroyed)
{
   if (destroyed)
      *destroyed = p && p->destroyed;
   return !p || p->prepared;
}

static void record_acpool_renderer_release(void *context, bool destroyed)
{
   record_android_capture_pool_t *p = (record_android_capture_pool_t *)context;
   (void)destroyed;
   p->renderer_leases--;
}

static void record_acpool_renderer_close(record_android_capture_pool_t *p)
{
   if (p->renderer_stopping && !p->closed)
      record_android_capture_pool_finish(p, (int64_t)p->renderer_end);
}

static int record_acpool_renderer_record(void *context,
      const record_android_capture_source_t *source, VkCommandBuffer command,
      uint64_t pts, unsigned dims, unsigned mode)
{
   record_android_capture_pool_t *p = (record_android_capture_pool_t *)context;
   int result;
   if (p->closed || p->preparing || p->renderer_stopping)
      return 0;
   if (!source || source->owner != p
         || source->release != record_acpool_renderer_release || dims != p->dims
         || mode != p->mode)
   {
      record_android_capture_pool_cancel(p);
      record_acpool_renderer_close(p);
      return -1;
   }
   if (p->renderer_offer && pts <= p->renderer_last_offer)
      return 0;
   p->renderer_offer = true;
   p->renderer_last_offer = pts;
   result = record_android_capture_pool_record(
         p, source, pts, p->renderer_duration, command);
   if (result == 1)
   {
      p->renderer_leases++;
      p->renderer_end = pts + p->renderer_duration;
      p->renderer_recorded = true;
   }
   else if (result < 0 || (result == 0 && p->fail_on_drop))
   {
      record_android_capture_pool_cancel(p);
      record_acpool_renderer_close(p);
      return -1;
   }
   return result;
}

static void record_acpool_renderer_service(void *context)
{
   record_android_capture_pool_t *p = (record_android_capture_pool_t *)context;
   record_acpool_renderer_close(p);
   if (record_android_capture_pool_step(p) < 0)
   {
      record_android_capture_pool_cancel(p);
      record_acpool_renderer_close(p);
   }
}

static void record_acpool_renderer_submitted(void *context, VkResult result)
{
   record_android_capture_pool_t *p = (record_android_capture_pool_t *)context;
   if (!p->renderer_recorded)
      return;
   p->renderer_recorded = false;
   if (result != VK_SUCCESS || record_android_capture_pool_commit(p) < 0)
   {
      record_android_capture_pool_cancel(p);
      record_acpool_renderer_close(p);
      return;
   }
   record_acpool_renderer_service(p);
}

bool record_android_capture_pool_bind_renderer(record_android_capture_pool_t *p,
      unsigned duration, record_android_capture_renderer_t *binding)
{
   if (!p || !binding || !duration || duration > 1000000 || !p->pipe
         || p->closed || p->preparing || p->renderer_bound)
      return false;
   p->renderer_duration = duration;
   p->renderer_bound = true;
   binding->context = p;
   binding->flags = 0;
   binding->release = record_acpool_renderer_release;
   binding->record = record_acpool_renderer_record;
   binding->submitted = record_acpool_renderer_submitted;
   binding->service = record_acpool_renderer_service;
   return true;
}
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_OPS)
bool record_android_capture_load_ops(record_gpu_mediacodec_config_t *config,
      record_android_capture_resolve_t resolve, void *context)
{
   record_gpu_mediacodec_config_t loaded;
   function_t proc;
   if (!config)
      return false;
   memset(&config->surface, 0, sizeof(config->surface));
   memset(&config->capture, 0, sizeof(config->capture));
   memset(&config->draw, 0, sizeof(config->draw));
   if (!resolve)
      return false;
   memset(&loaded, 0, sizeof(loaded));
   proc = resolve(context, "eglQueryString");
   if (!proc)
      return false;
   loaded.surface.query_string = (record_egl_query_string_t)proc;
   proc = resolve(context, "eglGetConfigAttrib");
   if (!proc)
      return false;
   loaded.surface.config_attrib = (record_egl_get_config_attrib_t)proc;
   proc = resolve(context, "eglCreateContext");
   if (!proc)
      return false;
   loaded.surface.create_context = (record_egl_create_context_t)proc;
   proc = resolve(context, "eglCreateWindowSurface");
   if (!proc)
      return false;
   loaded.surface.create_surface = (record_egl_create_window_surface_t)proc;
   proc = resolve(context, "eglDestroyContext");
   if (!proc)
      return false;
   loaded.surface.destroy_context = (record_egl_destroy_context_t)proc;
   proc = resolve(context, "eglDestroySurface");
   if (!proc)
      return false;
   loaded.surface.destroy_surface = (record_egl_destroy_surface_t)proc;
   proc = resolve(context, "eglQuerySurface");
   if (!proc)
      return false;
   loaded.surface.query_surface = (record_egl_query_surface_t)proc;
   proc = resolve(context, "eglQueryAPI");
   if (!proc)
      return false;
   loaded.surface.query_api = (record_egl_query_api_t)proc;
   proc = resolve(context, "eglGetCurrentContext");
   if (!proc)
      return false;
   loaded.surface.current_context = (record_egl_get_current_context_t)proc;
   proc = resolve(context, "eglGetCurrentDisplay");
   if (!proc)
      return false;
   loaded.surface.current_display = (record_egl_get_current_display_t)proc;
   proc = resolve(context, "eglGetCurrentSurface");
   if (!proc)
      return false;
   loaded.surface.current_surface = (record_egl_get_current_surface_t)proc;
   proc = resolve(context, "eglMakeCurrent");
   if (!proc)
      return false;
   loaded.surface.make_current = (record_egl_make_current_t)proc;
   proc = resolve(context, "eglPresentationTimeANDROID");
   if (!proc)
      return false;
   loaded.surface.presentation_time = (PFNEGLPRESENTATIONTIMEANDROIDPROC)proc;
   proc = resolve(context, "eglSwapBuffers");
   if (!proc)
      return false;
   loaded.surface.swap = (record_egl_swap_buffers_t)proc;
   proc = resolve(context, "eglQueryString");
   if (!proc)
      return false;
   loaded.capture.query_string = (record_egl_query_string_t)proc;
   proc = resolve(context, "eglGetNativeClientBufferANDROID");
   if (!proc)
      return false;
   loaded.capture.native_buffer = (PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC)proc;
   proc = resolve(context, "eglCreateImageKHR");
   if (!proc)
      return false;
   loaded.capture.create_image = (PFNEGLCREATEIMAGEKHRPROC)proc;
   proc = resolve(context, "eglDestroyImageKHR");
   if (!proc)
      return false;
   loaded.capture.destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)proc;
   proc = resolve(context, "eglCreateSyncKHR");
   if (!proc)
      return false;
   loaded.capture.create_sync = (PFNEGLCREATESYNCKHRPROC)proc;
   proc = resolve(context, "eglDestroySyncKHR");
   if (!proc)
      return false;
   loaded.capture.destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)proc;
   proc = resolve(context, "eglWaitSyncKHR");
   if (!proc)
      return false;
   loaded.capture.wait_sync = (PFNEGLWAITSYNCKHRPROC)proc;
   proc = resolve(context, "glGenTextures");
   if (!proc)
      return false;
   loaded.capture.gen_textures = (PFNGLGENTEXTURESPROC)proc;
   proc = resolve(context, "glDeleteTextures");
   if (!proc)
      return false;
   loaded.capture.delete_textures = (PFNGLDELETETEXTURESPROC)proc;
   proc = resolve(context, "glBindTexture");
   if (!proc)
      return false;
   loaded.capture.bind_texture = (PFNGLBINDTEXTUREPROC)proc;
   proc = resolve(context, "glTexParameteri");
   if (!proc)
      return false;
   loaded.capture.texture_parameter = (PFNGLTEXPARAMETERIPROC)proc;
   proc = resolve(context, "glEGLImageTargetTexture2DOES");
   if (!proc)
      return false;
   loaded.capture.image_target = (record_capture_gl_image_target_t)proc;
   proc = resolve(context, "glGetError");
   if (!proc)
      return false;
   loaded.capture.error = (PFNGLGETERRORPROC)proc;
   proc = resolve(context, "glGetString");
   if (!proc)
      return false;
   loaded.capture.string = (PFNGLGETSTRINGPROC)proc;
   proc = resolve(context, "glFenceSync");
   if (!proc)
      return false;
   loaded.capture.fence = (PFNGLFENCESYNCPROC)proc;
   proc = resolve(context, "glClientWaitSync");
   if (!proc)
      return false;
   loaded.capture.poll = (PFNGLCLIENTWAITSYNCPROC)proc;
   proc = resolve(context, "glDeleteSync");
   if (!proc)
      return false;
   loaded.capture.delete_fence = (PFNGLDELETESYNCPROC)proc;
   proc = resolve(context, "glFlush");
   if (!proc)
      return false;
   loaded.capture.flush = (PFNGLFLUSHPROC)proc;
   proc = resolve(context, "glCreateShader");
   if (!proc)
      return false;
   loaded.draw.create_shader = (PFNGLCREATESHADERPROC)proc;
   proc = resolve(context, "glShaderSource");
   if (!proc)
      return false;
   loaded.draw.shader_source = (PFNGLSHADERSOURCEPROC)proc;
   proc = resolve(context, "glCompileShader");
   if (!proc)
      return false;
   loaded.draw.compile_shader = (PFNGLCOMPILESHADERPROC)proc;
   proc = resolve(context, "glGetShaderiv");
   if (!proc)
      return false;
   loaded.draw.shader_status = (PFNGLGETSHADERIVPROC)proc;
   proc = resolve(context, "glDeleteShader");
   if (!proc)
      return false;
   loaded.draw.delete_shader = (PFNGLDELETESHADERPROC)proc;
   proc = resolve(context, "glCreateProgram");
   if (!proc)
      return false;
   loaded.draw.create_program = (PFNGLCREATEPROGRAMPROC)proc;
   proc = resolve(context, "glAttachShader");
   if (!proc)
      return false;
   loaded.draw.attach_shader = (PFNGLATTACHSHADERPROC)proc;
   proc = resolve(context, "glLinkProgram");
   if (!proc)
      return false;
   loaded.draw.link_program = (PFNGLLINKPROGRAMPROC)proc;
   proc = resolve(context, "glGetProgramiv");
   if (!proc)
      return false;
   loaded.draw.program_status = (PFNGLGETPROGRAMIVPROC)proc;
   proc = resolve(context, "glDeleteProgram");
   if (!proc)
      return false;
   loaded.draw.delete_program = (PFNGLDELETEPROGRAMPROC)proc;
   proc = resolve(context, "glGetUniformLocation");
   if (!proc)
      return false;
   loaded.draw.uniform_location = (PFNGLGETUNIFORMLOCATIONPROC)proc;
   proc = resolve(context, "glGenVertexArrays");
   if (!proc)
      return false;
   loaded.draw.gen_arrays = (PFNGLGENVERTEXARRAYSPROC)proc;
   proc = resolve(context, "glDeleteVertexArrays");
   if (!proc)
      return false;
   loaded.draw.delete_arrays = (PFNGLDELETEVERTEXARRAYSPROC)proc;
   proc = resolve(context, "glBindVertexArray");
   if (!proc)
      return false;
   loaded.draw.bind_array = (PFNGLBINDVERTEXARRAYPROC)proc;
   proc = resolve(context, "glUseProgram");
   if (!proc)
      return false;
   loaded.draw.use_program = (PFNGLUSEPROGRAMPROC)proc;
   proc = resolve(context, "glUniform1i");
   if (!proc)
      return false;
   loaded.draw.uniform = (PFNGLUNIFORM1IPROC)proc;
   proc = resolve(context, "glActiveTexture");
   if (!proc)
      return false;
   loaded.draw.active_texture = (PFNGLACTIVETEXTUREPROC)proc;
   proc = resolve(context, "glBindTexture");
   if (!proc)
      return false;
   loaded.draw.bind_texture = (PFNGLBINDTEXTUREPROC)proc;
   proc = resolve(context, "glBindFramebuffer");
   if (!proc)
      return false;
   loaded.draw.bind_framebuffer = (PFNGLBINDFRAMEBUFFERPROC)proc;
   proc = resolve(context, "glViewport");
   if (!proc)
      return false;
   loaded.draw.viewport = (PFNGLVIEWPORTPROC)proc;
   proc = resolve(context, "glDisable");
   if (!proc)
      return false;
   loaded.draw.disable = (PFNGLDISABLEPROC)proc;
   proc = resolve(context, "glColorMask");
   if (!proc)
      return false;
   loaded.draw.color_mask = (PFNGLCOLORMASKPROC)proc;
   proc = resolve(context, "glDrawArrays");
   if (!proc)
      return false;
   loaded.draw.draw = (PFNGLDRAWARRAYSPROC)proc;
   proc = resolve(context, "glGetError");
   if (!proc)
      return false;
   loaded.draw.error = (PFNGLGETERRORPROC)proc;
   config->surface = loaded.surface;
   config->capture = loaded.capture;
   config->draw = loaded.draw;
   return true;
}
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_EGL)
#if defined(__ANDROID__) || defined(RECORD_ANDROID_CAPTURE_EGL_TEST)

static function_t record_ace_resolve(void *context, const char *name)
{
   record_android_capture_egl_t *e = (record_android_capture_egl_t *)context;
   function_t proc = dylib_proc(name[0] == 'e' ? e->egl : e->gles, name);
   if (!proc && e->address)
      proc = (function_t)e->address(name);
   return proc;
}

bool record_android_capture_egl_free(record_android_capture_egl_t *e)
{
   if (!e)
      return true;
   if (e->failed)
      return false;
   if (e->initialized)
   {
      e->initialized = false;
      if (!e->terminate(e->gpu.display))
      {
         e->failed = true;
         return false;
      }
   }
   if (e->gles)
      dylib_close(e->gles);
   if (e->egl)
      dylib_close(e->egl);
   free(e);
   return true;
}

static bool record_ace_choose(
      record_android_capture_egl_t *e, record_egl_choose_config_t choose)
{
   static const EGLint tokens[]
         = {EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE, EGL_ALPHA_SIZE};
   EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE,
         EGL_OPENGL_ES3_BIT_KHR, EGL_RECORDABLE_ANDROID, EGL_TRUE, EGL_RED_SIZE,
         8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 0,
         EGL_STENCIL_SIZE, 0, EGL_SAMPLE_BUFFERS, 0, EGL_NONE};
   EGLint count = 0, written = 0, i, j, value, bits = e->gpu.mode ? 10 : 8;
   EGLConfig *configs;
   bool found = false;
   attrs[7] = attrs[9] = attrs[11] = bits;
   if (!choose(e->gpu.display, attrs, NULL, 0, &count) || count <= 0
         || count > 4096)
      return false;
   configs = (EGLConfig *)calloc((size_t)count, sizeof(*configs));
   if (!configs)
      return false;
   if (choose(e->gpu.display, attrs, configs, count, &written) && written > 0
         && written <= count)
      for (i = 0; i < written; i++)
      {
         if (!configs[i])
            continue;
         for (j = 0; j < 4; j++)
         {
            if (!e->gpu.surface.config_attrib(
                      e->gpu.display, configs[i], tokens[j], &value))
               break;
            if (j < 3 ? value != bits
                      : (value != 0 && value != (bits == 10 ? 2 : 8)))
               break;
         }
         if (j == 4)
         {
            e->gpu.config = configs[i];
            found = true;
            break;
         }
      }
   free(configs);
   return found;
}

bool record_android_capture_egl_new(
      unsigned mode, record_android_capture_egl_t **output)
{
   record_android_capture_egl_t *e;
   record_egl_get_display_t display;
   record_egl_initialize_t initialize;
   record_egl_choose_config_t choose;
   if (!output)
      return false;
   *output = NULL;
   if (mode > 2)
      return false;
   e = (record_android_capture_egl_t *)calloc(1, sizeof(*e));
   if (!e)
      return false;
   e->gpu.mode = mode;
   e->egl = dylib_load("libEGL.so");
   e->gles = dylib_load("libGLESv2.so");
   if (!e->egl || !e->gles)
      goto error;
   e->address
         = (record_egl_get_proc_address_t)dylib_proc(e->egl, "eglGetProcAddress");
   e->terminate = (record_egl_terminate_t)dylib_proc(e->egl, "eglTerminate");
   display = (record_egl_get_display_t)dylib_proc(e->egl, "eglGetDisplay");
   initialize = (record_egl_initialize_t)dylib_proc(e->egl, "eglInitialize");
   choose = (record_egl_choose_config_t)dylib_proc(e->egl, "eglChooseConfig");
   if (!e->address || !e->terminate || !display || !initialize || !choose
         || !record_android_capture_load_ops(&e->gpu, record_ace_resolve, e))
      goto error;
   e->gpu.display = display(EGL_DEFAULT_DISPLAY);
   if (e->gpu.display == EGL_NO_DISPLAY
         || !initialize(e->gpu.display, NULL, NULL))
      goto error;
   e->initialized = true;
   if (!record_ace_choose(e, choose))
      goto error;
   *output = e;
   return true;
error:
   if (!record_android_capture_egl_free(e))
      *output = e;
   return false;
}

bool record_android_capture_egl_configure(const record_android_capture_egl_t *e,
      record_gpu_mediacodec_config_t *config)
{
   if (!e || !config || !e->initialized || e->failed || !e->gpu.config)
      return false;
   config->surface = e->gpu.surface;
   config->capture = e->gpu.capture;
   config->draw = e->gpu.draw;
   config->display = e->gpu.display;
   config->config = e->gpu.config;
   config->share = EGL_NO_CONTEXT;
   config->mode = e->gpu.mode;
   return true;
}
#else
bool record_android_capture_egl_new(
      unsigned mode, record_android_capture_egl_t **output)
{
   (void)mode;
   if (output)
      *output = NULL;
   return false;
}
bool record_android_capture_egl_configure(
      const record_android_capture_egl_t *egl,
      record_gpu_mediacodec_config_t *config)
{
   (void)egl;
   (void)config;
   return false;
}
bool record_android_capture_egl_free(record_android_capture_egl_t *egl)
{
   return !egl;
}
#endif
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_GL)
static bool record_capture_gl_extension(const char *list, const char *name)
{
   const char *p;
   size_t n = strlen(name);
   if (!list)
      return false;
   for (p = list; (p = strstr(p, name)) != NULL; p += n)
      if ((p == list || p[-1] == ' ') && (!p[n] || p[n] == ' '))
         return true;
   return false;
}
bool record_android_capture_gl_free(record_android_capture_gl_t *c)
{
   unsigned i;
   if (!c)
      return true;
   if (c->recovery)
      return false;
   for (i = 0; i < c->count; i++)
      if (c->slots[i].reading || c->slots[i].done)
         return false;
   c->failed = true;
   for (i = 0; i < c->count; i++)
   {
      record_capture_gl_slot_t *s = &c->slots[i];
      if (s->ready)
      {
         if (!c->ops.destroy_sync(c->display, s->ready))
            return false;
         s->ready = EGL_NO_SYNC_KHR;
      }
      if (s->texture)
      {
         c->ops.delete_textures(1, &s->texture);
         s->texture = 0;
      }
      if (s->image)
      {
         if (!c->ops.destroy_image(c->display, s->image))
            return false;
         s->image = EGL_NO_IMAGE_KHR;
      }
   }
   free(c);
   return true;
}
bool record_android_capture_gl_new(EGLDisplay display,
      const record_android_capture_gl_ops_t *ops,
      struct AHardwareBuffer *const *buffers, unsigned count,
      record_android_capture_gl_t **output)
{
   record_android_capture_gl_t *c;
   const char *extensions;
   unsigned i, j;
   if (!output)
      return false;
   *output = NULL;
   if (display == EGL_NO_DISPLAY || !ops || !buffers || !count || count > 16
         || !ops->query_string || !ops->native_buffer || !ops->create_image
         || !ops->destroy_image || !ops->create_sync || !ops->destroy_sync
         || !ops->wait_sync || !ops->gen_textures || !ops->delete_textures
         || !ops->bind_texture || !ops->texture_parameter || !ops->image_target
         || !ops->error || !ops->string || !ops->fence || !ops->poll
         || !ops->delete_fence || !ops->flush)
      return false;
   extensions = ops->query_string(display, EGL_EXTENSIONS);
   if (!record_capture_gl_extension(
             extensions, "EGL_ANDROID_get_native_client_buffer")
         || !record_capture_gl_extension(
               extensions, "EGL_ANDROID_image_native_buffer")
         || !record_capture_gl_extension(extensions, "EGL_KHR_image_base")
         || !record_capture_gl_extension(
               extensions, "EGL_ANDROID_native_fence_sync")
         || !record_capture_gl_extension(extensions, "EGL_KHR_wait_sync")
         || !record_capture_gl_extension(extensions, "EGL_KHR_fence_sync")
         || !record_capture_gl_extension(
               (const char *)ops->string(GL_EXTENSIONS), "GL_OES_EGL_image")
         || !record_capture_gl_extension(
               (const char *)ops->string(GL_EXTENSIONS), "GL_OES_EGL_sync")
         || ops->error() != GL_NO_ERROR)
      return false;
   for (i = 0; i < count; i++)
   {
      if (!buffers[i])
         return false;
      for (j = 0; j < i; j++)
         if (buffers[i] == buffers[j])
            return false;
   }
   c = (record_android_capture_gl_t *)calloc(1, sizeof(*c));
   if (!c)
      return false;
   *output = c;
   c->ops = *ops;
   c->display = display;
   c->count = count;
   for (i = 0; i < count; i++)
   {
      const EGLint attributes[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
      EGLClientBuffer buffer = ops->native_buffer(buffers[i]);
      record_capture_gl_slot_t *s = &c->slots[i];
      if (!buffer)
         break;
      s->image = ops->create_image(display, EGL_NO_CONTEXT,
            EGL_NATIVE_BUFFER_ANDROID, buffer, attributes);
      if (!s->image)
         break;
      ops->gen_textures(1, &s->texture);
      if (!s->texture)
         break;
      ops->bind_texture(GL_TEXTURE_2D, s->texture);
      ops->texture_parameter(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      ops->texture_parameter(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      ops->texture_parameter(
            GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      ops->texture_parameter(
            GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      ops->image_target(GL_TEXTURE_2D, (void *)s->image);
      if (ops->error() != GL_NO_ERROR)
         break;
   }
   ops->bind_texture(GL_TEXTURE_2D, 0);
   if (i == count)
      return true;
   if (record_android_capture_gl_free(c))
      *output = NULL;
   return false;
}
bool record_android_capture_gl_begin(record_android_capture_gl_t *c,
      unsigned slot, int *owned_fd, GLuint *texture)
{
   record_capture_gl_slot_t *s;
   EGLint attributes[3];
   int fd;
   if (!c || c->failed || slot >= c->count || !owned_fd || !texture
         || *owned_fd < -1)
      return false;
   s = &c->slots[slot];
   if (s->reading || s->done || s->ready)
      return false;
   fd = *owned_fd;
   *owned_fd = -2;
   if (fd >= 0)
   {
      attributes[0] = EGL_SYNC_NATIVE_FENCE_FD_ANDROID;
      attributes[1] = fd;
      attributes[2] = EGL_NONE;
      s->ready = c->ops.create_sync(
            c->display, EGL_SYNC_NATIVE_FENCE_ANDROID, attributes);
      if (!s->ready || !c->ops.wait_sync(c->display, s->ready, 0))
      {
         c->failed = true;
         return false;
      }
      if (!c->ops.destroy_sync(c->display, s->ready))
      {
         c->failed = true;
         return false;
      }
      s->ready = EGL_NO_SYNC_KHR;
   }
   s->reading = true;
   *texture = s->texture;
   return true;
}
bool record_android_capture_gl_end(
      record_android_capture_gl_t *c, unsigned slot)
{
   record_capture_gl_slot_t *s;
   if (!c || slot >= c->count)
      return false;
   s = &c->slots[slot];
   if (!s->reading || s->ended)
      return false;
   s->ended = true;
   s->done = c->ops.fence(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
   c->ops.flush();
   if (!s->done)
   {
      c->failed = true;
      return false;
   }
   return true;
}
int record_android_capture_gl_poll(
      record_android_capture_gl_t *c, unsigned slot)
{
   record_capture_gl_slot_t *s;
   GLenum status;
   if (!c || slot >= c->count)
      return -1;
   s = &c->slots[slot];
   if (!s->reading)
      return 1;
   if (!s->done)
      return c->failed ? -1 : 0;
   status = c->ops.poll(s->done, 0, 0);
   if (status == GL_TIMEOUT_EXPIRED)
      return 0;
   if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
   {
      c->failed = true;
      return -1;
   }
   c->ops.delete_fence(s->done);
   s->done = NULL;
   s->reading = false;
   s->ended = false;
   return 1;
}
bool record_android_capture_gl_wait(
      record_android_capture_gl_t *c, unsigned slot, uint64_t timeout_ns)
{
   record_capture_gl_slot_t *s;
   GLenum status;
   if (!c || c->failed || slot >= c->count)
      return false;
   s = &c->slots[slot];
   if (!s->reading || !s->done)
      return false;
   /* The end flushed the fence; a failure here is the poll's to report */
   status = c->ops.poll(s->done, 0, (GLuint64)timeout_ns);
   return status != GL_WAIT_FAILED;
}
int record_android_capture_gl_recover_step(record_android_capture_gl_t *c)
{
   unsigned i;
   GLenum status;
   if (!c)
      return -1;
   c->failed = true;
   if (c->recovered)
      return 1;
   if (!c->recovery)
   {
      c->recovery = c->ops.fence(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
      if (!c->recovery)
         return -1;
      c->ops.flush();
      return 0;
   }
   status = c->ops.poll(c->recovery, 0, 0);
   if (status == GL_TIMEOUT_EXPIRED)
      return 0;
   if (status != GL_ALREADY_SIGNALED && status != GL_CONDITION_SATISFIED)
      return -1;
   c->ops.delete_fence(c->recovery);
   c->recovery = NULL;
   for (i = 0; i < c->count; i++)
   {
      record_capture_gl_slot_t *s = &c->slots[i];
      if (s->done)
         c->ops.delete_fence(s->done);
      s->done = NULL;
      s->reading = s->ended = false;
   }
   c->recovered = true;
   return 1;
}
void record_android_capture_gl_after_context_retired(
      record_android_capture_gl_t *c)
{
   unsigned i;
   if (!c)
      return;
   c->failed = true;
   c->recovery = NULL;
   c->recovered = true;
   for (i = 0; i < c->count; i++)
   {
      c->slots[i].texture = 0;
      c->slots[i].done = NULL;
      c->slots[i].reading = false;
   }
}
#endif

#if !defined(RECORD_ANDROID_CAPTURE_ONLY) || defined(RECORD_ANDROID_CAPTURE_WITH_DRAW)
void record_android_capture_draw_free(
      record_android_capture_draw_t *d, bool abandon)
{
   if (!d)
      return;
   if (!abandon)
   {
      if (d->array)
         d->ops.delete_arrays(1, &d->array);
      if (d->program)
         d->ops.delete_program(d->program);
   }
   free(d);
}
static GLuint record_capture_draw_shader(
      const record_android_capture_draw_ops_t *ops, GLenum type,
      const char *const *text, GLsizei count)
{
   GLint status = 0;
   GLuint shader = ops->create_shader(type);
   if (!shader)
      return 0;
   ops->shader_source(shader, count, text, NULL);
   ops->compile_shader(shader);
   ops->shader_status(shader, GL_COMPILE_STATUS, &status);
   if (status)
      return shader;
   ops->delete_shader(shader);
   return 0;
}
record_android_capture_draw_t *record_android_capture_draw_new(
      const record_android_capture_draw_ops_t *ops, unsigned width,
      unsigned height, unsigned mode, bool flip_y)
{
   record_android_capture_draw_t *d;
   GLuint vertex, fragment;
   GLint status = 0;
   if (!ops || !width || !height || width > 16384 || height > 16384 || mode > 2
         || !ops->create_shader || !ops->shader_source || !ops->compile_shader
         || !ops->shader_status || !ops->delete_shader || !ops->create_program
         || !ops->attach_shader || !ops->link_program || !ops->program_status
         || !ops->delete_program || !ops->uniform_location || !ops->gen_arrays
         || !ops->delete_arrays || !ops->bind_array || !ops->use_program
         || !ops->uniform || !ops->active_texture || !ops->bind_texture
         || !ops->bind_framebuffer || !ops->viewport || !ops->disable
         || !ops->color_mask || !ops->draw || !ops->error
         || ops->error() != GL_NO_ERROR)
      return NULL;
   vertex = record_capture_draw_shader(
         ops, GL_VERTEX_SHADER, record_capture_gl_vertex, 1);
   if (!vertex)
      return NULL;
   fragment = record_capture_draw_shader(
         ops, GL_FRAGMENT_SHADER, record_capture_gl_fragment, 4);
   if (!fragment)
   {
      ops->delete_shader(vertex);
      return NULL;
   }
   d = (record_android_capture_draw_t *)calloc(1, sizeof(*d));
   if (!d)
   {
      ops->delete_shader(vertex);
      ops->delete_shader(fragment);
      return NULL;
   }
   d->ops = *ops;
   d->width = width;
   d->height = height;
   d->mode = mode;
   d->flip = flip_y;
   d->program = ops->create_program();
   if (d->program)
   {
      ops->attach_shader(d->program, vertex);
      ops->attach_shader(d->program, fragment);
      ops->link_program(d->program);
      ops->program_status(d->program, GL_LINK_STATUS, &status);
   }
   ops->delete_shader(vertex);
   ops->delete_shader(fragment);
   if (status)
   {
      d->image = ops->uniform_location(d->program, "image");
      d->mode_location = ops->uniform_location(d->program, "mode");
      d->flip_location = ops->uniform_location(d->program, "flip_y");
      ops->gen_arrays(1, &d->array);
      if (d->image >= 0 && d->mode_location >= 0 && d->flip_location >= 0
            && d->array && ops->error() == GL_NO_ERROR)
         return d;
   }
   record_android_capture_draw_free(d, false);
   return NULL;
}
bool record_android_capture_draw_frame(
      record_android_capture_draw_t *d, GLuint texture)
{
   static const GLenum disabled[] = {GL_BLEND, GL_DEPTH_TEST, GL_STENCIL_TEST,
         GL_SCISSOR_TEST, GL_CULL_FACE, GL_DITHER, GL_RASTERIZER_DISCARD,
         GL_SAMPLE_ALPHA_TO_COVERAGE, GL_SAMPLE_COVERAGE};
   unsigned i;
   if (!d || d->failed || !texture)
      return false;
   d->ops.bind_framebuffer(GL_FRAMEBUFFER, 0);
   d->ops.viewport(0, 0, (GLsizei)d->width, (GLsizei)d->height);
   for (i = 0; i < sizeof(disabled) / sizeof(disabled[0]); i++)
      d->ops.disable(disabled[i]);
   d->ops.color_mask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
   d->ops.use_program(d->program);
   d->ops.uniform(d->image, 0);
   d->ops.uniform(d->mode_location, (GLint)d->mode);
   d->ops.uniform(d->flip_location, d->flip ? 1 : 0);
   d->ops.active_texture(GL_TEXTURE0);
   d->ops.bind_texture(GL_TEXTURE_2D, texture);
   d->ops.bind_array(d->array);
   d->ops.draw(GL_TRIANGLES, 0, 3);
   d->failed = d->ops.error() != GL_NO_ERROR;
   return !d->failed;
}
#endif
