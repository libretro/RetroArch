/* A Vulkan layer that watches how the driver fills the swapchain images
 * it presents, and can take the window away for a while.
 *
 * The driver emulates a swap interval above 1 by presenting each frame
 * that many times. A repeat is either drawn or copied from an image the
 * driver keeps of the frame: this layer counts the copies. A copy out
 * of a swapchain image is a frame being kept ("kept"), a copy into one
 * from anywhere else is a repeat of it ("copied"). With
 * REPEAT_LAYER_INTERVAL=<n> a kept frame may be copied n - 1 times and
 * no more: a copy past that shows a picture kept from an earlier frame
 * and is counted as stale. So is a copy of a picture kept before the
 * window was last hidden.
 *
 * With REPEAT_LAYER_HIDE_EVERY=<n> the window is minimised every n
 * presents, as a window manager would have it: the next acquire finds
 * the swapchain out of date and the surface reports no extent, so no
 * swapchain can be made and frames go without an image. After
 * REPEAT_LAYER_HIDE_FOR=<n> (default 8) such reports the surface has
 * its extent back; each time it stays away for one report more than
 * the last, so the window comes back at every point of a frame's
 * presents in turn.
 *
 * The counts are logged every 16 presents and when the device goes.
 *
 * One instance and one device at a time, which is how the frontend
 * runs the driver; the next layer's entry points are kept in globals. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/include/vulkan/vulkan.h"
#include "../../../gfx/include/vulkan/vk_layer.h"

#if defined(_WIN32)
#define RL_EXPORT __declspec(dllexport)
#else
#define RL_EXPORT __attribute__((visibility("default")))
#endif

/* Far more images than any swapchain has. */
#define RL_IMAGES 16

#define RL_NEXT(n) ((PFN_vk##n)s_next_gdpa(s_device, "vk" #n))

static PFN_vkGetInstanceProcAddr s_next_gipa;
static PFN_vkGetDeviceProcAddr   s_next_gdpa;
static VkInstance                s_instance;
static VkDevice                  s_device;
static VkImage                   s_images[RL_IMAGES];
static uint32_t                  s_num_images;
static unsigned long             s_presents;
static unsigned long             s_kept;
static unsigned long             s_copied;
static unsigned long             s_stale;
/* copies of the frame last kept */
static unsigned long             s_copies_of_kept;
/* REPEAT_LAYER_INTERVAL - 1; 0 leaves stale uncounted */
static unsigned long             s_copies_allowed;
/* REPEAT_LAYER_HIDE_EVERY, 0 for never; REPEAT_LAYER_HIDE_FOR */
static unsigned long             s_hide_every;
static unsigned long             s_hide_for;
/* the present count the window is next hidden at */
static unsigned long             s_hide_at;
static unsigned long             s_hidden_reports;
static int                       s_hidden;
static int                       s_hide_told;
/* a frame was kept since the window was last hidden */
static int                       s_kept_since_hidden;

static void rl_log_counts(void)
{
   printf("[info] repeat-layer: presents %lu kept %lu copied %lu stale %lu\n",
         s_presents, s_kept, s_copied, s_stale);
   fflush(stdout);
}

