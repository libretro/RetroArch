/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vulkan_switch2_window_test.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* Who holds the window after a Vulkan context is torn down for a
 * content load, through the real vulkan_context_destroy() of the
 * Switch 2 build against fake entry points.
 *
 * The default window there takes one producer. A VkSurfaceKHR on it,
 * and the swapchain on that, are the producer for as long as they
 * live, so the teardown keeps both only when a Vulkan context is what
 * comes up next. The drivers of the session before are torn down with
 * the new core's hardware-render request taken out of the video state
 * and the configured driver not yet changed for it: a core that asked
 * for OpenGL ES is given the GL driver on the same window right after,
 * and draws nowhere if the surface is still there. */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "../../../gfx/common/vulkan_common.h"
#include "../../../gfx/video_driver.h"
#include "../../../configuration.h"

#define FAKE_INSTANCE  ((VkInstance)(uintptr_t)0x10)
#define FAKE_DEVICE    ((VkDevice)(uintptr_t)0x20)
#define FAKE_SURFACE   ((VkSurfaceKHR)(uintptr_t)0x30)
#define FAKE_SWAPCHAIN ((VkSwapchainKHR)(uintptr_t)0x40)

static unsigned failures;

static void check(bool ok, const char *what)
{
   if (!ok)
   {
      printf("FAIL: %s\n", what);
      failures++;
   }
}

/* what holds the window, and what the teardown left of the context */
static bool surface_live;
static bool swapchain_live;
static bool device_live;
static bool instance_live;

