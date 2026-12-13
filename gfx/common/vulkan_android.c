/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_DEVICE)
#include "vulkan_android_device.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_IMAGE)
#include "vulkan_android_image.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_SYNC)
#include "vulkan_android_sync.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_PIPELINE)
#include "vulkan_android_pipeline.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_SUBMIT)
#include <formats/image.h>
#include "video_import_color.h"
#include "vulkan_android_submit.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE_ENTRY)
#include "vulkan_android_cache_entry.h"
#endif
#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE)
#include "vulkan_android_cache.h"
#endif

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VULKAN_ANDROID_ONLY and a
 * VULKAN_ANDROID_WITH_<piece> per piece wanted, of
 * DEVICE, IMAGE, SYNC, PIPELINE, SUBMIT, CACHE_ENTRY, CACHE. */

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE_ENTRY)
static const uint32_t vulkan_android_entry_rgba8_shader[] =
#include "../drivers/vulkan_shaders/external_rgb_to_rgba8888.comp.inc"
      ;
static const uint32_t vulkan_android_entry_fp16_shader[] =
#include "../drivers/vulkan_shaders/external_rgb_to_rgba16f.comp.inc"
      ;
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE)
struct vulkan_android_cache
{
   vulkan_android_entry_config_t config;
   VkPhysicalDeviceMemoryProperties memory;
   struct vulkan_android_cache *retired_next;
   unsigned count, next;
   bool fp16, closed, deferred, children_destroyed;
   bool occupied[32];
   vulkan_android_cache_entry_t entry[32];
};

static vulkan_android_cache_t *vulkan_android_retired_caches;
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_DEVICE)
bool vulkan_android_device_plan_query(VkPhysicalDevice gpu,
      unsigned api_version, const char *const *extensions, unsigned count,
      PFN_vkGetPhysicalDeviceFeatures2 features,
      PFN_vkGetPhysicalDeviceExternalSemaphoreProperties semaphores,
      PFN_vkGetPhysicalDeviceProperties2 properties,
      vulkan_android_device_plan_t *plan)
{
   VkPhysicalDeviceFeatures2 f;
   VkPhysicalDeviceExternalSemaphoreInfo info;
   VkExternalSemaphoreProperties semaphore;
   VkPhysicalDeviceMaintenance6PropertiesKHR limits;
   VkPhysicalDeviceProperties2 props;
   bool ahb = false, foreign = false, sync_fd = false, maintenance6 = false;
   unsigned i;
   if (!plan)
      return false;
   memset(plan, 0, sizeof(*plan));
   if (!gpu || api_version < VK_API_VERSION_1_1 || !features || !semaphores
         || !extensions || !count || count > 256)
      return false;
   for (i = 0; i < count; i++)
   {
      if (!extensions[i])
         return false;
      if (!strcmp(extensions[i],
                "VK_ANDROID_external_memory_android_hardware_buffer"))
         ahb = true;
      if (!strcmp(extensions[i], "VK_EXT_queue_family_foreign"))
         foreign = true;
      if (!strcmp(extensions[i], "VK_KHR_external_semaphore_fd"))
         sync_fd = true;
      if (!strcmp(extensions[i], "VK_KHR_maintenance6"))
         maintenance6 = true;
   }
   if (!ahb || !foreign || !sync_fd)
      return false;
   memset(&f, 0, sizeof(f));
   f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
   plan->conversion.sType
         = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES;
   f.pNext = &plan->conversion;
   features(gpu, &f);
   if (!plan->conversion.samplerYcbcrConversion)
      goto fail;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
   info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   memset(&semaphore, 0, sizeof(semaphore));
   semaphore.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
   semaphores(gpu, &info, &semaphore);
   if ((semaphore.externalSemaphoreFeatures
             & (VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT
                   | VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT))
               != (VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT
                     | VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT)
         || !(semaphore.compatibleHandleTypes
               & VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT))
      goto fail;
   if (maintenance6 || api_version >= VK_MAKE_VERSION(1, 4, 0))
   {
      if (!properties)
         goto fail;
      memset(&limits, 0, sizeof(limits));
      limits.sType
            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_PROPERTIES_KHR;
      memset(&props, 0, sizeof(props));
      props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
      props.pNext = &limits;
      properties(gpu, &props);
      if (!limits.maxCombinedImageSamplerDescriptorCount)
         goto fail;
      plan->sampler_descriptors = limits.maxCombinedImageSamplerDescriptorCount;
   }
   else
   {
      /* Legacy three-plane reservation; allocation remains cold admission. */
      plan->sampler_descriptors = 3;
      plan->legacy_descriptor_budget = true;
   }
   plan->conversion.pNext = NULL;
   plan->supported = true;
   return true;
fail:
   memset(plan, 0, sizeof(*plan));
   return false;
}
const void *vulkan_android_device_plan_chain(
      vulkan_android_device_plan_t *plan, const void *previous)
{
   if (!plan || !plan->supported)
      return previous;
   plan->conversion.pNext = (void *)previous;
   return &plan->conversion;
}

