/* gfx/drivers_shader/shader_vulkan.c's filter chain creation with each
 * allocation it makes failed in turn: slang_chain_new() gives a chain
 * with every pass and every deferred-disposal queue it was asked for,
 * or none, and what a failed one made is freed (ASan, LSan).
 *
 * The file is compiled into this one (slang_chain_new() is static)
 * with malloc(), calloc() and realloc() routed through the test. The
 * Vulkan entry points it calls go through the real symbol wrapper,
 * pointed here at mocks that hand out handles and host memory; the
 * rest of what the file links against is stood in for in stubs.c. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned alloc_calls; /* allocations so far */
static unsigned fail_at;     /* the one to fail, 1-based; 0 none */

static void *test_malloc(size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return malloc(size);
}

static void *test_calloc(size_t n, size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return calloc(n, size);
}

static void *test_realloc(void *p, size_t size)
{
   if (++alloc_calls == fail_at)
      return NULL;
   return realloc(p, size);
}

#define malloc(size)     test_malloc(size)
#define calloc(n, size)  test_calloc(n, size)
#define realloc(p, size) test_realloc(p, size)
#include "../../../gfx/drivers_shader/shader_vulkan.c"
#undef malloc
#undef calloc
#undef realloc

static unsigned failures;

extern int      test_sensor_readers;
extern unsigned test_sensor_borrows;

#define CHECK(cond, ...) do { if (!(cond)) { \
   printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

/* ---- Vulkan ---- */
static uint64_t next_handle = 1;
static int      live_objects;

#define MOCK_CREATE(name, Info, Handle) \
   static VkResult VKAPI_CALL name(VkDevice d, const Info *i, \
         const VkAllocationCallbacks *a, Handle *out) \
   { (void)d; (void)i; (void)a; *out = (Handle)(uintptr_t)next_handle++; \
     live_objects++; return VK_SUCCESS; }
#define MOCK_DESTROY(name, Handle) \
   static void VKAPI_CALL name(VkDevice d, Handle h, \
         const VkAllocationCallbacks *a) \
   { (void)d; (void)a; if (h != VK_NULL_HANDLE) live_objects--; }

static unsigned fence_waits, submits, lut_copies, lut_reads;

MOCK_CREATE(mock_create_buffer,  VkBufferCreateInfo,  VkBuffer)
MOCK_DESTROY(mock_destroy_buffer, VkBuffer)
MOCK_CREATE(mock_create_sampler, VkSamplerCreateInfo, VkSampler)
MOCK_DESTROY(mock_destroy_sampler, VkSampler)

