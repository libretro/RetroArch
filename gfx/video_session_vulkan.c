/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <string.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <retro_miscellaneous.h>

#include "../core_instance.h"

#if defined(HAVE_VULKAN) && defined(CORE_INSTANCE_HAVE_CONSOLES)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <libretro_vulkan.h>

#include "video_session_vulkan.h"

#include "video_driver.h"
#include "../verbosity.h"

#define SESSION_VK_SYNC      32 /* get_sync_index_mask's bits */
#define SESSION_VK_COMMANDS  16 /* that a console hands over for a frame */
#define SESSION_VK_WAITS     8  /* semaphores, likewise */
#define SESSION_VK_NO_FAMILY VK_QUEUE_FAMILY_IGNORED

typedef struct
{
   struct retro_hw_render_interface_vulkan iface;
   const struct retro_vulkan_image *image;
   VkSemaphore waits[SESSION_VK_WAITS];
   VkCommandBuffer commands[SESSION_VK_COMMANDS];
   VkSemaphore signal;
   uint32_t wait_count;
   uint32_t command_count;
   uint32_t family;           /* that owns the image */
   unsigned console;
   bool staged;               /* it has presented since the last compose */
   bool waited;               /* with semaphores: its image changes family */
} session_vk_console_t;

typedef struct
{
   PFN_vkGetPhysicalDeviceMemoryProperties get_memory_properties;
   PFN_vkCreateCommandPool create_command_pool;
   PFN_vkDestroyCommandPool destroy_command_pool;
   PFN_vkAllocateCommandBuffers allocate_command_buffers;
   PFN_vkBeginCommandBuffer begin_command_buffer;
   PFN_vkEndCommandBuffer end_command_buffer;
   PFN_vkCreateFence create_fence;
   PFN_vkDestroyFence destroy_fence;
   PFN_vkResetFences reset_fences;
   PFN_vkWaitForFences wait_for_fences;
   PFN_vkCreateImage create_image;
   PFN_vkDestroyImage destroy_image;
   PFN_vkGetImageMemoryRequirements get_image_memory_requirements;
   PFN_vkAllocateMemory allocate_memory;
   PFN_vkFreeMemory free_memory;
   PFN_vkBindImageMemory bind_image_memory;
   PFN_vkCreateImageView create_image_view;
   PFN_vkDestroyImageView destroy_image_view;
   PFN_vkCmdPipelineBarrier cmd_pipeline_barrier;
   PFN_vkCmdClearColorImage cmd_clear_color_image;
   PFN_vkCmdCopyImage cmd_copy_image;
   PFN_vkCmdBlitImage cmd_blit_image;
   PFN_vkQueueSubmit queue_submit;
   PFN_vkQueueWaitIdle queue_wait_idle;
   PFN_vkDeviceWaitIdle device_wait_idle;
} session_vk_entries_t;

typedef struct
{
   session_vk_entries_t vk;
   struct retro_hw_render_interface_vulkan driver;
   session_vk_console_t consoles[VIDEO_SESSION_CONSOLES];
   struct retro_vulkan_image frame;     /* what the driver is handed */
   VkDeviceMemory memory;
   VkCommandPool pool;
   VkCommandBuffer commands[SESSION_VK_SYNC];
   VkFence fences[SESSION_VK_SYNC];
   bool in_use[SESSION_VK_SYNC];        /* submitted with its fence */
   unsigned dims;                       /* the frame's, packed */
   bool ready;                          /* pool, buffers and fences made */
} session_vk_t;

static session_vk_t session_vk;

static bool session_vk_init(void);

static void session_vk_submit(const VkSubmitInfo *submit)
{
   if (     submit->commandBufferCount
         || submit->waitSemaphoreCount
         || submit->signalSemaphoreCount)
      session_vk.vk.queue_submit(session_vk.driver.queue, 1, submit,
            VK_NULL_HANDLE);
}

