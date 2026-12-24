/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (vulkan_validation_test.c).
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

/* Runs RetroArch's real Vulkan context setup and teardown under
 * VK_LAYER_KHRONOS_validation and fails on any validation
 * error or warning.
 *
 * The other vulkan samples in this directory each pin down one
 * known defect.  This one is the opposite shape: it asserts a
 * property -- "gfx/common/vulkan_common.c provokes no
 * complaint from the validation layer" -- so it catches
 * regressions nobody has thought of yet.  Wrong queue family
 * indices, extensions used without being enabled, objects
 * outliving their parent, semaphores destroyed while pending:
 * all of it is invisible to a normal run on a forgiving driver
 * and all of it is a validation error here.
 *
 * HOW IT IS WIRED
 *
 * No debug messenger of our own.  vulkan_common.c already has
 * one: built with -DVULKAN_DEBUG it enables the validation layer
 * and VK_EXT_debug_utils and installs vulkan_debug_cb(), which
 * formats every message through RARCH_LOG.  The test supplies
 * that RARCH_LOG (see stubs_retroarch.c) and counts the lines.
 * So the instrumentation being exercised is the driver's own,
 * which is worth something on its own account -- if the debug
 * path stops reporting, this test stops passing.
 *
 * The context is brought up over a real Xlib surface, because
 * VULKAN_WSI_NONE reaches almost nothing:
 * vulkan_context_init_device() is called from
 * vulkan_surface_create(), not from vulkan_context_init(), and
 * vulkan_surface_create() answers VULKAN_WSI_NONE with `return
 * false`.  Init alone therefore leaves context.gpu NULL and
 * memory_properties zeroed -- a check written against it passes
 * by having nothing to check.
 *
 * With an Xvfb display and lavapipe the whole path runs
 * headless anyway:
 *
 *     apt-get install mesa-vulkan-drivers vulkan-validationlayers
 *     Xvfb :99 -screen 0 1280x720x24 &
 *     export DISPLAY=:99
 *     export VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json
 *
 * With no X display or no Vulkan device the test exits 77 (the
 * automake convention for "skipped") rather than failing, so it
 * is safe to run unconditionally.
 *
 * WHAT IT IS NOT
 *
 * gfx/drivers/vulkan.c proper is out of reach: it has 169
 * undefined frontend symbols, so standing it up would mean
 * stubbing most of the frontend, and its texture and descriptor
 * helpers are static besides.  What is covered here is
 * vulkan_common.c -- instance creation, physical device
 * selection, queue family selection, logical device creation,
 * the extension and layer negotiation around all of it, and the
 * teardown.  That is where the validation-visible mistakes in
 * the Vulkan backend have historically lived.
 *
 * THE HARNESS HAS TEETH
 *
 * Verified by deliberately breaking the driver: removing the
 * vkDestroyDebugUtilsMessengerEXT() call from
 * vulkan_context_destroy() makes the run fail with
 *
 *   ERROR Validation: [ VUID-vkDestroyInstance-instance-00629 ]
 *   ... VkDebugUtilsMessengerEXT 0x10000000001[] has not been
 *   destroyed ...
 *   errors=1
 *
 * so a leaked child object really does come back as a failure
 * rather than passing quietly.
 *
 * Build and run:
 *
 *     make
 *     VK_DRIVER_FILES=/usr/share/vulkan/icd.d/lvp_icd.json \
 *         ./vulkan_validation_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>

#include <X11/Xlib.h>

#include <retro_timers.h>

#include "../../../gfx/common/vulkan_common.h"
#include "../../../configuration.h"

bool video_driver_thread_wrapper_active(void) { return false; }

/* Scored by the RARCH_LOG hook in stubs_retroarch.c. */
extern int g_vk_validation_errors;
extern int g_vk_validation_warnings;
extern const char *g_vk_validation_expect;
extern int g_vk_validation_expected;

#define SKIP_EXIT_CODE 77

static Display *s_dpy;
static Window   s_win;

static void reset_counts(void)
{
   g_vk_validation_errors   = 0;
   g_vk_validation_warnings = 0;
}

static int report(const char *what)
{
   if (g_vk_validation_errors || g_vk_validation_warnings)
   {
      fprintf(stderr,
            "FAIL: %s produced %d validation error(s)"
            " and %d warning(s)\n",
            what, g_vk_validation_errors, g_vk_validation_warnings);
      return 1;
   }
   printf("[pass] %s is validation-clean\n", what);
   return 0;
}

/* Bring the whole thing up: instance, surface, physical device,
 * queues, logical device, swapchain.  Then take it down. */
static int context_up(gfx_ctx_vulkan_data_t *vk)
{
   memset(vk, 0, sizeof(*vk));

   if (!vulkan_context_init(vk, VULKAN_WSI_XLIB))
      return 0;

   if (!vulkan_surface_create(vk, VULKAN_WSI_XLIB,
            s_dpy, &s_win, VIDEO_SCALE_PACK(640, 480), 1))
   {
      vulkan_context_destroy(vk, true);
      return 0;
   }
   return 1;
}