static VkResult VKAPI_CALL mock_allocate_memory(VkDevice d,
      const VkMemoryAllocateInfo *i, const VkAllocationCallbacks *a,
      VkDeviceMemory *out)
{
   void *host = malloc((size_t)i->allocationSize);
   (void)d; (void)a;
   if (!host)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   *out = (VkDeviceMemory)(uintptr_t)host;
   live_objects++;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_free_memory(VkDevice d, VkDeviceMemory m,
      const VkAllocationCallbacks *a)
{
   (void)d; (void)a;
   if (m != VK_NULL_HANDLE)
   {
      free((void*)(uintptr_t)m);
      live_objects--;
   }
}

static VkResult VKAPI_CALL mock_map_memory(VkDevice d, VkDeviceMemory m,
      VkDeviceSize off, VkDeviceSize size, VkMemoryMapFlags f, void **p)
{
   (void)d; (void)size; (void)f;
   *p = (char*)(uintptr_t)m + off;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_unmap_memory(VkDevice d, VkDeviceMemory m)
{ (void)d; (void)m; }

static void VKAPI_CALL mock_buffer_requirements(VkDevice d, VkBuffer b,
      VkMemoryRequirements *r)
{
   (void)d; (void)b;
   r->size           = 4096;
   r->alignment      = 256;
   r->memoryTypeBits = 1;
}

static VkResult VKAPI_CALL mock_bind_buffer_memory(VkDevice d, VkBuffer b,
      VkDeviceMemory m, VkDeviceSize off)
{ (void)d; (void)b; (void)m; (void)off; return VK_SUCCESS; }

static void mock_install(void)
{
   vkCreateBuffer               = mock_create_buffer;
   vkDestroyBuffer              = mock_destroy_buffer;
   vkCreateSampler              = mock_create_sampler;
   vkDestroySampler             = mock_destroy_sampler;
   vkAllocateMemory             = mock_allocate_memory;
   vkFreeMemory                 = mock_free_memory;
   vkMapMemory                  = mock_map_memory;
   vkUnmapMemory                = mock_unmap_memory;
   vkGetBufferMemoryRequirements= mock_buffer_requirements;
   vkBindBufferMemory           = mock_bind_buffer_memory;
}

/* gfx/common/vulkan_common.c's memory helpers, over the mocks: the
 * device has one memory type */
uint32_t vulkan_find_memory_type(
      const VkPhysicalDeviceMemoryProperties *mem_props,
      uint32_t device_reqs, uint32_t host_reqs)
{ (void)mem_props; (void)device_reqs; (void)host_reqs; return 0; }

VkResult vulkan_allocate_cpu_write_memory(VkDevice device,
      const VkPhysicalDeviceMemoryProperties *mem_props,
      uint32_t type_bits, const VkMemoryAllocateInfo *alloc,
      VkDeviceMemory *mem)
{
   (void)mem_props; (void)type_bits;
   return vkAllocateMemory(device, alloc, NULL, mem);
}

static unsigned submission_waits;
static void wait_submissions(void *handle) { (void)handle; submission_waits++; }

#define PASSES  3
#define INDICES 3

/* The render pass a target is drawn with, as created */
static VkAttachmentLoadOp last_load_op;
static VkResult VKAPI_CALL mock_create_render_pass(VkDevice d,
      const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *a,
      VkRenderPass *out)
{
   (void)d; (void)a;
   last_load_op = info->pAttachments[0].loadOp;
   *out = (VkRenderPass)(uintptr_t)0x2000;
   return VK_SUCCESS;
}

/* What a pass's commands did to its target */
static VkImageLayout first_old_layout;
static unsigned      barriers, clears;
static VkRect2D      render_area;
static void VKAPI_CALL mock_barrier(VkCommandBuffer c, VkPipelineStageFlags s,
      VkPipelineStageFlags d, VkDependencyFlags f, uint32_t mn,
      const VkMemoryBarrier *m, uint32_t bn, const VkBufferMemoryBarrier *b,
      uint32_t in, const VkImageMemoryBarrier *i)
{
   (void)c; (void)s; (void)d; (void)f; (void)mn; (void)m; (void)bn; (void)b;
   if (in && !barriers++)
      first_old_layout = i[0].oldLayout;
}
static void VKAPI_CALL mock_clear_image(VkCommandBuffer c, VkImage i,
      VkImageLayout l, const VkClearColorValue *v, uint32_t n,
      const VkImageSubresourceRange *r)
{ (void)c; (void)i; (void)l; (void)v; (void)n; (void)r; clears++; }
static void VKAPI_CALL mock_begin_render_pass(VkCommandBuffer c,
      const VkRenderPassBeginInfo *info, VkSubpassContents s)
{ (void)c; (void)s; render_area = info->renderArea; }
static void VKAPI_CALL mock_cmd_nop(void) { }

/* A subframe of the rolling scanline simulation draws one band of a
 * pass's target and keeps the rest: the render area is the band and
 * the target is not discarded, cleared once when new; any other frame
 * draws the whole target from undefined contents. */
static void test_scanline_band(struct vulkan_filter_chain *chain)
{
   struct slang_pass *pass = chain->passes[0];
   struct slang_framebuffer fb;
   Texture original, source;
   VkViewport vp;
   VkDescriptorSet sets[INDICES];
   unsigned frame;

   vkCmdPipelineBarrier   = mock_barrier;
   vkCmdClearColorImage   = mock_clear_image;
   vkCmdBeginRenderPass   = mock_begin_render_pass;
   vkCmdBindPipeline      = (PFN_vkCmdBindPipeline)mock_cmd_nop;
   vkCmdBindDescriptorSets= (PFN_vkCmdBindDescriptorSets)mock_cmd_nop;
   vkCmdBindVertexBuffers = (PFN_vkCmdBindVertexBuffers)mock_cmd_nop;
   vkCmdSetViewport       = (PFN_vkCmdSetViewport)mock_cmd_nop;
   vkCmdSetScissor        = (PFN_vkCmdSetScissor)mock_cmd_nop;
   vkCmdDraw              = (PFN_vkCmdDraw)mock_cmd_nop;
   vkCmdEndRenderPass     = (PFN_vkCmdEndRenderPass)mock_cmd_nop;

   memset(&fb, 0, sizeof(fb));
   fb.size_dims   = VIDEO_SCALE_PACK(64, 64);
   fb.image       = (VkImage)(uintptr_t)0x3000;
   fb.levels      = 1;
   memset(&original, 0, sizeof(original));
   memset(&source, 0, sizeof(source));
   original.texture.dims = source.texture.dims = VIDEO_SCALE_PACK(64, 64);
   memset(&vp, 0, sizeof(vp));
   memset(sets, 0, sizeof(sets));
   pass->framebuffer            = &fb;
   pass->sets                   = sets;
   pass->final_pass             = false;
   pass->pass_info.scale_type_x = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
   pass->pass_info.scale_type_y = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
   pass->pass_info.scale_x      = 1.0f;
   pass->pass_info.scale_y      = 1.0f;

   pass->common->simulate_scanline = true;
   pass->common->total_subframes   = 4;
   for (frame = 0; frame < 2; frame++)
   {
      pass->common->current_subframe = 2;
      barriers = clears = 0;
      slang_pass_build_commands(pass, NULL, VK_NULL_HANDLE, &original,
            &source, &vp, NULL, true);
      CHECK(render_area.offset.y == 16 && render_area.extent.height == 16
            && render_area.extent.width == 64,
            "subframe 2 of 4 draws rows 16-31: %d + %u", render_area.offset.y,
            render_area.extent.height);
      CHECK(clears == (frame ? 0u : 1u), "the new target is cleared once: %u", clears);
      CHECK(first_old_layout == (frame ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
               : VK_IMAGE_LAYOUT_UNDEFINED) && fb.defined,
            "the target keeps its contents");
   }

   pass->common->simulate_scanline = false;
   barriers = clears = 0;
   slang_pass_build_commands(pass, NULL, VK_NULL_HANDLE, &original,
         &source, &vp, NULL, true);
   CHECK(render_area.offset.y == 0 && render_area.extent.height == 64 && !clears
         && first_old_layout == VK_IMAGE_LAYOUT_UNDEFINED,
         "without the simulation the whole target is drawn, contents discarded");
   pass->framebuffer = NULL;
   pass->sets        = NULL;
}

/* A pass whose fragment stage can discard draws to a target cleared to
 * transparent black, as glcore and D3D clear theirs; one that writes
 * every pixel keeps the cheaper don't-care load. */
static void test_discard_clears(void)
{
   /* header; OpConstant %t %c 252 (an operand that looks like OpKill);
    * then OpKill, OpTerminateInvocation or OpDemoteToHelperInvocation */
   uint32_t words[10] = { 0x07230203, 0x10000, 0, 16, 0,
      (4u << 16) | 43, 1, 2, 252, 0 };
   VkRenderPass rp = VK_NULL_HANDLE;

   words[9] = (1u << 16) | 253;   /* OpReturn */
   CHECK(!spirv_can_discard(words, 10), "a stage without discard");
   words[9] = (1u << 16) | 252;
   CHECK(spirv_can_discard(words, 10), "OpKill");
   words[9] = (1u << 16) | 4416;
   CHECK(spirv_can_discard(words, 10), "OpTerminateInvocation");
   words[9] = (1u << 16) | 5380;
   CHECK(spirv_can_discard(words, 10), "OpDemoteToHelperInvocation");
   CHECK(!spirv_can_discard(NULL, 0), "no stage");

   vkCreateRenderPass = mock_create_render_pass;
   CHECK(vulkan_initialize_render_pass((VkDevice)(uintptr_t)0x1000,
            VK_FORMAT_R8G8B8A8_UNORM, true, &rp)
         && last_load_op == VK_ATTACHMENT_LOAD_OP_CLEAR,
         "a discarding pass's target is cleared");
   CHECK(vulkan_initialize_render_pass((VkDevice)(uintptr_t)0x1000,
            VK_FORMAT_R8G8B8A8_UNORM, false, &rp)
         && last_load_op == VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         "any other pass's target is not");
}

/* ---- Replay ---- */
MOCK_CREATE(mock_create_image, VkImageCreateInfo, VkImage)
MOCK_DESTROY(mock_destroy_image, VkImage)
MOCK_CREATE(mock_create_image_view, VkImageViewCreateInfo, VkImageView)
MOCK_DESTROY(mock_destroy_image_view, VkImageView)
MOCK_CREATE(mock_create_framebuffer, VkFramebufferCreateInfo, VkFramebuffer)
MOCK_DESTROY(mock_destroy_framebuffer, VkFramebuffer)
MOCK_DESTROY(mock_destroy_render_pass, VkRenderPass)

static void VKAPI_CALL mock_image_requirements(VkDevice d, VkImage i,
      VkMemoryRequirements *r)
{
   (void)d; (void)i;
   r->size           = 4096;
   r->alignment      = 256;
   r->memoryTypeBits = 1;
}

static VkResult VKAPI_CALL mock_bind_image_memory(VkDevice d, VkImage i,
      VkDeviceMemory m, VkDeviceSize off)
{ (void)d; (void)i; (void)m; (void)off; return VK_SUCCESS; }

/* The view each binding of the final pass's set was last written. */
static VkImageView written_view[4];
static void VKAPI_CALL mock_update_sets(VkDevice d, uint32_t n,
      const VkWriteDescriptorSet *w, uint32_t cn, const VkCopyDescriptorSet *c)
{
   uint32_t i;
   (void)d; (void)cn; (void)c;
   for (i = 0; i < n; i++)
      if (w[i].dstBinding < 4 && w[i].pImageInfo)
         written_view[w[i].dstBinding] = w[i].pImageInfo[0].imageView;
}

/* A replay of the last frame's final pass, in a later frame and at
 * another size, reads what that pass read: the second pass's output as
 * the frame left it - not the framebuffer the feedback swap gave it -
 * that pass's feedback, the history the frame saw, and that frame's
 * count; and swaps no feedback. */
static void test_replay(struct vulkan_filter_chain *chain)
{
   struct slang_pass *last = chain->passes[PASSES - 1];
   struct slang_pass *prev = chain->passes[PASSES - 2];
   slang_texture_semantic_meta source_meta[1], feedback_meta[PASSES - 1];
   slang_texture_semantic_meta history_meta[2];
   slang_texture_semantic_meta unread[SLANG_NUM_TEXTURE_SEMANTICS];
   struct slang_framebuffer swapped, feedback;
   unsigned i;
   VkDescriptorSet sets[INDICES];
   uint32_t push[4];
   VkViewport vp;
   float mvp[16];

   vkUpdateDescriptorSets = mock_update_sets;
   vkCmdPipelineBarrier   = mock_barrier;
   vkCmdBindPipeline      = (PFN_vkCmdBindPipeline)mock_cmd_nop;
   vkCmdBindDescriptorSets= (PFN_vkCmdBindDescriptorSets)mock_cmd_nop;
   vkCmdBindVertexBuffers = (PFN_vkCmdBindVertexBuffers)mock_cmd_nop;
   vkCmdSetViewport       = (PFN_vkCmdSetViewport)mock_cmd_nop;
   vkCmdSetScissor        = (PFN_vkCmdSetScissor)mock_cmd_nop;
   vkCmdDraw              = (PFN_vkCmdDraw)mock_cmd_nop;

   CHECK(!vulkan_filter_chain_replay_ready(chain),
         "a chain with no frame drawn is ready to replay");

   memset(unread, 0, sizeof(unread));
   for (i = 0; i < SLANG_NUM_TEXTURE_SEMANTICS; i++)
   {
      last->reflection.semantic_textures[i].data = &unread[i];
      last->reflection.semantic_textures[i].size = 1;
   }
   memset(source_meta, 0, sizeof(source_meta));
   memset(feedback_meta, 0, sizeof(feedback_meta));
   memset(history_meta, 0, sizeof(history_meta));
   source_meta[0].texture              = true;
   source_meta[0].binding              = 0;
   feedback_meta[PASSES - 2].texture   = true;
   feedback_meta[PASSES - 2].binding   = 1;
   history_meta[1].texture             = true;
   history_meta[1].binding             = 2;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_SOURCE].data = source_meta;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_SOURCE].size = 1;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].data = feedback_meta;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_FEEDBACK].size = PASSES - 1;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].data = history_meta;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].size = 2;
   last->reflection.semantics[SLANG_SEMANTIC_FRAME_COUNT].push_constant = true;
   last->reflection.semantics[SLANG_SEMANTIC_FRAME_COUNT].push_constant_offset = 0;
   memset(push, 0, sizeof(push));
   memset(sets, 0, sizeof(sets));
   last->push.buffer = push;
   last->push.stages = 0;
   last->sets        = sets;
   last->final_pass  = true;
   last->framebuffer = NULL;

   /* As the last frame left the chain: the second pass's output was
    * frame A, the feedback swap gave it the other framebuffer. */
   memset(&swapped, 0, sizeof(swapped));
   memset(&feedback, 0, sizeof(feedback));
   swapped.view       = (VkImageView)(uintptr_t)0xB1;
   swapped.size_dims  = VIDEO_SCALE_PACK(64, 32);
   feedback.view      = (VkImageView)(uintptr_t)0xA1;
   feedback.size_dims = VIDEO_SCALE_PACK(64, 32);
   prev->framebuffer  = &swapped;
   prev->fb_feedback  = &feedback;
   texture_array_resize(&chain->common.pass_outputs,
         &chain->common.num_pass_outputs, PASSES);
   texture_array_resize(&chain->common.fb_feedback,
         &chain->common.num_fb_feedback, PASSES - 1);
   texture_array_resize(&chain->common.original_history,
         &chain->common.num_original_history, 1);
   chain->common.pass_outputs[PASSES - 2].texture.view = (VkImageView)(uintptr_t)0xA1;
   chain->common.pass_outputs[PASSES - 2].texture.dims = VIDEO_SCALE_PACK(64, 32);
   chain->common.fb_feedback[PASSES - 2].texture.view  = (VkImageView)(uintptr_t)0xF1;
   chain->common.fb_feedback[PASSES - 2].texture.dims  = VIDEO_SCALE_PACK(64, 32);
   chain->common.original_history[0].texture.view      = (VkImageView)(uintptr_t)0xC1;
   chain->common.original_history[0].texture.dims      = VIDEO_SCALE_PACK(64, 32);
   chain->input_texture.view  = (VkImageView)(uintptr_t)0xD1;
   chain->input_texture.dims  = VIDEO_SCALE_PACK(64, 32);
   chain->drawn             = true;
   chain->drawn_frame_count = 7;
   last->frame_count        = 9;

   CHECK(vulkan_filter_chain_replay_ready(chain), "no replay after a frame");
   memset(&vp, 0, sizeof(vp));
   vp.width  = 80.0f;
   vp.height = 40.0f;
   build_identity_matrix(mvp);
   memset(written_view, 0, sizeof(written_view));
   vulkan_filter_chain_build_viewport_pass_replay(chain, VK_NULL_HANDLE,
         &vp, mvp);
   CHECK(written_view[0] == (VkImageView)(uintptr_t)0xA1,
         "replay Source: view %p, want the frame's output",
         (void*)(uintptr_t)written_view[0]);
   CHECK(written_view[1] == (VkImageView)(uintptr_t)0xF1,
         "replay PassFeedback: view %p", (void*)(uintptr_t)written_view[1]);
   CHECK(written_view[2] == (VkImageView)(uintptr_t)0xC1,
         "replay OriginalHistory1: view %p", (void*)(uintptr_t)written_view[2]);
   CHECK(push[0] == 7, "replay drew with count %u, want 7", push[0]);
   CHECK(last->frame_count == 9, "replay left the count at %u",
         (unsigned)last->frame_count);
   CHECK(prev->framebuffer == &swapped && prev->fb_feedback == &feedback,
         "replay swapped the feedback buffers");

   prev->framebuffer = NULL;
   prev->fb_feedback = NULL;
   memset(&last->reflection, 0, sizeof(last->reflection));
   last->push.buffer = NULL;
   last->sets        = NULL;
}

