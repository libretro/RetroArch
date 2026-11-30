/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#include <stdlib.h>

#include "vulkan_encode_hevc.h"
#include "vulkan_encode_hevc_session.h"
#include "vulkan_encode_hevc_submit.h"

/* Every piece builds by default. The tests build a piece at a time
 * around fakes of the others: define VULKAN_ENCODE_HEVC_ONLY and a
 * VULKAN_ENCODE_HEVC_WITH_<piece> per piece wanted, of SESSION, SUBMIT,
 * ENCODER. */

#if !defined(VULKAN_ENCODE_HEVC_ONLY) || defined(VULKAN_ENCODE_HEVC_WITH_ENCODER)
struct vulkan_encode_hevc
{
   const vulkan_encode_hevc_ops_t *ops;
   vulkan_encode_hevc_session_t *session;
   vulkan_encode_pool_t *pool;
   vulkan_encode_hevc_submit_t transaction[VULKAN_ENCODE_POOL_SLOTS];
   vulkan_encode_hevc_resources_t resources[VULKAN_ENCODE_POOL_SLOTS];
   vulkan_encode_packet_t packet[VULKAN_ENCODE_POOL_SLOTS];
   vulkan_encode_hevc_picture_t picture[2];
   const vulkan_encode_hevc_picture_t *previous;
   vulkan_encode_hevc_dpb_t dpb;
   uint64_t last_ready, last_end;
   unsigned fifo[VULKAN_ENCODE_POOL_SLOTS];
   unsigned head, count, initialized, gop, qp;
   bool closing, failed, borrowed;
};
#endif