static int test_context_init_destroy(int *skipped)
{
   gfx_ctx_vulkan_data_t vk;

   *skipped = 0;
   reset_counts();

   if (!context_up(&vk))
   {
      fputs("SKIP: could not bring up a Vulkan context"
            " (need a display and an ICD;"
            " see the header of this file)\n", stderr);
      *skipped = 1;
      return 0;
   }

   printf("       device: %s, %u memory type(s),"
          " %u swapchain image(s)\n",
         vk.context.gpu_properties.deviceName,
         vk.context.memory_properties.memoryTypeCount,
         vk.context.num_swapchain_images);

   /* Guard against the whole suite passing by having reached
    * nothing.  VULKAN_WSI_NONE used to leave exactly this state
    * and every check below still went green. */
   if (!vk.context.gpu)
   {
      fputs("FAIL: no physical device was selected\n", stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }
   if (!vk.context.device)
   {
      fputs("FAIL: no logical device was created\n", stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }
   if (!vk.context.memory_properties.memoryTypeCount)
   {
      fputs("FAIL: device reports no memory types\n", stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }
   if (!vk.context.num_swapchain_images)
   {
      fputs("FAIL: swapchain has no images\n", stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }

   vulkan_context_destroy(&vk, true);

   return report("context init/surface/device/swapchain/destroy");
}

/* Repeat it.  A leak that validation only notices at
 * vkDestroyInstance shows up the first time round; one that
 * needs state left over from a previous context -- a cached
 * device, a stale queue index -- only shows up on a later one.
 * RetroArch does this for real on every driver reinit. */
static int test_context_cycle(void)
{
   int i;

   for (i = 0; i < 3; i++)
   {
      gfx_ctx_vulkan_data_t vk;

      reset_counts();

      if (!context_up(&vk))
      {
         fprintf(stderr, "FAIL: context setup failed on cycle %d\n", i);
         return 1;
      }
      vulkan_context_destroy(&vk, true);

      if (g_vk_validation_errors || g_vk_validation_warnings)
      {
         fprintf(stderr,
               "FAIL: cycle %d produced %d validation error(s)"
               " and %d warning(s)\n",
               i, g_vk_validation_errors, g_vk_validation_warnings);
         return 1;
      }
   }

   printf("[pass] three setup/teardown cycles are validation-clean\n");
   return 0;
}

/* The validation layer retires a present's semaphore waits the moment
 * vkQueuePresentKHR returns - it has no fence to learn otherwise from
 * - so a semaphore destroyed under a pending present passes it clean.
 * This tracker sits on the symbol wrapper's function pointers and
 * keeps the one fact the layer drops: a present's wait, and the
 * swapchain it was made against, stay pending on that queue until a
 * fence submitted to the queue after the present has been waited on,
 * or the queue or device has been drained. Destroying either while it
 * is pending is the hazard. */
#define TRACK_MAX 64

struct track_present
{
   VkQueue        queue;
   VkSemaphore    sem;        /* VK_NULL_HANDLE for a swapchain entry */
   VkSwapchainKHR swapchain;  /* VK_NULL_HANDLE for a semaphore entry */
   unsigned       seq;        /* present count on queue when queued */
};

struct track_fence
{
   VkQueue queue;
   VkFence fence;
   unsigned seq;              /* present count on queue when submitted */
};

static struct track_present s_pending[TRACK_MAX];
static unsigned s_num_pending;
static struct track_fence s_fences[TRACK_MAX];
static unsigned s_num_fences;
static VkQueue  s_seq_queue[8];
static unsigned s_seq_count[8];
static unsigned s_num_queues;
static int      s_hazards;
static int      s_idle_waits;      /* vkQueueWaitIdle + vkDeviceWaitIdle calls */
static int      s_fail_present;    /* the next presents report out-of-date */
static int      s_suboptimal;      /* the next presents report suboptimal */

static PFN_vkQueuePresentKHR      s_real_present;
static PFN_vkQueueSubmit          s_real_submit;
static PFN_vkWaitForFences        s_real_wait;
static PFN_vkQueueWaitIdle        s_real_queue_idle;
static PFN_vkDeviceWaitIdle       s_real_device_idle;
static PFN_vkDestroySemaphore     s_real_destroy_sem;
static PFN_vkDestroySwapchainKHR  s_real_destroy_swapchain;

static unsigned *track_seq(VkQueue queue)
{
   unsigned i;
   for (i = 0; i < s_num_queues; i++)
      if (s_seq_queue[i] == queue)
         return &s_seq_count[i];
   if (s_num_queues < 8)
   {
      s_seq_queue[s_num_queues] = queue;
      s_seq_count[s_num_queues] = 0;
      return &s_seq_count[s_num_queues++];
   }
   return &s_seq_count[0];
}

static void track_retire(VkQueue queue, unsigned upto)
{
   unsigned i = 0;
   while (i < s_num_pending)
   {
      if (     (queue == VK_NULL_HANDLE || s_pending[i].queue == queue)
            && s_pending[i].seq <= upto)
         s_pending[i] = s_pending[--s_num_pending];
      else
         i++;
   }
}

static VKAPI_ATTR VkResult VKAPI_CALL track_present_khr(VkQueue queue,
      const VkPresentInfoKHR *info)
{
   VkResult res     = s_real_present(queue, info);
   unsigned *seq    = track_seq(queue);
   unsigned i;
   (*seq)++;
   /* The present is made all the same - a failed one has still queued
    * its semaphore wait - and then reported as failed. */
   if (s_fail_present)
   {
      res = VK_ERROR_OUT_OF_DATE_KHR;
      if (info->pResults)
         info->pResults[0] = VK_ERROR_OUT_OF_DATE_KHR;
   }
   else if (s_suboptimal && res == VK_SUCCESS)
   {
      res = VK_SUBOPTIMAL_KHR;
      if (info->pResults)
         info->pResults[0] = VK_SUBOPTIMAL_KHR;
   }
   for (i = 0; i < info->waitSemaphoreCount && s_num_pending < TRACK_MAX; i++)
   {
      s_pending[s_num_pending].queue     = queue;
      s_pending[s_num_pending].sem       = info->pWaitSemaphores[i];
      s_pending[s_num_pending].swapchain = VK_NULL_HANDLE;
      s_pending[s_num_pending].seq       = *seq;
      s_num_pending++;
   }
   for (i = 0; i < info->swapchainCount && s_num_pending < TRACK_MAX; i++)
   {
      s_pending[s_num_pending].queue     = queue;
      s_pending[s_num_pending].sem       = VK_NULL_HANDLE;
      s_pending[s_num_pending].swapchain = info->pSwapchains[i];
      s_pending[s_num_pending].seq       = *seq;
      s_num_pending++;
   }
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL track_submit(VkQueue queue,
      uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
   VkResult res = s_real_submit(queue, count, submits, fence);
   if (fence != VK_NULL_HANDLE && res == VK_SUCCESS)
   {
      unsigned i;
      for (i = 0; i < s_num_fences; i++)
         if (s_fences[i].fence == fence)
            break;
      if (i == s_num_fences && s_num_fences < TRACK_MAX)
         s_num_fences++;
      if (i < TRACK_MAX)
      {
         s_fences[i].queue = queue;
         s_fences[i].fence = fence;
         s_fences[i].seq   = *track_seq(queue);
      }
   }
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL track_wait(VkDevice device,
      uint32_t count, const VkFence *fences, VkBool32 wait_all,
      uint64_t timeout)
{
   VkResult res = s_real_wait(device, count, fences, wait_all, timeout);
   if (res == VK_SUCCESS && wait_all)
   {
      unsigned i, j;
      for (i = 0; i < count; i++)
         for (j = 0; j < s_num_fences; j++)
            if (s_fences[j].fence == fences[i])
               track_retire(s_fences[j].queue, s_fences[j].seq);
   }
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL track_queue_idle(VkQueue queue)
{
   VkResult res = s_real_queue_idle(queue);
   s_idle_waits++;
   if (res == VK_SUCCESS)
      track_retire(queue, ~0u);
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL track_device_idle(VkDevice device)
{
   VkResult res = s_real_device_idle(device);
   s_idle_waits++;
   if (res == VK_SUCCESS)
      track_retire(VK_NULL_HANDLE, ~0u);
   return res;
}

static VKAPI_ATTR void VKAPI_CALL track_destroy_sem(VkDevice device,
      VkSemaphore sem, const VkAllocationCallbacks *alloc)
{
   unsigned i;
   for (i = 0; i < s_num_pending; i++)
      if (s_pending[i].sem == sem && sem != VK_NULL_HANDLE)
      {
         fprintf(stderr, "HAZARD: semaphore destroyed while a present"
               " queued behind it is not known to have completed\n");
         s_hazards++;
      }
   s_real_destroy_sem(device, sem, alloc);
}

static VKAPI_ATTR void VKAPI_CALL track_destroy_swapchain(VkDevice device,
      VkSwapchainKHR swapchain, const VkAllocationCallbacks *alloc)
{
   unsigned i;
   for (i = 0; i < s_num_pending; i++)
      if (s_pending[i].swapchain == swapchain && swapchain != VK_NULL_HANDLE)
      {
         fprintf(stderr, "HAZARD: swapchain destroyed while a present"
               " into it is not known to have completed\n");
         s_hazards++;
      }
   s_real_destroy_swapchain(device, swapchain, alloc);
}

static void track_install(void)
{
   s_num_pending = s_num_fences = s_num_queues = 0;
   s_hazards     = 0;
   s_idle_waits  = 0;
   s_fail_present = 0;
   s_suboptimal   = 0;
   s_real_present           = vkQueuePresentKHR;
   s_real_submit            = vkQueueSubmit;
   s_real_wait              = vkWaitForFences;
   s_real_queue_idle        = vkQueueWaitIdle;
   s_real_device_idle       = vkDeviceWaitIdle;
   s_real_destroy_sem       = vkDestroySemaphore;
   s_real_destroy_swapchain = vkDestroySwapchainKHR;
   vkQueuePresentKHR        = track_present_khr;
   vkQueueSubmit            = track_submit;
   vkWaitForFences          = track_wait;
   vkQueueWaitIdle          = track_queue_idle;
   vkDeviceWaitIdle         = track_device_idle;
   vkDestroySemaphore       = track_destroy_sem;
   vkDestroySwapchainKHR    = track_destroy_swapchain;
}

static void track_remove(void)
{
   vkQueuePresentKHR        = s_real_present;
   vkQueueSubmit            = s_real_submit;
   vkWaitForFences          = s_real_wait;
   vkQueueWaitIdle          = s_real_queue_idle;
   vkDeviceWaitIdle         = s_real_device_idle;
   vkDestroySemaphore       = s_real_destroy_sem;
   vkDestroySwapchainKHR    = s_real_destroy_swapchain;
}

/* A present is a queue operation: vkQueuePresentKHR returns while
 * the presentation engine still has to wait on the frame's swapchain
 * semaphore, and nothing on the frame fences covers that wait - the
 * fences are signalled by the render submission, which the present
 * comes after. A swapchain rebuild or teardown that waited on the
 * frame fences alone then destroyed the semaphore, and the swapchain
 * it belongs to, under a pending present. On Mali (Android, issue
 * #19601) that broke the driver's presentation sync for good: every
 * present after it failed, the swapchain was rebuilt every frame and
 * the menu froze. The validation layer cannot see it (see the tracker
 * above), so the tracker is the oracle: no semaphore or swapchain a
 * present is queued against is destroyed before a fence behind that
 * present has been waited on.
 *
 * The sequence is the driver's: acquire (done by the surface create),
 * a fenced submission signalling the swapchain semaphore, the present,
 * and a teardown right behind it. */
static int test_present_then_teardown(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkSubmitInfo submit;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier barrier;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   unsigned index;
   unsigned frame;

   reset_counts();

   if (!context_up(&vk))
   {
      fputs("FAIL: context setup failed for the present test\n", stderr);
      return 1;
   }
   /* The pointers are loaded by the context init above. */
   track_install();

   if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
   {
      fputs("FAIL: surface create did not acquire an image\n", stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }

   index = vk.context.current_swapchain_index;
   frame = vk.context.current_frame_index;

   if (     vk.context.swapchain_semaphores[index] == VK_NULL_HANDLE
         || vk.context.swapchain_fences[frame]     == VK_NULL_HANDLE)
   {
      fputs("FAIL: acquire left no swapchain semaphore or frame fence\n",
            stderr);
      vulkan_context_destroy(&vk, true);
      return 1;
   }

   /* The one command the frame needs: the acquired image into the
    * layout a present takes. */
   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);

   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, &cmd);

   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   vkBeginCommandBuffer(cmd, &begin);

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.dstAccessMask                   = VK_ACCESS_MEMORY_READ_BIT;
   barrier.oldLayout                       = VK_IMAGE_LAYOUT_UNDEFINED;
   barrier.newLayout                       = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
   barrier.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                           = vk.context.swapchain_images[index];
   barrier.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   barrier.subresourceRange.levelCount     = 1;
   barrier.subresourceRange.layerCount     = 1;
   vkCmdPipelineBarrier(cmd,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         0, 0, NULL, 0, NULL, 1, &barrier);
   vkEndCommandBuffer(cmd);

   memset(&submit, 0, sizeof(submit));
   submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount   = 1;
   submit.pCommandBuffers      = &cmd;
   submit.waitSemaphoreCount   = vulkan_context_take_acquire_waits(
         &vk.context, frame, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   submit.pWaitSemaphores      = wait_sems;
   submit.pWaitDstStageMask    = wait_stages;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores    = &vk.context.swapchain_semaphores[index];

   vkQueueSubmit(vk.context.queue, 1, &submit,
         vk.context.swapchain_fences[frame]);
   vk.context.swapchain_fences_signalled[frame] = true;

   vk.context.flags &= ~VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;
   vulkan_present(&vk, index);

   /* The teardown right behind the present: the same path a resize
    * or an out-of-date acquire takes through vulkan_destroy_swapchain. */
   vulkan_surface_destroy(&vk);

   /* The context teardown drains the device; the pool goes after
    * that, once its command buffer can no longer be running. */
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);
   track_remove();

   if (s_hazards)
   {
      fprintf(stderr, "FAIL: a teardown right behind a present destroyed"
            " %d object(s) the present still needed\n", s_hazards);
      return 1;
   }
   return report("a teardown right behind a present");
}

/* An acquire whose semaphore no submission waits on leaves a signal
 * pending: the semaphore can neither be acquired with again nor
 * destroyed. The driver keeps such semaphores on a list for the next
 * frame to wait on, and when frames go unsubmitted-against for a whole
 * swapchain's worth the list is full and has to be emptied on the
 * spot. It used to do that with vkDeviceWaitIdle - on the thread that
 * presents, without the queue lock, while a hardware core may be
 * submitting on that queue from another thread; draining the core's
 * work with its own; and without even waiting for the acquire signals,
 * which are not queue work. It is a batch that waits on the list now,
 * with a fence.
 *
 * So: frames are presented here without anything waiting on their
 * acquires, for well over two lists' worth, and the driver must get
 * through it without draining the queue or the device once.
 *
 * Presenting such a frame is the fault the list exists to survive, and
 * the validation layer says so at every present (MissingAcquireWait).
 * Those are this test's doing and are expected; anything else the
 * layer says - about the batch that waits on the list, or the
 * semaphores destroyed behind it - fails the test. */
static int test_unsubmitted_acquires(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkSubmitInfo submit;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier barrier;
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmd[2 * VULKAN_MAX_SWAPCHAIN_IMAGES + 5];
   unsigned rounds    = 2 * VULKAN_MAX_SWAPCHAIN_IMAGES + 4;
   unsigned i;
   int idle_waits;
   int fail = 0;

   reset_counts();
   g_vk_validation_expect   = "MissingAcquireWait";
   g_vk_validation_expected = 0;

   if (!context_up(&vk))
   {
      g_vk_validation_expect = NULL;
      fputs("FAIL: context setup failed for the acquire test\n", stderr);
      return 1;
   }
   track_install();

   if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
   {
      fputs("FAIL: surface create did not acquire an image\n", stderr);
      vulkan_context_destroy(&vk, true);
      track_remove();
      g_vk_validation_expect = NULL;
      return 1;
   }

   /* The path under test is the one that acquires with a semaphore;
    * the driver picks it per platform, so pick it here. */
   vk.flags |= VK_DATA_FLAG_USE_WSI_SEMAPHORE;

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);

   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = rounds + 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, cmd);

   /* One more round than `rounds`: the last one does wait on the
    * acquires, the way a frame does, so the list ends empty. */
   for (i = 0; i <= rounds && !fail; i++)
   {
      unsigned index = vk.context.current_swapchain_index;
      unsigned frame = vk.context.current_frame_index;

      memset(&begin, 0, sizeof(begin));
      begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
      begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
      vkBeginCommandBuffer(cmd[i], &begin);

      memset(&barrier, 0, sizeof(barrier));
      barrier.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      barrier.dstAccessMask               = VK_ACCESS_MEMORY_READ_BIT;
      barrier.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
      barrier.newLayout                   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
      barrier.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
      barrier.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
      barrier.image                       = vk.context.swapchain_images[index];
      barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      barrier.subresourceRange.levelCount = 1;
      barrier.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(cmd[i],
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            0, 0, NULL, 0, NULL, 1, &barrier);
      vkEndCommandBuffer(cmd[i]);

      memset(&submit, 0, sizeof(submit));
      submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
      submit.commandBufferCount   = 1;
      submit.pCommandBuffers      = &cmd[i];
      if (i == rounds)
      {
         submit.waitSemaphoreCount = vulkan_context_take_acquire_waits(
               &vk.context, frame, wait_sems, wait_stages,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
         submit.pWaitSemaphores    = wait_sems;
         submit.pWaitDstStageMask  = wait_stages;
      }
      submit.signalSemaphoreCount = 1;
      submit.pSignalSemaphores    = &vk.context.swapchain_semaphores[index];

      vkQueueSubmit(vk.context.queue, 1, &submit,
            vk.context.swapchain_fences[frame]);
      vk.context.swapchain_fences_signalled[frame] = true;

      vk.context.flags &= ~VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;
      vulkan_present(&vk, index);
      if (i == rounds)
         break;
      vulkan_acquire_next_image(&vk);
      if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      {
         fprintf(stderr, "FAIL: no image acquired in round %u\n", i);
         fail = 1;
      }
   }
   idle_waits = s_idle_waits;

   vulkan_surface_destroy(&vk);
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);
   track_remove();
   g_vk_validation_expect = NULL;

   if (fail)
      return 1;
   if (!g_vk_validation_expected)
   {
      fputs("FAIL: the acquire test never presented a frame whose"
            " acquire nothing waited on\n", stderr);
      return 1;
   }
   if (idle_waits)
   {
      fprintf(stderr, "FAIL: %d queue or device drain(s) while presenting"
            " frames whose acquires nothing waited on\n", idle_waits);
      return 1;
   }
   return report("frames whose acquires nothing waited on");
}

static void failed_present_timeout(int sig)
{
   static const char msg[] =
      "FAIL: a failed present never returned - the swapchain teardown"
      " behind it waits on the queue lock the present still holds\n";
   (void)sig;
   if (write(2, msg, sizeof(msg) - 1) < 0) { }
   _exit(1);
}

/* A present that fails - out of date, on every resize - tears the
 * swapchain down on the spot. The teardown has to outlive the present
 * it follows, which it does with an empty fenced submission behind it,
 * and a submission takes queue_lock. vulkan_present() still held
 * queue_lock when it called the teardown: on every platform whose
 * mutex is not recursive the thread waited on itself, for good.
 *
 * queue_lock is for the queue call. The present drops it before it
 * looks at the result. */
static int test_failed_present(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkSubmitInfo submit;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier barrier;
   VkCommandPool pool = VK_NULL_HANDLE;
   VkCommandBuffer cmd = VK_NULL_HANDLE;
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   unsigned index;
   unsigned frame;
   int torn_down;

   reset_counts();

   if (!context_up(&vk))
   {
      fputs("FAIL: context setup failed for the failed-present test\n", stderr);
      return 1;
   }
   track_install();

   if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
   {
      fputs("FAIL: surface create did not acquire an image\n", stderr);
      vulkan_context_destroy(&vk, true);
      track_remove();
      return 1;
   }

   index = vk.context.current_swapchain_index;
   frame = vk.context.current_frame_index;

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.queueFamilyIndex = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);

   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, &cmd);

   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   vkBeginCommandBuffer(cmd, &begin);

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.dstAccessMask               = VK_ACCESS_MEMORY_READ_BIT;
   barrier.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
   barrier.newLayout                   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
   barrier.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                       = vk.context.swapchain_images[index];
   barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   barrier.subresourceRange.levelCount = 1;
   barrier.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         0, 0, NULL, 0, NULL, 1, &barrier);
   vkEndCommandBuffer(cmd);

   memset(&submit, 0, sizeof(submit));
   submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount   = 1;
   submit.pCommandBuffers      = &cmd;
   submit.waitSemaphoreCount   = vulkan_context_take_acquire_waits(
         &vk.context, frame, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   submit.pWaitSemaphores      = wait_sems;
   submit.pWaitDstStageMask    = wait_stages;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores    = &vk.context.swapchain_semaphores[index];

   vkQueueSubmit(vk.context.queue, 1, &submit,
         vk.context.swapchain_fences[frame]);
   vk.context.swapchain_fences_signalled[frame] = true;

   vk.context.flags &= ~VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;

   /* A thread waiting on itself does not come back; give it ten
    * seconds to, and fail instead of hanging the job. */
   signal(SIGALRM, failed_present_timeout);
   alarm(10);
   s_fail_present = 1;
   vulkan_present(&vk, index);
   s_fail_present = 0;
   alarm(0);
   signal(SIGALRM, SIG_DFL);

   torn_down = (vk.swapchain == VK_NULL_HANDLE);

   vulkan_surface_destroy(&vk);
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);
   track_remove();

   if (!torn_down)
   {
      fputs("FAIL: a failed present left its swapchain standing\n", stderr);
      return 1;
   }
   if (s_hazards)
   {
      fprintf(stderr, "FAIL: the teardown behind a failed present destroyed"
            " %d object(s) the present still needed\n", s_hazards);
      return 1;
   }
   return report("a present that fails");
}

/* One frame the way the driver makes one: the acquired image into the
 * present layout, waiting on its acquire, signalling the swapchain
 * semaphore, fenced - then the present. */
static void mailbox_frame(gfx_ctx_vulkan_data_t *vk, VkCommandBuffer cmd)
{
   VkSubmitInfo submit;
   VkCommandBufferBeginInfo begin;
   VkImageMemoryBarrier barrier;
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   unsigned index = vk->context.current_swapchain_index;
   unsigned frame = vk->context.current_frame_index;

   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   vkBeginCommandBuffer(cmd, &begin);

   memset(&barrier, 0, sizeof(barrier));
   barrier.sType                       = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   barrier.dstAccessMask               = VK_ACCESS_MEMORY_READ_BIT;
   barrier.oldLayout                   = VK_IMAGE_LAYOUT_UNDEFINED;
   barrier.newLayout                   = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
   barrier.srcQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   barrier.dstQueueFamilyIndex         = VK_QUEUE_FAMILY_IGNORED;
   barrier.image                       = vk->context.swapchain_images[index];
   barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   barrier.subresourceRange.levelCount = 1;
   barrier.subresourceRange.layerCount = 1;
   vkCmdPipelineBarrier(cmd,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         0, 0, NULL, 0, NULL, 1, &barrier);
   vkEndCommandBuffer(cmd);

   memset(&submit, 0, sizeof(submit));
   submit.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit.commandBufferCount   = 1;
   submit.pCommandBuffers      = &cmd;
   submit.waitSemaphoreCount   = vulkan_context_take_acquire_waits(
         &vk->context, frame, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   submit.pWaitSemaphores      = wait_sems;
   submit.pWaitDstStageMask    = wait_stages;
   submit.signalSemaphoreCount = 1;
   submit.pSignalSemaphores    = &vk->context.swapchain_semaphores[index];

   vkQueueSubmit(vk->context.queue, 1, &submit,
         vk->context.swapchain_fences[frame]);
   vk->context.swapchain_fences_signalled[frame] = true;

   vk->context.flags &= ~VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;
   vulkan_present(vk, index);
}

/* A suboptimal present is a WSI asking for a new swapchain: on
 * Wayland the compositor's dma-buf feedback has changed - a window
 * gone fullscreen is offered the scanout tranche - and only a rebuild
 * lets the WSI allocate from it, so only a rebuild puts the window on
 * the display plane (issue #19841, NVIDIA on GNOME). The answer used
 * to be rewritten to success and the swapchain kept for good.
 *
 * One rebuild per answer, though: a surface that stays suboptimal
 * (Android without prerotate) would otherwise rebuild every frame. So
 * the first suboptimal present tears the swapchain down, a suboptimal
 * present from the swapchain built in its place is kept, and an
 * optimal present arms the rebuild again. */
static int test_suboptimal_present(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandPool pool   = VK_NULL_HANDLE;
   VkCommandBuffer cmd  = VK_NULL_HANDLE;
   int fail             = 0;
   unsigned step;
   /* present answer, swapchain expected standing afterwards */
   static const struct { int suboptimal; int standing; } plan[] = {
      { 1, 0 },   /* first suboptimal: rebuilt */
      { 1, 1 },   /* the rebuilt one is suboptimal too: kept */
      { 1, 1 },   /* still kept */
      { 0, 1 },   /* optimal: the rebuild is armed again */
      { 1, 0 }    /* and taken */
   };

   reset_counts();

   if (!context_up(&vk))
   {
      fputs("FAIL: context setup failed for the suboptimal-present test\n", stderr);
      return 1;
   }
   track_install();

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool_info.queueFamilyIndex = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);
   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, &cmd);

   for (step = 0; step < sizeof(plan) / sizeof(plan[0]) && !fail; step++)
   {
      unsigned asks = 0;

      /* An image to draw into: the surface create acquired the first,
       * a rebuilt swapchain's first acquire makes the swapchain. */
      while (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
            && asks++ < 1000)
         vulkan_acquire_next_image(&vk);
      if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      {
         fprintf(stderr, "FAIL: step %u: no image acquired\n", step);
         fail = 1;
         break;
      }
      vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;

      vkDeviceWaitIdle(vk.context.device);
      s_suboptimal = plan[step].suboptimal;
      mailbox_frame(&vk, cmd);
      s_suboptimal = 0;

      if ((vk.swapchain != VK_NULL_HANDLE) != plan[step].standing)
      {
         fprintf(stderr, "FAIL: step %u: a%s present %s the swapchain\n",
               step, plan[step].suboptimal ? " suboptimal" : "n optimal",
               plan[step].standing ? "tore down" : "left standing");
         fail = 1;
      }
   }

   vulkan_surface_destroy(&vk);
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);
   track_remove();

   if (fail)
      return 1;
   if (s_hazards)
   {
      fprintf(stderr, "FAIL: the rebuild behind a suboptimal present"
            " destroyed %d object(s) the present still needed\n", s_hazards);
      return 1;
   }
   return report("a suboptimal present rebuilds the swapchain once");
}