/* A chain made to replay keeps one history framebuffer more than its
 * passes read, so the frame's input goes where the last frame did not
 * read: a replay still finds that frame's history. */
static void test_history_spare(struct vulkan_filter_chain *chain)
{
   slang_texture_semantic_meta history_meta[3];
   struct slang_pass *last = chain->passes[PASSES - 1];
   unsigned before;

   vkCreateImage                = mock_create_image;
   vkDestroyImage               = mock_destroy_image;
   vkCreateImageView            = mock_create_image_view;
   vkDestroyImageView           = mock_destroy_image_view;
   vkCreateFramebuffer          = mock_create_framebuffer;
   vkDestroyFramebuffer         = mock_destroy_framebuffer;
   vkCreateRenderPass           = mock_create_render_pass;
   vkDestroyRenderPass          = mock_destroy_render_pass;
   vkGetImageMemoryRequirements = mock_image_requirements;
   vkBindImageMemory            = mock_bind_image_memory;

   memset(history_meta, 0, sizeof(history_meta));
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].data = history_meta;
   last->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_ORIGINAL_HISTORY].size = 3;
   /* Any other chain keeps only what its passes read. */
   chain->replay = false;
   CHECK(slang_chain_init_history(chain), "history not made");
   CHECK(chain->num_history == 2 && chain->common.num_original_history == 2,
         "without replay: %u framebuffers for %u read",
         (unsigned)chain->num_history,
         (unsigned)chain->common.num_original_history);
   chain->replay = true;
   CHECK(slang_chain_init_history(chain), "history not made");
   CHECK(chain->num_history == 3 && chain->common.num_original_history == 2,
         "history: %u framebuffers for %u read",
         (unsigned)chain->num_history,
         (unsigned)chain->common.num_original_history);
   if (chain->num_history == 3)
   {
      slang_chain_update_history_info(chain);
      before = gfx_media_history_ring_target(&chain->history_ring, false);
      CHECK(before != gfx_media_history_ring_get(&chain->history_ring, 0)
            && before != gfx_media_history_ring_get(&chain->history_ring, 1),
            "the frame's end writes a slot the frame read");
      CHECK(chain->common.original_history[1].texture.image
            == chain->original_history[1]->image,
            "history 2 is not the ring's second slot");
      gfx_media_history_ring_advance(&chain->history_ring, before);
      gfx_media_history_ring_advance(&chain->history_ring, before);
      gfx_media_history_ring_advance(&chain->history_ring, before);
      slang_chain_update_history_info(chain);
      before = gfx_media_history_ring_target(&chain->history_ring, false);
      CHECK(before != gfx_media_history_ring_get(&chain->history_ring, 0)
            && before != gfx_media_history_ring_get(&chain->history_ring, 1),
            "an aliased history keeps replay's inputs immutable");
   }
   memset(&last->reflection, 0, sizeof(last->reflection));
}

