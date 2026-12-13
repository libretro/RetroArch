/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>
#include <string.h>

#include "vaapi_hevc_vulkan_cache.h"

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VAAPI_HEVC_VULKAN_ONLY and a
 * VAAPI_HEVC_VULKAN_WITH_<piece> per piece wanted, of
 * RESOURCES, FRAME, SUBMIT, LEASE, CACHE. */

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_RESOURCES)
static const uint32_t vaapi_hevc_rgba8_shader[] =
#include "../drivers/vulkan_shaders/yuv_image_to_rgba8888.comp.inc"
      ;
static const uint32_t vaapi_hevc_fp16_shader[] =
#include "../drivers/vulkan_shaders/yuv_image_to_rgba16f.comp.inc"
      ;
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_CACHE)
typedef struct vaapi_hevc_vulkan_cache_entry
{
   vaapi_hevc_vulkan_frame_t frame;
   vaapi_hevc_vulkan_submission_t submission;
   vaapi_hevc_vulkan_lease_t lease;
   bool occupied;
} vaapi_hevc_vulkan_cache_entry_t;

struct vaapi_hevc_vulkan_cache
{
   vaapi_hevc_vulkan_cache_config_t config;
   VkPhysicalDeviceMemoryProperties memory;
   vaapi_hevc_vulkan_resources_t resources;
   vaapi_hevc_vulkan_cache_entry_t entries[32];
   video_hw_frame_t stranded;
   struct vaapi_hevc_vulkan_cache *retired_next;
   unsigned count, next;
   bool fp16, closed, deferred, children_destroyed;
};

static vaapi_hevc_vulkan_cache_t *vaapi_hevc_vulkan_retired_caches;
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_RESOURCES)

void vaapi_hevc_vulkan_resources_destroy(vaapi_hevc_vulkan_resources_t *r)
{
   unsigned i;
   if (!r || !r->device)
      return;
   for (i = 0; i < 32; i++)
      if (r->fences[i])
         r->ops.destroy_fence(r->device, r->fences[i], NULL);
   if (r->command_pool)
      r->ops.destroy_commands(r->device, r->command_pool, NULL);
   if (r->pipeline)
      r->ops.destroy_pipeline(r->device, r->pipeline, NULL);
   if (r->pool)
      r->ops.destroy_pool(r->device, r->pool, NULL);
   if (r->layout)
      r->ops.destroy_layout(r->device, r->layout, NULL);
   if (r->set_layout)
      r->ops.destroy_set_layout(r->device, r->set_layout, NULL);
   if (r->sampler)
      r->ops.destroy_sampler(r->device, r->sampler, NULL);
   memset(r, 0, sizeof(*r));
}

bool vaapi_hevc_vulkan_resources_after_device_destroy(
      vaapi_hevc_vulkan_resources_t *r, VkDevice device)
{
   if (!r || !device || r->device != device)
      return false;
   memset(r, 0, sizeof(*r));
   return true;
}