/* A console handed over a frame: it goes to the GPU now, as it would from
 * the driver's frame(). The core may wait for the device next and destroy
 * what the frame drew with. */
void video_session_vulkan_staged(unsigned console)
{
   session_vk_console_t *c = &session_vk.consoles[console];
   VkPipelineStageFlags stages[SESSION_VK_WAITS];
   VkSubmitInfo submit;
   uint32_t i;

   if (!session_vk_init())
      return;
   memset(&submit, 0, sizeof(submit));
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = c->command_count;
   submit.pCommandBuffers    = c->commands;
   /* with command buffers, semaphores are ignored */
   if (!c->command_count && c->wait_count)
   {
      submit.waitSemaphoreCount = c->wait_count;
      submit.pWaitSemaphores    = c->waits;
      submit.pWaitDstStageMask  = stages;
      for (i = 0; i < c->wait_count; i++)
         stages[i] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
      c->waited              = true;
   }
   session_vk.driver.lock_queue(session_vk.driver.handle);
   session_vk_submit(&submit);
   session_vk.driver.unlock_queue(session_vk.driver.handle);
   c->wait_count    = 0;
   c->command_count = 0;
   c->staged        = true;
}

/* A console that draws again before the frame it handed over was composed,
 * as a loading screen does: the driver would have moved on to another sync
 * index, but this one is still the same, so what it covers is waited for. */
static void session_vk_flush(session_vk_console_t *c)
{
   VkSubmitInfo submit;

   if (!c->staged)
      return;
   c->staged = false;
   memset(&submit, 0, sizeof(submit));
   submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   if (c->signal != VK_NULL_HANDLE)
   {
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores    = &c->signal;
   }
   session_vk.driver.lock_queue(session_vk.driver.handle);
   session_vk_submit(&submit);
   session_vk.vk.queue_wait_idle(session_vk.driver.queue);
   session_vk.driver.unlock_queue(session_vk.driver.handle);
   c->signal = VK_NULL_HANDLE;
}

/* What the compose of this index submitted, and what the consoles did
 * before it. The driver's own wait does not cover it when its thread
 * dropped the frame unseen. */
static void session_vk_index_wait(uint32_t index)
{
   if (!session_vk.in_use[index])
      return;
   session_vk.vk.wait_for_fences(session_vk.driver.device, 1,
         &session_vk.fences[index], VK_TRUE, UINT64_MAX);
   session_vk.vk.reset_fences(session_vk.driver.device, 1,
         &session_vk.fences[index]);
   session_vk.in_use[index] = false;
}

/* What a console is handed */

static void session_vk_set_image(void *handle,
      const struct retro_vulkan_image *image, uint32_t num_semaphores,
      const VkSemaphore *semaphores, uint32_t src_queue_family)
{
   session_vk_console_t *c = (session_vk_console_t*)handle;
   uint32_t i;

   session_vk_flush(c);
   if (num_semaphores > SESSION_VK_WAITS)
   {
      RARCH_ERR("[Session] Console %u hands over %u semaphores, past %u.\n",
            c->console + 1, (unsigned)num_semaphores,
            (unsigned)SESSION_VK_WAITS);
      num_semaphores = SESSION_VK_WAITS;
   }
   c->image      = image;
   c->family     = src_queue_family;
   c->wait_count = num_semaphores;
   for (i = 0; i < num_semaphores; i++)
      c->waits[i] = semaphores[i];
}

static void session_vk_set_command_buffers(void *handle, uint32_t num_cmd,
      const VkCommandBuffer *cmd)
{
   session_vk_console_t *c = (session_vk_console_t*)handle;
   uint32_t i;

   session_vk_flush(c);
   if (num_cmd > SESSION_VK_COMMANDS)
   {
      RARCH_ERR("[Session] Console %u hands over %u command buffers,"
            " past %u.\n", c->console + 1, (unsigned)num_cmd,
            (unsigned)SESSION_VK_COMMANDS);
      num_cmd = SESSION_VK_COMMANDS;
   }
   c->command_count = num_cmd;
   for (i = 0; i < num_cmd; i++)
      c->commands[i] = cmd[i];
}