/* The history copy: its source and region */
static VkImage     copied_from;
static VkImageCopy copied_region;
static unsigned    copies;
static void VKAPI_CALL mock_copy_image(VkCommandBuffer c, VkImage src,
      VkImageLayout src_layout, VkImage dst, VkImageLayout dst_layout,
      uint32_t n, const VkImageCopy *regions)
{
   (void)c; (void)src_layout; (void)dst; (void)dst_layout; (void)n;
   copied_from   = src;
   copied_region = regions[0];
   copies++;
}

/* A frame read where it lies in a larger image keeps the chain reading
 * it there with history too: the frame's end copies the history
 * straight out of the frame's rectangle. A frame of its own is copied
 * from its corner. */
static void test_history_in_place(struct vulkan_filter_chain *chain)
{
   unsigned i;
   vkCmdCopyImage = mock_copy_image;
   chain->common.frame_rect = true;
   for (i = 0; i < chain->pass_count; i++)
      chain->passes[i]->frame_copy = false;
   slang_chain_init_frame_in_place(chain);
   CHECK(chain->num_history && vulkan_filter_chain_reads_in_place(chain),
         "a chain with history reads frames where they lie");

   memset(&chain->input_texture, 0, sizeof(chain->input_texture));
   chain->input_texture.image       = (VkImage)(uintptr_t)0x2001;
   chain->input_texture.layout      = VK_IMAGE_LAYOUT_GENERAL;
   chain->input_texture.dims        = VIDEO_SCALE_PACK(64, 32);
   chain->input_texture.padded_dims = VIDEO_SCALE_PACK(256, 128);
   chain->input_texture.origin      = VIDEO_SCALE_PACK(16, 8);
   chain->input_texture.format      = VK_FORMAT_R8G8B8A8_UNORM;
   copies = 0;
   slang_chain_update_history(chain, &chain->deferred_calls[0],
         VK_NULL_HANDLE);
   CHECK(copies == 1 && copied_from == (VkImage)(uintptr_t)0x2001,
         "history: %u copies", copies);
   CHECK(     copied_region.srcOffset.x == 16 && copied_region.srcOffset.y == 8
         && copied_region.extent.width == 64 && copied_region.extent.height == 32
         && !copied_region.dstOffset.x && !copied_region.dstOffset.y,
         "history copied from (%d, %d), %ux%u",
         copied_region.srcOffset.x, copied_region.srcOffset.y,
         copied_region.extent.width, copied_region.extent.height);

   chain->input_texture.padded_dims = 0;
   chain->input_texture.origin      = 0;
   slang_chain_update_history(chain, &chain->deferred_calls[0],
         VK_NULL_HANDLE);
   CHECK(copies == 2 && !copied_region.srcOffset.x && !copied_region.srcOffset.y,
         "a frame of its own copied from (%d, %d)",
         copied_region.srcOffset.x, copied_region.srcOffset.y);
   chain->common.frame_rect = false;
   slang_chain_init_frame_in_place(chain);
}