bool vaapi_hevc_vulkan_resources_create(vaapi_hevc_vulkan_resources_t *r,
      VkDevice device, unsigned family, unsigned count, bool fp16,
      const vaapi_hevc_vulkan_resource_ops_t *ops)
{
   VkSamplerCreateInfo sampler;
   VkDescriptorSetLayoutBinding bindings[3];
   VkDescriptorSetLayoutCreateInfo set;
   VkPipelineLayoutCreateInfo layout;
   VkPushConstantRange push;
   VkDescriptorPoolSize sizes[2];
   VkDescriptorPoolCreateInfo pool;
   VkDescriptorSetAllocateInfo allocation;
   VkDescriptorSetLayout layouts[32];
   VkShaderModuleCreateInfo shader;
   VkComputePipelineCreateInfo pipeline;
   VkCommandPoolCreateInfo commands;
   VkCommandBufferAllocateInfo buffers;
   VkFenceCreateInfo fence;
   VkShaderModule module = VK_NULL_HANDLE;
   vaapi_hevc_vulkan_resource_ops_t native;
   unsigned i;
   if (!r || r->device || !device || !count || count > 32
         || family >= VK_QUEUE_FAMILY_FOREIGN_EXT || !ops
         || !ops->create_sampler || !ops->destroy_sampler
         || !ops->create_set_layout || !ops->destroy_set_layout
         || !ops->create_layout || !ops->destroy_layout || !ops->create_pool
         || !ops->destroy_pool || !ops->allocate_sets || !ops->create_shader
         || !ops->destroy_shader || !ops->create_pipeline
         || !ops->destroy_pipeline || !ops->create_commands
         || !ops->destroy_commands || !ops->allocate_commands
         || !ops->create_fence || !ops->destroy_fence)
      return false;
   native = *ops;
   memset(r, 0, sizeof(*r));
   r->ops                          = native;
   r->device                       = device;
   ops                             = &r->ops;
   sampler.pNext                   = NULL;
   sampler.flags                   = 0;
   sampler.magFilter               = VK_FILTER_NEAREST;
   sampler.minFilter               = VK_FILTER_NEAREST;
   sampler.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   sampler.mipLodBias              = 0.0f;
   sampler.anisotropyEnable        = VK_FALSE;
   sampler.maxAnisotropy           = 0.0f;
   sampler.compareEnable           = VK_FALSE;
   sampler.compareOp               = VK_COMPARE_OP_NEVER;
   sampler.minLod                  = 0.0f;
   sampler.maxLod                  = 0.0f;
   sampler.borderColor             = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
   sampler.unnormalizedCoordinates = VK_FALSE;
   sampler.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
         VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   if (ops->create_sampler(device, &sampler, NULL, &r->sampler) != VK_SUCCESS)
      goto failed;

   for (i = 0; i < 3; i++)
   {
      bindings[i].pImmutableSamplers = NULL;
      bindings[i].binding            = i + 1;
      bindings[i].descriptorCount    = 1;
      bindings[i].stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT;
      bindings[i].descriptorType     = i < 2
                ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   }
   set.pNext        = NULL;
   set.flags        = 0;
   set.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   set.bindingCount = 3;
   set.pBindings    = bindings;
   if (ops->create_set_layout(device, &set, NULL, &r->set_layout) != VK_SUCCESS)
      goto failed;
   push.offset           = 0;
   push.stageFlags       = VK_SHADER_STAGE_COMPUTE_BIT;
   push.size             = 80;
   layout.pNext          = NULL;
   layout.flags          = 0;
   layout.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   layout.setLayoutCount = 1;
   layout.pSetLayouts    = &r->set_layout;
   layout.pushConstantRangeCount = 1;
   layout.pPushConstantRanges    = &push;
   if (ops->create_layout(device, &layout, NULL, &r->layout) != VK_SUCCESS)
      goto failed;

   sizes[0].type            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[0].descriptorCount = 2 * count;
   sizes[1].type            = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   sizes[1].descriptorCount = count;
   pool.pNext               = NULL;
   pool.flags               = 0;
   pool.sType               = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool.maxSets             = count;
   pool.poolSizeCount       = 2;
   pool.pPoolSizes          = sizes;
   if (ops->create_pool(device, &pool, NULL, &r->pool) != VK_SUCCESS)
      goto failed;
   for (i = 0; i < count; i++)
      layouts[i] = r->set_layout;
   allocation.pNext          = NULL;
   allocation.sType          = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   allocation.descriptorPool = r->pool;
   allocation.descriptorSetCount = count;
   allocation.pSetLayouts        = layouts;
   if (ops->allocate_sets(device, &allocation, r->sets) != VK_SUCCESS)
      goto failed;
   shader.pNext    = NULL;
   shader.flags    = 0;
   shader.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   shader.pCode    = fp16 ? vaapi_hevc_fp16_shader : vaapi_hevc_rgba8_shader;
   shader.codeSize = fp16 ? sizeof(vaapi_hevc_fp16_shader)
                          : sizeof(vaapi_hevc_rgba8_shader);
   if (ops->create_shader(device, &shader, NULL, &module) != VK_SUCCESS)
      goto failed;
   pipeline.pNext                     = NULL;
   pipeline.flags                     = 0;
   pipeline.basePipelineHandle        = VK_NULL_HANDLE;
   pipeline.basePipelineIndex         = 0;
   pipeline.stage.pNext               = NULL;
   pipeline.stage.flags               = 0;
   pipeline.stage.pSpecializationInfo = NULL;
   pipeline.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
   pipeline.layout       = r->layout;
   pipeline.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   pipeline.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
   pipeline.stage.module = module;
   pipeline.stage.pName  = "main";
   if (ops->create_pipeline(
             device, VK_NULL_HANDLE, 1, &pipeline, NULL, &r->pipeline)
         != VK_SUCCESS)
      goto failed;
   ops->destroy_shader(device, module, NULL);
   module                    = VK_NULL_HANDLE;
   commands.pNext            = NULL;
   commands.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   commands.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   commands.queueFamilyIndex = family;
   if (ops->create_commands(device, &commands, NULL, &r->command_pool)
         != VK_SUCCESS)
      goto failed;
   buffers.pNext              = NULL;
   buffers.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   buffers.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   buffers.commandPool        = r->command_pool;
   buffers.commandBufferCount = count;
   if (ops->allocate_commands(device, &buffers, r->commands) != VK_SUCCESS)
      goto failed;
   fence.pNext = NULL;
   fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
   for (i = 0; i < count; i++)
      if (ops->create_fence(device, &fence, NULL, &r->fences[i]) != VK_SUCCESS)
         goto failed;
   r->format = fp16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
   r->count  = count;
   return true;
failed:
   if (module)
      ops->destroy_shader(device, module, NULL);
   vaapi_hevc_vulkan_resources_destroy(r);
   return false;
}
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_FRAME)

bool vaapi_hevc_vulkan_frame_prepare(vaapi_hevc_vulkan_frame_t *out,
      const vaapi_hevc_export_t *source, VkPhysicalDevice gpu, VkDevice device,
      bool prime_device, const VkPhysicalDeviceMemoryProperties *memory,
      const vulkan_prime_image_ops_t *ops,
      PFN_vkGetPhysicalDeviceFormatProperties2 get_format,
      PFN_vkGetPhysicalDeviceImageFormatProperties2 get_image)
{
   vulkan_prime_format_t plans[2];
   vulkan_prime_plane_t planes[4];
   unsigned i, j;
   if (!out || out->active || out->source.active || out->device || !source
         || source == &out->source || !device || !ops)
      return false;
   for (i = 0; i < 2; i++)
   {
      if (out->layers[i].image || out->layers[i].view)
         return false;
      for (j = 0; j < 4; j++)
         if (out->layers[i].memory[j])
            return false;
   }
   if (!vaapi_hevc_vulkan_query(
             plans, source, gpu, prime_device, get_format, get_image))
      return false;
   for (i = 0; i < 2; i++)
   {
      memset(planes, 0, sizeof(planes));
      for (j = 0; j < plans[i].memory_planes; j++)
      {
         unsigned object = source->descriptor.layers[i].object_index[j];
         planes[j].fd    = source->descriptor.objects[object].fd;
         planes[j].allocation_size = source->descriptor.objects[object].size;
         planes[j].offset          = source->descriptor.layers[i].offset[j];
         planes[j].pitch           = source->descriptor.layers[i].pitch[j];
      }
      if (!vulkan_prime_image_create(
                device, ops, memory, &plans[i], planes, &out->layers[i]))
      {
         for (j = 0; j < 2; j++)
            vulkan_prime_image_destroy(device, ops, &out->layers[j]);
         memset(out, 0, sizeof(*out));
         return false;
      }
   }
   out->descriptor = source->descriptor;
   out->pool       = vaapi_export_owner(source);
   out->slot       = source->slot;
   for (i = 0; i < 4; i++)
   {
      out->descriptor.objects[i].fd = -1;
      out->object_device[i]         = source->object_device[i];
      out->object_inode[i]          = source->object_inode[i];
   }
   out->ops    = *ops;
   out->device = device;
   out->active = true;
   return true;
}