static int rl_is_swapchain_image(VkImage image)
{
   uint32_t i;
   for (i = 0; i < s_num_images; i++)
      if (s_images[i] == image)
         return 1;
   return 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_GetSwapchainImagesKHR(
      VkDevice device, VkSwapchainKHR swapchain, uint32_t *count,
      VkImage *images)
{
   uint32_t i;
   VkResult res = RL_NEXT(GetSwapchainImagesKHR)(device, swapchain,
         count, images);
   if (res >= 0 && images)
   {
      s_num_images = *count < RL_IMAGES ? *count : RL_IMAGES;
      for (i = 0; i < s_num_images; i++)
         s_images[i] = images[i];
   }
   return res;
}

static VKAPI_ATTR void VKAPI_CALL rl_DestroySwapchainKHR(VkDevice device,
      VkSwapchainKHR swapchain, const VkAllocationCallbacks *cb)
{
   /* Their handles may name other images from here on. */
   s_num_images = 0;
   RL_NEXT(DestroySwapchainKHR)(device, swapchain, cb);
}

static VKAPI_ATTR void VKAPI_CALL rl_CmdCopyImage(VkCommandBuffer cmd,
      VkImage src, VkImageLayout src_layout,
      VkImage dst, VkImageLayout dst_layout,
      uint32_t count, const VkImageCopy *regions)
{
   if (rl_is_swapchain_image(src))
   {
      s_kept++;
      s_copies_of_kept    = 0;
      s_kept_since_hidden = 1;
   }
   else if (rl_is_swapchain_image(dst))
   {
      s_copied++;
      if (     !s_kept_since_hidden
            || (s_copies_allowed && ++s_copies_of_kept > s_copies_allowed))
         s_stale++;
   }
   RL_NEXT(CmdCopyImage)(cmd, src, src_layout, dst, dst_layout,
         count, regions);
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_AcquireNextImageKHR(
      VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
      VkSemaphore semaphore, VkFence fence, uint32_t *index)
{
   if (s_hidden && !s_hide_told)
   {
      s_hide_told         = 1;
      s_kept_since_hidden = 0;
      return VK_ERROR_OUT_OF_DATE_KHR;
   }
   return RL_NEXT(AcquireNextImageKHR)(device, swapchain, timeout,
         semaphore, fence, index);
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_QueuePresentKHR(VkQueue queue,
      const VkPresentInfoKHR *info)
{
   VkResult res = RL_NEXT(QueuePresentKHR)(queue, info);
   if (res < 0)
      return res;
   s_presents++;
   if (!(s_presents % 16))
      rl_log_counts();
   if (s_hide_every && !s_hidden && s_presents >= s_hide_at)
   {
      s_hidden         = 1;
      s_hide_told      = 0;
      s_hidden_reports = 0;
      printf("[info] repeat-layer: window hidden\n");
      fflush(stdout);
   }
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_GetPhysicalDeviceSurfaceCapabilitiesKHR(
      VkPhysicalDevice gpu, VkSurfaceKHR surface,
      VkSurfaceCapabilitiesKHR *caps)
{
   PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR next =
      (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)s_next_gipa(
            s_instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
   VkResult res = next(gpu, surface, caps);
   /* Only once the driver has been told: a report in between is of the
    * swapchain it still has. */
   if (res < 0 || !s_hidden || !s_hide_told)
      return res;
   if (++s_hidden_reports > s_hide_for)
   {
      s_hidden  = 0;
      s_hide_at = s_presents + s_hide_every;
      s_hide_for++;
      printf("[info] repeat-layer: window shown\n");
      fflush(stdout);
      return res;
   }
   caps->currentExtent.width  = 0;
   caps->currentExtent.height = 0;
   return res;
}

static VKAPI_ATTR void VKAPI_CALL rl_DestroyDevice(VkDevice device,
      const VkAllocationCallbacks *cb)
{
   PFN_vkDestroyDevice next = RL_NEXT(DestroyDevice);
   rl_log_counts();
   s_num_images = 0;
   next(device, cb);
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_CreateDevice(VkPhysicalDevice gpu,
      const VkDeviceCreateInfo *info, const VkAllocationCallbacks *cb,
      VkDevice *device)
{
   VkLayerDeviceCreateInfo *chain = (VkLayerDeviceCreateInfo*)info->pNext;
   PFN_vkGetInstanceProcAddr gipa;
   PFN_vkCreateDevice create;
   VkResult res;

   while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO
            && chain->function == VK_LAYER_LINK_INFO))
      chain = (VkLayerDeviceCreateInfo*)chain->pNext;
   if (!chain)
      return VK_ERROR_INITIALIZATION_FAILED;

   gipa                = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   s_next_gdpa         = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;
   chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;

   create = (PFN_vkCreateDevice)gipa(s_instance, "vkCreateDevice");
   res    = create(gpu, info, cb, device);
   if (res == VK_SUCCESS)
      s_device = *device;
   return res;
}

static unsigned long rl_env(const char *name, unsigned long fallback)
{
   const char *value = getenv(name);
   return value ? strtoul(value, NULL, 10) : fallback;
}

static VKAPI_ATTR VkResult VKAPI_CALL rl_CreateInstance(
      const VkInstanceCreateInfo *info, const VkAllocationCallbacks *cb,
      VkInstance *instance)
{
   VkLayerInstanceCreateInfo *chain = (VkLayerInstanceCreateInfo*)info->pNext;
   unsigned long interval           = rl_env("REPEAT_LAYER_INTERVAL", 0);
   PFN_vkCreateInstance create;
   VkResult res;

   while (chain && !(chain->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO
            && chain->function == VK_LAYER_LINK_INFO))
      chain = (VkLayerInstanceCreateInfo*)chain->pNext;
   if (!chain)
      return VK_ERROR_INITIALIZATION_FAILED;

   s_next_gipa         = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
   chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;
   s_copies_allowed    = interval > 1 ? interval - 1 : 0;
   s_hide_every        = rl_env("REPEAT_LAYER_HIDE_EVERY", 0);
   s_hide_for          = rl_env("REPEAT_LAYER_HIDE_FOR", 8);
   s_hide_at           = s_hide_every;
   s_kept_since_hidden = 1;

   create = (PFN_vkCreateInstance)s_next_gipa(NULL, "vkCreateInstance");
   res    = create(info, cb, instance);
   if (res == VK_SUCCESS)
      s_instance = *instance;
   return res;
}

RL_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rl_GetDeviceProcAddr(
      VkDevice device, const char *name);
RL_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rl_GetInstanceProcAddr(
      VkInstance instance, const char *name);
RL_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(
      VkNegotiateLayerInterface *v);

#define RL_HOOK(n) if (!strcmp(name, "vk" #n)) return (PFN_vkVoidFunction)rl_##n
#define RL_DEVICE_HOOKS \
   RL_HOOK(GetSwapchainImagesKHR); \
   RL_HOOK(DestroySwapchainKHR); \
   RL_HOOK(CmdCopyImage); \
   RL_HOOK(AcquireNextImageKHR); \
   RL_HOOK(QueuePresentKHR); \
   RL_HOOK(DestroyDevice); \
   RL_HOOK(GetDeviceProcAddr)

RL_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rl_GetDeviceProcAddr(
      VkDevice device, const char *name)
{
   RL_DEVICE_HOOKS;
   return s_next_gdpa ? s_next_gdpa(device, name) : NULL;
}

RL_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL rl_GetInstanceProcAddr(
      VkInstance instance, const char *name)
{
   RL_HOOK(CreateInstance);
   RL_HOOK(CreateDevice);
   RL_HOOK(GetPhysicalDeviceSurfaceCapabilitiesKHR);
   RL_HOOK(GetInstanceProcAddr);
   RL_DEVICE_HOOKS;
   return s_next_gipa ? s_next_gipa(instance, name) : NULL;
}

RL_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(
      VkNegotiateLayerInterface *v)
{
   if (v->loaderLayerInterfaceVersion > 2)
      v->loaderLayerInterfaceVersion = 2;
   v->pfnGetInstanceProcAddr       = rl_GetInstanceProcAddr;
   v->pfnGetDeviceProcAddr         = rl_GetDeviceProcAddr;
   v->pfnGetPhysicalDeviceProcAddr = NULL;
   return VK_SUCCESS;
}