/* The device's own report of when a present was shown,
 * VK_GOOGLE_display_timing, from a stand-in for a driver that has it:
 * the extension is added to the device's list and taken off again on
 * the way to the real one, whose presents never see the timing struct.
 * Each present names itself, and vulkan_last_present_time() answers
 * with what the driver says of the last frame it has timed.
 *
 * A real driver hands each present's time over once, late, and several
 * at a time: the stand-in holds back the presents past s_timed_ready.
 * A present is 1000 us after the one before it.
 *
 * A present names itself only while the reports are read: timing one is
 * work for the driver (Mesa submits a timestamp query with each), and
 * nothing asks by default. */
static bool s_timing;                /* the stand-in is in place */
static unsigned s_timed_presents;
static uint32_t s_timed_id;
static uint32_t s_timed_ready;       /* presents up to this are reported */
static uint32_t s_timed_given;       /* and up to this they have been */
static uint32_t s_timed_lost;        /* but this one never is */
static PFN_vkGetInstanceProcAddr s_timing_gipa;
static PFN_vkGetDeviceProcAddr s_timing_gdpa;
static PFN_vkEnumerateDeviceExtensionProperties s_timing_enumerate;
static PFN_vkCreateDevice s_timing_create_device;
static PFN_vkQueuePresentKHR s_timing_present;