static VKAPI_ATTR VkResult VKAPI_CALL fake_wait_idle(VkDevice device)
{
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_wait_fences(VkDevice device,
      uint32_t count, const VkFence *fences, VkBool32 all, uint64_t timeout)
{
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL fake_reset_fences(VkDevice device,
      uint32_t count, const VkFence *fences)
{
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL fake_destroy_fence(VkDevice device,
      VkFence fence, const VkAllocationCallbacks *alloc) { }

static VKAPI_ATTR void VKAPI_CALL fake_destroy_semaphore(VkDevice device,
      VkSemaphore semaphore, const VkAllocationCallbacks *alloc) { }

static VKAPI_ATTR void VKAPI_CALL fake_destroy_swapchain(VkDevice device,
      VkSwapchainKHR swapchain, const VkAllocationCallbacks *alloc)
{
   check(device == FAKE_DEVICE && device_live,
         "the swapchain is destroyed on its live device");
   if (swapchain == FAKE_SWAPCHAIN)
      swapchain_live = false;
}

static VKAPI_ATTR void VKAPI_CALL fake_destroy_surface(VkInstance instance,
      VkSurfaceKHR surface, const VkAllocationCallbacks *alloc)
{
   check(instance == FAKE_INSTANCE && instance_live,
         "the surface is destroyed on its live instance");
   check(!swapchain_live, "the surface is destroyed after its swapchain");
   if (surface == FAKE_SURFACE)
      surface_live = false;
}

static VKAPI_ATTR void VKAPI_CALL fake_destroy_device(VkDevice device,
      const VkAllocationCallbacks *alloc)
{
   check(!swapchain_live, "the device is destroyed after its swapchain");
   device_live = false;
}

static VKAPI_ATTR void VKAPI_CALL fake_destroy_instance(VkInstance instance,
      const VkAllocationCallbacks *alloc)
{
   check(!surface_live, "the instance is destroyed after its surface");
   instance_live = false;
}

/* OunceVK is linked into the Switch 2 build; nothing is looked up here */
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(
      VkInstance instance, const char *name)
{
   return NULL;
}

/* The frontend and, in a Windows build of the harness, the DXGI
 * presenter, as far as the file links them */
bool video_driver_thread_wrapper_active(void) { return false; }

#ifdef VULKAN_DXGI_PACING
#include "../../../gfx/common/win_vulkan_dxgi.h"
ra_vulkan_dxgi_t *ra_vulkan_dxgi_create(VkInstance instance,
      VkPhysicalDevice gpu, VkDevice device, VkQueue queue, unsigned family,
      HWND window, unsigned width, unsigned height, VkFormat format,
      void *queue_lock) { return NULL; }
int ra_vulkan_dxgi_resize(ra_vulkan_dxgi_t *p, unsigned width,
      unsigned height, VkFormat format) { return 0; }
int ra_vulkan_dxgi_presentable(ra_vulkan_dxgi_t *p) { return 0; }
void ra_vulkan_dxgi_destroy(ra_vulkan_dxgi_t *p) { }
void ra_vulkan_dxgi_hdr_metadata(ra_vulkan_dxgi_t *p, float peak) { }
int64_t ra_vulkan_dxgi_present_time(ra_vulkan_dxgi_t *p) { return 0; }
VkImage ra_vulkan_dxgi_image(ra_vulkan_dxgi_t *p, unsigned index)
{ return VK_NULL_HANDLE; }
VkResult ra_vulkan_dxgi_acquire(ra_vulkan_dxgi_t *p, VkSemaphore semaphore,
      VkFence fence, unsigned *index, unsigned interval)
{ return VK_ERROR_OUT_OF_DATE_KHR; }
VkResult ra_vulkan_dxgi_present(ra_vulkan_dxgi_t *p, unsigned index,
      unsigned count, const VkSemaphore *wait, unsigned interval)
{ return VK_SUCCESS; }
void *ra_vulkan_dxgi_device(ra_vulkan_dxgi_t *p) { return NULL; }
#endif

int main(int argc, char *argv[])
{
   static gfx_ctx_vulkan_data_t vk;
   video_driver_state_t *video_st = video_state_get_ptr();
   settings_t *settings           = config_get_ptr();
   const char *lane               = argc > 1 ? argv[1] : "";
   bool keep;

   vkDeviceWaitIdle      = fake_wait_idle;
   vkWaitForFences       = fake_wait_fences;
   vkResetFences         = fake_reset_fences;
   vkDestroyFence        = fake_destroy_fence;
   vkDestroySemaphore    = fake_destroy_semaphore;
   vkDestroySwapchainKHR = fake_destroy_swapchain;
   vkDestroySurfaceKHR   = fake_destroy_surface;
   vkDestroyDevice       = fake_destroy_device;
   vkDestroyInstance     = fake_destroy_instance;

   /* The menu's context: Vulkan is the configured driver */
   strcpy(settings->arrays.video_driver, "vulkan");
   vk.context.instance = FAKE_INSTANCE;
   vk.context.device   = FAKE_DEVICE;
   vk.vk_surface       = FAKE_SURFACE;
   vk.swapchain        = FAKE_SWAPCHAIN;
   surface_live = swapchain_live = device_live = instance_live = true;

   /* What the next core asked for, as video_driver_hw_request_take()
    * leaves it for the teardown of the drivers before it */
   if (!strcmp(lane, "software"))
   {
      video_st->hw_request_taken = RETRO_HW_CONTEXT_NONE;
      keep                       = true;
   }
   else if (!strcmp(lane, "vulkan"))
   {
      video_st->hw_request_taken = RETRO_HW_CONTEXT_VULKAN;
      keep                       = true;
   }
   else if (!strcmp(lane, "gles"))
   {
      video_st->hw_request_taken = RETRO_HW_CONTEXT_OPENGLES3;
      keep                       = false;
   }
   else
   {
      printf("usage: %s software|vulkan|gles\n", argv[0]);
      return 2;
   }

   vulkan_context_destroy(&vk, true);

   if (keep)
   {
      check(surface_live && swapchain_live,
            "a Vulkan context next: the window's surface and swapchain are kept for it");
      check(device_live && instance_live,
            "the kept surface and swapchain keep their device and instance");
   }
   else
   {
      check(!swapchain_live && !surface_live,
            "a GL context next: the window is let go for it");
      check(!device_live && !instance_live,
            "nothing of the context is kept with the window gone");
   }

   if (failures)
   {
      printf("FAILED (%s): %u check(s)\n", lane, failures);
      return 1;
   }
   printf("ok: %s core next, the window is %s\n", lane,
         keep ? "kept for Vulkan" : "free for its GL driver");
   return 0;
}