bool vulkan_android_device_extension(const char *name)
{
   static const char *const names[]
         = {"VK_ANDROID_external_memory_android_hardware_buffer",
               "VK_EXT_queue_family_foreign", "VK_KHR_external_semaphore_fd",
               "VK_KHR_external_memory", "VK_KHR_external_semaphore",
               "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_bind_memory2",
               "VK_KHR_maintenance1", "VK_KHR_get_memory_requirements2",
               "VK_KHR_dedicated_allocation", "VK_KHR_maintenance6"};
   unsigned i;
   if (!name)
      return false;
   for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
      if (!strcmp(name, names[i]))
         return true;
   return false;
}
bool vulkan_android_device_plan_disable(vulkan_android_device_plan_t *plan,
      const void **chain, const char **extensions, unsigned *count)
{
   const void *node, *next;
   unsigned i, kept = 0;
   bool removed = false;
   if (!plan || !chain || !extensions || !count || *count > 256)
      return false;
   for (i = 0; i < *count; i++)
      if (!extensions[i])
         return false;
   if (plan->supported)
   {
      if (*chain == &plan->conversion)
      {
         *chain = plan->conversion.pNext;
         removed = true;
      }
      else
         for (node = *chain, i = 0; node && i < 32; i++, node = next)
         {
            /* Vulkan chain prefixes have common offsets. memcpy avoids aliasing
             * a caller's typed feature structure through VkBaseOutStructure. */
            memcpy(&next,
                  (const char *)node + offsetof(VkBaseOutStructure, pNext),
                  sizeof(next));
            if (next == &plan->conversion)
            {
               next = plan->conversion.pNext;
               memcpy((char *)node + offsetof(VkBaseOutStructure, pNext), &next,
                     sizeof(next));
               removed = true;
               break;
            }
         }
      if (!removed)
         return false;
   }
   for (i = 0; i < *count; i++)
   {
      if (vulkan_android_device_extension(extensions[i]))
         removed = true;
      else
         extensions[kept++] = extensions[i];
   }
   *count = kept;
   memset(plan, 0, sizeof(*plan));
   return removed;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_IMAGE)