static VKAPI_ATTR VkResult VKAPI_CALL timing_enumerate(VkPhysicalDevice gpu,
      const char *layer, uint32_t *count, VkExtensionProperties *props)
{
   uint32_t room = *count;
   VkResult res;
   if (layer)
      return s_timing_enumerate(gpu, layer, count, props);
   if (props && room)
      *count = room - 1;
   res = s_timing_enumerate(gpu, NULL, count, props);
   if (res == VK_SUCCESS)
   {
      if (props && room)
      {
         memset(&props[*count], 0, sizeof(*props));
         strcpy(props[*count].extensionName,
               VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
         props[*count].specVersion = 1;
      }
      (*count)++;
   }
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL timing_create_device(
      VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDevice *device)
{
   const char *exts[64];
   VkDeviceCreateInfo own = *info;
   uint32_t i;
   own.enabledExtensionCount   = 0;
   own.ppEnabledExtensionNames = exts;
   for (i = 0; i < info->enabledExtensionCount; i++)
      if (     own.enabledExtensionCount < 64
            && strcmp(info->ppEnabledExtensionNames[i],
               VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME))
         exts[own.enabledExtensionCount++] = info->ppEnabledExtensionNames[i];
   return s_timing_create_device(gpu, &own, alloc, device);
}

static VKAPI_ATTR VkResult VKAPI_CALL timing_present(VkQueue queue,
      const VkPresentInfoKHR *info)
{
   VkPresentInfoKHR own            = *info;
   const VkBaseInStructure *chain  = (const VkBaseInStructure*)info->pNext;
   if (chain && chain->sType == VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE)
   {
      s_timed_id = ((const VkPresentTimesInfoGOOGLE*)chain)->pTimes[0].presentID;
      s_timed_presents++;
      own.pNext  = chain->pNext;
   }
   return s_timing_present(queue, &own);
}

static VKAPI_ATTR VkResult VKAPI_CALL timing_query(VkDevice device,
      VkSwapchainKHR swapchain, uint32_t *count,
      VkPastPresentationTimingGOOGLE *timings)
{
   uint32_t n = 0;
   (void)device;
   (void)swapchain;
   if (!timings)
   {
      *count = s_timed_ready - s_timed_given;
      return VK_SUCCESS;
   }
   while (n < *count && s_timed_given < s_timed_ready)
   {
      if (++s_timed_given == s_timed_lost)
         continue;
      memset(&timings[n], 0, sizeof(timings[n]));
      timings[n].presentID         = s_timed_given;
      timings[n].actualPresentTime = (uint64_t)s_timed_given * 1000000;
      n++;
   }
   *count = n;
   return s_timed_given < s_timed_ready ? VK_INCOMPLETE : VK_SUCCESS;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL timing_gdpa(VkDevice device,
      const char *name)
{
   if (!strcmp(name, "vkGetPastPresentationTimingGOOGLE"))
      return (PFN_vkVoidFunction)timing_query;
   if (!strcmp(name, "vkQueuePresentKHR"))
   {
      s_timing_present = (PFN_vkQueuePresentKHR)s_timing_gdpa(device, name);
      return (PFN_vkVoidFunction)timing_present;
   }
   return s_timing_gdpa(device, name);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL timing_gipa(
      VkInstance instance, const char *name)
{
   PFN_vkVoidFunction real = s_timing_gipa(instance, name);
   if (!real)
      return NULL;
   if (!strcmp(name, "vkEnumerateDeviceExtensionProperties"))
   {
      s_timing_enumerate = (PFN_vkEnumerateDeviceExtensionProperties)real;
      return (PFN_vkVoidFunction)timing_enumerate;
   }
   if (!strcmp(name, "vkCreateDevice"))
   {
      s_timing_create_device = (PFN_vkCreateDevice)real;
      return (PFN_vkVoidFunction)timing_create_device;
   }
   if (!strcmp(name, "vkGetDeviceProcAddr"))
   {
      s_timing_gdpa = (PFN_vkGetDeviceProcAddr)real;
      return (PFN_vkVoidFunction)timing_gdpa;
   }
   return real;
}

/* A surface with no sampled swapchain images, from a stand-in: one
 * that leaves the usage off its list (UNSAMPLED_LISTS), and one that
 * lists it and then makes no such swapchain, as v3dv does on
 * VK_KHR_display (UNSAMPLED_REFUSES). */
enum { UNSAMPLED_OFF = 0, UNSAMPLED_LISTS, UNSAMPLED_REFUSES };
static int s_unsampled;
static unsigned s_sampled_asks;      /* creates that asked for the usage */
static unsigned s_unsampled_made;    /* swapchains made without it */
static PFN_vkGetDeviceProcAddr s_unsampled_gdpa;
static PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR s_unsampled_caps;
static PFN_vkCreateSwapchainKHR s_unsampled_create;

static VKAPI_ATTR VkResult VKAPI_CALL unsampled_caps(VkPhysicalDevice gpu,
      VkSurfaceKHR surface, VkSurfaceCapabilitiesKHR *caps)
{
   VkResult res = s_unsampled_caps(gpu, surface, caps);
   if (res == VK_SUCCESS && s_unsampled == UNSAMPLED_LISTS)
      caps->supportedUsageFlags &= ~VK_IMAGE_USAGE_SAMPLED_BIT;
   return res;
}

static VKAPI_ATTR VkResult VKAPI_CALL unsampled_create(VkDevice device,
      const VkSwapchainCreateInfoKHR *info,
      const VkAllocationCallbacks *alloc, VkSwapchainKHR *swapchain)
{
   VkResult res;
   if (info->imageUsage & VK_IMAGE_USAGE_SAMPLED_BIT)
   {
      s_sampled_asks++;
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   res = s_unsampled_create(device, info, alloc, swapchain);
   if (res == VK_SUCCESS)
      s_unsampled_made++;
   return res;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL unsampled_gdpa(
      VkDevice device, const char *name)
{
   PFN_vkVoidFunction real = s_unsampled_gdpa(device, name);
   if (real && !strcmp(name, "vkCreateSwapchainKHR"))
   {
      s_unsampled_create = (PFN_vkCreateSwapchainKHR)real;
      return (PFN_vkVoidFunction)unsampled_create;
   }
   return real;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL unsampled_gipa(
      VkInstance instance, const char *name)
{
   PFN_vkVoidFunction real = s_timing_gipa(instance, name);
   if (!real)
      return NULL;
   if (!strcmp(name, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
   {
      s_unsampled_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)real;
      return (PFN_vkVoidFunction)unsampled_caps;
   }
   if (!strcmp(name, "vkGetDeviceProcAddr"))
   {
      s_unsampled_gdpa = (PFN_vkGetDeviceProcAddr)real;
      return (PFN_vkVoidFunction)unsampled_gdpa;
   }
   if (!strcmp(name, "vkCreateSwapchainKHR"))
   {
      s_unsampled_create = (PFN_vkCreateSwapchainKHR)real;
      return (PFN_vkVoidFunction)unsampled_create;
   }
   return real;
}

/* Where vulkan_common.c hands the loader over; see the Makefile. */
void __real_vulkan_symbol_wrapper_init(PFN_vkGetInstanceProcAddr gipa);
void __wrap_vulkan_symbol_wrapper_init(PFN_vkGetInstanceProcAddr gipa);
void __wrap_vulkan_symbol_wrapper_init(PFN_vkGetInstanceProcAddr gipa)
{
   s_timing_gipa = gipa;
   __real_vulkan_symbol_wrapper_init(s_timing ? timing_gipa
         : s_unsampled ? unsampled_gipa : gipa);
}

/* The swapchain's images are sampled where the surface makes them so,
 * and the context comes up, and says so, where it does not. A surface
 * that refused once is not asked again. */
static int test_unsampled_swapchain(void)
{
   gfx_ctx_vulkan_data_t vk;
   int mode;
   int fail = 0;

   reset_counts();
   for (mode = UNSAMPLED_OFF; mode <= UNSAMPLED_REFUSES && !fail; mode++)
   {
      unsigned asks;
      bool unsampled;
      s_unsampled      = mode;
      s_sampled_asks   = 0;
      s_unsampled_made = 0;
      if (!context_up(&vk))
      {
         s_unsampled = UNSAMPLED_OFF;
         fprintf(stderr, "FAIL: no context on a surface whose swapchain"
               " images are not sampled (stand-in %d)\n", mode);
         return 1;
      }
      /* Another swapchain for the same surface */
      vkDeviceWaitIdle(vk.context.device);
      if (!vulkan_create_swapchain(&vk, VIDEO_SCALE_PACK(640, 480), 1))
         fail = 1;
      asks      = s_sampled_asks;
      unsampled = (vk.context.flags & VK_CTX_FLAG_SWAPCHAIN_UNSAMPLED) != 0;
      if (     fail
            || unsampled != (mode != UNSAMPLED_OFF)
            || asks != (mode == UNSAMPLED_REFUSES ? 1u : 0u)
            || s_unsampled_made != (mode != UNSAMPLED_OFF ? 2u : 0u))
      {
         fprintf(stderr, "FAIL: stand-in %d: two swapchains took %u asks for"
               " sampled images, %u were made without, and the context"
               " says its images are %ssampled\n", mode, asks,
               s_unsampled_made, unsampled ? "not " : "");
         fail = 1;
      }
      vulkan_surface_destroy(&vk);
      vkDeviceWaitIdle(vk.context.device);
      vulkan_context_destroy(&vk, true);
   }
   s_unsampled = UNSAMPLED_OFF;

   if (fail)
      return 1;
   return report("a surface whose swapchain images are not sampled");
}

static void timing_show(gfx_ctx_vulkan_data_t *vk, VkCommandBuffer cmd,
      uint32_t frame)
{
   if (!(vk->context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      vulkan_acquire_next_image(vk);
   vk->context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;
   vkDeviceWaitIdle(vk->context.device);
   vk->present_frame = frame;
   mailbox_frame(vk, cmd);
}

/* Everything the stand-in holds, read to the end */
static retro_time_t timing_drain(gfx_ctx_vulkan_data_t *vk, uint32_t *frame)
{
   retro_time_t shown;
   s_timed_ready = s_timed_id;
   do
   {
      shown = vulkan_last_present_time(vk, frame);
   } while (s_timed_given < s_timed_ready);
   return shown;
}

static int test_display_timing(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandPool pool   = VK_NULL_HANDLE;
   VkCommandBuffer cmd  = VK_NULL_HANDLE;
   int fail             = 0;
   retro_time_t last_at = 0;
   uint32_t last_frame  = 0;
   unsigned i;

   reset_counts();
   s_timing         = true;
   s_timed_presents = 0;
   s_timed_ready    = 0;
   s_timed_given    = 0;
   s_timed_lost     = 0;

   if (!context_up(&vk))
   {
      s_timing = false;
      fputs("FAIL: context setup failed for the display timing test\n", stderr);
      return 1;
   }

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType             = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.flags             = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool_info.queueFamilyIndex  = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);
   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, &cmd);

   /* Nothing has asked: no present carries an ID. The first ask finds
    * no report, and the presents after it are timed. */
   timing_show(&vk, cmd, 0);
   timing_show(&vk, cmd, 0);
   if (s_timed_presents || vulkan_last_present_time(&vk, NULL))
   {
      fprintf(stderr, "FAIL: %u presents carried an ID before any report"
            " was asked for\n", s_timed_presents);
      fail = 1;
   }

   /* A frame a present, each reported as soon as it is made */
   for (i = 1; i <= 3 && !fail; i++)
   {
      retro_time_t shown;
      uint32_t frame = 0;
      if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
         vulkan_acquire_next_image(&vk);
      vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;
      vkDeviceWaitIdle(vk.context.device);
      vk.present_frame = i;
      mailbox_frame(&vk, cmd);
      s_timed_ready = s_timed_id;
      shown = vulkan_last_present_time(&vk, &frame);
      if (     s_timed_presents != i || s_timed_id != i
            || shown != (retro_time_t)i * 1000 || frame != i)
      {
         fprintf(stderr, "FAIL: present %u: %u carried an ID, the last %u,"
               " and frame %u was shown at %ld\n", i, s_timed_presents,
               (unsigned)s_timed_id, (unsigned)frame, (long)shown);
         fail = 1;
      }
   }

   /* Two presents a frame, as at a swap interval of 2, reported two
    * presents late - the newest is then a frame's second - and nothing
    * at all on every third ask, so the next brings several. The answer
    * is always of a frame's first present,
    * so two answers are as far apart as their frames; with nothing new
    * it is the last one again. Frame f's presents are 2f - 4 and
    * 2f - 3 here, after the three above. The driver never reports
    * frame 9's first present, and its second does not stand in. */
   s_timed_lost = 2 * 9 - 4;
   for (i = 4; i <= 15 && !fail; i++)
   {
      retro_time_t shown;
      uint32_t frame = 0;
      unsigned k;
      for (k = 0; k < 2; k++)
      {
         if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
            vulkan_acquire_next_image(&vk);
         vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;
         vkDeviceWaitIdle(vk.context.device);
         vk.present_frame = i;
         mailbox_frame(&vk, cmd);
      }
      if (i % 3)
         s_timed_ready = s_timed_id - 2;
      shown = vulkan_last_present_time(&vk, &frame);
      if (     !frame || frame > i || frame == 9
            || shown != (retro_time_t)(frame > 3 ? 2 * frame - 4 : frame) * 1000
            || (!(i % 3) && (shown != last_at || frame != last_frame))
            || (int32_t)(frame - last_frame) < 0)
      {
         fprintf(stderr, "FAIL: after frame %u the driver's last report,"
               " of present %u, gave frame %u shown at %ld (before it"
               " frame %u at %ld)\n", i, (unsigned)s_timed_given,
               (unsigned)frame, (long)shown, (unsigned)last_frame,
               (long)last_at);
         fail = 1;
      }
      last_at    = shown;
      last_frame = frame;
   }
   if (!fail && last_frame < 12)
   {
      fprintf(stderr, "FAIL: the reports stopped at frame %u\n",
            (unsigned)last_frame);
      fail = 1;
   }

   /* The asking stops: the IDs do, VULKAN_PRESENT_FRAMES presents on */
   if (!fail)
   {
      unsigned before = s_timed_presents;
      for (i = 0; i < VULKAN_PRESENT_FRAMES + 2; i++)
         timing_show(&vk, cmd, 16 + i);
      if (s_timed_presents != before + VULKAN_PRESENT_FRAMES)
      {
         fprintf(stderr, "FAIL: %u of %u presents carried an ID after the"
               " last ask\n", s_timed_presents - before,
               (unsigned)VULKAN_PRESENT_FRAMES + 2);
         fail = 1;
      }
   }

   /* Asked again between a frame's two presents: the second is the
    * first to carry an ID and is not taken for the frame's first. The
    * frame after it is timed as before. */
   if (!fail)
   {
      uint32_t frame = 0;
      uint32_t old   = 0;
      timing_show(&vk, cmd, 100);
      timing_drain(&vk, &old);
      timing_show(&vk, cmd, 100);
      timing_drain(&vk, &frame);
      if (frame != old || frame == 100)
      {
         fprintf(stderr, "FAIL: frame 100's second present was reported"
               " as its first (frame %u, before it %u)\n",
               (unsigned)frame, (unsigned)old);
         fail = 1;
      }
      timing_show(&vk, cmd, 101);
      if (     timing_drain(&vk, &frame) != (retro_time_t)s_timed_id * 1000
            || frame != 101)
      {
         fprintf(stderr, "FAIL: frame 101 was not timed after the asking"
               " resumed (frame %u)\n", (unsigned)frame);
         fail = 1;
      }
   }

   vulkan_surface_destroy(&vk);
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);
   s_timing = false;

   if (fail)
      return 1;
   return report("presents the device reports the time of, late and several at a time");
}

/* Emulated mailbox: with vsync on and a swap interval of 0 asked for
 * (fast-forward), the swapchain stays in FIFO and a second thread does
 * the acquiring, so the presenting thread never blocks on the display:
 * it asks, and draws the frames for which an image has come back.
 *
 * The two threads pass a request and an answer back and forth. That
 * was a mutex and a condition variable; it is three atomic words and
 * two eventcounts now. What has to hold either way:
 *
 *   - frames keep coming: every request is answered, and the image it
 *     names is one the presenting thread can render to and present
 *     (the validation layer checks each one);
 *   - switching emulation off, with a request possibly in flight, ends
 *     with an image acquired and the acquire thread joined;
 *   - so does tearing the swapchain down while it is on.
 *
 * Run under ThreadSanitizer this is also the check on the hand-over
 * itself (make SANITIZER=thread). */
static int test_emulated_mailbox(void)
{
   gfx_ctx_vulkan_data_t vk;
   VkCommandPoolCreateInfo pool_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandPool pool   = VK_NULL_HANDLE;
   VkCommandBuffer cmd  = VK_NULL_HANDLE;
   unsigned frames      = 0;
   unsigned asks        = 0;
   unsigned round;
   int fail             = 0;

   reset_counts();

   if (!context_up(&vk))
   {
      fputs("FAIL: context setup failed for the mailbox test\n", stderr);
      return 1;
   }
   if (!(vk.flags & VK_DATA_FLAG_EMULATE_MAILBOX))
   {
      /* Not compiled in for this platform. */
      vulkan_context_destroy(&vk, true);
      puts("[skip] emulated mailbox is not available here");
      return 0;
   }

   memset(&pool_info, 0, sizeof(pool_info));
   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool_info.queueFamilyIndex = vk.context.graphics_queue_index;
   vkCreateCommandPool(vk.context.device, &pool_info, NULL, &pool);
   memset(&cmd_info, 0, sizeof(cmd_info));
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.commandPool        = pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   vkAllocateCommandBuffers(vk.context.device, &cmd_info, &cmd);

   /* A swapchain is marked invalid when it is made, until the driver
    * has rebuilt what hangs off it; only then are interval changes
    * applied to it in place, which is where emulation is switched on
    * and off. This test is the driver here. */
   vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;

   for (round = 0; round < 3 && !fail; round++)
   {
      unsigned want = frames + 40;

      /* Fast-forward with vsync on: emulation comes up. The swapchain
       * is made from the context's copy, as a frame would set it. */
      vk.context.swapchain_settings.vsync = true;
      if (     !vulkan_create_swapchain(&vk, vk.context.swapchain_dims, 0)
            || !(vk.flags & VK_DATA_FLAG_EMULATING_MAILBOX)
            || vk.mailbox.swapchain == VK_NULL_HANDLE)
      {
         fputs("FAIL: mailbox emulation did not come up\n", stderr);
         fail = 1;
         break;
      }
      vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;

      while (frames < want && asks < 200000)
      {
         if (vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         {
            /* The one command buffer is reused: wait out its last use. */
            vkDeviceWaitIdle(vk.context.device);
            mailbox_frame(&vk, cmd);
            frames++;
         }
         /* Non-blocking: no image yet is a frame the driver skips. */
         vulkan_acquire_next_image(&vk);
         asks++;
         if (!(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
            retro_sleep(1);
      }
      if (frames < want)
      {
         fprintf(stderr, "FAIL: only %u frame(s) got an image in %u asks\n",
               frames, asks);
         fail = 1;
         break;
      }

      if (round == 2)
         break;   /* the last round is torn down with emulation on */

      /* Fast-forward released: emulation goes, with an image in hand. */
      if (     !vulkan_create_swapchain(&vk, vk.context.swapchain_dims, 1)
            || (vk.flags & VK_DATA_FLAG_EMULATING_MAILBOX)
            || vk.mailbox.swapchain != VK_NULL_HANDLE
            || !(vk.context.flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      {
         fputs("FAIL: leaving mailbox emulation did not end with an"
               " image acquired and the acquire thread gone\n", stderr);
         fail = 1;
      }
      vk.context.flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;
   }
   vk.context.swapchain_settings.vsync = false;

   vulkan_surface_destroy(&vk);
   vkDeviceWaitIdle(vk.context.device);
   vkDestroyCommandPool(vk.context.device, pool, NULL);
   vulkan_context_destroy(&vk, true);

   if (fail)
      return 1;
   printf("       emulated mailbox: %u frames from %u asks\n", frames, asks);
   return report("emulated mailbox, on, off and torn down");
}

/* vulkan_find_memory_type() picks the heap for every allocation
 * the backend makes; a wrong answer is a validation error at the
 * first vkBindImageMemory rather than here, so check the
 * contract directly. */
static int test_memory_type_selection(void)
{
   gfx_ctx_vulkan_data_t vk;
   uint32_t i, checked = 0;
   int fail = 0;

   reset_counts();

   if (!context_up(&vk))
   {
      fputs("FAIL: context setup failed\n", stderr);
      return 1;
   }

   for (i = 0; i < vk.context.memory_properties.memoryTypeCount; i++)
   {
      const VkMemoryPropertyFlags want =
         vk.context.memory_properties.memoryTypes[i].propertyFlags;
      uint32_t got;

      if (!want)
         continue;

      checked++;
      got = vulkan_find_memory_type(&vk.context.memory_properties,
            1u << i, want);

      if (got >= vk.context.memory_properties.memoryTypeCount)
      {
         fprintf(stderr,
               "FAIL: memory type %u advertises 0x%x but"
               " vulkan_find_memory_type() could not match it\n",
               i, (unsigned)want);
         fail = 1;
         break;
      }
      if (!(vk.context.memory_properties.memoryTypes[got].propertyFlags
               & want))
      {
         fprintf(stderr,
               "FAIL: asked for 0x%x, got type %u with 0x%x\n",
               (unsigned)want, got,
               (unsigned)vk.context.memory_properties
                  .memoryTypes[got].propertyFlags);
         fail = 1;
         break;
      }
   }

   vulkan_context_destroy(&vk, true);

   if (fail)
      return 1;
   if (!checked)
   {
      fputs("FAIL: no memory types to check\n", stderr);
      return 1;
   }

   printf("[pass] all %u advertised memory type(s) are selectable\n",
         checked);
   return 0;
}

int main(void)
{
   int skipped = 0;
   int ret     = 0;

   if (!(s_dpy = XOpenDisplay(NULL)))
   {
      fputs("SKIP: no X display (try Xvfb; see the header"
            " of this file)\n", stderr);
      return SKIP_EXIT_CODE;
   }
   s_win = XCreateSimpleWindow(s_dpy, DefaultRootWindow(s_dpy),
         0, 0, 640, 480, 0, 0, 0);
   XMapWindow(s_dpy, s_win);
   XSync(s_dpy, False);

   if (test_context_init_destroy(&skipped))
      ret = 1;
   else if (skipped)
      ret = SKIP_EXIT_CODE;
   else if (test_context_cycle())
      ret = 1;
   else if (test_memory_type_selection())
      ret = 1;
   else if (test_present_then_teardown())
      ret = 1;
   else if (test_unsubmitted_acquires())
      ret = 1;
   else if (test_failed_present())
      ret = 1;
   else if (test_suboptimal_present())
      ret = 1;
   else if (test_emulated_mailbox())
      ret = 1;
   else if (test_display_timing())
      ret = 1;
   else if (test_unsampled_swapchain())
      ret = 1;

   XDestroyWindow(s_dpy, s_win);
   XCloseDisplay(s_dpy);

   if (ret == 0)
      puts("ALL OK");
   return ret;
}