static void session_vk_set_signal_semaphore(void *handle,
      VkSemaphore semaphore)
{
   ((session_vk_console_t*)handle)->signal = semaphore;
}

static uint32_t session_vk_get_sync_index(void *handle)
{
   session_vk_flush((session_vk_console_t*)handle);
   return session_vk.driver.get_sync_index(session_vk.driver.handle);
}

static uint32_t session_vk_get_sync_index_mask(void *handle)
{
   (void)handle;
   return session_vk.driver.get_sync_index_mask(session_vk.driver.handle);
}

static void session_vk_wait_sync_index(void *handle)
{
   session_vk_flush((session_vk_console_t*)handle);
   session_vk.driver.wait_sync_index(session_vk.driver.handle);
   session_vk_index_wait(session_vk.driver.get_sync_index(
            session_vk.driver.handle) % SESSION_VK_SYNC);
}

static void session_vk_lock_queue(void *handle)
{
   (void)handle;
   session_vk.driver.lock_queue(session_vk.driver.handle);
}

static void session_vk_unlock_queue(void *handle)
{
   (void)handle;
   session_vk.driver.unlock_queue(session_vk.driver.handle);
}

void video_session_vulkan_refresh(
      const struct retro_hw_render_interface *driver)
{
   unsigned k;

   if (!driver || driver->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN)
      return;
   memcpy(&session_vk.driver, driver, sizeof(session_vk.driver));
   for (k = 0; k < VIDEO_SESSION_CONSOLES; k++)
   {
      session_vk_console_t *c = &session_vk.consoles[k];
      struct retro_hw_render_interface_vulkan iface;

      memcpy(&iface, driver, sizeof(iface));
      iface.handle               = c;
      iface.set_image            = session_vk_set_image;
      iface.set_command_buffers  = session_vk_set_command_buffers;
      iface.set_signal_semaphore = session_vk_set_signal_semaphore;
      iface.get_sync_index       = session_vk_get_sync_index;
      iface.get_sync_index_mask  = session_vk_get_sync_index_mask;
      iface.wait_sync_index      = session_vk_wait_sync_index;
      iface.lock_queue           = session_vk_lock_queue;
      iface.unlock_queue         = session_vk_unlock_queue;
      c->console                 = k;
      /* a core's own threads may be reading it */
      if (memcmp(&iface, &c->iface, sizeof(iface)))
         memcpy(&c->iface, &iface, sizeof(iface));
   }
}

const struct retro_hw_render_interface *video_session_vulkan_interface(
      unsigned console, const struct retro_hw_render_interface *driver)
{
   if (     !driver
         || driver->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN
         || console >= VIDEO_SESSION_CONSOLES)
      return NULL;
   video_session_vulkan_refresh(driver);
   return (const struct retro_hw_render_interface*)
      &session_vk.consoles[console].iface;
}

/* A console's negotiation. What it asks to have made is there already:
 * console 0 is the same core, on the same GPU with the same options, and
 * its request made the device. */

static VkInstance session_vk_adopt_instance(void *opaque,
      const VkInstanceCreateInfo *info)
{
   (void)info;
   return ((const struct retro_hw_render_interface_vulkan*)opaque)->instance;
}

static VkDevice session_vk_adopt_device(VkPhysicalDevice gpu, void *opaque,
      const VkDeviceCreateInfo *info)
{
   const struct retro_hw_render_interface_vulkan *drv =
      (const struct retro_hw_render_interface_vulkan*)opaque;
   (void)info;
   return gpu == drv->gpu ? drv->device : VK_NULL_HANDLE;
}