bool vaapi_hevc_vulkan_frame_create(vaapi_hevc_vulkan_frame_t *out,
      vaapi_hevc_export_t *source, VkPhysicalDevice gpu, VkDevice device,
      bool prime_device, const VkPhysicalDeviceMemoryProperties *memory,
      const vulkan_prime_image_ops_t *ops,
      PFN_vkGetPhysicalDeviceFormatProperties2 get_format,
      PFN_vkGetPhysicalDeviceImageFormatProperties2 get_image)
{
   if (!vaapi_hevc_vulkan_frame_prepare(out, source, gpu, device, prime_device,
             memory, ops, get_format, get_image))
      return false;
   out->source = *source;
   memset(source, 0, sizeof(*source));
   return true;
}

bool vaapi_hevc_vulkan_frame_barrier(const vaapi_hevc_vulkan_frame_t *frame,
      VkCommandBuffer command, PFN_vkCmdPipelineBarrier barrier,
      unsigned graphics_family, VkPipelineStageFlags stage, bool acquire)
{
   VkImageMemoryBarrier images[2];
   unsigned i;
   if (!frame || !frame->active || !frame->source.active || frame->pending
         || frame->broken || !command || !barrier || !frame->layers[0].image
         || !frame->layers[1].image
         || graphics_family >= VK_QUEUE_FAMILY_FOREIGN_EXT
         || (stage != VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
               && stage != VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT))
      return false;
   for (i = 0; i < 2; i++)
   {
      images[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      images[i].pNext = NULL;
      images[i].subresourceRange.baseMipLevel   = 0;
      images[i].subresourceRange.baseArrayLayer = 0;
      images[i].image                           = frame->layers[i].image;
      images[i].subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      images[i].subresourceRange.levelCount =
            images[i].subresourceRange.layerCount = 1;
      images[i].srcQueueFamilyIndex =
            acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : graphics_family;
      images[i].dstQueueFamilyIndex =
            acquire ? graphics_family : VK_QUEUE_FAMILY_FOREIGN_EXT;
      images[i].oldLayout = acquire ? VK_IMAGE_LAYOUT_GENERAL
                                    : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      images[i].newLayout = acquire ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                    : VK_IMAGE_LAYOUT_GENERAL;
      images[i].srcAccessMask = acquire ? 0 : VK_ACCESS_SHADER_READ_BIT;
      images[i].dstAccessMask = acquire ? VK_ACCESS_SHADER_READ_BIT : 0;
   }
   barrier(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : stage,
         acquire ? stage : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0,
         NULL, 2, images);
   return true;
}

bool vaapi_hevc_vulkan_frame_track(
      vaapi_hevc_vulkan_frame_t *frame, VkFence fence)
{
   if (!frame || !frame->active || !frame->source.active || frame->pending
         || frame->broken || !fence)
      return false;
   frame->fence   = fence;
   frame->pending = true;
   return true;
}

bool vaapi_hevc_vulkan_frame_detach(
      vaapi_hevc_vulkan_frame_t *frame, vaapi_hevc_export_t *returned)
{
   if (!frame || !frame->active || !frame->source.active || frame->pending
         || frame->broken || !returned || returned->active
         || returned == &frame->source)
      return false;
   *returned = frame->source;
   memset(&frame->source, 0, sizeof(frame->source));
   return true;
}

bool vaapi_hevc_vulkan_frame_matches(
      const vaapi_hevc_vulkan_frame_t *frame, const vaapi_hevc_export_t *source)
{
   const VADRMPRIMESurfaceDescriptor *a, *b;
   unsigned i, j;
   if (!frame || !frame->active || frame->broken || !source || !source->active
         || !source->ready || source == &frame->source
         || vaapi_export_owner(source) != frame->pool
         || source->slot != frame->slot || !vaapi_export_owner(source)
         || source->slot >= 32 || !source->ticket)
      return false;
   a = &frame->descriptor;
   b = &source->descriptor;
   if (!a->num_objects || a->num_objects > 4 || a->num_layers != 2
         || a->fourcc != b->fourcc || a->width != b->width
         || a->height != b->height || a->num_objects != b->num_objects
         || a->num_layers != b->num_layers)
      return false;
   for (i = 0; i < a->num_objects; i++)
      if (b->objects[i].fd < 0 || !frame->object_inode[i]
            || frame->object_device[i] != source->object_device[i]
            || frame->object_inode[i] != source->object_inode[i]
            || a->objects[i].size != b->objects[i].size
            || a->objects[i].drm_format_modifier
                  != b->objects[i].drm_format_modifier)
         return false;
   for (i = 0; i < 2; i++)
   {
      if (!a->layers[i].num_planes || a->layers[i].num_planes > 4
            || a->layers[i].drm_format != b->layers[i].drm_format
            || a->layers[i].num_planes != b->layers[i].num_planes)
         return false;
      for (j = 0; j < a->layers[i].num_planes; j++)
         if (a->layers[i].object_index[j] != b->layers[i].object_index[j]
               || a->layers[i].offset[j] != b->layers[i].offset[j]
               || a->layers[i].pitch[j] != b->layers[i].pitch[j])
            return false;
   }
   return true;
}

bool vaapi_hevc_vulkan_frame_adopt(
      vaapi_hevc_vulkan_frame_t *frame, vaapi_hevc_export_t *source)
{
   if (!frame || frame->source.active || frame->pending
         || !vaapi_hevc_vulkan_frame_matches(frame, source))
      return false;
   frame->source = *source;
   memset(source, 0, sizeof(*source));
   return true;
}

int vaapi_hevc_vulkan_frame_poll(
      vaapi_hevc_vulkan_frame_t *frame, PFN_vkGetFenceStatus status)
{
   VkResult result;
   if (!frame || !frame->active || frame->broken || !status)
      return -1;
   if (!frame->pending)
      return 1;
   result = status(frame->device, frame->fence);
   if (result == VK_NOT_READY)
      return 0;
   if (result != VK_SUCCESS)
   {
      frame->broken = true;
      return -1;
   }
   frame->pending = false;
   frame->fence   = VK_NULL_HANDLE;
   return 1;
}

static bool vaapi_hevc_vulkan_frame_returnable(
      const vaapi_hevc_vulkan_frame_t *frame,
      const vaapi_hevc_export_t *returned)
{
   return frame && frame->active && returned && !returned->active
         && returned != &frame->source;
}

static void vaapi_hevc_vulkan_frame_return(
      vaapi_hevc_vulkan_frame_t *frame, vaapi_hevc_export_t *returned)
{
   *returned = frame->source;
   memset(frame, 0, sizeof(*frame));
}

bool vaapi_hevc_vulkan_frame_retire(
      vaapi_hevc_vulkan_frame_t *frame, vaapi_hevc_export_t *returned)
{
   unsigned i;
   if (!vaapi_hevc_vulkan_frame_returnable(frame, returned) || frame->pending
         || frame->broken)
      return false;
   for (i = 0; i < 2; i++)
      vulkan_prime_image_destroy(frame->device, &frame->ops, &frame->layers[i]);
   vaapi_hevc_vulkan_frame_return(frame, returned);
   return true;
}

bool vaapi_hevc_vulkan_frame_after_device_destroy(
      vaapi_hevc_vulkan_frame_t *frame, VkDevice device,
      vaapi_hevc_export_t *returned)
{
   if (!vaapi_hevc_vulkan_frame_returnable(frame, returned) || !device
         || frame->device != device)
      return false;
   vaapi_hevc_vulkan_frame_return(frame, returned);
   return true;
}
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_SUBMIT)

