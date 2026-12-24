/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */

/* A core that draws with the GPU, in OpenGL, Vulkan or Metal as
 * SESSION_HW_CONTEXT says (gl, glcore, vulkan, metal; the last built as
 * Objective-C). Its picture is two bands
 * whose colors come from the first letter of the content's name, so
 * session_hw_test.py can tell the consoles' pictures apart, and which way
 * up each is. */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#ifdef HAVE_VULKAN
#define VK_NO_PROTOTYPES
#include <libretro_vulkan.h>
#endif
#ifdef HAVE_METAL
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <libretro_metal.h>
#endif

#define FIXTURE_WIDTH  160
#define FIXTURE_HEIGHT 120

#ifndef APIENTRY
#define APIENTRY
#endif

#define FIXTURE_GL_FRAMEBUFFER      0x8D40
#define FIXTURE_GL_SCISSOR_TEST     0x0C11
#define FIXTURE_GL_COLOR_BUFFER_BIT 0x4000

typedef void (APIENTRY *fixture_gl_clear_t)(unsigned mask);
typedef void (APIENTRY *fixture_gl_clear_color_t)(float r, float g, float b,
      float a);
typedef void (APIENTRY *fixture_gl_rect_t)(int x, int y, int w, int h);
typedef void (APIENTRY *fixture_gl_cap_t)(unsigned cap);
typedef void (APIENTRY *fixture_gl_bind_t)(unsigned target, unsigned name);

static retro_environment_t fixture_environment;
static retro_video_refresh_t fixture_video;
static struct retro_hw_render_callback fixture_hw;
static unsigned fixture_letter;
static unsigned fixture_frames;

static fixture_gl_clear_t fixture_gl_clear;
static fixture_gl_clear_color_t fixture_gl_clear_color;
static fixture_gl_rect_t fixture_gl_scissor;
static fixture_gl_cap_t fixture_gl_enable;
static fixture_gl_cap_t fixture_gl_disable;
static fixture_gl_bind_t fixture_gl_bind_framebuffer;

/* 0xRRGGBB; @band 0 is the upper one */
static unsigned fixture_color(unsigned band)
{
   static const unsigned colors[4] = {
      0xC00000, 0x00C000, 0x0000C0, 0xC0C000 };
   return band ? 0x404040 + (fixture_letter & 3) * 0x101010
               : colors[fixture_letter & 3];
}

static void fixture_gl_band(unsigned band)
{
   unsigned color = fixture_color(band);
   fixture_gl_scissor(0, band ? 0 : FIXTURE_HEIGHT / 2,
         FIXTURE_WIDTH, FIXTURE_HEIGHT / 2);
   fixture_gl_clear_color(((color >> 16) & 0xFF) / 255.0f,
         ((color >> 8) & 0xFF) / 255.0f, (color & 0xFF) / 255.0f, 1.0f);
   fixture_gl_clear(FIXTURE_GL_COLOR_BUFFER_BIT);
}

#ifdef HAVE_VULKAN
#define FIXTURE_VK_SLOTS 32

typedef struct
{
   struct retro_vulkan_image shown;
   VkDeviceMemory memory;
   VkCommandPool pool;
   VkCommandBuffer commands;
} fixture_vk_slot_t;

static const struct retro_hw_render_interface_vulkan *fixture_vk;
static fixture_vk_slot_t fixture_vk_slots[FIXTURE_VK_SLOTS];
static VkBuffer fixture_vk_pixels;
static VkDeviceMemory fixture_vk_pixels_memory;