bool video_session_vulkan_adoptable(
      const struct retro_hw_render_context_negotiation_interface *iface)
{
   const struct retro_hw_render_context_negotiation_interface_vulkan *vk =
      (const struct retro_hw_render_context_negotiation_interface_vulkan*)
      iface;

   if (     iface->interface_type
            != RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN
         || !iface->interface_version)
      return false;
   /* the first version's create_device makes the device itself */
   return !vk->create_device
      || (iface->interface_version >= 2 && vk->create_device2);
}

bool video_session_vulkan_adopt(
      const struct retro_hw_render_context_negotiation_interface *iface,
      const struct retro_hw_render_interface *drv)
{
   const struct retro_hw_render_context_negotiation_interface_vulkan *vk =
      (const struct retro_hw_render_context_negotiation_interface_vulkan*)
      iface;
   const struct retro_hw_render_interface_vulkan *to =
      (const struct retro_hw_render_interface_vulkan*)drv;
   struct retro_vulkan_context context;

   if (     !drv || drv->interface_type != RETRO_HW_RENDER_INTERFACE_VULKAN
         || !video_session_vulkan_adoptable(iface))
      return false;
   if (vk->interface_version < 2)
      return true;
   if (vk->create_instance)
   {
      const VkApplicationInfo *app = vk->get_application_info
         ? vk->get_application_info() : NULL;
      if (vk->create_instance(to->get_instance_proc_addr, app,
               session_vk_adopt_instance, (void*)to) != to->instance)
         return false;
   }
   if (!vk->create_device2)
      return true;
   memset(&context, 0, sizeof(context));
   return vk->create_device2(&context, to->instance, to->gpu,
         VK_NULL_HANDLE, to->get_instance_proc_addr,
         session_vk_adopt_device, (void*)to)
      && context.device == to->device;
}

/* The compositor's own */