bool vulkan_android_image_barrier(VkCommandBuffer command,
      PFN_vkCmdPipelineBarrier barrier, VkImage image, unsigned graphics_family,
      VkPipelineStageFlags sample_stage, bool acquire)
{
   VkImageMemoryBarrier info;
   if (!command || !barrier || !image
         || graphics_family >= VK_QUEUE_FAMILY_FOREIGN_EXT
         || (sample_stage != VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
               && sample_stage != VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT))
      return false;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   info.image = image;
   info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   info.subresourceRange.levelCount = info.subresourceRange.layerCount = 1;
   info.srcQueueFamilyIndex
         = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : graphics_family;
   info.dstQueueFamilyIndex
         = acquire ? graphics_family : VK_QUEUE_FAMILY_FOREIGN_EXT;
   info.oldLayout = acquire ? VK_IMAGE_LAYOUT_GENERAL
                            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   info.newLayout = acquire ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                            : VK_IMAGE_LAYOUT_GENERAL;
   info.srcAccessMask = acquire ? 0 : VK_ACCESS_SHADER_READ_BIT;
   info.dstAccessMask = acquire ? VK_ACCESS_SHADER_READ_BIT : 0;
   barrier(command, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : sample_stage,
         acquire ? sample_stage : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
         NULL, 0, NULL, 1, &info);
   return true;
}
void vulkan_android_image_destroy(VkDevice device,
      const vulkan_android_image_ops_t *ops, vulkan_android_image_t *image)
{
   if (!image || !ops)
      return;
   if (image->view)
      ops->destroy_view(device, image->view, NULL);
   if (image->sampler)
      ops->destroy_sampler(device, image->sampler, NULL);
   if (image->conversion)
      ops->destroy_conversion(device, image->conversion, NULL);
   if (image->image)
      ops->destroy_image(device, image->image, NULL);
   if (image->memory)
      ops->free_memory(device, image->memory, NULL);
   memset(image, 0, sizeof(*image));
}
bool vulkan_android_image_create(VkDevice device,
      const vulkan_android_image_ops_t *ops, struct AHardwareBuffer *buffer,
      unsigned width, unsigned height,
      const VkPhysicalDeviceMemoryProperties *memory,
      VkSamplerYcbcrModelConversion model, VkSamplerYcbcrRange range,
      vulkan_android_image_t *out)
{
   VkAndroidHardwareBufferPropertiesANDROID properties;
   VkAndroidHardwareBufferFormatPropertiesANDROID format;
   VkExternalFormatANDROID external;
   VkExternalMemoryImageCreateInfo external_image;
   VkImageCreateInfo image;
   VkImportAndroidHardwareBufferInfoANDROID import;
   VkMemoryDedicatedAllocateInfo dedicated;
   VkMemoryAllocateInfo allocation;
   VkSamplerYcbcrConversionCreateInfo conversion;
   VkSamplerYcbcrConversionInfo conversion_info;
   VkSamplerCreateInfo sampler;
   VkImageViewCreateInfo view;
   unsigned i;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!device || !buffer || !width || !height || width > 16384
         || height > 16384 || !memory || !memory->memoryTypeCount
         || memory->memoryTypeCount > 32 || !ops || !ops->properties
         || !ops->create_image || !ops->destroy_image || !ops->allocate
         || !ops->free_memory || !ops->bind || !ops->create_conversion
         || !ops->destroy_conversion || !ops->create_sampler
         || !ops->destroy_sampler || !ops->create_view || !ops->destroy_view
         || (model != VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601
               && model != VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709
               && model != VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020)
         || (range != VK_SAMPLER_YCBCR_RANGE_ITU_FULL
               && range != VK_SAMPLER_YCBCR_RANGE_ITU_NARROW))
      return false;
   memset(&properties, 0, sizeof(properties));
   memset(&format, 0, sizeof(format));
   properties.sType
         = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID;
   properties.pNext = &format;
   format.sType
         = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID;
   if (ops->properties(device, buffer, &properties) != VK_SUCCESS
         || !properties.allocationSize || !format.externalFormat
         || !(format.formatFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
      return false;
   /* Protected memory must never be silently imported into an unprotected path.
    */
   for (i = 0; i < memory->memoryTypeCount; i++)
      if ((properties.memoryTypeBits & ((uint32_t)1 << i))
            && !(memory->memoryTypes[i].propertyFlags
                  & VK_MEMORY_PROPERTY_PROTECTED_BIT))
         break;
   if (i == memory->memoryTypeCount)
      return false;
   if ((format.suggestedXChromaOffset != VK_CHROMA_LOCATION_MIDPOINT
             && format.suggestedXChromaOffset
                   != VK_CHROMA_LOCATION_COSITED_EVEN)
         || (format.suggestedYChromaOffset != VK_CHROMA_LOCATION_MIDPOINT
               && format.suggestedYChromaOffset
                     != VK_CHROMA_LOCATION_COSITED_EVEN))
      return false;
   if (((format.suggestedXChromaOffset == VK_CHROMA_LOCATION_MIDPOINT
              || format.suggestedYChromaOffset == VK_CHROMA_LOCATION_MIDPOINT)
             && !(format.formatFeatures
                   & VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT))
         || ((format.suggestedXChromaOffset == VK_CHROMA_LOCATION_COSITED_EVEN
                   || format.suggestedYChromaOffset
                         == VK_CHROMA_LOCATION_COSITED_EVEN)
               && !(format.formatFeatures
                     & VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT)))
      return false;
   memset(&external, 0, sizeof(external));
   external.sType = VK_STRUCTURE_TYPE_EXTERNAL_FORMAT_ANDROID;
   external.externalFormat = format.externalFormat;
   memset(&external_image, 0, sizeof(external_image));
   external_image.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
   external_image.pNext = &external;
   external_image.handleTypes
         = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
   memset(&image, 0, sizeof(image));
   image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image.pNext = &external_image;
   image.imageType = VK_IMAGE_TYPE_2D;
   image.format = VK_FORMAT_UNDEFINED;
   image.extent.width = width;
   image.extent.height = height;
   image.extent.depth = 1;
   image.mipLevels = image.arrayLayers = 1;
   image.samples = VK_SAMPLE_COUNT_1_BIT;
   image.tiling = VK_IMAGE_TILING_OPTIMAL;
   image.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
   image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (ops->create_image(device, &image, NULL, &out->image) != VK_SUCCESS)
      goto fail;
   memset(&import, 0, sizeof(import));
   import.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID;
   import.buffer = buffer;
   memset(&dedicated, 0, sizeof(dedicated));
   dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
   dedicated.pNext = &import;
   dedicated.image = out->image;
   memset(&allocation, 0, sizeof(allocation));
   allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   allocation.pNext = &dedicated;
   allocation.allocationSize = properties.allocationSize;
   allocation.memoryTypeIndex = i;
   if (ops->allocate(device, &allocation, NULL, &out->memory) != VK_SUCCESS
         || ops->bind(device, out->image, out->memory, 0) != VK_SUCCESS)
      goto fail;
   memset(&conversion, 0, sizeof(conversion));
   conversion.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_CREATE_INFO;
   conversion.pNext = &external;
   conversion.format = VK_FORMAT_UNDEFINED;
   conversion.ycbcrModel = model;
   conversion.ycbcrRange = range;
   conversion.components = format.samplerYcbcrConversionComponents;
   conversion.xChromaOffset = format.suggestedXChromaOffset;
   conversion.yChromaOffset = format.suggestedYChromaOffset;
   conversion.chromaFilter = VK_FILTER_NEAREST;
   if (ops->create_conversion(device, &conversion, NULL, &out->conversion)
         != VK_SUCCESS)
      goto fail;
   memset(&conversion_info, 0, sizeof(conversion_info));
   conversion_info.sType = VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO;
   conversion_info.conversion = out->conversion;
   memset(&sampler, 0, sizeof(sampler));
   sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   sampler.pNext = &conversion_info;
   sampler.magFilter = sampler.minFilter = VK_FILTER_NEAREST;
   sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   sampler.addressModeU = sampler.addressModeV = sampler.addressModeW
         = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   if (ops->create_sampler(device, &sampler, NULL, &out->sampler) != VK_SUCCESS)
      goto fail;
   memset(&view, 0, sizeof(view));
   view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.pNext = &conversion_info;
   view.image = out->image;
   view.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view.format = VK_FORMAT_UNDEFINED;
   view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.levelCount = view.subresourceRange.layerCount = 1;
   if (ops->create_view(device, &view, NULL, &out->view) != VK_SUCCESS)
      goto fail;
   out->external_format = format.externalFormat;
   return true;
fail:
   vulkan_android_image_destroy(device, ops, out);
   return false;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_SYNC)
void vulkan_android_sync_destroy(VkDevice device,
      const vulkan_android_sync_ops_t *ops, vulkan_android_sync_t *sync)
{
   if (!sync || !ops || !ops->destroy)
      return;
   if (sync->ready)
      ops->destroy(device, sync->ready, NULL);
   if (sync->done)
      ops->destroy(device, sync->done, NULL);
   memset(sync, 0, sizeof(*sync));
}
bool vulkan_android_sync_create(VkDevice device,
      const vulkan_android_sync_ops_t *ops, vulkan_android_sync_t *out)
{
   VkSemaphoreCreateInfo info;
   VkExportSemaphoreCreateInfo export;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!device || !ops || !ops->create || !ops->destroy || !ops->import_fd
         || !ops->export_fd)
      return false;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
   if (ops->create(device, &info, NULL, &out->ready) != VK_SUCCESS)
      goto fail;
   memset(&export, 0, sizeof(export));
   export.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
   export.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   info.pNext = &export;
   if (ops->create(device, &info, NULL, &out->done) != VK_SUCCESS)
      goto fail;
   return true;
fail:
   vulkan_android_sync_destroy(device, ops, out);
   return false;
}
bool vulkan_android_sync_import(VkDevice device,
      const vulkan_android_sync_ops_t *ops, VkSemaphore ready, int borrowed_fd)
{
   VkImportSemaphoreFdInfoKHR info;
   int fd = -1;
   if (!device || !ops || !ops->import_fd || !ready || borrowed_fd < -1)
      return false;
   if (borrowed_fd >= 0)
   {
      fd = fcntl(borrowed_fd, F_DUPFD_CLOEXEC, 0);
      if (fd < 0)
         return false;
   }
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
   info.semaphore = ready;
   info.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
   info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   info.fd = fd;
   if (ops->import_fd(device, &info) == VK_SUCCESS)
      return true;
   if (fd >= 0)
      close(fd);
   return false;
}
bool vulkan_android_sync_export(VkDevice device,
      const vulkan_android_sync_ops_t *ops, VkSemaphore done, int *owned_fd)
{
   VkSemaphoreGetFdInfoKHR info;
   int fd = -1;
   if (!owned_fd)
      return false;
   *owned_fd = -1;
   if (!device || !ops || !ops->export_fd || !done)
      return false;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
   info.semaphore = done;
   info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
   if (ops->export_fd(device, &info, &fd) != VK_SUCCESS)
   {
      if (fd >= 0)
         close(fd);
      return false;
   }
   if (fd < -1)
      return false;
   *owned_fd = fd;
   return true;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_PIPELINE)