bool vaapi_hevc_vulkan_submission_configure(vaapi_hevc_vulkan_submission_t *e,
      vaapi_hevc_vulkan_frame_t *frame, unsigned x, unsigned y, unsigned width,
      unsigned height, unsigned yuv, const video_color_metadata_t *color,
      bool fp16)
{
   return vaapi_hevc_vulkan_submission_configure_position(
         e, frame, x, y, width, height, yuv, 0, color, fp16);
}

bool vaapi_hevc_vulkan_submission_configure_position(
      vaapi_hevc_vulkan_submission_t *e, vaapi_hevc_vulkan_frame_t *frame,
      unsigned x, unsigned y, unsigned width, unsigned height, unsigned yuv,
      unsigned chroma_position, const video_color_metadata_t *color, bool fp16)
{
   vulkan_video_layout_t layout;
   unsigned pixfmt;
   if (chroma_position > 2 || !e || !frame || !frame->active
         || !frame->source.active || frame->pending || frame->broken
         || (e->frame && (e->frame->pending || e->frame->broken)) || !width
         || !height || ((x | y) & 1) || x >= frame->source.descriptor.width
         || y >= frame->source.descriptor.height
         || width > frame->source.descriptor.width - x
         || height > frame->source.descriptor.height - y)
      return false;
   pixfmt = frame->source.descriptor.fourcc == VA_FOURCC_P010
         ? IMAGE_PIXFMT_P010
         : IMAGE_PIXFMT_NV12;
   if (!vulkan_video_layout(&layout, width, height, pixfmt, yuv)
         || !vulkan_video_color(&layout, yuv, color))
      return false;
   layout.header[2] = x;
   layout.header[3] = y;
   layout.header[4] = chroma_position;
   if (fp16)
   {
      float linear = -1.0f;
      memcpy(&layout.header[19], &linear, sizeof(linear));
   }
   memcpy(e->header, layout.header, sizeof(e->header));
   e->frame  = frame;
   e->pool   = vaapi_export_owner(&frame->source);
   e->ticket = frame->source.ticket;
   e->slot   = frame->source.slot;
   e->device = frame->device;
   e->output_format =
         fp16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
   return true;
}