static bool chain_whole(const struct vulkan_filter_chain *chain)
{
   return chain->pass_count == PASSES && chain->num_deferred == INDICES;
}

/* ---- A final pass's pipelines for other targets ---- */
static VkRenderPass made_against;
static int pipelines_made, pipelines_destroyed, modules_made;
static bool fail_pipelines;

static VkResult VKAPI_CALL mock_create_module(VkDevice d,
      const VkShaderModuleCreateInfo *i, const VkAllocationCallbacks *a,
      VkShaderModule *out)
{
   (void)d; (void)i; (void)a;
   *out = (VkShaderModule)(uintptr_t)next_handle++;
   modules_made++;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_destroy_module(VkDevice d, VkShaderModule m,
      const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (m) modules_made--; }

static VkResult VKAPI_CALL mock_create_pipelines(VkDevice d,
      VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i,
      const VkAllocationCallbacks *a, VkPipeline *out)
{
   (void)d; (void)c; (void)a;
   if (fail_pipelines || n != 1)
      return VK_ERROR_INITIALIZATION_FAILED;
   made_against = i->renderPass;
   *out = (VkPipeline)(uintptr_t)next_handle++;
   pipelines_made++;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_destroy_pipeline(VkDevice d, VkPipeline p,
      const VkAllocationCallbacks *a)
{ (void)d; (void)a; if (p) pipelines_destroyed++; }

/* The final pass draws into another target's pass with a pipeline made
 * against it once and kept, its own again for VK_NULL_HANDLE or the
 * swapchain's; one that can't be made leaves its own; the pipelines go
 * when forgotten or when the pass's own is made again */
static void test_final_targets(struct vulkan_filter_chain *chain)
{
   struct slang_pass *last = chain->passes[PASSES - 1];
   VkPipeline own          = (VkPipeline)(uintptr_t)0x9000;
   VkPipeline made;
   VkRenderPass own_pass   = (VkRenderPass)(uintptr_t)0x9100;
   unsigned i;

   vkCreateShaderModule      = mock_create_module;
   vkDestroyShaderModule     = mock_destroy_module;
   vkCreateGraphicsPipelines = mock_create_pipelines;
   vkDestroyPipeline         = mock_destroy_pipeline;
   pipelines_made = pipelines_destroyed = modules_made = 0;

   last->final_pass            = true;
   last->pipeline              = VK_NULL_HANDLE;
   last->swapchain_render_pass = own_pass;
   CHECK(!vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9200),
         "a final pass with no pipeline yet takes no other target");
   CHECK(vulkan_filter_chain_set_final_target(chain, VK_NULL_HANDLE),
         "nor needs one for its own");
   last->pipeline = own;

   CHECK(vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9200), "another target");
   made = last->draw_pipeline;
   CHECK(pipelines_made == 1 && made != VK_NULL_HANDLE && made != own
         && made_against == (VkRenderPass)(uintptr_t)0x9200
         && modules_made == 0,
         "one pipeline, against that target's pass, modules freed");
   CHECK(vulkan_filter_chain_set_final_target(chain, VK_NULL_HANDLE)
         && last->draw_pipeline == VK_NULL_HANDLE, "its own again");
   CHECK(vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9200)
         && last->draw_pipeline == made && pipelines_made == 1,
         "the same target's pipeline kept");
   CHECK(vulkan_filter_chain_set_final_target(chain, own_pass)
         && last->draw_pipeline == VK_NULL_HANDLE && pipelines_made == 1,
         "the swapchain's pass is its own");

   fail_pipelines = true;
   CHECK(!vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9300)
         && last->draw_pipeline == VK_NULL_HANDLE,
         "one that can't be made leaves its own");
   fail_pipelines = false;
   for (i = 0; i < 3; i++)
      CHECK(vulkan_filter_chain_set_final_target(chain,
               (VkRenderPass)(uintptr_t)(0x9400 + i)), "target %u", i);
   CHECK(!vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9500)
         && pipelines_made == SLANG_PASS_TARGETS,
         "no more than SLANG_PASS_TARGETS");

   vulkan_filter_chain_forget_final_targets(chain);
   CHECK(pipelines_destroyed == SLANG_PASS_TARGETS
         && last->draw_pipeline == VK_NULL_HANDLE,
         "forgotten: each destroyed once");
   CHECK(vulkan_filter_chain_set_final_target(chain,
            (VkRenderPass)(uintptr_t)0x9200)
         && pipelines_made == SLANG_PASS_TARGETS + 1,
         "made again after");
   slang_pass_free_targets(last);
   CHECK(pipelines_destroyed == SLANG_PASS_TARGETS + 1,
         "and destroyed with the pass's own");
   last->pipeline = VK_NULL_HANDLE;
}