#if !defined(VULKAN_ENCODE_HEVC_ONLY) || defined(VULKAN_ENCODE_HEVC_WITH_SESSION)
static bool vehes_family(const vulkan_encode_hevc_session_config_t *config,
      const vulkan_encode_hevc_session_ops_t *ops)
{
   struct family_properties
   {
      VkQueueFamilyProperties2 family[64];
      VkQueueFamilyVideoPropertiesKHR video[64];
   } *properties;
   uint32_t count = 0, i;
   bool valid;
   ops->families(config->physical, &count, NULL);
   if (!count || count > 64 || config->family >= count)
      return false;
   properties = (struct family_properties*)calloc(1, sizeof(*properties));
   if (!properties)
      return false;
   for (i = 0; i < count; i++)
   {
      properties->family[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
      properties->family[i].pNext = &properties->video[i];
      properties->video[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR;
      properties->video[i].pNext = NULL;
   }
   ops->families(config->physical, &count, properties->family);
   valid = count <= 64 && config->family < count &&
         properties->family[config->family].queueFamilyProperties.queueCount &&
         (properties->family[config->family].queueFamilyProperties.queueFlags &
               VK_QUEUE_VIDEO_ENCODE_BIT_KHR) &&
         (properties->video[config->family].videoCodecOperations &
               VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR);
   free(properties);
   return valid;
}

static bool vehes_format(const vulkan_encode_hevc_session_config_t *config,
      vulkan_encode_hevc_session_t *s, VkImageUsageFlags usage)
{
   VkPhysicalDeviceVideoFormatInfoKHR info;
   VkVideoFormatPropertiesKHR *formats;
   uint32_t count = 0, i, capacity;
   bool found = false;
   info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_FORMAT_INFO_KHR;
   info.pNext = &s->profiles;
   info.imageUsage = usage;
   if (s->ops->formats(config->physical, &info, &count, NULL) != VK_SUCCESS ||
         !count || count > 64)
      return false;
   formats = (VkVideoFormatPropertiesKHR*)calloc(count, sizeof(*formats));
   if (!formats)
      return false;
   capacity = count;
   for (i = 0; i < count; i++)
   {
      formats[i].sType = VK_STRUCTURE_TYPE_VIDEO_FORMAT_PROPERTIES_KHR;
      formats[i].pNext = NULL;
   }
   if (s->ops->formats(config->physical, &info, &count, formats) == VK_SUCCESS &&
         count <= capacity)
      for (i = 0; i < count; i++)
         if (formats[i].format == s->format &&
             formats[i].imageType == VK_IMAGE_TYPE_2D &&
             formats[i].imageTiling == VK_IMAGE_TILING_OPTIMAL &&
             (formats[i].imageUsageFlags & usage) == usage)
            found = true;
   free(formats);
   return found;
}

static bool vehes_bind(vulkan_encode_hevc_session_t *s,
      VkPhysicalDevice physical)
{
   struct session_memory
   {
      VkVideoSessionMemoryRequirementsKHR requirements[32];
      VkBindVideoSessionMemoryInfoKHR bind[32];
      VkPhysicalDeviceMemoryProperties properties;
   } *memory;
   VkMemoryAllocateInfo allocate;
   uint32_t count = 0, i, j, chosen;
   bool bound = false;
   if (s->ops->requirements(s->device, s->session, &count, NULL) != VK_SUCCESS ||
       count > 32)
      return false;
   if (!count)
      return true;
   memory = (struct session_memory*)calloc(1, sizeof(*memory));
   if (!memory)
      return false;
   for (i = 0; i < count; i++)
   {
      memory->requirements[i].sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_MEMORY_REQUIREMENTS_KHR;
      memory->requirements[i].pNext = NULL;
   }
   s->ops->memory(physical, &memory->properties);
   if (s->ops->requirements(s->device, s->session, &count,
            memory->requirements) != VK_SUCCESS || count > 32 ||
         memory->properties.memoryTypeCount > VK_MAX_MEMORY_TYPES)
      goto done;
   if (!count)
   {
      bound = true;
      goto done;
   }
   for (i = 0; i < count; i++)
   {
      const VkMemoryRequirements *req = &memory->requirements[i].memoryRequirements;
      chosen = VK_MAX_MEMORY_TYPES;
      for (j = 0; j < memory->properties.memoryTypeCount; j++)
      {
         VkMemoryPropertyFlags flags = memory->properties.memoryTypes[j].propertyFlags;
         if (!(req->memoryTypeBits & (1u << j)) ||
               (flags & VK_MEMORY_PROPERTY_PROTECTED_BIT))
            continue;
         if (chosen == VK_MAX_MEMORY_TYPES)
            chosen = j;
         if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
         {
            chosen = j;
            break;
         }
      }
      if (!req->size || chosen == VK_MAX_MEMORY_TYPES)
         goto done;
      allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      allocate.pNext = NULL;
      allocate.allocationSize = req->size;
      allocate.memoryTypeIndex = chosen;
      if (s->ops->allocate(s->device, &allocate, NULL,
               &s->memory[s->memory_count]) != VK_SUCCESS)
         goto done;
      memory->bind[i].sType = VK_STRUCTURE_TYPE_BIND_VIDEO_SESSION_MEMORY_INFO_KHR;
      memory->bind[i].pNext = NULL;
      memory->bind[i].memoryBindIndex = memory->requirements[i].memoryBindIndex;
      memory->bind[i].memory = s->memory[s->memory_count++];
      memory->bind[i].memoryOffset = 0;
      memory->bind[i].memorySize = req->size;
   }
   bound = s->ops->bind(s->device, s->session, count, memory->bind) == VK_SUCCESS;
done:
   free(memory);
   return bound;
}

void vulkan_encode_hevc_session_free(vulkan_encode_hevc_session_t *s)
{
   unsigned i;
   if (!s)
      return;
   if (s->parameters)
      s->ops->destroy_parameters(s->device, s->parameters, NULL);
   if (s->session)
      s->ops->destroy(s->device, s->session, NULL);
   for (i = 0; i < s->memory_count; i++)
      s->ops->free_memory(s->device, s->memory[i], NULL);
   free(s);
}

static bool vehes_params(vulkan_encode_hevc_session_t *s,
      const vulkan_encode_hevc_config_t *video)
{
   vulkan_encode_hevc_config_t aligned;
   unsigned w = s->capabilities.pictureAccessGranularity.width;
   unsigned h = s->capabilities.pictureAccessGranularity.height;
   if (!w || !h || w > 8192 || h > 8192
         || !vulkan_encode_hevc_params(&s->params, video, s->codec.maxLevelIdc))
      return false;
   aligned = *video;
   aligned.width = ((s->params.coded_width + w - 1) / w) * w;
   aligned.height = ((s->params.coded_height + h - 1) / h) * h;
   if (!vulkan_encode_hevc_params(&s->params, &aligned, s->codec.maxLevelIdc))
      return false;
   /* Device padding is coded, but never part of the displayed picture. */
   s->params.sps.flags.conformance_window_flag =
         s->params.coded_width != video->width || s->params.coded_height != video->height;
   s->params.sps.conf_win_right_offset = (s->params.coded_width - video->width) / 2;
   s->params.sps.conf_win_bottom_offset = (s->params.coded_height - video->height) / 2;
   return true;
}

vulkan_encode_hevc_session_t *vulkan_encode_hevc_session_new(
      const vulkan_encode_hevc_session_config_t *config,
      const vulkan_encode_hevc_session_ops_t *ops)
{
   vulkan_encode_hevc_session_t *s;
   VkVideoSessionCreateInfoKHR create;
   VkVideoSessionKHR session;
   VkVideoSessionParametersKHR native_parameters;
   VkVideoSessionParametersCreateInfoKHR parameters;
   VkVideoEncodeH265SessionParametersCreateInfoKHR codec;
   VkVideoEncodeH265SessionParametersAddInfoKHR add;
   VkVideoEncodeH265TransformBlockSizeFlagsKHR transforms =
         VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_4_BIT_KHR |
         VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_8_BIT_KHR |
         VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_16_BIT_KHR;
   if (!config || !config->physical || !config->device || !ops ||
       !ops->families || !ops->memory || !ops->capabilities || !ops->formats ||
       !ops->create || !ops->destroy || !ops->requirements || !ops->bind ||
       !ops->allocate || !ops->free_memory || !ops->parameters ||
       !ops->destroy_parameters || !ops->headers || !vehes_family(config, ops))
      return NULL;
   s = (vulkan_encode_hevc_session_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   if (config->video.ctb_size != 16)
      transforms |= VK_VIDEO_ENCODE_H265_TRANSFORM_BLOCK_SIZE_32_BIT_KHR;
   s->ops = ops;
   s->device = config->device;
   s->codec_profile.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR;
   s->codec_profile.pNext = NULL;
   s->codec_profile.stdProfileIdc = config->video.bit_depth == 10
      ? STD_VIDEO_H265_PROFILE_IDC_MAIN_10 : STD_VIDEO_H265_PROFILE_IDC_MAIN;
   s->profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
   s->profile.pNext = &s->codec_profile;
   s->profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR;
   s->profile.chromaSubsampling = VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
   s->profile.lumaBitDepth = config->video.bit_depth == 10
      ? VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR : VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
   s->profile.chromaBitDepth = s->profile.lumaBitDepth;
   s->format = config->video.bit_depth == 10
      ? VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16
      : VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
   s->profiles.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_LIST_INFO_KHR;
   s->profiles.pNext = NULL;
   s->profiles.profileCount = 1;
   s->profiles.pProfiles = &s->profile;
   s->capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
   s->capabilities.pNext = &s->encode;
   s->encode.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_CAPABILITIES_KHR;
   s->encode.pNext = &s->codec;
   s->codec.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_CAPABILITIES_KHR;
   s->codec.pNext = NULL;
   if (ops->capabilities(config->physical, &s->profile, &s->capabilities) != VK_SUCCESS ||
       !vehes_params(s, &config->video) ||
       s->capabilities.maxDpbSlots < 2 || s->capabilities.maxActiveReferencePictures < 1 ||
       !(s->encode.rateControlModes & VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR) ||
       !s->encode.maxQualityLevels || !s->codec.maxPPictureL0ReferenceCount ||
       !s->codec.maxSliceSegmentCount || !s->codec.maxSubLayerCount ||
       !(s->codec.ctbSizes & (config->video.ctb_size == 64
          ? VK_VIDEO_ENCODE_H265_CTB_SIZE_64_BIT_KHR
          : config->video.ctb_size == 32 ? VK_VIDEO_ENCODE_H265_CTB_SIZE_32_BIT_KHR
          : VK_VIDEO_ENCODE_H265_CTB_SIZE_16_BIT_KHR)) ||
       (s->codec.transformBlockSizes & transforms) != transforms ||
       s->capabilities.stdHeaderVersion.specVersion !=
             VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_SPEC_VERSION ||
       strcmp(s->capabilities.stdHeaderVersion.extensionName,
             VK_STD_VULKAN_VIDEO_CODEC_H265_ENCODE_EXTENSION_NAME) ||
       !s->capabilities.pictureAccessGranularity.width ||
       !s->capabilities.pictureAccessGranularity.height ||
       s->params.coded_width % s->capabilities.pictureAccessGranularity.width ||
       s->params.coded_height % s->capabilities.pictureAccessGranularity.height ||
       s->params.coded_width < s->capabilities.minCodedExtent.width ||
       s->params.coded_height < s->capabilities.minCodedExtent.height ||
       s->params.coded_width > s->capabilities.maxCodedExtent.width ||
       s->params.coded_height > s->capabilities.maxCodedExtent.height ||
       !vehes_format(config, s, VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR) ||
       !vehes_format(config, s, VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR))
      goto fail;
   create.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_CREATE_INFO_KHR;
   create.pNext = NULL;
   create.queueFamilyIndex = config->family;
   create.flags = 0;
   create.pVideoProfile = &s->profile;
   create.pictureFormat = s->format;
   create.maxCodedExtent.width = s->params.coded_width;
   create.maxCodedExtent.height = s->params.coded_height;
   create.referencePictureFormat = s->format;
   create.maxDpbSlots = 2;
   create.maxActiveReferencePictures = 1;
   create.pStdHeaderVersion = &s->capabilities.stdHeaderVersion;
   if (ops->create(s->device, &create, NULL, &session) != VK_SUCCESS)
      goto fail;
   s->session = session;
   if (!vehes_bind(s, config->physical))
      goto fail;
   add.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_ADD_INFO_KHR;
   add.pNext = NULL;
   add.stdVPSCount = 1;
   add.pStdVPSs = &s->params.vps;
   add.stdSPSCount = 1;
   add.pStdSPSs = &s->params.sps;
   add.stdPPSCount = 1;
   add.pStdPPSs = &s->params.pps;
   codec.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_CREATE_INFO_KHR;
   codec.pNext = NULL;
   codec.maxStdVPSCount = 1;
   codec.maxStdSPSCount = 1;
   codec.maxStdPPSCount = 1;
   codec.pParametersAddInfo = &add;
   parameters.sType = VK_STRUCTURE_TYPE_VIDEO_SESSION_PARAMETERS_CREATE_INFO_KHR;
   parameters.pNext = &codec;
   parameters.flags = 0;
   parameters.videoSessionParametersTemplate = VK_NULL_HANDLE;
   parameters.videoSession = s->session;
   if (ops->parameters(s->device, &parameters, NULL, &native_parameters) != VK_SUCCESS)
      goto fail;
   s->parameters = native_parameters;
   return s;
fail:
   vulkan_encode_hevc_session_free(s);
   return NULL;
}

bool vulkan_encode_hevc_session_headers(vulkan_encode_hevc_session_t *s,
      void *data, size_t capacity, size_t *size)
{
   VkVideoEncodeH265SessionParametersGetInfoKHR codec;
   VkVideoEncodeSessionParametersGetInfoKHR info;
   VkVideoEncodeSessionParametersFeedbackInfoKHR feedback;
   size_t required = 0, written;
   if (!s || !size)
      return false;
   *size = 0;
   codec.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_SESSION_PARAMETERS_GET_INFO_KHR;
   codec.pNext = NULL;
   codec.writeStdVPS = VK_TRUE;
   codec.stdVPSId = 0;
   codec.writeStdSPS = VK_TRUE;
   codec.writeStdPPS = VK_TRUE;
   codec.stdSPSId = 0;
   codec.stdPPSId = 0;
   info.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_GET_INFO_KHR;
   info.pNext = &codec;
   info.videoSessionParameters = s->parameters;
   feedback.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_SESSION_PARAMETERS_FEEDBACK_INFO_KHR;
   feedback.pNext = NULL;
   if (s->ops->headers(s->device, &info, &feedback, &required, NULL) != VK_SUCCESS ||
         !required || required > 65536)
      return false;
   *size = required;
   if (!data || capacity < required)
      return false;
   written = required;
   if (s->ops->headers(s->device, &info, &feedback, &written, data) != VK_SUCCESS ||
         !written || written > required)
   {
      *size = 0;
      return false;
   }
   *size = written;
   return true;
}
#endif

#if !defined(VULKAN_ENCODE_HEVC_ONLY) || defined(VULKAN_ENCODE_HEVC_WITH_SUBMIT)
static void vehet_image(VkImageMemoryBarrier2 *barrier, VkImage image,
      VkImageLayout old_layout, VkImageLayout layout,
      VkPipelineStageFlags2 source, VkAccessFlags2 read,
      VkPipelineStageFlags2 destination, VkAccessFlags2 write)
{
   barrier->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
   barrier->pNext = NULL;
   barrier->srcStageMask = source;
   barrier->srcAccessMask = read;
   barrier->dstStageMask = destination;
   barrier->dstAccessMask = write;
   barrier->oldLayout = old_layout;
   barrier->newLayout = layout;
   barrier->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier->image = image;
   barrier->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   barrier->subresourceRange.baseMipLevel = 0;
   barrier->subresourceRange.levelCount = 1;
   barrier->subresourceRange.baseArrayLayer = 0;
   barrier->subresourceRange.layerCount = 1;
}
static void vehet_resource(VkVideoPictureResourceInfoKHR *out,
      const vulkan_encode_hevc_session_t *s, VkImageView view)
{
   out->sType = VK_STRUCTURE_TYPE_VIDEO_PICTURE_RESOURCE_INFO_KHR;
   out->pNext = NULL;
   out->codedOffset.x = out->codedOffset.y = 0;
   out->codedExtent.width = s->params.coded_width;
   out->codedExtent.height = s->params.coded_height;
   out->baseArrayLayer = 0;
   out->imageViewBinding = view;
}
static int vehet_error(vulkan_encode_hevc_submit_t *t, VkResult error, bool uncertain)
{
   t->error = error;
   t->poisoned = uncertain;
   t->gpu_complete = !uncertain;
   return VULKAN_ENCODE_HEVC_ERROR;
}
int vulkan_encode_hevc_submit_start(vulkan_encode_hevc_submit_t *t,
      const vulkan_encode_hevc_session_t *s,
      const vulkan_encode_hevc_submit_ops_t *ops,
      const vulkan_encode_hevc_resources_t *r,
      const vulkan_encode_hevc_picture_t *picture,
      const vulkan_encode_hevc_picture_t *previous,
      unsigned initialized_mask, bool reset)
{
   VkResult result;
   unsigned target, reference, count;
   bool keyframe, initialized;
   if (!t)
      return VULKAN_ENCODE_HEVC_ERROR;
   if (t->active)
      return VULKAN_ENCODE_HEVC_BUSY;
   if (!s || !s->device || !s->session || !s->parameters || !r || !ops || !picture ||
       picture->slot > 1 || initialized_mask > 3 ||
       !ops->reset_command || !ops->begin || !ops->end || !ops->barrier ||
       !ops->reset_query || !ops->begin_query || !ops->end_query ||
       !ops->begin_coding || !ops->control || !ops->encode || !ops->end_coding ||
       !ops->reset_fence || !ops->submit || !ops->status || !ops->feedback ||
       !ops->wait ||
       !r->dpb || !r->mapped || !r->capacity || r->capacity > 64u * 1024u * 1024u ||
       !s->capabilities.minBitstreamBufferSizeAlignment ||
       r->capacity % s->capabilities.minBitstreamBufferSizeAlignment ||
       r->query == UINT32_MAX || !r->queue || !r->command || !r->fence || !r->queries || !r->bitstream ||
       !r->input || !r->input_view || !r->ready || !r->done || r->ready == r->done ||
       !r->ready_value || !r->done_value ||
       !r->dpb->image[0] || !r->dpb->image[1] || !r->dpb->view[0] || !r->dpb->view[1] ||
       r->dpb->image[0] == r->dpb->image[1] || r->dpb->view[0] == r->dpb->view[1] ||
       r->input == r->dpb->image[0] || r->input == r->dpb->image[1] ||
       r->input_view == r->dpb->view[0] || r->input_view == r->dpb->view[1] ||
       picture->header.pRefLists != &picture->lists ||
       picture->header.pShortTermRefPicSet != (picture->position ?
             &picture->reference_set : NULL) ||
       picture->header.flags.short_term_ref_pic_set_sps_flag != !!picture->position ||
       !picture->header.flags.is_reference ||
       picture->position > 65535 ||
       picture->header.PicOrderCntVal != (int32_t)picture->position ||
       picture->header.flags.IrapPicFlag != !picture->position ||
       picture->info.naluSliceSegmentEntryCount != 1 ||
       picture->info.pStdPictureInfo != &picture->header ||
       picture->info.pNaluSliceSegmentEntries != &picture->nalu ||
       picture->nalu.pStdSliceSegmentHeader != &picture->slice ||
       picture->dpb.pStdReferenceInfo != &picture->reference ||
       picture->nalu.constantQp < s->codec.minQp || picture->nalu.constantQp > s->codec.maxQp)
      return VULKAN_ENCODE_HEVC_ERROR;
   target = picture->slot;
   reference = target ^ 1;
   keyframe = picture->header.flags.IrapPicFlag;
   if ((!keyframe && (!previous || previous->slot != reference ||
              previous->dpb.pStdReferenceInfo != &previous->reference ||
              picture->position != previous->position + 1 ||
              !(initialized_mask & (1u << reference)) ||
              picture->lists.RefPicList0[0] != reference)) ||
         (reset && !keyframe))
      return VULKAN_ENCODE_HEVC_ERROR;
   t->session = s;
   t->ops = ops;
   t->resources = r;
   t->packet = NULL;
   t->packet_size = 0;
   t->active = true;
   t->gpu_complete = t->packet_ready = t->poisoned = false;
   t->error = VK_SUCCESS;
   t->completion_status = 0;
   result = ops->reset_command(r->command, 0);
   if (result != VK_SUCCESS)
      return vehet_error(t, result, false);
   t->command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   t->command.pNext = NULL;
   t->command.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   t->command.pInheritanceInfo = NULL;
   result = ops->begin(r->command, &t->command);
   if (result != VK_SUCCESS)
      return vehet_error(t, result, false);
   vehet_image(&t->images[0], r->input, VK_IMAGE_LAYOUT_GENERAL,
         VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR, VK_PIPELINE_STAGE_2_NONE, 0,
         VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR);
   initialized = !!(initialized_mask & (1u << target));
   vehet_image(&t->images[1], r->dpb->image[target], initialized ?
         VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR : VK_IMAGE_LAYOUT_UNDEFINED,
         VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR,
         initialized ? VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR : VK_PIPELINE_STAGE_2_NONE,
         initialized ? VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR | VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR : 0,
         VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR);
   count = 2;
   if (!keyframe)
   {
      vehet_image(&t->images[2], r->dpb->image[reference],
            VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR, VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR,
            VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR,
            VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR, VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR);
      count++;
   }
   t->buffer.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
   t->buffer.pNext = NULL;
   t->buffer.srcStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
   t->buffer.srcAccessMask = VK_ACCESS_2_HOST_READ_BIT;
   t->buffer.dstStageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
   t->buffer.dstAccessMask = VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR;
   t->buffer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   t->buffer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   t->buffer.buffer = r->bitstream;
   t->buffer.offset = 0;
   t->buffer.size = r->capacity;
   t->dependency.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
   t->dependency.pNext = NULL;
   t->dependency.dependencyFlags = 0;
   t->dependency.memoryBarrierCount = 0;
   t->dependency.pMemoryBarriers = NULL;
   t->dependency.bufferMemoryBarrierCount = 1;
   t->dependency.pBufferMemoryBarriers = &t->buffer;
   t->dependency.imageMemoryBarrierCount = count;
   t->dependency.pImageMemoryBarriers = t->images;
   ops->barrier(r->command, &t->dependency);
   ops->reset_query(r->command, r->queries, r->query, 1);
   vehet_resource(&t->encode.srcPictureResource, s, r->input_view);
   vehet_resource(&t->dpb[target], s, r->dpb->view[target]);
   t->bound[0].sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR;
   t->bound[0].pNext = &picture->dpb;
   t->bound[0].slotIndex = -1;
   t->bound[0].pPictureResource = &t->dpb[target];
   if (!keyframe)
   {
      vehet_resource(&t->dpb[reference], s, r->dpb->view[reference]);
      t->bound[1].sType = VK_STRUCTURE_TYPE_VIDEO_REFERENCE_SLOT_INFO_KHR;
      t->bound[1].pNext = &previous->dpb;
      t->bound[1].slotIndex = (int32_t)reference;
      t->bound[1].pPictureResource = &t->dpb[reference];
   }
   t->rate.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_RATE_CONTROL_INFO_KHR;
   t->rate.pNext = reset ? NULL : &picture->remaining;
   t->rate.flags = 0;
   t->rate.rateControlMode = VK_VIDEO_ENCODE_RATE_CONTROL_MODE_DISABLED_BIT_KHR;
   t->rate.layerCount = 0;
   t->rate.pLayers = NULL;
   t->rate.virtualBufferSizeInMs = t->rate.initialVirtualBufferSizeInMs = 0;
   t->begin.sType = VK_STRUCTURE_TYPE_VIDEO_BEGIN_CODING_INFO_KHR;
   t->begin.pNext = reset ? (const void*)&picture->remaining : (const void*)&t->rate;
   t->begin.flags = 0;
   t->begin.videoSession = s->session;
   t->begin.videoSessionParameters = s->parameters;
   t->begin.referenceSlotCount = keyframe ? 1 : 2;
   t->begin.pReferenceSlots = t->bound;
   ops->begin_coding(r->command, &t->begin);
   if (reset)
   {
      t->control.sType = VK_STRUCTURE_TYPE_VIDEO_CODING_CONTROL_INFO_KHR;
      t->control.pNext = &t->rate;
      t->control.flags = VK_VIDEO_CODING_CONTROL_RESET_BIT_KHR |
            VK_VIDEO_CODING_CONTROL_ENCODE_RATE_CONTROL_BIT_KHR;
      ops->control(r->command, &t->control);
   }
   t->bound[0].slotIndex = (int32_t)target;
   t->encode.sType = VK_STRUCTURE_TYPE_VIDEO_ENCODE_INFO_KHR;
   t->encode.pNext = &picture->info;
   t->encode.flags = 0;
   t->encode.dstBuffer = r->bitstream;
   t->encode.dstBufferOffset = 0;
   t->encode.dstBufferRange = r->capacity;
   t->encode.pSetupReferenceSlot = &t->bound[0];
   t->encode.referenceSlotCount = keyframe ? 0 : 1;
   t->encode.pReferenceSlots = keyframe ? NULL : &t->bound[1];
   t->encode.precedingExternallyEncodedBytes = 0;
   ops->begin_query(r->command, r->queries, r->query, 0);
   ops->encode(r->command, &t->encode);
   ops->end_query(r->command, r->queries, r->query);
   t->end.sType = VK_STRUCTURE_TYPE_VIDEO_END_CODING_INFO_KHR;
   t->end.pNext = NULL;
   t->end.flags = 0;
   ops->end_coding(r->command, &t->end);
   vehet_image(&t->images[0], r->input, VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR,
         VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR,
         VK_ACCESS_2_VIDEO_ENCODE_READ_BIT_KHR, VK_PIPELINE_STAGE_2_NONE, 0);
   t->buffer.srcStageMask = VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR;
   t->buffer.srcAccessMask = VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR;
   t->buffer.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
   t->buffer.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
   t->dependency.imageMemoryBarrierCount = 1;
   ops->barrier(r->command, &t->dependency);
   result = ops->end(r->command);
   if (result != VK_SUCCESS)
      return vehet_error(t, result, false);
   result = ops->reset_fence(s->device, 1, &r->fence);
   if (result != VK_SUCCESS)
      return vehet_error(t, result, false);
   t->timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
   t->timeline.pNext = NULL;
   t->timeline.waitSemaphoreValueCount = 1;
   t->timeline.pWaitSemaphoreValues = &r->ready_value;
   t->timeline.signalSemaphoreValueCount = 1;
   t->timeline.pSignalSemaphoreValues = &r->done_value;
   t->wait_stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
   t->submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   t->submit.pNext = &t->timeline;
   t->submit.waitSemaphoreCount = 1;
   t->submit.pWaitSemaphores = &r->ready;
   t->submit.pWaitDstStageMask = &t->wait_stage;
   t->submit.commandBufferCount = 1;
   t->submit.pCommandBuffers = &r->command;
   t->submit.signalSemaphoreCount = 1;
   t->submit.pSignalSemaphores = &r->done;
   result = ops->submit(r->queue, 1, &t->submit, r->fence);
   if (result != VK_SUCCESS)
   {
      /* Queue OOM leaves submitted resources untouched. */
      bool uncertain = result != VK_ERROR_OUT_OF_HOST_MEMORY &&
            result != VK_ERROR_OUT_OF_DEVICE_MEMORY;
      return vehet_error(t, result, uncertain);
   }
   return VULKAN_ENCODE_HEVC_OK;
}
int vulkan_encode_hevc_submit_poll(vulkan_encode_hevc_submit_t *t,
      const void **data, size_t *size)
{
   uint32_t feedback[3];
   VkResult result;
   if (!t || !data || !size)
      return VULKAN_ENCODE_HEVC_ERROR;
   *data = NULL;
   *size = 0;
   if (!t->active || (t->error != VK_SUCCESS && !t->poisoned))
      return VULKAN_ENCODE_HEVC_ERROR;
   if (!t->gpu_complete)
   {
      result = t->ops->status(t->session->device, t->resources->fence);
      if (result == VK_NOT_READY)
         return t->error == VK_SUCCESS ? VULKAN_ENCODE_HEVC_BUSY : VULKAN_ENCODE_HEVC_ERROR;
      if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST)
         return vehet_error(t, result, true);
      t->gpu_complete = true;
      t->poisoned = false;
      if (result == VK_ERROR_DEVICE_LOST)
         return vehet_error(t, result, false);
      if (t->error != VK_SUCCESS)
         return VULKAN_ENCODE_HEVC_ERROR;
   }
   if (!t->packet_ready)
   {
      result = t->ops->feedback(t->session->device, t->resources->queries,
            t->resources->query, 1, sizeof(feedback), feedback, sizeof(feedback),
            VK_QUERY_RESULT_WITH_STATUS_BIT_KHR);
      if (result == VK_NOT_READY)
         return VULKAN_ENCODE_HEVC_BUSY;
      if (result != VK_SUCCESS)
         return vehet_error(t, result, false);
      t->completion_status = (int32_t)feedback[2];
      if (!t->completion_status)
         return VULKAN_ENCODE_HEVC_BUSY;
      if (t->completion_status < 0 || !feedback[1] ||
          feedback[0] > t->resources->capacity ||
          feedback[1] > t->resources->capacity - feedback[0])
         return vehet_error(t, VK_ERROR_UNKNOWN, false);
      t->packet = (const uint8_t*)t->resources->mapped + feedback[0];
      t->packet_size = feedback[1];
      t->packet_ready = true;
   }
   *data = t->packet;
   *size = t->packet_size;
   return VULKAN_ENCODE_HEVC_OK;
}
bool vulkan_encode_hevc_submit_retire(vulkan_encode_hevc_submit_t *t)
{
   if (!t || (t->active && (!t->gpu_complete || t->poisoned)))
      return false;
   t->active = t->packet_ready = false;
   t->session = NULL;
   t->ops = NULL;
   t->resources = NULL;
   t->packet = NULL;
   t->packet_size = 0;
   return true;
}

bool vulkan_encode_hevc_submit_wait(const vulkan_encode_hevc_submit_t *t,
      uint64_t timeout_ns)
{
   if (!t || !t->active || t->gpu_complete)
      return false;
   t->ops->wait(t->session->device, 1, &t->resources->fence, VK_TRUE, timeout_ns);
   return true;
}
#endif

#if !defined(VULKAN_ENCODE_HEVC_ONLY) || defined(VULKAN_ENCODE_HEVC_WITH_ENCODER)

vulkan_encode_hevc_t *vulkan_encode_hevc_open(
      const vulkan_encode_hevc_open_t *c, const vulkan_encode_hevc_ops_t *ops)
{
   vulkan_encode_hevc_t *e;
   vulkan_encode_pool_config_t pool;
   unsigned i;
   if (!c || !ops || !c->queue || !c->gop || c->gop > 65536 || c->qp > 51 ||
       !c->slots || c->slots > VULKAN_ENCODE_POOL_SLOTS ||
       !ops->submit.reset_command || !ops->submit.begin || !ops->submit.end ||
       !ops->submit.barrier || !ops->submit.reset_query || !ops->submit.begin_query ||
       !ops->submit.end_query || !ops->submit.begin_coding || !ops->submit.control ||
       !ops->submit.encode || !ops->submit.end_coding || !ops->submit.reset_fence ||
       !ops->submit.submit || !ops->submit.status || !ops->submit.feedback ||
       !ops->submit.wait)
      return NULL;
   e = (vulkan_encode_hevc_t*)calloc(1, sizeof(*e));
   if (!e)
      return NULL;
   e->ops = ops;
   e->gop = c->gop;
   e->qp = c->qp;
   e->session = vulkan_encode_hevc_session_new(&c->session, &ops->session);
   if (!e->session || (int32_t)c->qp < e->session->codec.minQp ||
       (int32_t)c->qp > e->session->codec.maxQp)
      goto fail;
   pool.profile = &e->session->profile;
   pool.capabilities = &e->session->capabilities;
   pool.physical = c->session.physical;
   pool.device = c->session.device;
   pool.extent.width = e->session->params.coded_width;
   pool.extent.height = e->session->params.coded_height;
   pool.format = e->session->format;
   pool.packet_size = c->packet_size;
   pool.slots = c->slots;
   pool.encode_family = c->session.family;
   pool.producer_family = c->producer_family;
   pool.storage_image_extended_formats = c->storage_image_extended_formats;
   e->pool = vulkan_encode_pool_new(&pool, &ops->pool);
   if (!e->pool)
      goto fail;
   for (i = 0; i < 2; i++)
   {
      e->dpb.image[i] = e->pool->dpb.image[i];
      e->dpb.view[i] = e->pool->dpb.view[i];
   }
   for (i = 0; i < e->pool->count; i++)
   {
      const vulkan_encode_pool_slot_t *slot = &e->pool->slot[i];
      vulkan_encode_hevc_resources_t *r = &e->resources[i];
      r->dpb = &e->dpb;
      r->mapped = slot->output.mapped;
      r->capacity = (size_t)slot->output.size;
      r->queue = c->queue;
      r->command = slot->command;
      r->fence = slot->fence;
      r->queries = e->pool->queries;
      r->query = i;
      r->bitstream = slot->output.buffer;
      r->input = slot->image;
      r->input_view = slot->view;
      r->ready = e->pool->ready;
      r->done = e->pool->done;
   }
   return e;
fail:
   vulkan_encode_pool_free(e->pool);
   vulkan_encode_hevc_session_free(e->session);
   free(e);
   return NULL;
}

const vulkan_encode_pool_t *vulkan_encode_hevc_pool(const vulkan_encode_hevc_t *e)
{
   return e ? e->pool : NULL;
}

bool vulkan_encode_hevc_headers(vulkan_encode_hevc_t *e,
      void *data, size_t capacity, size_t *size)
{
   return e && !e->previous && !e->closing && !e->failed &&
      vulkan_encode_hevc_session_headers(e->session, data, capacity, size);
}

int vulkan_encode_hevc_submit(vulkan_encode_hevc_t *e, unsigned slot,
      uint64_t timestamp, uint64_t duration, uint64_t ready, bool keyframe)
{
   vulkan_encode_hevc_picture_t *picture;
   vulkan_encode_hevc_resources_t *r;
   vulkan_encode_packet_t *packet;
   unsigned target;
   int result;
   if (!e || e->closing || e->failed || slot >= e->pool->count || !duration ||
       timestamp > UINT64_MAX - duration || !ready)
      return VULKAN_ENCODE_ERROR;
   if (e->count == e->pool->count || e->transaction[slot].active)
      return VULKAN_ENCODE_BUSY;
   if (timestamp < e->last_end || ready <= e->last_ready)
      return VULKAN_ENCODE_ERROR;
   target = e->previous ? e->previous->slot ^ 1 : 0;
   picture = &e->picture[target];
   if (!vulkan_encode_hevc_picture(picture, e->previous, target,
            e->gop, e->qp, keyframe))
      return VULKAN_ENCODE_ERROR;
   r = &e->resources[slot];
   r->ready_value = r->done_value = ready;
   result = vulkan_encode_hevc_submit_start(&e->transaction[slot], e->session,
         &e->ops->submit, r, picture, e->previous, e->initialized, !e->previous);
   if (result != VULKAN_ENCODE_HEVC_OK)
   {
      e->failed = true;
      return VULKAN_ENCODE_ERROR;
   }
   e->previous = picture;
   e->initialized |= 1u << target;
   e->fifo[(e->head + e->count) % e->pool->count] = slot;
   e->count++;
   e->last_ready = ready;
   e->last_end = timestamp + duration;
   packet = &e->packet[slot];
   packet->timestamp = timestamp;
   packet->duration = duration;
   packet->slot = slot;
   packet->keyframe = picture->header.flags.IrapPicFlag;
   return VULKAN_ENCODE_OK;
}

int vulkan_encode_hevc_poll(vulkan_encode_hevc_t *e, vulkan_encode_packet_t *packet)
{
   vulkan_encode_packet_t *oldest;
   unsigned slot;
   int result;
   if (!e || !packet || e->failed)
      return VULKAN_ENCODE_ERROR;
   if (!e->count)
      return e->closing ? VULKAN_ENCODE_END : VULKAN_ENCODE_BUSY;
   slot = e->fifo[e->head];
   oldest = &e->packet[slot];
   result = vulkan_encode_hevc_submit_poll(&e->transaction[slot],
         &oldest->data, &oldest->size);
   if (result == VULKAN_ENCODE_HEVC_ERROR)
   {
      e->failed = true;
      return VULKAN_ENCODE_ERROR;
   }
   if (result == VULKAN_ENCODE_HEVC_BUSY)
      return VULKAN_ENCODE_BUSY;
   e->borrowed = true;
   *packet = *oldest;
   return VULKAN_ENCODE_OK;
}

bool vulkan_encode_hevc_wait(vulkan_encode_hevc_t *e, uint64_t timeout_ns)
{
   if (!e || e->failed || e->borrowed || !e->count)
      return false;
   return vulkan_encode_hevc_submit_wait(&e->transaction[e->fifo[e->head]],
         timeout_ns);
}

bool vulkan_encode_hevc_release(vulkan_encode_hevc_t *e)
{
   unsigned slot;
   if (!e || !e->borrowed || !e->count)
      return false;
   slot = e->fifo[e->head];
   if (!vulkan_encode_hevc_submit_retire(&e->transaction[slot]))
      return false;
   e->packet[slot].data = NULL;
   e->packet[slot].size = 0;
   e->count--;
   e->head = (e->head + 1) % e->pool->count;
   e->borrowed = false;
   return true;
}

int vulkan_encode_hevc_finish(vulkan_encode_hevc_t *e)
{
   if (!e || e->failed)
      return VULKAN_ENCODE_ERROR;
   e->closing = true;
   return VULKAN_ENCODE_OK;
}

bool vulkan_encode_hevc_drain(vulkan_encode_hevc_t *e)
{
   unsigned i;
   bool complete = true;
   if (!e)
      return true;
   e->failed = e->closing = true;
   if (e->borrowed)
      return false;
   for (i = 0; i < e->pool->count; i++)
      if (e->transaction[i].active)
      {
         const void *data;
         size_t size;
         vulkan_encode_hevc_submit_poll(&e->transaction[i], &data, &size);
         if (!vulkan_encode_hevc_submit_retire(&e->transaction[i]))
            complete = false;
      }
   if (complete)
      e->head = e->count = 0;
   return complete;
}

bool vulkan_encode_hevc_free(vulkan_encode_hevc_t *e)
{
   unsigned i;
   if (!e)
      return true;
   if (e->count || e->borrowed)
      return false;
   for (i = 0; i < e->pool->count; i++)
      if (e->transaction[i].active)
         return false;
   vulkan_encode_pool_free(e->pool);
   vulkan_encode_hevc_session_free(e->session);
   free(e);
   return true;
}
#endif
