/* Runs the driver's render pass makers against a fake device that keeps
 * each pass's dependency. The frame waits on the acquire semaphore at
 * the colour output stage, so a pass that moves a swapchain image out of
 * UNDEFINED has to start its dependency there; and passes that share
 * pipelines and framebuffers must all declare the same one. */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>

#include <vulkan/vulkan_core.h>

#define MAX_PASSES 16

struct made_pass
{
   VkSubpassDependency dependency;
   VkImageLayout initial;
   unsigned dependencies;
};

static struct made_pass made[MAX_PASSES];
static unsigned num_made;

struct test_context
{
   VkDevice device;
   VkFormat swapchain_format;
};

typedef struct
{
   struct test_context *context;
   VkRenderPass render_pass;
   VkRenderPass keep_render_pass;
   VkRenderPass sdr_render_pass;
   struct
   {
      VkRenderPass keep_sdr_pass;
   } bloom;
   struct
   {
      VkRenderPass render_pass;
      VkRenderPass ui_render_pass;
      VkRenderPass compose_pass;
      VkFormat ui_format;
   } views;
} vk_t;

static VkResult test_create_render_pass(VkDevice device,
      const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkRenderPass *pass)
{
   struct made_pass *m = &made[num_made];
   (void)device;
   (void)alloc;
   if (num_made >= MAX_PASSES)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   memset(m, 0, sizeof(*m));
   m->initial      = info->pAttachments[0].initialLayout;
   m->dependencies = info->dependencyCount;
   if (info->dependencyCount)
      m->dependency = info->pDependencies[0];
   num_made++;
   memset(pass, 0, sizeof(*pass));
   return VK_SUCCESS;
}
#define vkCreateRenderPass test_create_render_pass

#include "production_passes.h"

static unsigned check(const struct made_pass *m, unsigned index)
{
   const VkSubpassDependency *d = &m->dependency;
   const VkSubpassDependency *f = &made[0].dependency;

   if (m->dependencies != 1)
   {
      printf("[FAIL] pass %u: %u dependencies, not 1\n", index,
            m->dependencies);
      return 1;
   }
   if (     d->srcSubpass != VK_SUBPASS_EXTERNAL
         || d->dstSubpass != 0
         || !(d->srcStageMask & VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
         || !(d->dstStageMask & VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)
         || !(d->dstAccessMask & VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT))
   {
      printf("[FAIL] pass %u: not ordered after the acquire\n", index);
      return 1;
   }
   if (     d->srcStageMask    != f->srcStageMask
         || d->dstStageMask    != f->dstStageMask
         || d->srcAccessMask   != f->srcAccessMask
         || d->dstAccessMask   != f->dstAccessMask
         || d->dependencyFlags != f->dependencyFlags)
   {
      printf("[FAIL] pass %u: not compatible with the first\n", index);
      return 1;
   }
   return 0;
}

int main(void)
{
   vk_t vk;
   struct test_context context;
   VkRenderPass target;
   unsigned i;
   unsigned failures = 0;

   memset(&vk, 0, sizeof(vk));
   memset(&context, 0, sizeof(context));
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   vk.context               = &context;

   vulkan_init_render_pass(&vk);
   if (     !num_made
         || made[0].initial != VK_IMAGE_LAYOUT_UNDEFINED)
   {
      printf("[FAIL] the swapchain's pass is not the first made\n");
      failures++;
   }
   if (!vulkan_target_render_pass(&vk, VK_FORMAT_R16G16B16A16_SFLOAT,
            VK_ATTACHMENT_LOAD_OP_CLEAR, &target))
   {
      printf("[FAIL] no target pass\n");
      failures++;
   }

   for (i = 0; i < num_made; i++)
      failures += check(&made[i], i);

   if (failures)
      return 1;
   printf("[PASS] %u passes start after the acquire\n", num_made);
   return 0;
}