/* Which framebuffer each offscreen pass draws into
 * (slang_chain_share_targets()): a pass draws into an earlier pass's
 * image once nothing reads that image again this frame, matching in
 * size, format, levels and load op, and gives its own back; a pass read
 * through PassFeedback, or a frame drawn in scanline bands, keeps its
 * own. */
#define SHARE_PASSES 5
struct share_rig
{
   struct vulkan_filter_chain chain;
   struct slang_pass         *passes[SHARE_PASSES];
   struct slang_pass          pass[SHARE_PASSES];
   struct slang_framebuffer   fb[SHARE_PASSES];
   struct slang_framebuffer   feedback;
   slang_texture_semantic_meta outputs[SHARE_PASSES][SHARE_PASSES];
   struct deferred_disposes   disposer;
};

static void share_rig_init(struct share_rig *r)
{
   unsigned i;
   memset(r, 0, sizeof(*r));
   r->chain.passes              = r->passes;
   r->chain.pass_count          = SHARE_PASSES;
   r->chain.input_texture.dims  = VIDEO_SCALE_PACK(320, 240);
   for (i = 0; i < SHARE_PASSES; i++)
   {
      struct slang_pass *pass        = &r->pass[i];
      r->passes[i]                   = pass;
      pass->common                   = &r->chain.common;
      pass->pass_info.scale_type_x   = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
      pass->pass_info.scale_type_y   = GLSLANG_FILTER_CHAIN_SCALE_SOURCE;
      pass->pass_info.scale_x        = 1.0f;
      pass->pass_info.scale_y        = 1.0f;
      pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT]
         .data = r->outputs[i];
      pass->reflection.semantic_textures[SLANG_TEXTURE_SEMANTIC_PASS_OUTPUT]
         .size = SHARE_PASSES;
      if (i == SHARE_PASSES - 1)
      {
         pass->final_pass = true;
         continue;
      }
      r->fb[i].device     = (VkDevice)(uintptr_t)0x1000;
      r->fb[i].image      = (VkImage)(uintptr_t)(0x7000 + i);
      r->fb[i].view       = (VkImageView)(uintptr_t)(0x7100 + i);
      r->fb[i].format     = VK_FORMAT_R8G8B8A8_UNORM;
      r->fb[i].max_levels = 1;
      r->fb[i].levels     = 1;
      r->fb[i].size_dims  = VIDEO_SCALE_PACK(320, 240);
      pass->framebuffer   = &r->fb[i];
      pass->fb_target     = &r->fb[i];
   }
}

/* Each offscreen pass's target as an index into the rig's framebuffers */
static void share_rig_check(struct share_rig *r, const char *what,
      const int *want, unsigned released)
{
   unsigned i;
   VkViewport vp;
   memset(&vp, 0, sizeof(vp));
   vp.width  = 640.0f;
   vp.height = 480.0f;
   slang_chain_share_targets(&r->chain, &r->disposer, &vp);
   for (i = 0; i < SHARE_PASSES - 1; i++)
   {
      int got = (int)(r->pass[i].fb_target - r->fb);
      CHECK(got == want[i], "%s: pass %u draws into %d, want %d",
            what, i, got, want[i]);
      CHECK((want[i] == (int)i) == (r->fb[i].image != VK_NULL_HANDLE),
            "%s: pass %u %s its own image", what, i,
            r->fb[i].image ? "kept" : "gave up");
   }
   CHECK(r->disposer.size == released, "%s: %u images given up, want %u",
         what, (unsigned)r->disposer.size, released);
   for (i = 0; i < r->disposer.size; i++)
      CHECK(r->disposer.calls[i].pool == NULL
            && r->disposer.calls[i].buffer == VK_NULL_HANDLE
            && r->disposer.calls[i].render_pass == VK_NULL_HANDLE,
            "%s: a given-up image went to the resize pool, kept a buffer "
            "or took its render pass", what);
   free(r->disposer.calls);
   r->disposer.calls = NULL;
   r->disposer.size  = r->disposer.cap = 0;
}