void vulkan_android_pipeline_destroy(VkDevice device,
      const vulkan_android_pipeline_ops_t *ops, vulkan_android_pipeline_t *p)
{
   if (!p || !ops)
      return;
   if (p->pipeline)
      ops->destroy_pipeline(device, p->pipeline, NULL);
   if (p->pool)
      ops->destroy_pool(device, p->pool, NULL);
   if (p->layout)
      ops->destroy_layout(device, p->layout, NULL);
   if (p->set_layout)
      ops->destroy_set_layout(device, p->set_layout, NULL);
   memset(p, 0, sizeof(*p));
}
bool vulkan_android_pipeline_create(VkDevice device,
      const vulkan_android_pipeline_ops_t *ops, VkSampler sampler,
      unsigned sampler_descriptors, unsigned slots, const uint32_t *shader,
      size_t shader_bytes, vulkan_android_pipeline_t *out)
{
   VkDescriptorSetLayoutBinding bindings[2];
   VkDescriptorSetLayoutCreateInfo set_info;
   VkPipelineLayoutCreateInfo layout;
   VkPushConstantRange push;
   VkDescriptorPoolSize sizes[2];
   VkDescriptorPoolCreateInfo pool;
   VkDescriptorSetAllocateInfo sets;
   VkDescriptorSetLayout layouts[32];
   VkShaderModuleCreateInfo module_info;
   VkComputePipelineCreateInfo pipeline;
   VkShaderModule module = VK_NULL_HANDLE;
   VkResult result;
   unsigned i;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!device || !sampler || !sampler_descriptors || !slots || slots > 32
         || sampler_descriptors > UINT32_MAX / slots || !shader
         || ((uintptr_t)shader & 3) || shader_bytes < 20 || shader_bytes % 4
         || shader[0] != 0x07230203 || !ops || !ops->create_set_layout
         || !ops->destroy_set_layout || !ops->create_layout
         || !ops->destroy_layout || !ops->create_pool || !ops->destroy_pool
         || !ops->allocate_sets || !ops->update_sets || !ops->create_shader
         || !ops->destroy_shader || !ops->create_pipeline
         || !ops->destroy_pipeline)
      return false;
   memset(bindings, 0, sizeof(bindings));
   bindings[0].binding = 1;
   bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   bindings[0].descriptorCount = 1;
   bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[0].pImmutableSamplers = &sampler;
   bindings[1].binding = 3;
   bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   bindings[1].descriptorCount = 1;
   bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   memset(&set_info, 0, sizeof(set_info));
   set_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   set_info.bindingCount = 2;
   set_info.pBindings = bindings;
   if (ops->create_set_layout(device, &set_info, NULL, &out->set_layout)
         != VK_SUCCESS)
      goto fail;
   memset(&push, 0, sizeof(push));
   push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   push.size = 80;
   memset(&layout, 0, sizeof(layout));
   layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   layout.setLayoutCount = 1;
   layout.pSetLayouts = &out->set_layout;
   layout.pushConstantRangeCount = 1;
   layout.pPushConstantRanges = &push;
   if (ops->create_layout(device, &layout, NULL, &out->layout) != VK_SUCCESS)
      goto fail;
   memset(sizes, 0, sizeof(sizes));
   sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[0].descriptorCount = sampler_descriptors * slots;
   sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   sizes[1].descriptorCount = slots;
   memset(&pool, 0, sizeof(pool));
   pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool.maxSets = slots;
   pool.poolSizeCount = 2;
   pool.pPoolSizes = sizes;
   if (ops->create_pool(device, &pool, NULL, &out->pool) != VK_SUCCESS)
      goto fail;
   for (i = 0; i < slots; i++)
      layouts[i] = out->set_layout;
   memset(&sets, 0, sizeof(sets));
   sets.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   sets.descriptorPool = out->pool;
   sets.descriptorSetCount = slots;
   sets.pSetLayouts = layouts;
   if (ops->allocate_sets(device, &sets, out->sets) != VK_SUCCESS)
      goto fail;
   memset(&module_info, 0, sizeof(module_info));
   module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   module_info.codeSize = shader_bytes;
   module_info.pCode = shader;
   if (ops->create_shader(device, &module_info, NULL, &module) != VK_SUCCESS)
      goto fail;
   memset(&pipeline, 0, sizeof(pipeline));
   pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
   pipeline.layout = out->layout;
   pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   pipeline.stage.module = module;
   pipeline.stage.pName = "main";
   result = ops->create_pipeline(
         device, VK_NULL_HANDLE, 1, &pipeline, NULL, &out->pipeline);
   ops->destroy_shader(device, module, NULL);
   if (result != VK_SUCCESS)
      goto fail;
   out->count = slots;
   return true;