static void vaapi_hevc_vulkan_destination(vaapi_hevc_vulkan_submission_t *e,
      VkImage image, VkImageLayout old, bool before)
{
   VkImageMemoryBarrier barrier;
   barrier.pNext                           = NULL;
   barrier.subresourceRange.baseMipLevel   = 0;
   barrier.subresourceRange.baseArrayLayer = 0;
   barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.image               = image;
   barrier.oldLayout           = before ? old : VK_IMAGE_LAYOUT_GENERAL;
   barrier.newLayout           = before ? VK_IMAGE_LAYOUT_GENERAL
                                        : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex =
         VK_QUEUE_FAMILY_IGNORED;
   barrier.srcAccessMask = before
         ? (old == VK_IMAGE_LAYOUT_UNDEFINED ? 0
                       : old == VK_IMAGE_LAYOUT_GENERAL
                       ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT
                       : VK_ACCESS_SHADER_READ_BIT)
         : VK_ACCESS_SHADER_WRITE_BIT;
   barrier.dstAccessMask =
         before ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
   barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   barrier.subresourceRange.levelCount = barrier.subresourceRange.layerCount =
         1;
   e->ops.barrier(e->command,
         before ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
         before ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         0, 0, NULL, 0, NULL, 1, &barrier);
}

int vaapi_hevc_vulkan_submission_present(vaapi_hevc_vulkan_submission_t *e,
      VkImage destination, VkImageView view, VkFormat format, unsigned width,
      unsigned height, VkImageLayout layout)
{
   VkDescriptorImageInfo images[3];
   VkWriteDescriptorSet writes[3];
   VkCommandBufferBeginInfo begin;
   VkSubmitInfo submit;
   unsigned i;
   int status;
   VkResult result;
   if (!e || !e->frame || !e->frame->active || !e->frame->source.active
         || !destination || !view || !e->device || e->device != e->frame->device
         || !e->queue || !e->command || !e->fence || !e->pipeline || !e->layout
         || !e->set || !e->sampler || e->family >= VK_QUEUE_FAMILY_FOREIGN_EXT
         || width != e->header[0] || height != e->header[1]
         || format != e->output_format
         || destination == e->frame->layers[0].image
         || destination == e->frame->layers[1].image
         || view == e->frame->layers[0].view || view == e->frame->layers[1].view
         || (layout != VK_IMAGE_LAYOUT_UNDEFINED
               && layout != VK_IMAGE_LAYOUT_GENERAL
               && layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
         || e->pool != vaapi_export_owner(&e->frame->source)
         || e->slot != e->frame->source.slot
         || e->ticket != e->frame->source.ticket || !e->ops.fence_status
         || !e->ops.reset_fences || !e->ops.reset_command || !e->ops.begin
         || !e->ops.end || !e->ops.update || !e->ops.barrier
         || !e->ops.bind_pipeline || !e->ops.bind_sets || !e->ops.push
         || !e->ops.dispatch || !e->ops.submit)
      return -1;
   status = vaapi_hevc_vulkan_frame_poll(e->frame, e->ops.fence_status);
   if (status <= 0)
      return status;
   for (i = 0; i < 3; i++)
   {
      images[i].imageView   = i < 2 ? e->frame->layers[i].view : view;
      images[i].sampler     = i < 2 ? e->sampler : VK_NULL_HANDLE;
      images[i].imageLayout = i < 2 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                    : VK_IMAGE_LAYOUT_GENERAL;
      writes[i].pNext       = NULL;
      writes[i].dstArrayElement  = 0;
      writes[i].pBufferInfo      = NULL;
      writes[i].pTexelBufferView = NULL;
      writes[i].sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet           = e->set;
      writes[i].dstBinding       = i + 1;
      writes[i].descriptorCount  = 1;
      writes[i].descriptorType   = i < 2
              ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
              : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[i].pImageInfo       = &images[i];
   }
   e->ops.update(e->device, 3, writes, 0, NULL);
   if (e->ops.reset_command(e->command, 0) != VK_SUCCESS)
      return -1;
   begin.pNext            = NULL;
   begin.pInheritanceInfo = NULL;
   begin.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   if (e->ops.begin(e->command, &begin) != VK_SUCCESS)
      return -1;
   if (!vaapi_hevc_vulkan_frame_barrier(e->frame, e->command, e->ops.barrier,
             e->family, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, true))
      return -1;
   vaapi_hevc_vulkan_destination(e, destination, layout, true);
   e->ops.bind_pipeline(
         e->command, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipeline);
   e->ops.bind_sets(e->command, VK_PIPELINE_BIND_POINT_COMPUTE, e->layout, 0, 1,
         &e->set, 0, NULL);
   e->ops.push(e->command, e->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
         sizeof(e->header), e->header);
   e->ops.dispatch(e->command, (width + 7) / 8, (height + 7) / 8, 1);
   vaapi_hevc_vulkan_destination(e, destination, layout, false);
   if (!vaapi_hevc_vulkan_frame_barrier(e->frame, e->command, e->ops.barrier,
             e->family, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, false)
         || e->ops.end(e->command) != VK_SUCCESS
         || e->ops.reset_fences(e->device, 1, &e->fence) != VK_SUCCESS)
      return -1;
   submit.pNext                = NULL;
   submit.waitSemaphoreCount   = 0;
   submit.pWaitSemaphores      = NULL;
   submit.pWaitDstStageMask    = NULL;
   submit.signalSemaphoreCount = 0;
   submit.pSignalSemaphores    = NULL;
   submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount   = 1;
   submit.pCommandBuffers      = &e->command;
   if (!vaapi_hevc_vulkan_frame_track(e->frame, e->fence))
      return -1;
   result = e->ops.submit(e->ops.context, e->queue, 1, &submit, e->fence);
   if (result == VK_TIMEOUT)
   {
      e->frame->pending = false;
      e->frame->fence   = VK_NULL_HANDLE;
      return 0;
   }
   if (result != VK_SUCCESS && result != VK_NOT_READY)
   {
      e->frame->broken = true;
      return -2;
   }
   return 1;
}
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_LEASE)