static void test_share_targets(void)
{
   struct share_rig *r = (struct share_rig*)calloc(1, sizeof(*r));
   static const int ping_pong[]  = { 0, 1, 0, 1 };
   static const int read_late[]  = { 0, 1, 2, 1 };
   static const int pinned[]     = { 0, 1, 2, 1 };
   static const int resized[]    = { 0, 1, 2, 3 };
   static const int formats[]    = { 0, 1, 2, 0 };
   static const int own[]        = { 0, 1, 2, 3 };
   static const int mipped[]     = { 0, 1, 0, 3 };
   if (!r)
      return;

   share_rig_init(r);
   share_rig_check(r, "same sizes", ping_pong, 2);
   /* Steady: the next frame gives nothing up again */
   share_rig_check(r, "next frame", ping_pong, 0);

   /* The last pass reading pass 0's output keeps it until then */
   share_rig_init(r);
   r->outputs[3][0].texture = true;
   share_rig_check(r, "PassOutput0 read by pass 3", read_late, 1);

   /* A read of its own or a later pass's output reads the frame's
    * input: no read of that image */
   share_rig_init(r);
   r->outputs[1][3].texture = true;
   r->outputs[2][2].texture = true;
   share_rig_check(r, "forward and self reads", ping_pong, 2);

   /* Read through PassFeedback next frame: pass 0 keeps its own */
   share_rig_init(r);
   r->pass[0].fb_feedback = &r->feedback;
   share_rig_check(r, "PassFeedback0", pinned, 1);

   /* Pass 2 renders at twice the size: pass 3 has nothing to share */
   share_rig_init(r);
   r->pass[2].pass_info.scale_x = 2.0f;
   share_rig_check(r, "a pass at another size", resized, 0);

   /* Another format, level count or load op is another kind of image */
   share_rig_init(r);
   r->fb[2].format = VK_FORMAT_R16G16B16A16_SFLOAT;
   r->fb[3].clear  = false;
   r->fb[1].clear  = true;
   share_rig_check(r, "formats and load ops", formats, 1);
   share_rig_init(r);
   r->fb[1].max_levels = 4;
   r->fb[3].max_levels = 4;
   share_rig_check(r, "levels alike", ping_pong, 2);
   share_rig_init(r);
   r->fb[3].max_levels = 4;
   share_rig_check(r, "levels apart", mipped, 1);

   /* Bands keep what earlier subframes drew */
   share_rig_init(r);
   r->chain.common.simulate_scanline = true;
   share_rig_check(r, "scanline bands", own, 0);

   /* Too short a chain to share */
   share_rig_init(r);
   r->chain.pass_count = 3;
   r->pass[2].final_pass = true;
   r->pass[2].framebuffer = NULL;
   {
      unsigned i;
      VkViewport vp;
      memset(&vp, 0, sizeof(vp));
      slang_chain_share_targets(&r->chain, &r->disposer, &vp);
      for (i = 0; i < 2; i++)
         CHECK(r->pass[i].fb_target == &r->fb[i],
               "two offscreen passes: pass %u shared", i);
      CHECK(r->disposer.size == 0, "two offscreen passes gave up images");
   }
   free(r);
}

/* ---- A screen's lent preset ---- */

/* Any path: one pixel */
bool image_texture_load(struct texture_image *img, const char *path)
{
   (void)path;
   lut_reads++;
   img->pixels = (uint32_t*)calloc(1, sizeof(uint32_t));
   img->width  = 1;
   img->height = 1;
   return img->pixels != NULL;
}

/* As the real one, the size zeroed too */
void image_texture_free(struct texture_image *img)
{
   free(img->pixels);
   img->pixels = NULL;
   img->width  = 0;
   img->height = 0;
}

void glslang_last_pass_init(const struct video_shader *shader,
      void *cache, struct glslang_last_pass *state)
{
   (void)shader; (void)cache;
   memset(state, 0, sizeof(*state));
}

MOCK_CREATE(mock_create_fence, VkFenceCreateInfo, VkFence)
MOCK_DESTROY(mock_destroy_fence, VkFence)