#define FIXTURE_VK(name) \
   ((PFN_##name)fixture_vk->get_device_proc_addr(fixture_vk->device, #name))

static VkDeviceMemory fixture_vk_memory(const VkMemoryRequirements *needs,
      VkMemoryPropertyFlags flags)
{
   VkPhysicalDeviceMemoryProperties types;
   VkMemoryAllocateInfo info;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   uint32_t i;

   ((PFN_vkGetPhysicalDeviceMemoryProperties)
      fixture_vk->get_instance_proc_addr(fixture_vk->instance,
         "vkGetPhysicalDeviceMemoryProperties"))(fixture_vk->gpu, &types);
   for (i = 0; i < types.memoryTypeCount; i++)
      if (     (needs->memoryTypeBits & (1u << i))
            && (types.memoryTypes[i].propertyFlags & flags) == flags)
         break;
   memset(&info, 0, sizeof(info));
   info.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   info.allocationSize  = needs->size;
   info.memoryTypeIndex = i;
   FIXTURE_VK(vkAllocateMemory)(fixture_vk->device, &info, NULL, &memory);
   return memory;
}

static void fixture_vk_slot_make(fixture_vk_slot_t *slot)
{
   VkImageCreateInfo image;
   VkCommandPoolCreateInfo pool;
   VkCommandBufferAllocateInfo buffer;
   VkMemoryRequirements needs;
   VkImageViewCreateInfo *view = &slot->shown.create_info;

   memset(&image, 0, sizeof(image));
   image.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image.imageType     = VK_IMAGE_TYPE_2D;
   image.format        = VK_FORMAT_R8G8B8A8_UNORM;
   image.extent.width  = FIXTURE_WIDTH;
   image.extent.height = FIXTURE_HEIGHT;
   image.extent.depth  = 1;
   image.mipLevels     = 1;
   image.arrayLayers   = 1;
   image.samples       = VK_SAMPLE_COUNT_1_BIT;
   image.usage         = VK_IMAGE_USAGE_SAMPLED_BIT
      | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   view->sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view->viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   view->format                      = image.format;
   view->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   view->subresourceRange.levelCount = 1;
   view->subresourceRange.layerCount = 1;
   FIXTURE_VK(vkCreateImage)(fixture_vk->device, &image, NULL, &view->image);
   FIXTURE_VK(vkGetImageMemoryRequirements)(fixture_vk->device, view->image,
         &needs);
   slot->memory = fixture_vk_memory(&needs, 0);
   FIXTURE_VK(vkBindImageMemory)(fixture_vk->device, view->image,
         slot->memory, 0);
   FIXTURE_VK(vkCreateImageView)(fixture_vk->device, view, NULL,
         &slot->shown.image_view);
   slot->shown.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

   memset(&pool, 0, sizeof(pool));
   pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool.queueFamilyIndex = fixture_vk->queue_index;
   FIXTURE_VK(vkCreateCommandPool)(fixture_vk->device, &pool, NULL,
         &slot->pool);
   memset(&buffer, 0, sizeof(buffer));
   buffer.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   buffer.commandPool        = slot->pool;
   buffer.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   buffer.commandBufferCount = 1;
   FIXTURE_VK(vkAllocateCommandBuffers)(fixture_vk->device, &buffer,
         &slot->commands);
}

/* SESSION_HW_NEGOTIATE: the core asks for a device of its own making, with
 * create_device2 and nothing older, and with a feature that it then uses:
 * the validation layer knows a device that does not have it. */
static struct retro_hw_render_context_negotiation_interface_vulkan
   fixture_vk_negotiation;
static VkDevice fixture_vk_made;

static const VkApplicationInfo *fixture_vk_application(void)
{
   static VkApplicationInfo info;
   info.sType      = VK_STRUCTURE_TYPE_APPLICATION_INFO;
   info.apiVersion = VK_API_VERSION_1_0;
   return &info;
}

static bool fixture_vk_create_device2(struct retro_vulkan_context *context,
      VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get,
      retro_vulkan_create_device_wrapper_t create, void *opaque)
{
   static const float priority = 1.0f;
   VkPhysicalDeviceFeatures features;
   VkDeviceQueueCreateInfo queue;
   VkDeviceCreateInfo info;

   (void)surface;
   if (!gpu)
      return false;
   memset(&features, 0, sizeof(features));
   features.samplerAnisotropy = VK_TRUE;
   memset(&queue, 0, sizeof(queue));
   queue.sType                = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
   queue.queueCount           = 1;
   queue.pQueuePriorities     = &priority;
   memset(&info, 0, sizeof(info));
   info.sType                 = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
   info.queueCreateInfoCount  = 1;
   info.pQueueCreateInfos     = &queue;
   info.pEnabledFeatures      = &features;
   if (!(context->device = create(gpu, opaque, &info)))
      return false;
   fixture_vk_made            = context->device;
   context->gpu               = gpu;
   ((PFN_vkGetDeviceQueue)get(instance, "vkGetDeviceQueue"))(
         context->device, 0, 0, &context->queue);
   context->presentation_queue              = context->queue;
   context->queue_family_index              = 0;
   context->presentation_queue_family_index = 0;
   return true;
}

/* The device is the one this console believes it made */
static bool fixture_vk_negotiated(void)
{
   VkSamplerCreateInfo info;
   VkSampler sampler = VK_NULL_HANDLE;

   if (!fixture_vk_negotiation.interface_version)
      return true;
   if (fixture_vk_made != fixture_vk->device)
   {
      fprintf(stderr, "[fixture] the device is not the one asked for\n");
      fixture_vk = NULL;
      return false;
   }
   memset(&info, 0, sizeof(info));
   info.sType            = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   info.anisotropyEnable = VK_TRUE;
   info.maxAnisotropy    = 2.0f;
   FIXTURE_VK(vkCreateSampler)(fixture_vk->device, &info, NULL, &sampler);
   FIXTURE_VK(vkDestroySampler)(fixture_vk->device, sampler, NULL);
   return true;
}

static void fixture_vk_reset(void)
{
   VkBufferCreateInfo info;
   VkMemoryRequirements needs;
   unsigned char *pixels = NULL;
   unsigned i;

   if (!fixture_environment(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
            (void*)&fixture_vk) || !fixture_vk_negotiated())
      abort();
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size  = FIXTURE_WIDTH * FIXTURE_HEIGHT * 4;
   info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   FIXTURE_VK(vkCreateBuffer)(fixture_vk->device, &info, NULL,
         &fixture_vk_pixels);
   FIXTURE_VK(vkGetBufferMemoryRequirements)(fixture_vk->device,
         fixture_vk_pixels, &needs);
   fixture_vk_pixels_memory = fixture_vk_memory(&needs,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   FIXTURE_VK(vkBindBufferMemory)(fixture_vk->device, fixture_vk_pixels,
         fixture_vk_pixels_memory, 0);
   FIXTURE_VK(vkMapMemory)(fixture_vk->device, fixture_vk_pixels_memory, 0,
         VK_WHOLE_SIZE, 0, (void**)&pixels);
   for (i = 0; i < FIXTURE_WIDTH * FIXTURE_HEIGHT; i++)
   {
      unsigned color = fixture_color(
            i >= FIXTURE_WIDTH * FIXTURE_HEIGHT / 2);
      pixels[i * 4]     = (unsigned char)(color >> 16);
      pixels[i * 4 + 1] = (unsigned char)(color >> 8);
      pixels[i * 4 + 2] = (unsigned char)color;
      pixels[i * 4 + 3] = 0xFF;
   }
   FIXTURE_VK(vkUnmapMemory)(fixture_vk->device, fixture_vk_pixels_memory);
}

static void fixture_vk_destroy(void)
{
   unsigned i;

   if (!fixture_vk)
      return;
   fixture_vk->lock_queue(fixture_vk->handle);
   FIXTURE_VK(vkDeviceWaitIdle)(fixture_vk->device);
   fixture_vk->unlock_queue(fixture_vk->handle);
   for (i = 0; i < FIXTURE_VK_SLOTS; i++)
   {
      fixture_vk_slot_t *slot = &fixture_vk_slots[i];
      if (!slot->commands)
         continue;
      FIXTURE_VK(vkDestroyCommandPool)(fixture_vk->device, slot->pool, NULL);
      FIXTURE_VK(vkDestroyImageView)(fixture_vk->device,
            slot->shown.image_view, NULL);
      FIXTURE_VK(vkDestroyImage)(fixture_vk->device,
            slot->shown.create_info.image, NULL);
      FIXTURE_VK(vkFreeMemory)(fixture_vk->device, slot->memory, NULL);
   }
   memset(fixture_vk_slots, 0, sizeof(fixture_vk_slots));
   FIXTURE_VK(vkDestroyBuffer)(fixture_vk->device, fixture_vk_pixels, NULL);
   FIXTURE_VK(vkFreeMemory)(fixture_vk->device, fixture_vk_pixels_memory,
         NULL);
   fixture_vk = NULL;
}

static void fixture_vk_barrier(const fixture_vk_slot_t *slot,
      VkImageLayout from, VkImageLayout to, VkAccessFlags src,
      VkAccessFlags dst, VkPipelineStageFlags src_stage,
      VkPipelineStageFlags dst_stage)
{
   VkImageMemoryBarrier barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.srcAccessMask       = src;
   barrier.dstAccessMask       = dst;
   barrier.oldLayout           = from;
   barrier.newLayout           = to;
   barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   barrier.image               = slot->shown.create_info.image;
   barrier.subresourceRange    = slot->shown.create_info.subresourceRange;
   FIXTURE_VK(vkCmdPipelineBarrier)(slot->commands, src_stage, dst_stage, 0,
         0, NULL, 0, NULL, 1, &barrier);
}

static void fixture_vk_draw(void)
{
   uint32_t index          = fixture_vk->get_sync_index(fixture_vk->handle);
   fixture_vk_slot_t *slot = &fixture_vk_slots[index];
   VkCommandBufferBeginInfo begin;
   VkBufferImageCopy region;

   if (!slot->commands)
      fixture_vk_slot_make(slot);
   fixture_vk->wait_sync_index(fixture_vk->handle);
   FIXTURE_VK(vkResetCommandPool)(fixture_vk->device, slot->pool, 0);
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   FIXTURE_VK(vkBeginCommandBuffer)(slot->commands, &begin);
   fixture_vk_barrier(slot, VK_IMAGE_LAYOUT_UNDEFINED,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);
   memset(&region, 0, sizeof(region));
   region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount = 1;
   region.imageExtent.width           = FIXTURE_WIDTH;
   region.imageExtent.height          = FIXTURE_HEIGHT;
   region.imageExtent.depth           = 1;
   FIXTURE_VK(vkCmdCopyBufferToImage)(slot->commands, fixture_vk_pixels,
         slot->shown.create_info.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         1, &region);
   fixture_vk_barrier(slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         slot->shown.image_layout, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   FIXTURE_VK(vkEndCommandBuffer)(slot->commands);
   fixture_vk->set_image(fixture_vk->handle, &slot->shown, 0, NULL,
         VK_QUEUE_FAMILY_IGNORED);
   fixture_vk->set_command_buffers(fixture_vk->handle, 1, &slot->commands);
}
#endif

#ifdef HAVE_METAL
#define FIXTURE_METAL_SLOTS 32

/* Without ARC: each is released by hand */
static const struct retro_hw_render_interface_metal *fixture_metal;
static id<MTLTexture> fixture_metal_slots[FIXTURE_METAL_SLOTS];
static id<MTLBuffer> fixture_metal_pixels;

static void fixture_metal_reset(void)
{
   uint32_t *pixels;
   unsigned i;

   if (     !fixture_environment(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE,
               (void*)&fixture_metal)
         || fixture_metal->interface_type != RETRO_HW_RENDER_INTERFACE_METAL)
      abort();
   fixture_metal_pixels = [(id<MTLDevice>)fixture_metal->device
      newBufferWithLength:FIXTURE_WIDTH * FIXTURE_HEIGHT * 4
                  options:MTLResourceStorageModeShared];
   pixels = (uint32_t*)[fixture_metal_pixels contents];
   for (i = 0; i < FIXTURE_WIDTH * FIXTURE_HEIGHT; i++)
      pixels[i] = 0xFF000000u
         | fixture_color(i >= FIXTURE_WIDTH * FIXTURE_HEIGHT / 2);
}

static void fixture_metal_destroy(void)
{
   unsigned i;

   if (!fixture_metal)
      return;
   fixture_metal->set_texture(fixture_metal->handle, NULL);
   for (i = 0; i < FIXTURE_METAL_SLOTS; i++)
   {
      [fixture_metal_slots[i] release];
      fixture_metal_slots[i] = nil;
   }
   [fixture_metal_pixels release];
   fixture_metal_pixels = nil;
   fixture_metal        = NULL;
}

static void fixture_metal_draw(void)
{
   NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
   unsigned index          = fixture_metal->get_sync_index(
         fixture_metal->handle);
   id<MTLCommandBuffer> commands;
   id<MTLBlitCommandEncoder> blit;

   if (     index >= FIXTURE_METAL_SLOTS
         || !(fixture_metal->get_sync_index_mask(fixture_metal->handle)
            & (1u << index)))
      abort();
   if (!fixture_metal_slots[index])
   {
      MTLTextureDescriptor *info = [MTLTextureDescriptor
         texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
         width:FIXTURE_WIDTH height:FIXTURE_HEIGHT mipmapped:NO];
      info.storageMode           = MTLStorageModePrivate;
      info.usage                 = MTLTextureUsageShaderRead;
      fixture_metal_slots[index] = [(id<MTLDevice>)fixture_metal->device
         newTextureWithDescriptor:info];
   }
   fixture_metal->wait_sync_index(fixture_metal->handle);
   commands = [(id<MTLCommandQueue>)fixture_metal->command_queue
      commandBuffer];
   blit     = [commands blitCommandEncoder];
   [blit copyFromBuffer:fixture_metal_pixels sourceOffset:0
      sourceBytesPerRow:FIXTURE_WIDTH * 4 sourceBytesPerImage:0
      sourceSize:MTLSizeMake(FIXTURE_WIDTH, FIXTURE_HEIGHT, 1)
      toTexture:fixture_metal_slots[index] destinationSlice:0
      destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
   [blit endEncoding];
   [commands commit];
   fixture_metal->set_texture(fixture_metal->handle,
         fixture_metal_slots[index]);
   [pool release];
}
#endif

static void fixture_context_reset(void)
{
#ifdef HAVE_METAL
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_METAL)
   {
      fixture_metal_reset();
      return;
   }
#endif
#ifdef HAVE_VULKAN
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_VULKAN)
   {
      fixture_vk_reset();
      return;
   }
#endif
   fixture_gl_clear       = (fixture_gl_clear_t)
      fixture_hw.get_proc_address("glClear");
   fixture_gl_clear_color = (fixture_gl_clear_color_t)
      fixture_hw.get_proc_address("glClearColor");
   fixture_gl_scissor     = (fixture_gl_rect_t)
      fixture_hw.get_proc_address("glScissor");
   fixture_gl_enable      = (fixture_gl_cap_t)
      fixture_hw.get_proc_address("glEnable");
   fixture_gl_disable     = (fixture_gl_cap_t)
      fixture_hw.get_proc_address("glDisable");
   fixture_gl_bind_framebuffer = (fixture_gl_bind_t)
      fixture_hw.get_proc_address("glBindFramebuffer");
}

static void fixture_context_destroy(void)
{
#ifdef HAVE_METAL
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_METAL)
   {
      fixture_metal_destroy();
      return;
   }
#endif
#ifdef HAVE_VULKAN
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_VULKAN)
   {
      fixture_vk_destroy();
      return;
   }
#endif
   fixture_gl_clear = NULL;
}

static void fixture_present(void)
{
#ifdef HAVE_METAL
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_METAL)
   {
      if (!fixture_metal)
         return;
      fixture_metal_draw();
   }
   else
#endif
#ifdef HAVE_VULKAN
   if (fixture_hw.context_type == RETRO_HW_CONTEXT_VULKAN)
   {
      if (!fixture_vk)
         return;
      fixture_vk_draw();
   }
   else
#endif
   {
      if (!fixture_gl_clear)
         return;
      fixture_gl_bind_framebuffer(FIXTURE_GL_FRAMEBUFFER,
            (unsigned)fixture_hw.get_current_framebuffer());
      fixture_gl_enable(FIXTURE_GL_SCISSOR_TEST);
      fixture_gl_band(0);
      fixture_gl_band(1);
      fixture_gl_disable(FIXTURE_GL_SCISSOR_TEST);
      fixture_gl_bind_framebuffer(FIXTURE_GL_FRAMEBUFFER, 0);
   }
   fixture_video(RETRO_HW_FRAME_BUFFER_VALID, FIXTURE_WIDTH, FIXTURE_HEIGHT,
         0);
}