fail:
   vulkan_android_pipeline_destroy(device, ops, out);
   return false;
}
bool vulkan_android_pipeline_update(VkDevice device,
      const vulkan_android_pipeline_ops_t *ops,
      const vulkan_android_pipeline_t *p, unsigned slot, VkImageView source,
      VkImageView destination)
{
   VkDescriptorImageInfo images[2];
   VkWriteDescriptorSet writes[2];
   unsigned i;
   if (!device || !ops || !ops->update_sets || !p || slot >= p->count
         || p->count > 32 || !p->sets[slot] || !source || !destination)
      return false;
   memset(images, 0, sizeof(images));
   memset(writes, 0, sizeof(writes));
   images[0].imageView = source;
   images[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   images[1].imageView = destination;
   images[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
   for (i = 0; i < 2; i++)
   {
      writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[i].dstSet = p->sets[slot];
      writes[i].dstBinding = i ? 3 : 1;
      writes[i].descriptorCount = 1;
      writes[i].pImageInfo = &images[i];
      writes[i].descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
                                   : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   }
   ops->update_sets(device, 2, writes, 0, NULL);
   return true;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_SUBMIT)
bool vulkan_android_submission_configure(vulkan_android_submission_t *e,
      const android_frame_view_t *source, bool fp16)
{
   unsigned yuv = 0;
   float coefficients[6], hdr[4];
   /* Coded RGBA8 needs no inferred EOTF; linear output does. */
   bool encoded = source && !fp16 && source->pixfmt == IMAGE_PIXFMT_NV12
         && source->color.primaries == 1
         && (!source->color.transfer || source->color.transfer == 2)
         && !source->color.max_cll && !source->color.max_fall
         && !source->color.mastering.present;
   if (!e || !source || e->inflight || e->held_owner || e->broken
         || !source->image.buffer || !source->image.buffer_width
         || !source->image.buffer_height
         || source->image.left >= source->image.right
         || source->image.top >= source->image.bottom
         || source->image.right > source->image.buffer_width
         || source->image.bottom > source->image.buffer_height
         || (!encoded && source->color.transfer != 1 && source->color.transfer != 6
               && source->color.transfer != 13 && source->color.transfer != 14
               && source->color.transfer != 15 && source->color.transfer != 16
               && source->color.transfer != 18)
         || (source->color.primaries != 1 && source->color.primaries != 5
               && source->color.primaries != 6
               && source->color.primaries != 9)
         || ((source->color.primaries == 5 || source->color.primaries == 6)
               && source->color.transfer != 1
               && source->color.transfer != 6 && source->color.transfer != 13)
         || ((source->color.transfer != 16 && source->color.transfer != 18)
               && source->color.primaries == 9)
         || !video_import_color(&yuv, &source->color, coefficients, hdr))
      return false;
   memset(e->header, 0, sizeof(e->header));
   e->header[0] = source->image.right - source->image.left;
   e->header[1] = source->image.bottom - source->image.top;
   e->header[2] = source->image.left;
   e->header[3] = source->image.top;
   e->header[4] = source->image.buffer_width;
   e->header[5] = source->image.buffer_height;
   e->header[6] = source->color.primaries;
   e->header[7] = source->color.transfer;
   if (fp16)
      hdr[3] = -1.0f;
   memcpy(e->header + 16, hdr, sizeof(hdr));
   e->source = *source;
   return true;
}
int vulkan_android_submission_poll(vulkan_android_submission_t *e)
{
   VkResult status;
   if (!e || e->broken || !e->ops.fence_status)
      return -1;
   if (!e->inflight)
      return 1;
   status = e->ops.fence_status(e->device, e->fence);
   if (status == VK_NOT_READY)
      return 0;
   if (status != VK_SUCCESS)
   {
      e->broken = 1;
      return -1;
   }
   if (e->held_owner)
   {
      int fd;
      bool exported = vulkan_android_sync_export(
            e->device, &e->sync_ops, e->sync.done, &fd);
      if (exported && fd >= 0)
         close(fd);
      if (!android_frame_finish(
                e->held_owner, e->held_slot, e->held_generation, -1))
      {
         e->broken = 1;
         return -1;
      }
      e->held_owner = NULL;
      /* Without consuming the binary signal payload, this entry cannot signal
       * done again. Fence proof permits image return, but not semaphore reuse.
       */
      if (!exported)
      {
         e->inflight = 0;
         e->broken = 1;
         return -1;
      }
   }
   e->inflight = 0;
   return 1;
}
static void vulkan_android_destination_barrier(vulkan_android_submission_t *e,
      VkImage image, VkImageLayout old, VkImageLayout next, bool before)
{
   VkImageMemoryBarrier b;
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.image = image;
   b.oldLayout = old;
   b.newLayout = next;
   b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.srcAccessMask = before ? (old == VK_IMAGE_LAYOUT_UNDEFINED ? 0
                                          : old == VK_IMAGE_LAYOUT_GENERAL
                                          ? (VK_ACCESS_MEMORY_READ_BIT
                                                  | VK_ACCESS_MEMORY_WRITE_BIT)
                                          : VK_ACCESS_SHADER_READ_BIT)
                            : VK_ACCESS_SHADER_WRITE_BIT;
   b.dstAccessMask
         = before ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_SHADER_READ_BIT;
   b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   b.subresourceRange.levelCount = b.subresourceRange.layerCount = 1;
   e->ops.barrier(e->command,
         before ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT
                : VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
         before ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
                : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         0, 0, NULL, 0, NULL, 1, &b);
}
bool vulkan_android_submission_after_device_destroy(
      vulkan_android_submission_t *e)
{
   if (!e)
      return true;
   if (e->held_owner
         && !android_frame_finish(
               e->held_owner, e->held_slot, e->held_generation, -1))
      return false;
   e->held_owner = NULL;
   e->inflight = 0;
   e->broken = 1;
   e->device = VK_NULL_HANDLE;
   e->queue = VK_NULL_HANDLE;
   e->command = VK_NULL_HANDLE;
   e->fence = VK_NULL_HANDLE;
   memset(&e->image, 0, sizeof(e->image));
   memset(&e->pipeline, 0, sizeof(e->pipeline));
   memset(&e->sync, 0, sizeof(e->sync));
   return true;
}
int vulkan_android_submission_present(vulkan_android_submission_t *e,
      const video_hw_frame_t *frame, VkImage destination, VkImageView view,
      VkImageLayout layout)
{
   android_frame_view_t source;
   VkCommandBufferBeginInfo begin;
   VkSubmitInfo submit;
   VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   VkResult result;
   int status, fd;
   if (!e || !frame || !android_frame_callback(frame->abandon) || !destination
         || !view
         || (layout != VK_IMAGE_LAYOUT_UNDEFINED
               && layout != VK_IMAGE_LAYOUT_GENERAL
               && layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
         || !e->device || !e->queue || !e->command || !e->fence
         || !e->image.image || !e->image.view || !e->pipeline.pipeline
         || !e->pipeline.count || !e->sync.ready || !e->sync.done
         || !e->ops.reset_fences || !e->ops.reset_command || !e->ops.begin
         || !e->ops.end || !e->ops.barrier || !e->ops.bind_pipeline
         || !e->ops.bind_sets || !e->ops.push || !e->ops.dispatch
         || !e->ops.submit || e->family >= VK_QUEUE_FAMILY_FOREIGN_EXT)
      return -1;
   status = vulkan_android_submission_poll(e);
   if (status <= 0)
      return status;
   if (!android_frame_claim(frame->owner, frame->done, frame->done_value,
             frame->image, &source))
      return -1;
   if (!android_frame_resolve_color(&source, &frame->color))
      goto refuse;
   if (source.image.buffer != e->source.image.buffer
         || source.image.buffer_width != e->source.image.buffer_width
         || source.image.buffer_height != e->source.image.buffer_height
         || source.image.left != e->source.image.left
         || source.image.top != e->source.image.top
         || source.image.right != e->source.image.right
         || source.image.bottom != e->source.image.bottom
         || source.pixfmt != e->source.pixfmt
         || memcmp(&source.color, &e->source.color, sizeof(source.color)))
      goto refuse;
   if (!vulkan_android_pipeline_update(
             e->device, &e->pipeline_ops, &e->pipeline, 0, e->image.view, view)
         || !vulkan_android_sync_import(
               e->device, &e->sync_ops, e->sync.ready, source.image.ready_fd)
         || e->ops.reset_command(e->command, 0) != VK_SUCCESS)
      goto refuse;
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   if (e->ops.begin(e->command, &begin) != VK_SUCCESS)
      goto refuse;
   vulkan_android_image_barrier(e->command, e->ops.barrier, e->image.image,
         e->family, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, true);
   vulkan_android_destination_barrier(
         e, destination, layout, VK_IMAGE_LAYOUT_GENERAL, true);
   e->ops.bind_pipeline(
         e->command, VK_PIPELINE_BIND_POINT_COMPUTE, e->pipeline.pipeline);
   e->ops.bind_sets(e->command, VK_PIPELINE_BIND_POINT_COMPUTE,
         e->pipeline.layout, 0, 1, e->pipeline.sets, 0, NULL);
   e->ops.push(e->command, e->pipeline.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0,
         sizeof(e->header), e->header);
   e->ops.dispatch(
         e->command, (e->header[0] + 7) / 8, (e->header[1] + 7) / 8, 1);
   vulkan_android_destination_barrier(e, destination, VK_IMAGE_LAYOUT_GENERAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
   vulkan_android_image_barrier(e->command, e->ops.barrier, e->image.image,
         e->family, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, false);
   if (e->ops.end(e->command) != VK_SUCCESS
         || e->ops.reset_fences(e->device, 1, &e->fence) != VK_SUCCESS)
      goto refuse;
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers = &e->command;
   submit.waitSemaphoreCount = 1;
   submit.pWaitSemaphores = &e->sync.ready;
   submit.pWaitDstStageMask = &wait_stage;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores = &e->sync.done;
   e->held_owner = frame->owner;
   e->held_slot = frame->done;
   e->held_generation = frame->done_value;
   e->inflight = 1;
   result = e->ops.submit(
         e->ops.submit_context, e->queue, 1, &submit, e->fence);
   if (result == VK_NOT_READY)
      return 1;
   if (result == VK_TIMEOUT)
   {
      e->held_owner = NULL;
      e->inflight = 0;
      if (!android_frame_unclaim(frame->owner, frame->done, frame->done_value))
      {
         e->broken = 1;
         return -2;
      }
      return 0;
   }
   if (result != VK_SUCCESS)
   {
      e->broken = 1;
      return -2;
   }
   if (vulkan_android_sync_export(e->device, &e->sync_ops, e->sync.done, &fd))
   {
      if (!android_frame_finish(
                e->held_owner, e->held_slot, e->held_generation, fd))
      {
         if (fd >= 0)
            close(fd);
         e->broken = 1;
         return -2;
      }
      e->held_owner = NULL;
   }
   /* An export failure retains the frame until a later fence query proves done.
    */
   return 1;
refuse:
   if (!android_frame_unclaim(frame->owner, frame->done, frame->done_value))
   {
      e->broken = 1;
      return -2;
   }
   return -1;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE_ENTRY)
bool vulkan_android_cache_entry_destroy(vulkan_android_cache_entry_t *e)
{
   vulkan_android_submission_t *s;
   if (!e)
      return true;
   s = &e->submission;
   if (s->inflight || s->held_owner)
   {
      vulkan_android_submission_poll(s);
      if (s->inflight || s->held_owner)
         return false;
   }
   if (s->fence)
      e->ops.destroy_fence(s->device, s->fence, NULL);
   if (s->command)
      e->ops.free_commands(s->device, e->command_pool, 1, &s->command);
   vulkan_android_pipeline_destroy(s->device, &s->pipeline_ops, &s->pipeline);
   vulkan_android_sync_destroy(s->device, &s->sync_ops, &s->sync);
   vulkan_android_image_destroy(s->device, &e->image_ops, &s->image);
   memset(e, 0, sizeof(*e));
   return true;
}
bool vulkan_android_cache_entry_create(const vulkan_android_entry_config_t *c,
      const android_frame_view_t *source, bool fp16,
      vulkan_android_cache_entry_t *out)
{
   VkSamplerYcbcrModelConversion model;
   VkSamplerYcbcrRange range;
   VkCommandBufferAllocateInfo command;
   VkFenceCreateInfo fence;
   vulkan_android_submission_t *s;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!c || !source || !c->device || !c->queue || !c->command_pool
         || !c->sampler_descriptors || !c->memory
         || c->family >= VK_QUEUE_FAMILY_FOREIGN_EXT
         || !c->entry.allocate_commands || !c->entry.free_commands
         || !c->entry.create_fence || !c->entry.destroy_fence
         || !c->submit.fence_status || !c->submit.reset_fences
         || !c->submit.reset_command || !c->submit.begin || !c->submit.end
         || !c->submit.barrier || !c->submit.bind_pipeline
         || !c->submit.bind_sets || !c->submit.push || !c->submit.dispatch
         || !c->submit.submit)
      return false;
   switch (source->color.matrix)
   {
   case 1:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709;
      break;
   case 5:
   case 6:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601;
      break;
   case 9:
      model = VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020;
      break;
   default:
      return false;
   }
   if (source->color.range != 1 && source->color.range != 2)
      return false;
   range = source->color.range == 2 ? VK_SAMPLER_YCBCR_RANGE_ITU_FULL
                                    : VK_SAMPLER_YCBCR_RANGE_ITU_NARROW;
   s = &out->submission;
   s->device = c->device;
   s->queue = c->queue;
   s->family = c->family;
   s->pipeline_ops = c->pipeline;
   s->sync_ops = c->sync;
   s->ops = c->submit;
   out->command_pool = c->command_pool;
   out->ops = c->entry;
   out->image_ops = c->image;
   if (!vulkan_android_submission_configure(s, source, fp16))
      goto fail;
   if (!vulkan_android_image_create(c->device, &c->image,
             (struct AHardwareBuffer *)source->image.buffer,
             source->image.buffer_width, source->image.buffer_height, c->memory,
             model, range, &s->image))
      goto fail;
   if (!vulkan_android_pipeline_create(c->device, &c->pipeline,
             s->image.sampler, c->sampler_descriptors, 1,
             fp16 ? vulkan_android_entry_fp16_shader
                  : vulkan_android_entry_rgba8_shader,
             fp16 ? sizeof(vulkan_android_entry_fp16_shader)
                  : sizeof(vulkan_android_entry_rgba8_shader),
             &s->pipeline))
      goto fail;
   if (!vulkan_android_sync_create(c->device, &c->sync, &s->sync))
      goto fail;
   memset(&command, 0, sizeof(command));
   command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   command.commandPool = c->command_pool;
   command.commandBufferCount = 1;
   if (c->entry.allocate_commands(c->device, &command, &s->command)
         != VK_SUCCESS)
      goto fail;
   memset(&fence, 0, sizeof(fence));
   fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
   if (c->entry.create_fence(c->device, &fence, NULL, &s->fence) != VK_SUCCESS)
      goto fail;
   return true;
fail:
   vulkan_android_cache_entry_destroy(out);
   return false;
}
#endif

#if !defined(VULKAN_ANDROID_ONLY) || defined(VULKAN_ANDROID_WITH_CACHE)
vulkan_android_cache_t *vulkan_android_cache_new(
      const vulkan_android_entry_config_t *c, unsigned count, bool fp16)
{
   vulkan_android_cache_t *cache;
   if (!c || !c->memory || !count || count > 32 || !c->device || !c->queue
         || !c->command_pool)
      return NULL;
   cache = (vulkan_android_cache_t *)calloc(1, sizeof(*cache));
   if (!cache)
      return NULL;
   cache->config = *c;
   cache->memory = *c->memory;
   cache->config.memory = &cache->memory;
   cache->count = count;
   cache->fp16 = fp16;
   return cache;
}
static bool vulkan_android_cache_matches(
      const vulkan_android_submission_t *e, const android_frame_view_t *v)
{
   const android_image_view_t *a = &e->source.image, *b = &v->image;
   return a->buffer == b->buffer && a->buffer_width == b->buffer_width
         && a->buffer_height == b->buffer_height && a->left == b->left
         && a->top == b->top && a->right == b->right && a->bottom == b->bottom
         && e->source.pixfmt == v->pixfmt
         && !memcmp(&e->source.color, &v->color, sizeof(v->color));
}
static bool vulkan_android_cache_claim(
      const video_hw_frame_t *frame, android_frame_view_t *view)
{
   if (!frame || !android_frame_callback(frame->abandon)
         || !android_frame_claim(frame->owner, frame->done, frame->done_value,
               frame->image, view))
      return false;
   if (android_frame_resolve_color(view, &frame->color))
      return true;
   android_frame_unclaim(frame->owner, frame->done, frame->done_value);
   return false;
}
int vulkan_android_cache_prepare(
      vulkan_android_cache_t *cache, const video_hw_frame_t *frame)
{
   android_frame_view_t view;
   unsigned i, index;
   int result = 0;
   if (!cache || cache->closed || !vulkan_android_cache_claim(frame, &view))
      return -1;
   for (i = 0; i < cache->count; i++)
      if (cache->occupied[i]
            && vulkan_android_cache_matches(&cache->entry[i].submission, &view))
      {
         result = vulkan_android_submission_poll(&cache->entry[i].submission);
         if (result < 0 && vulkan_android_cache_entry_destroy(&cache->entry[i]))
         {
            cache->occupied[i] = false;
            if (vulkan_android_cache_entry_create(
                      &cache->config, &view, cache->fp16, &cache->entry[i]))
            {
               cache->occupied[i] = true;
               result = 1;
            }
         }
         goto done;
      }
   /* Round-robin eviction only on this cold path, and only after completion. */
   for (i = 0; i < cache->count; i++)
   {
      index = (cache->next + i) % cache->count;
      if (cache->occupied[index]
            && !vulkan_android_cache_entry_destroy(&cache->entry[index]))
         continue;
      cache->occupied[index] = false;
      if (!vulkan_android_cache_entry_create(
                &cache->config, &view, cache->fp16, &cache->entry[index]))
      {
         result = -1;
         goto done;
      }
      cache->occupied[index] = true;
      cache->next = (index + 1) % cache->count;
      result = 1;
      break;
   }
done:
   if (!android_frame_unclaim(frame->owner, frame->done, frame->done_value))
      return -2;
   return result;
}
int vulkan_android_cache_present(vulkan_android_cache_t *cache,
      const video_hw_frame_t *frame, VkImage destination,
      VkImageView image_view, VkImageLayout layout, bool *prepare_needed)
{
   android_frame_view_t view;
   unsigned i;
   if (prepare_needed)
      *prepare_needed = false;
   if (!cache || cache->closed || !vulkan_android_cache_claim(frame, &view))
      return -1;
   for (i = 0; i < cache->count; i++)
      if (cache->occupied[i]
            && vulkan_android_cache_matches(&cache->entry[i].submission, &view))
         break;
   if (!android_frame_unclaim(frame->owner, frame->done, frame->done_value))
      return -2;
   if (i == cache->count)
   {
      if (prepare_needed)
         *prepare_needed = true;
      return 0;
   }
   return vulkan_android_submission_present(
         &cache->entry[i].submission, frame, destination, image_view, layout);
}
int vulkan_android_cache_poll(vulkan_android_cache_t *cache)
{
   unsigned i;
   int result = 1;
   if (!cache || cache->closed)
      return -1;
   for (i = 0; i < cache->count; i++)
      if (cache->occupied[i])
      {
         int status = vulkan_android_submission_poll(&cache->entry[i].submission);
         if (status < result)
            result = status;
      }
   return result;
}
void vulkan_android_cache_close(vulkan_android_cache_t *cache)
{
   if (cache)
      cache->closed = true;
}
bool vulkan_android_cache_free(vulkan_android_cache_t *cache)
{
   unsigned i;
   bool pending = false;
   if (!cache)
      return true;
   if (!cache->closed || cache->deferred)
      return false;
   for (i = 0; i < cache->count; i++)
      if (cache->occupied[i])
      {
         if (vulkan_android_cache_entry_destroy(&cache->entry[i]))
            cache->occupied[i] = false;
         else
            pending = true;
      }
   if (pending)
      return false;
   if (cache->config.destroy_owned_pool)
      cache->config.destroy_owned_pool(
            cache->config.device, cache->config.command_pool, NULL);
   free(cache);
   return true;
}
bool vulkan_android_cache_after_device_destroy(vulkan_android_cache_t *cache)
{
   unsigned i;
   bool complete = true;
   if (!cache)
      return true;
   if (!cache->children_destroyed)
      return false;
   cache->closed = true;
   for (i = 0; i < cache->count; i++)
      if (cache->occupied[i]
            && !vulkan_android_submission_after_device_destroy(
                  &cache->entry[i].submission))
         complete = false;
   return complete;
}

/* Lifecycle-owner list, never accessed by frame or decoder producer threads. */
void vulkan_android_cache_defer(vulkan_android_cache_t *cache)
{
   if (!cache || cache->deferred)
      return;
   cache->closed = true;
   cache->deferred = true;
   cache->retired_next = vulkan_android_retired_caches;
   vulkan_android_retired_caches = cache;
}
bool vulkan_android_cache_device_pending(VkDevice device)
{
   vulkan_android_cache_t *cache = vulkan_android_retired_caches;
   if (!device)
      return false;
   for (; cache; cache = cache->retired_next)
      if (cache->config.device == device)
         return true;
   return false;
}
void vulkan_android_cache_device_collect(VkDevice device)
{
   vulkan_android_cache_t **link = &vulkan_android_retired_caches;
   if (!device)
      return;
   while (*link)
   {
      vulkan_android_cache_t *cache = *link;
      vulkan_android_cache_t *next = cache->retired_next;
      void (*destroy_destination)(VkDevice, void *);
      void *destination;
      if (cache->config.device != device || cache->children_destroyed)
      {
         link = &cache->retired_next;
         continue;
      }
      destroy_destination = cache->config.destroy_deferred_destination;
      destination = cache->config.deferred_destination;
      cache->deferred = false;
      if (!vulkan_android_cache_free(cache))
      {
         cache->deferred = true;
         link = &cache->retired_next;
         continue;
      }
      *link = next;
      if (destroy_destination)
         destroy_destination(device, destination);
   }
}
void vulkan_android_cache_device_destroying(VkDevice device)
{
   vulkan_android_cache_t *cache = vulkan_android_retired_caches;
   if (!device)
      return;
   for (; cache; cache = cache->retired_next)
      if (cache->config.device == device && !cache->children_destroyed)
      {
         unsigned i;
         for (i = 0; i < cache->count; i++)
            if (cache->occupied[i])
            {
               vulkan_android_submission_t *s = &cache->entry[i].submission;
               void *owner = s->held_owner;
               uint64_t slot = s->held_slot, generation = s->held_generation;
               /* Device idle or loss permits child teardown, but external
                * producer memory remains leased until actual device
                * destruction. Do not poll/return it. */
               s->inflight = 0;
               s->held_owner = NULL;
               vulkan_android_cache_entry_destroy(&cache->entry[i]);
               s->held_owner = owner;
               s->held_slot = slot;
               s->held_generation = generation;
            }
         if (cache->config.destroy_owned_pool)
            cache->config.destroy_owned_pool(
                  device, cache->config.command_pool, NULL);
         if (cache->config.destroy_deferred_destination)
            cache->config.destroy_deferred_destination(
                  device, cache->config.deferred_destination);
         cache->children_destroyed = true;
      }
}
void vulkan_android_cache_device_destroyed(VkDevice device)
{
   vulkan_android_cache_t **link = &vulkan_android_retired_caches;
   if (!device)
      return;
   while (*link)
   {
      vulkan_android_cache_t *cache = *link;
      if (cache->config.device != device || !cache->children_destroyed)
      {
         link = &cache->retired_next;
         continue;
      }
      if (!vulkan_android_cache_after_device_destroy(cache))
      {
         link = &cache->retired_next;
         continue;
      }
      *link = cache->retired_next;
      free(cache);
   }
}
#endif