static VkResult VKAPI_CALL mock_allocate_cmds(VkDevice d,
      const VkCommandBufferAllocateInfo *i, VkCommandBuffer *out)
{
   (void)d; (void)i;
   *out = (VkCommandBuffer)(uintptr_t)next_handle++;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_free_cmds(VkDevice d, VkCommandPool p,
      uint32_t n, const VkCommandBuffer *c)
{ (void)d; (void)p; (void)n; (void)c; }

static VkResult VKAPI_CALL mock_begin_cmds(VkCommandBuffer c,
      const VkCommandBufferBeginInfo *i)
{ (void)c; (void)i; return VK_SUCCESS; }

static VkResult VKAPI_CALL mock_end_cmds(VkCommandBuffer c)
{ (void)c; return VK_SUCCESS; }

static VkResult VKAPI_CALL mock_submit(VkQueue q, uint32_t n,
      const VkSubmitInfo *s, VkFence f)
{ (void)q; (void)n; (void)s; (void)f; submits++; return VK_SUCCESS; }

static VkResult VKAPI_CALL mock_wait_fences(VkDevice d, uint32_t n,
      const VkFence *f, VkBool32 all, uint64_t timeout)
{
   (void)d; (void)n; (void)f; (void)all; (void)timeout;
   fence_waits++;
   return VK_SUCCESS;
}

static void VKAPI_CALL mock_copy_to_image(VkCommandBuffer c, VkBuffer b,
      VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r)
{ (void)c; (void)b; (void)i; (void)l; (void)n; (void)r; lut_copies++; }

/* A lent preset's LUT that a pass reads: no file read, submit or fence
 * wait for it in the finalize */
static void test_lent_luts(const struct vulkan_filter_chain_create_info *info)
{
   static struct video_shader lent;
   slang_texture_semantic_meta read;
   slang_texture_semantic_array *luts;
   struct vulkan_filter_chain *chain;
   int objects = live_objects;

   vkCreateImage                = mock_create_image;
   vkDestroyImage               = mock_destroy_image;
   vkCreateImageView            = mock_create_image_view;
   vkDestroyImageView           = mock_destroy_image_view;
   vkGetImageMemoryRequirements = mock_image_requirements;
   vkBindImageMemory            = mock_bind_image_memory;
   vkAllocateCommandBuffers     = mock_allocate_cmds;
   vkFreeCommandBuffers         = mock_free_cmds;
   vkBeginCommandBuffer         = mock_begin_cmds;
   vkEndCommandBuffer           = mock_end_cmds;
   vkCreateFence                = mock_create_fence;
   vkDestroyFence               = mock_destroy_fence;
   vkQueueSubmit                = mock_submit;
   vkWaitForFences              = mock_wait_fences;
   vkCmdCopyBufferToImage       = mock_copy_to_image;
   vkCmdPipelineBarrier         = mock_barrier;

   memset(&lent, 0, sizeof(lent));
   lent.passes = 1;
   lent.luts   = 1;
   strlcpy(lent.lut[0].id, "ScreenLut", sizeof(lent.lut[0].id));
   strlcpy(lent.lut[0].path, "screen_lut.png", sizeof(lent.lut[0].path));
   if (!(chain = slang_chain_new(info)))
   {
      CHECK(false, "a chain for a lent preset");
      return;
   }
   chain->common.preset_lent   = true;
   chain->common.shader_preset = &lent;
   memset(&read, 0, sizeof(read));
   read.texture = true;
   luts         = &chain->passes[0]->reflection.semantic_textures[
      SLANG_TEXTURE_SEMANTIC_USER];
   luts->data   = &read;
   luts->size   = 1;
   fence_waits  = submits = lut_copies = lut_reads = 0;

   CHECK(vulkan_filter_chain_load_luts(info, chain, &lent)
         && vulkan_filter_chain_read_luts(chain) && lut_reads == 1,
         "a lent preset's LUT read before its finalize");
   CHECK(slang_chain_load_luts(chain), "a lent preset's LUT loaded");
   CHECK(lut_reads == 1, "its finalize read %u LUT files", lut_reads - 1);
   CHECK(chain->common.luts[0].texture.texture.dims
         == VIDEO_SCALE_PACK(1, 1), "its size kept");
   CHECK(!submits && !fence_waits, "a lent preset's LUT upload made %u "
         "submits and %u fence waits", submits, fence_waits);
   CHECK(chain->luts_unrecorded && !lut_copies,
         "a lent preset's LUT recorded before a frame draws it");
   {
      unsigned index = chain->current_sync_index;
      slang_chain_record_luts(chain, (VkCommandBuffer)(uintptr_t)0x7000);
      CHECK(lut_copies == 1 && !chain->luts_unrecorded,
            "recorded once, into the first frame that draws it");
      CHECK(   chain->common.luts[0].buffer.buffer == VK_NULL_HANDLE
            && chain->deferred_calls[index].size == 1,
            "its staging buffer handed to that frame's slot");
      slang_chain_notify_sync_index(chain, (index + 1) % INDICES);
      CHECK(chain->deferred_calls[index].size == 1,
            "kept while another slot comes round");
      slang_chain_notify_sync_index(chain, index);
      CHECK(!chain->deferred_calls[index].size,
            "freed when its own slot comes round");
   }
   luts->data = NULL;
   luts->size = 0;
   slang_chain_free(chain);
   CHECK(live_objects == objects, "a lent chain left %d Vulkan objects",
         live_objects - objects);
}

/* A lent create that fails has submitted nothing: what it made is
 * freed without a wait on the driver's submissions */
static void test_lent_create_failed(
      const struct vulkan_filter_chain_create_info *info)
{
   static struct video_shader lent;
   unsigned passes = 0;
   unsigned waits  = submission_waits;
   int objects     = live_objects;

   memset(&lent, 0, sizeof(lent));
   lent.passes = 1;
   /* stubs.c's name maps refuse each name, as a duplicate alias is */
   strlcpy(lent.pass[0].alias, "Same", sizeof(lent.pass[0].alias));
   CHECK(!vulkan_filter_chain_create_deferred_lent(info, &lent,
            GLSLANG_FILTER_CHAIN_LINEAR, &passes),
         "a lent preset whose alias map fails");
   CHECK(submission_waits == waits, "a failed lent create waited %u times "
         "on the driver's submissions", submission_waits - waits);
   CHECK(live_objects == objects, "a failed lent create left %d Vulkan "
         "objects", live_objects - objects);
}

int main(void)
{
   VkPhysicalDeviceMemoryProperties props;
   struct vulkan_filter_chain_create_info info;
   struct vulkan_filter_chain *chain;
   unsigned allocs, k;

   mock_install();

   memset(&props, 0, sizeof(props));
   props.memoryTypeCount             = 1;
   props.memoryTypes[0].propertyFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

   memset(&info, 0, sizeof(info));
   info.device                = (VkDevice)(uintptr_t)0x1000;
   info.memory_properties     = &props;
   info.wait_submissions      = wait_submissions;
   info.num_passes            = PASSES;
   info.original_format       = VK_FORMAT_R8G8B8A8_UNORM;
   info.max_input_dims        = VIDEO_SCALE_PACK(256, 256);
   info.swapchain.format      = VK_FORMAT_B8G8R8A8_UNORM;
   info.swapchain.num_indices = INDICES;

   alloc_calls = 0;
   fail_at     = 0;
   chain       = slang_chain_new(&info);
   allocs      = alloc_calls;
   CHECK(chain && chain_whole(chain), "with memory: %u passes, %u queues",
         PASSES, INDICES);
   slang_chain_free(chain);
   CHECK(live_objects == 0, "with memory: %d Vulkan objects left",
         live_objects);

   for (k = 1; k <= allocs; k++)
   {
      alloc_calls = 0;
      fail_at     = k;
      chain       = slang_chain_new(&info);
      fail_at     = 0;
      CHECK(!chain || chain_whole(chain),
            "allocation %u of %u failed and slang_chain_new gave a chain "
            "of %u passes and %u queues", k, allocs,
            (unsigned)chain->pass_count, (unsigned)chain->num_deferred);
      slang_chain_free(chain);
      CHECK(live_objects == 0, "allocation %u of %u failed and %d Vulkan "
            "objects were left", k, allocs, live_objects);
      live_objects = 0;
   }

   /* A rejected private chain must not drain unrelated submitted frames. */
   info.frame_planar = true;
   k = submission_waits;
   chain = slang_chain_new(&info);
   CHECK(chain != NULL, "cold planar chain");
   slang_chain_free(chain);
   CHECK(submission_waits == k, "cold planar cleanup waited for submissions");
   chain = slang_chain_new(&info);
   CHECK(chain != NULL, "used planar chain");
   if (chain) chain->commands_recorded = true;
   slang_chain_free(chain);
   CHECK(submission_waits == k + 1, "used planar cleanup skipped submission retirement");
   info.frame_planar = false;

   test_discard_clears();
   test_share_targets();
   chain = slang_chain_new(&info);
   CHECK(chain != NULL, "a chain");
   if (chain)
   {
      test_scanline_band(chain);
      test_replay(chain);
      test_history_spare(chain);
      test_history_in_place(chain);
      test_final_targets(chain);
      slang_chain_free(chain);
   }
   test_lent_luts(&info);
   test_lent_create_failed(&info);
   /* No pass here reads sensors: none counted, none borrowed */
   CHECK(!test_sensor_readers && !test_sensor_borrows,
         "sensors: %d readers left, %u borrows", test_sensor_readers,
         test_sensor_borrows);

   if (failures)
   {
      printf("vulkan_chain_alloc_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("vulkan_chain_alloc_test: OK (%u allocations)\n", allocs);
   return 0;
}