void retro_set_environment(retro_environment_t cb) { fixture_environment = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { fixture_video = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { (void)cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { (void)cb; }
void retro_set_input_poll(retro_input_poll_t cb) { (void)cb; }
void retro_set_input_state(retro_input_state_t cb) { (void)cb; }
void retro_init(void) { }
void retro_deinit(void) { }
unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "Session HW fixture";
   info->library_version  = "1";
   info->valid_extensions = "bin";
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width   = FIXTURE_WIDTH;
   info->geometry.max_width    = FIXTURE_WIDTH;
   info->geometry.base_height  = FIXTURE_HEIGHT;
   info->geometry.max_height   = FIXTURE_HEIGHT;
   info->geometry.aspect_ratio = 4.0f / 3.0f;
   info->timing.fps            = 60.0;
   info->timing.sample_rate    = 48000.0;
}

bool retro_load_game(const struct retro_game_info *game)
{
   const char *context = getenv("SESSION_HW_CONTEXT");
   const char *name    = game->path;
   const char *c;
   enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;

   for (c = game->path; *c; c++)
      if (*c == '/' || *c == '\\')
         name = c + 1;
   /* through the C library's tables: a console of a library copy of its
    * own is loaded by one thread and runs on another */
   if (!isalpha((unsigned char)*name))
      return false;
   fixture_letter = (unsigned)(toupper((unsigned char)*name) - 'A');

   memset(&fixture_hw, 0, sizeof(fixture_hw));
   fixture_hw.context_reset      = fixture_context_reset;
   fixture_hw.context_destroy    = fixture_context_destroy;
   fixture_hw.bottom_left_origin = true;
#ifdef HAVE_METAL
   if (context && !strcmp(context, "metal"))
      fixture_hw.context_type       = RETRO_HW_CONTEXT_METAL;
   else
#endif
   if (context && !strcmp(context, "vulkan"))
   {
      fixture_hw.context_type       = RETRO_HW_CONTEXT_VULKAN;
      fixture_hw.version_major      = VK_MAKE_VERSION(1, 0, 18);
      fixture_hw.bottom_left_origin = false;
   }
   else if (context && !strcmp(context, "glcore"))
   {
      fixture_hw.context_type  = RETRO_HW_CONTEXT_OPENGL_CORE;
      fixture_hw.version_major = 3;
      fixture_hw.version_minor = 2;
      fixture_hw.depth         = true;
      fixture_hw.stencil       = true;
   }
   else
   {
      fixture_hw.context_type = RETRO_HW_CONTEXT_OPENGL;
      fixture_hw.depth        = true;
   }
#ifdef HAVE_VULKAN
   if (     fixture_hw.context_type == RETRO_HW_CONTEXT_VULKAN
         && getenv("SESSION_HW_NEGOTIATE"))
   {
      fixture_vk_negotiation.interface_type       =
         RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN;
      fixture_vk_negotiation.interface_version    = 2;
      fixture_vk_negotiation.get_application_info = fixture_vk_application;
      fixture_vk_negotiation.create_device2       = fixture_vk_create_device2;
      if (     !fixture_environment(RETRO_ENVIRONMENT_SET_HW_RENDER,
                  &fixture_hw)
            || !fixture_environment(
                  RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE,
                  &fixture_vk_negotiation))
         return false;
   }
#endif
   return fixture_environment(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)
      && fixture_environment(RETRO_ENVIRONMENT_SET_HW_RENDER, &fixture_hw);
}

/* One console repeats every other frame, one presents twice in a run as a
 * loading screen does. */
void retro_run(void)
{
   fixture_frames++;
   if (fixture_letter == 1 && (fixture_frames & 1))
      fixture_video(NULL, FIXTURE_WIDTH, FIXTURE_HEIGHT, 0);
   else
      fixture_present();
   if (fixture_letter == 2 && !(fixture_frames % 5))
      fixture_present();
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
      size_t count) { (void)type; (void)info; (void)count; return false; }
void retro_unload_game(void) { }
void retro_reset(void) { }
size_t retro_serialize_size(void) { return 0; }
bool retro_serialize(void *data, size_t size)
{ (void)data; (void)size; return false; }
bool retro_unserialize(const void *data, size_t size)
{ (void)data; (void)size; return false; }
void retro_cheat_reset(void) { }
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{ (void)index; (void)enabled; (void)code; }
unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
void *retro_get_memory_data(unsigned id) { (void)id; return NULL; }
size_t retro_get_memory_size(unsigned id) { (void)id; return 0; }
void retro_set_controller_port_device(unsigned port, unsigned device)
{ (void)port; (void)device; }