bool vaapi_hevc_vulkan_lease_bind(vaapi_hevc_vulkan_lease_t *l,
      vaapi_hevc_vulkan_submission_t *e, bool fp16)
{
   if (!l || l->entry || l->owner || l->returned.active || l->broken || !e
         || !e->frame || !e->frame->active || e->frame->source.active
         || e->frame->pending || e->frame->broken)
      return false;
   l->entry = e;
   l->fp16  = fp16;
   return true;
}

static bool vaapi_hevc_vulkan_lease_put(
      vaapi_hevc_vulkan_lease_t *l, bool finish)
{
   bool result;
   if (!l->returned.active
         && !vaapi_hevc_vulkan_frame_detach(l->entry->frame, &l->returned))
      return false;
   result = finish
         ? vaapi_frame_finish(l->owner, l->index, l->generation, &l->returned)
         : vaapi_frame_unclaim(l->owner, l->index, l->generation, &l->returned);
   if (!result)
      return false;
   l->owner = NULL;
   l->index = l->generation = 0;
   return true;
}

int vaapi_hevc_vulkan_lease_poll(vaapi_hevc_vulkan_lease_t *l)
{
   int result;
   if (!l || !l->entry || l->broken)
      return -1;
   if (!l->owner)
      return 1;
   result = vaapi_hevc_vulkan_frame_poll(
         l->entry->frame, l->entry->ops.fence_status);
   if (result <= 0)
      return result;
   if (!vaapi_hevc_vulkan_lease_put(l, true))
   {
      l->broken = true;
      return -1;
   }
   return 1;
}

int vaapi_hevc_vulkan_lease_present(vaapi_hevc_vulkan_lease_t *l,
      const video_hw_frame_t *frame, VkImage destination, VkImageView view,
      VkFormat format, unsigned width, unsigned height, VkImageLayout layout)
{
   vaapi_frame_view_t source;
   unsigned i, yuv;
   int result = vaapi_hevc_vulkan_lease_poll(l);
   if (result <= 0)
      return result;
   if (!frame || !vaapi_frame_callback(frame->abandon)
         || !vaapi_frame_claim(frame->owner, frame->done, frame->done_value,
               frame->image, &source))
      return -1;
   if (!frame->width || !frame->height || frame->width > source.width
         || frame->height > source.height || frame->crop_x != source.x
         || frame->crop_y != source.y || frame->pixfmt != source.pixfmt
         || width != frame->width || height != frame->height
         || ((frame->yuv | source.yuv)
               & ~(IMAGE_YUV_FLAG_FULL_RANGE | IMAGE_YUV_FLAG_BT709))
         || !vaapi_hevc_vulkan_frame_matches(l->entry->frame, source.source))
   {
      if (vaapi_frame_unclaim(
                frame->owner, frame->done, frame->done_value, NULL))
         return -1;
      l->owner      = frame->owner;
      l->index      = frame->done;
      l->generation = frame->done_value;
      l->broken     = true;
      return -2;
   }
   yuv = source.yuv | frame->yuv;
   if (!source.color.primaries || source.color.primaries == 2)
      source.color.primaries = frame->color.primaries;
   if (!source.color.transfer || source.color.transfer == 2)
      source.color.transfer = frame->color.transfer;
   if (!source.color.matrix || source.color.matrix == 2)
      source.color.matrix = frame->color.matrix;
   if (!source.color.range)
      source.color.range = frame->color.range;
   for (i = 0; i < 8; i++)
      if (frame->color.mastering.present & (1u << i))
         source.color.mastering.chromaticity[i] =
               frame->color.mastering.chromaticity[i];
   if (frame->color.mastering.present & 0x100u)
      source.color.mastering.luminance_max =
            frame->color.mastering.luminance_max;
   if (frame->color.mastering.present & 0x200u)
      source.color.mastering.luminance_min =
            frame->color.mastering.luminance_min;
   source.color.mastering.present |= frame->color.mastering.present;
   if (frame->color.max_cll)
      source.color.max_cll = frame->color.max_cll;
   if (frame->color.max_fall)
      source.color.max_fall = frame->color.max_fall;
   l->owner      = frame->owner;
   l->index      = frame->done;
   l->generation = frame->done_value;
   if (!vaapi_frame_take(l->owner, l->index, l->generation, &l->returned))
   {
      if (vaapi_frame_unclaim(l->owner, l->index, l->generation, NULL))
      {
         l->owner = NULL;
         l->index = l->generation = 0;
         return -1;
      }
      l->broken = true;
      return -2;
   }
   if (!vaapi_hevc_vulkan_frame_adopt(l->entry->frame, &l->returned)
         || !vaapi_hevc_vulkan_submission_configure_position(l->entry,
               l->entry->frame, source.x, source.y, frame->width, frame->height,
               yuv, source.chroma_position, &source.color, l->fp16))
      result = -1;
   else
      result = vaapi_hevc_vulkan_submission_present(
            l->entry, destination, view, format, width, height, layout);
   if (result == 1)
      return 1;
   if (result == -2 || !vaapi_hevc_vulkan_lease_put(l, false))
   {
      l->broken = true;
      return -2;
   }
   return result;
}