static bool session_vk_load(void)
{
   session_vk_entries_t *vk = &session_vk.vk;
   PFN_vkGetDeviceProcAddr get = session_vk.driver.get_device_proc_addr;
   VkDevice device             = session_vk.driver.device;

   vk->get_memory_properties = (PFN_vkGetPhysicalDeviceMemoryProperties)
      session_vk.driver.get_instance_proc_addr(session_vk.driver.instance,
            "vkGetPhysicalDeviceMemoryProperties");
   if (!vk->get_memory_properties)
      return false;
#define SESSION_VK_ENTRY(member, name) \
   if (!(vk->member = (PFN_##name)get(device, #name))) \
      return false
   SESSION_VK_ENTRY(create_command_pool, vkCreateCommandPool);
   SESSION_VK_ENTRY(destroy_command_pool, vkDestroyCommandPool);
   SESSION_VK_ENTRY(allocate_command_buffers, vkAllocateCommandBuffers);
   SESSION_VK_ENTRY(begin_command_buffer, vkBeginCommandBuffer);
   SESSION_VK_ENTRY(end_command_buffer, vkEndCommandBuffer);
   SESSION_VK_ENTRY(create_fence, vkCreateFence);
   SESSION_VK_ENTRY(destroy_fence, vkDestroyFence);
   SESSION_VK_ENTRY(reset_fences, vkResetFences);
   SESSION_VK_ENTRY(wait_for_fences, vkWaitForFences);
   SESSION_VK_ENTRY(create_image, vkCreateImage);
   SESSION_VK_ENTRY(destroy_image, vkDestroyImage);
   SESSION_VK_ENTRY(get_image_memory_requirements, vkGetImageMemoryRequirements);
   SESSION_VK_ENTRY(allocate_memory, vkAllocateMemory);
   SESSION_VK_ENTRY(free_memory, vkFreeMemory);
   SESSION_VK_ENTRY(bind_image_memory, vkBindImageMemory);
   SESSION_VK_ENTRY(create_image_view, vkCreateImageView);
   SESSION_VK_ENTRY(destroy_image_view, vkDestroyImageView);
   SESSION_VK_ENTRY(cmd_pipeline_barrier, vkCmdPipelineBarrier);
   SESSION_VK_ENTRY(cmd_clear_color_image, vkCmdClearColorImage);
   SESSION_VK_ENTRY(cmd_copy_image, vkCmdCopyImage);
   SESSION_VK_ENTRY(cmd_blit_image, vkCmdBlitImage);
   SESSION_VK_ENTRY(queue_submit, vkQueueSubmit);
   SESSION_VK_ENTRY(queue_wait_idle, vkQueueWaitIdle);
   SESSION_VK_ENTRY(device_wait_idle, vkDeviceWaitIdle);
#undef SESSION_VK_ENTRY
   return true;
}

/* With the queue lock held */
static void session_vk_frame_free(void)
{
   const session_vk_entries_t *vk = &session_vk.vk;
   VkDevice device                = session_vk.driver.device;

   if (session_vk.frame.image_view)
      vk->destroy_image_view(device, session_vk.frame.image_view, NULL);
   if (session_vk.frame.create_info.image)
      vk->destroy_image(device, session_vk.frame.create_info.image, NULL);
   if (session_vk.memory)
      vk->free_memory(device, session_vk.memory, NULL);
   memset(&session_vk.frame, 0, sizeof(session_vk.frame));
   session_vk.memory = VK_NULL_HANDLE;
   session_vk.dims   = 0;
}

void video_session_vulkan_drop(unsigned console)
{
   session_vk_console_t *c = &session_vk.consoles[console];

   c->image         = NULL;
   c->staged        = false;
   c->waited        = false;
   c->signal        = VK_NULL_HANDLE;
   c->wait_count    = 0;
   c->command_count = 0;
}

void video_session_vulkan_free(void)
{
   const session_vk_entries_t *vk = &session_vk.vk;
   VkDevice device                = session_vk.driver.device;
   unsigned i;

   if (vk->device_wait_idle)
   {
      session_vk.driver.lock_queue(session_vk.driver.handle);
      vk->device_wait_idle(device);
      session_vk_frame_free();
      for (i = 0; i < SESSION_VK_SYNC; i++)
         if (session_vk.fences[i])
            vk->destroy_fence(device, session_vk.fences[i], NULL);
      if (session_vk.pool)
         vk->destroy_command_pool(device, session_vk.pool, NULL);
      session_vk.driver.unlock_queue(session_vk.driver.handle);
   }
   /* The interfaces stay as they are: console 0 has its context_destroy
    * yet to come, and calls through its own there. */
   memset(&session_vk.vk, 0, sizeof(session_vk.vk));
   memset(session_vk.commands, 0, sizeof(session_vk.commands));
   memset(session_vk.fences, 0, sizeof(session_vk.fences));
   memset(session_vk.in_use, 0, sizeof(session_vk.in_use));
   session_vk.pool  = VK_NULL_HANDLE;
   session_vk.ready = false;
   for (i = 0; i < VIDEO_SESSION_CONSOLES; i++)
      video_session_vulkan_drop(i);
}

static bool session_vk_init(void)
{
   session_vk_entries_t *vk = &session_vk.vk;
   VkDevice device          = session_vk.driver.device;
   VkCommandPoolCreateInfo pool;
   VkCommandBufferAllocateInfo buffers;
   unsigned i;

   if (session_vk.ready)
      return true;
   if (!device || !session_vk_load())
   {
      memset(vk, 0, sizeof(*vk));
      return false;
   }
   memset(&pool, 0, sizeof(pool));
   pool.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool.queueFamilyIndex = session_vk.driver.queue_index;
   if (vk->create_command_pool(device, &pool, NULL, &session_vk.pool)
         != VK_SUCCESS)
      return false;
   memset(&buffers, 0, sizeof(buffers));
   buffers.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   buffers.commandPool        = session_vk.pool;
   buffers.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   buffers.commandBufferCount = SESSION_VK_SYNC;
   if (vk->allocate_command_buffers(device, &buffers, session_vk.commands)
         != VK_SUCCESS)
      return false;
   for (i = 0; i < SESSION_VK_SYNC; i++)
   {
      VkFenceCreateInfo fence;
      memset(&fence, 0, sizeof(fence));
      fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      if (vk->create_fence(device, &fence, NULL, &session_vk.fences[i])
            != VK_SUCCESS)
         return false;
   }
   session_vk.ready = true;
   return true;
}

/* The one image, of the session frame's size and in the format that the
 * first console's is viewed in */
static bool session_vk_frame_make(unsigned dims, VkFormat format)
{
   const session_vk_entries_t *vk = &session_vk.vk;
   VkDevice device                = session_vk.driver.device;
   VkPhysicalDeviceMemoryProperties types;
   VkMemoryRequirements needs;
   VkMemoryAllocateInfo memory;
   VkImageCreateInfo image;
   VkImageViewCreateInfo *view = &session_vk.frame.create_info;
   VkImage made                = VK_NULL_HANDLE;
   uint32_t type;
   bool ok                     = false;

   if (     session_vk.dims == dims
         && session_vk.frame.create_info.format == format)
      return true;

   session_vk.driver.lock_queue(session_vk.driver.handle);
   if (session_vk.dims)
   {
      vk->device_wait_idle(device);
      session_vk_frame_free();
   }
   memset(&image, 0, sizeof(image));
   image.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image.flags         = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
   image.imageType     = VK_IMAGE_TYPE_2D;
   image.format        = format;
   image.extent.width  = VIDEO_SCALE_W(dims);
   image.extent.height = VIDEO_SCALE_H(dims);
   image.extent.depth  = 1;
   image.mipLevels     = 1;
   image.arrayLayers   = 1;
   image.samples       = VK_SAMPLE_COUNT_1_BIT;
   image.tiling        = VK_IMAGE_TILING_OPTIMAL;
   image.usage         = VK_IMAGE_USAGE_SAMPLED_BIT
                       | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
                       | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (vk->create_image(device, &image, NULL, &made) != VK_SUCCESS)
      goto done;
   view->image = made;
   vk->get_image_memory_requirements(device, made, &needs);
   vk->get_memory_properties(session_vk.driver.gpu, &types);
   for (type = 0; type < types.memoryTypeCount; type++)
      if (     (needs.memoryTypeBits & (1u << type))
            && (types.memoryTypes[type].propertyFlags
               & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
         break;
   if (type == types.memoryTypeCount)
      for (type = 0; type < types.memoryTypeCount; type++)
         if (needs.memoryTypeBits & (1u << type))
            break;
   memset(&memory, 0, sizeof(memory));
   memory.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   memory.allocationSize  = needs.size;
   memory.memoryTypeIndex = type;
   if (     vk->allocate_memory(device, &memory, NULL, &session_vk.memory)
            != VK_SUCCESS
         || vk->bind_image_memory(device, made, session_vk.memory, 0)
            != VK_SUCCESS)
      goto done;
   view->sType                       = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view->viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   view->format                      = format;
   view->components.r                = VK_COMPONENT_SWIZZLE_R;
   view->components.g                = VK_COMPONENT_SWIZZLE_G;
   view->components.b                = VK_COMPONENT_SWIZZLE_B;
   view->components.a                = VK_COMPONENT_SWIZZLE_A;
   view->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   view->subresourceRange.levelCount = 1;
   view->subresourceRange.layerCount = 1;
   if (vk->create_image_view(device, view, NULL, &session_vk.frame.image_view)
         != VK_SUCCESS)
      goto done;
   session_vk.frame.image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   session_vk.dims               = dims;
   ok                            = true;
done:
   if (!ok)
   {
      RARCH_ERR("[Session] No image of %ux%u for the consoles.\n",
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
      session_vk_frame_free();
   }
   session_vk.driver.unlock_queue(session_vk.driver.handle);
   return ok;
}

static void session_vk_barrier(VkCommandBuffer cmd, VkImage image,
      const VkImageSubresourceRange *range,
      VkImageLayout from, VkImageLayout to,
      VkAccessFlags src_access, VkAccessFlags dst_access,
      VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage,
      uint32_t src_family, uint32_t dst_family)
{
   VkImageMemoryBarrier barrier;

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.srcAccessMask       = src_access;
   barrier.dstAccessMask       = dst_access;
   barrier.oldLayout           = from;
   barrier.newLayout           = to;
   barrier.srcQueueFamilyIndex = src_family;
   barrier.dstQueueFamilyIndex = dst_family;
   barrier.image               = image;
   barrier.subresourceRange    = *range;
   session_vk.vk.cmd_pipeline_barrier(cmd, src_stage, dst_stage, 0,
         0, NULL, 0, NULL, 1, &barrier);
}

/* A console's image, as the driver itself would read it, into its cell */
static void session_vk_copy(VkCommandBuffer cmd,
      const session_vk_console_t *c, unsigned origin, unsigned w, unsigned h,
      bool transfer)
{
   const session_vk_entries_t *vk   = &session_vk.vk;
   const VkImageViewCreateInfo *src = &c->image->create_info;
   VkImage dst                      = session_vk.frame.create_info.image;
   VkImageLayout held               = c->image->image_layout;
   /* GENERAL allows for the core reading it meanwhile */
   VkImageLayout read               = held == VK_IMAGE_LAYOUT_GENERAL
      ? held : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   uint32_t own                     = session_vk.driver.queue_index;
   bool owned                       = transfer
      && c->family != SESSION_VK_NO_FAMILY && c->family != own;
   uint32_t from                    = owned ? c->family : SESSION_VK_NO_FAMILY;
   uint32_t to                      = owned ? own : SESSION_VK_NO_FAMILY;

   session_vk_barrier(cmd, src->image, &src->subresourceRange, held, read,
         owned ? 0 : VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         from, to);
   if (src->format == session_vk.frame.create_info.format)
   {
      VkImageCopy region;
      memset(&region, 0, sizeof(region));
      region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.srcSubresource.mipLevel       = src->subresourceRange.baseMipLevel;
      region.srcSubresource.baseArrayLayer = src->subresourceRange.baseArrayLayer;
      region.srcSubresource.layerCount     = 1;
      region.dstSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.dstSubresource.layerCount     = 1;
      region.dstOffset.x                   = VIDEO_POS_X(origin);
      region.dstOffset.y                   = VIDEO_POS_Y(origin);
      region.extent.width                  = w;
      region.extent.height                 = h;
      region.extent.depth                  = 1;
      vk->cmd_copy_image(cmd, src->image, read, dst,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
   }
   else
   {
      VkImageBlit region;
      memset(&region, 0, sizeof(region));
      region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.srcSubresource.mipLevel       = src->subresourceRange.baseMipLevel;
      region.srcSubresource.baseArrayLayer = src->subresourceRange.baseArrayLayer;
      region.srcSubresource.layerCount     = 1;
      region.srcOffsets[1].x               = (int32_t)w;
      region.srcOffsets[1].y               = (int32_t)h;
      region.srcOffsets[1].z               = 1;
      region.dstSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.dstSubresource.layerCount     = 1;
      region.dstOffsets[0].x               = VIDEO_POS_X(origin);
      region.dstOffsets[0].y               = VIDEO_POS_Y(origin);
      region.dstOffsets[1].x               = VIDEO_POS_X(origin) + (int32_t)w;
      region.dstOffsets[1].y               = VIDEO_POS_Y(origin) + (int32_t)h;
      region.dstOffsets[1].z               = 1;
      vk->cmd_blit_image(cmd, src->image, read, dst,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region,
            VK_FILTER_NEAREST);
   }
   /* back as it was; the driver's promise, that no drawing starts before
    * it is done with the image, is kept by the destination stage */
   session_vk_barrier(cmd, src->image, &src->subresourceRange, read, held,
         0, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, to, from);
}

bool video_session_vulkan_compose(unsigned fresh, bool all)
{
   const video_driver_state_t *video_st = video_state_get_ptr();
   const session_vk_entries_t *vk       = &session_vk.vk;
   unsigned cell_w = VIDEO_SCALE_W(video_st->session_cell_dims);
   unsigned cell_h = VIDEO_SCALE_H(video_st->session_cell_dims);
   VkSemaphore signals[VIDEO_SESSION_CONSOLES];
   VkImageSubresourceRange whole;
   VkCommandBufferBeginInfo begin;
   VkSubmitInfo submit;
   VkCommandBuffer cmd;
   VkFormat format = VK_FORMAT_UNDEFINED;
   uint32_t index;
   unsigned k;
   bool made;

   for (k = 0; k < video_st->session_consoles; k++)
      if (session_vk.consoles[k].image && video_st->session_frames[k].data)
      {
         format = session_vk.consoles[k].image->create_info.format;
         break;
      }
   if (format == VK_FORMAT_UNDEFINED || !session_vk_init())
      return false;
   made = session_vk.dims == video_st->session_frame_dims
      && session_vk.frame.create_info.format == format;
   if (!session_vk_frame_make(video_st->session_frame_dims, format))
      return false;
   if (!made)
      all = true;

   index = session_vk.driver.get_sync_index(session_vk.driver.handle)
      % SESSION_VK_SYNC;
   session_vk_index_wait(index);

   memset(&submit, 0, sizeof(submit));
   submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount = 1;
   submit.pCommandBuffers    = &cmd;
   submit.pSignalSemaphores  = signals;

   memset(&whole, 0, sizeof(whole));
   whole.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   whole.levelCount = 1;
   whole.layerCount = 1;
   memset(&begin, 0, sizeof(begin));
   begin.sType      = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags      = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   cmd              = session_vk.commands[index];
   vk->begin_command_buffer(cmd, &begin);
   session_vk_barrier(cmd, session_vk.frame.create_info.image, &whole,
         all ? VK_IMAGE_LAYOUT_UNDEFINED
             : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         SESSION_VK_NO_FAMILY, SESSION_VK_NO_FAMILY);
   if (all)
   {
      VkClearColorValue black;
      memset(&black, 0, sizeof(black));
      vk->cmd_clear_color_image(cmd, session_vk.frame.create_info.image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
      session_vk_barrier(cmd, session_vk.frame.create_info.image, &whole,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            SESSION_VK_NO_FAMILY, SESSION_VK_NO_FAMILY);
   }
   for (k = 0; k < video_st->session_consoles; k++)
   {
      session_vk_console_t *c            = &session_vk.consoles[k];
      const video_session_frame_t *frame = &video_st->session_frames[k];
      bool is_fresh                      = (fresh & (1u << k)) != 0;

      if (     c->image && frame->data == RETRO_HW_FRAME_BUFFER_VALID
            && (is_fresh || all))
         session_vk_copy(cmd, c, video_st->session_origins[k],
               MIN(frame->width, cell_w), MIN(frame->height, cell_h),
               c->waited);
      if (c->signal != VK_NULL_HANDLE)
         signals[submit.signalSemaphoreCount++] = c->signal;
      c->signal = VK_NULL_HANDLE;
      c->staged = false;
      c->waited = false;
   }
   session_vk_barrier(cmd, session_vk.frame.create_info.image, &whole,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
         SESSION_VK_NO_FAMILY, SESSION_VK_NO_FAMILY);
   vk->end_command_buffer(cmd);

   session_vk.driver.lock_queue(session_vk.driver.handle);
   session_vk.in_use[index] = vk->queue_submit(session_vk.driver.queue, 1,
         &submit, session_vk.fences[index]) == VK_SUCCESS;
   session_vk.driver.unlock_queue(session_vk.driver.handle);

   session_vk.driver.set_image(session_vk.driver.handle, &session_vk.frame,
         0, NULL, SESSION_VK_NO_FAMILY);
   return true;
}
#endif