bool vaapi_hevc_vulkan_lease_after_device_destroy(
      vaapi_hevc_vulkan_lease_t *l, VkDevice device)
{
   vaapi_hevc_vulkan_frame_t *frame;
   vaapi_hevc_export_t empty;
   if (!l || !l->entry || !device || l->entry->device != device)
      return false;
   frame = l->entry->frame;
   if (frame && frame->active)
   {
      if (l->returned.active && frame->source.active)
         return false;
      memset(&empty, 0, sizeof(empty));
      if (!vaapi_hevc_vulkan_frame_after_device_destroy(
                frame, device, l->returned.active ? &empty : &l->returned))
         return false;
   }
   if (l->owner
         && !vaapi_frame_finish(l->owner, l->index, l->generation,
               l->returned.active ? &l->returned : NULL))
      return false;
   memset(l, 0, sizeof(*l));
   return true;
}
#endif

#if !defined(VAAPI_HEVC_VULKAN_ONLY) || defined(VAAPI_HEVC_VULKAN_WITH_CACHE)

vaapi_hevc_vulkan_cache_t *vaapi_hevc_vulkan_cache_new(
      const vaapi_hevc_vulkan_cache_config_t *config, unsigned count, bool fp16)
{
   vaapi_hevc_vulkan_cache_t *cache;
   if (!config || !config->memory || !config->gpu || !config->device
         || !config->queue || !config->prime_device || !config->get_format
         || !config->get_image || !config->submit.fence_status || !count
         || count > 32)
      return NULL;
   cache = (vaapi_hevc_vulkan_cache_t *)calloc(1, sizeof(*cache));
   if (!cache)
      return NULL;
   cache->config        = *config;
   cache->memory        = *config->memory;
   cache->config.memory = &cache->memory;
   cache->count         = count;
   cache->fp16          = fp16;
   if (!vaapi_hevc_vulkan_resources_create(&cache->resources, config->device,
             config->family, count, fp16, &config->resources))
   {
      free(cache);
      return NULL;
   }
   return cache;
}

int vaapi_hevc_vulkan_cache_poll(vaapi_hevc_vulkan_cache_t *cache)
{
   unsigned i;
   int result = 1;
   if (!cache || cache->children_destroyed)
      return -1;
   if (cache->stranded.owner)
      result = -1;
   for (i = 0; i < cache->count; i++)
      if (cache->entries[i].occupied)
      {
         int status = vaapi_hevc_vulkan_lease_poll(&cache->entries[i].lease);
         if (status < 0)
         {
            cache->closed = true;
            result        = -1;
         }
         else if (!status && result > 0)
            result = 0;
      }
   return result;
}

static bool vaapi_hevc_vulkan_cache_claim(
      const video_hw_frame_t *frame, vaapi_frame_view_t *view)
{
   return frame && vaapi_frame_callback(frame->abandon)
         && vaapi_frame_claim(frame->owner, frame->done, frame->done_value,
               frame->image, view);
}

static bool vaapi_hevc_vulkan_cache_unclaim(
      vaapi_hevc_vulkan_cache_t *cache, const video_hw_frame_t *frame)
{
   if (vaapi_frame_unclaim(frame->owner, frame->done, frame->done_value, NULL))
      return true;
   cache->stranded = *frame;
   cache->closed   = true;
   return false;
}

static bool vaapi_hevc_vulkan_cache_populate(vaapi_hevc_vulkan_cache_t *cache,
      unsigned index, const vaapi_frame_view_t *view)
{
   vaapi_hevc_vulkan_cache_entry_t *entry         = &cache->entries[index];
   const vaapi_hevc_vulkan_cache_config_t *config = &cache->config;
   vaapi_hevc_vulkan_submission_t *submission     = &entry->submission;
   if (!vaapi_hevc_vulkan_frame_prepare(&entry->frame, view->source,
             config->gpu, config->device, config->prime_device, config->memory,
             &config->image, config->get_format, config->get_image))
      return false;
   submission->frame    = &entry->frame;
   submission->ops      = config->submit;
   submission->device   = config->device;
   submission->queue    = config->queue;
   submission->family   = config->family;
   submission->command  = cache->resources.commands[index];
   submission->fence    = cache->resources.fences[index];
   submission->set      = cache->resources.sets[index];
   submission->sampler  = cache->resources.sampler;
   submission->pipeline = cache->resources.pipeline;
   submission->layout   = cache->resources.layout;
   if (!vaapi_hevc_vulkan_lease_bind(&entry->lease, submission, cache->fp16))
   {
      vaapi_hevc_export_t empty;
      memset(&empty, 0, sizeof(empty));
      vaapi_hevc_vulkan_frame_retire(&entry->frame, &empty);
      memset(entry, 0, sizeof(*entry));
      return false;
   }
   entry->occupied = true;
   return true;
}

int vaapi_hevc_vulkan_cache_prepare(
      vaapi_hevc_vulkan_cache_t *cache, const video_hw_frame_t *frame)
{
   vaapi_frame_view_t view;
   vaapi_hevc_export_t empty;
   unsigned i, index;
   int result = 0;
   if (!cache || cache->closed || vaapi_hevc_vulkan_cache_poll(cache) < 0
         || !vaapi_hevc_vulkan_cache_claim(frame, &view))
      return -1;
   for (i = 0; i < cache->count; i++)
      if (cache->entries[i].occupied
            && vaapi_hevc_vulkan_frame_matches(
                  &cache->entries[i].frame, view.source))
      {
         result = cache->entries[i].lease.owner ? 0 : 1;
         goto done;
      }
   memset(&empty, 0, sizeof(empty));
   for (i = 0; i < cache->count; i++)
   {
      vaapi_hevc_vulkan_cache_entry_t *entry;
      index = (cache->next + i) % cache->count;
      entry = &cache->entries[index];
      if (entry->occupied)
      {
         if (entry->lease.owner || entry->lease.returned.active)
            continue;
         if (!vaapi_hevc_vulkan_frame_retire(&entry->frame, &empty))
            continue;
         memset(entry, 0, sizeof(*entry));
      }
      result = vaapi_hevc_vulkan_cache_populate(cache, index, &view) ? 1 : -1;
      cache->next = (index + 1) % cache->count;
      break;
   }
done:
   if (!vaapi_hevc_vulkan_cache_unclaim(cache, frame))
      return -2;
   return result;
}

int vaapi_hevc_vulkan_cache_present(vaapi_hevc_vulkan_cache_t *cache,
      const video_hw_frame_t *frame, VkImage destination, VkImageView view,
      VkFormat format, unsigned width, unsigned height, VkImageLayout layout,
      bool *prepare_needed)
{
   vaapi_frame_view_t source;
   unsigned i;
   int result;
   if (prepare_needed)
      *prepare_needed = false;
   if (!cache || cache->closed || vaapi_hevc_vulkan_cache_poll(cache) < 0
         || !vaapi_hevc_vulkan_cache_claim(frame, &source))
      return -1;
   for (i = 0; i < cache->count; i++)
      if (cache->entries[i].occupied
            && vaapi_hevc_vulkan_frame_matches(
                  &cache->entries[i].frame, source.source))
         break;
   if (!vaapi_hevc_vulkan_cache_unclaim(cache, frame))
      return -2;
   if (i == cache->count)
   {
      if (prepare_needed)
         *prepare_needed = true;
      return 0;
   }
   result = vaapi_hevc_vulkan_lease_present(&cache->entries[i].lease, frame,
         destination, view, format, width, height, layout);
   if (result == -2)
      cache->closed = true;
   return result;
}

void vaapi_hevc_vulkan_cache_close(vaapi_hevc_vulkan_cache_t *cache)
{
   if (cache)
      cache->closed = true;
}

bool vaapi_hevc_vulkan_cache_free(vaapi_hevc_vulkan_cache_t *cache)
{
   vaapi_hevc_export_t empty;
   unsigned i;
   if (!cache)
      return true;
   if (!cache->closed || cache->deferred
         || vaapi_hevc_vulkan_cache_poll(cache) != 1)
      return false;
   vaapi_hevc_vulkan_resources_destroy(&cache->resources);
   memset(&empty, 0, sizeof(empty));
   for (i = 0; i < cache->count; i++)
      if (cache->entries[i].occupied)
      {
         if (!vaapi_hevc_vulkan_frame_retire(&cache->entries[i].frame, &empty))
            return false;
         cache->entries[i].occupied = false;
      }
   free(cache);
   return true;
}

void vaapi_hevc_vulkan_cache_defer(vaapi_hevc_vulkan_cache_t *cache)
{
   if (!cache || cache->deferred)
      return;
   cache->closed                    = true;
   cache->deferred                  = true;
   cache->retired_next              = vaapi_hevc_vulkan_retired_caches;
   vaapi_hevc_vulkan_retired_caches = cache;
}

bool vaapi_hevc_vulkan_cache_device_pending(VkDevice device)
{
   vaapi_hevc_vulkan_cache_t *cache;
   if (!device)
      return false;
   for (cache  = vaapi_hevc_vulkan_retired_caches; cache;
         cache = cache->retired_next)
      if (cache->config.device == device)
         return true;
   return false;
}

void vaapi_hevc_vulkan_cache_device_destroying(VkDevice device)
{
   vaapi_hevc_vulkan_cache_t *cache;
   if (!device)
      return;
   for (cache  = vaapi_hevc_vulkan_retired_caches; cache;
         cache = cache->retired_next)
      if (cache->config.device == device && !cache->children_destroyed)
      {
         unsigned i, j;
         vaapi_hevc_vulkan_resources_destroy(&cache->resources);
         for (i = 0; i < cache->count; i++)
            if (cache->entries[i].occupied)
            {
               vaapi_hevc_vulkan_frame_t *frame = &cache->entries[i].frame;
               for (j = 0; j < 2; j++)
                  vulkan_prime_image_destroy(
                        device, &frame->ops, &frame->layers[j]);
            }
         if (cache->config.destroy_deferred_destination)
            cache->config.destroy_deferred_destination(
                  device, cache->config.deferred_destination);
         cache->children_destroyed = true;
      }
}

void vaapi_hevc_vulkan_cache_device_destroyed(VkDevice device)
{
   vaapi_hevc_vulkan_cache_t **link = &vaapi_hevc_vulkan_retired_caches;
   if (!device)
      return;
   while (*link)
   {
      vaapi_hevc_vulkan_cache_t *cache = *link;
      unsigned i;
      bool complete = true;
      if (cache->config.device != device || !cache->children_destroyed)
      {
         link = &cache->retired_next;
         continue;
      }
      for (i = 0; i < cache->count; i++)
         if (cache->entries[i].occupied)
         {
            if (vaapi_hevc_vulkan_lease_after_device_destroy(
                      &cache->entries[i].lease, device))
               cache->entries[i].occupied = false;
            else
               complete = false;
         }
      if (cache->stranded.owner)
      {
         video_hw_frame_t *frame = &cache->stranded;
         if (vaapi_frame_finish(
                   frame->owner, frame->done, frame->done_value, NULL))
            memset(frame, 0, sizeof(*frame));
         else
            complete = false;
      }
      if (!complete)
      {
         link = &cache->retired_next;
         continue;
      }
      *link = cache->retired_next;
      free(cache);
   }
}
#endif

