/* Vulkan retained-target failures use the real allocator, retirement and
 * shared ensure policy. Only device allocation and logging are replaced.
 * The XR draw and its slots run with the runtime's swapchains and the
 * pass steps stubbed: what reaches the runtime's images, when a chain
 * ends a frame, when a repeat replays the last frame's final pass, and a
 * slot's insets drawn into its image after it, each in its rect; an
 * image screen's slot or inset drawn from its picture, with no chain,
 * through the headset pass's pipelines.
 * The second outputs' render passes run against a fake device, and the
 * headset's format pick against a fake runtime; a screen window's
 * output is checked for whether it encodes HDR, and its repeat runs
 * with its publishes stubbed as video_driver.c keeps them. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include <retro_miscellaneous.h>
#include "gfx/video_views.h"
#include "gfx/video_windows.h"
#include "gfx/video_defines.h"
#include "gfx/video_xr.h"
#include "gfx/common/vulkan_surface_format.h"
#include <retro_assert.h>
#include <retro_atomic.h>

#define VULKAN_OPENXR_MAX_IMAGES 4
#define VULKAN_CHAINS_RETIRED (3 * RETRO_VIDEO_VIEWS_MAX + 5)
#define OPENXR_PROJECTION_SLOT VIDEO_XR_MAX_SLOTS
#define OPENXR_MAX_SLOTS (VIDEO_XR_MAX_SLOTS + 1)
#define RGBA16_WHITE (~(uint64_t)0)
#define VULKAN_DIRTY_DYNAMIC_BIT 0x0001
#define VULKAN_HDR_SWAPCHAIN
#define VK_CTX_FLAG_HDR_ENABLE 0x1
#define VK_CTX_FLAG_HDR_SCRGB 0x2
#define VK_CTX_FLAG_HDR_SUPPORT 0x4
#define VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK (1 << 3)
#define VK_WINDOW_EVENTS 8
#define VK_WINDOW_FLAG_OUTPUT 0x1
#define VK_WINDOW_FLAG_DROP 0x2
#define VK_WINDOW_FLAG_CLOSE (1 << 2)
#define VK_WINDOW_FLAG_PREPARED (1 << 3)
#define VK_WINDOW_FLAG_DRAWN (1 << 4)
#define VK_WINDOW_FLAG_SCREENS (1 << 5)
#define VK_WINDOW_FLAG_UP (1 << 6)
#define VK_WINDOW_FLAG_CHAINS (1 << 7)
#define VK_WINDOW_FLAG_STACK (1 << 8)
#define VK_WINDOW_FLAG_STACK_UNORM (1 << 9)
#define VK_OUTPUT_FLAG_LOST 0x20
#define VK_OUTPUT_FLAG_OUTCOME (1 << 7)
#define VULKAN_OUTPUT_LISTS_HDR10 1
#define VULKAN_OUTPUT_LISTS_SCRGB 2
#define VK_FLAG_SOURCE_HDR10 (1 << 17)
#define VK_FLAG_HW_ENABLE (1 << 4)
#define VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, img, a, b, c, d, e, f) \
   do { (void)(cmd); (void)(img); } while (0)

struct vk_image
{
   VkImage image;
   VkDeviceMemory memory;
   VkFramebuffer framebuffer;
};

struct vk_vertex
{
   float x, y, tex_x, tex_y;
   uint16_t color[4];
};

struct vk_effect_template
{
   VkGraphicsPipelineCreateInfo           pipe;
   VkPipelineInputAssemblyStateCreateInfo input_assembly;
   VkPipelineVertexInputStateCreateInfo   vertex_input;
   VkVertexInputAttributeDescription      attributes[3];
   VkVertexInputBindingDescription        binding;
   VkPipelineRasterizationStateCreateInfo raster;
   VkPipelineColorBlendAttachmentState    blend_attachment;
   VkPipelineColorBlendStateCreateInfo    blend;
   VkPipelineMultisampleStateCreateInfo   multisample;
   VkPipelineViewportStateCreateInfo      vp;
   VkPipelineDepthStencilStateCreateInfo  depth_stencil;
   VkPipelineDynamicStateCreateInfo       dynamic;
   bool                                   valid;
};

struct vk_target_pass
{
   VkRenderPass pass;
   VkPipeline premult;
   VkPipeline stock_rect;
   VkPipeline stock_rect_blend;
   VkFormat format;
   VkRenderPass keep;
   VkPipeline hdr_opaque, hdr;
   VkPipeline stock_rect_hdr;
};

struct vk_hdr_handles
{
   VkRenderPass clear, keep;
   VkPipeline hdr_opaque, hdr, stock_rect_hdr;
};

#define VK_VIEWS_TARGETS 4

typedef struct { float data[16]; } math_matrix_4x4;
#define MAT_ELEM_4X4(mat, r, c) ((mat).data[4 * (c) + (r)])
#include <math.h>
#include <retro_math.h>
#include <compat/mingw_math.h>
#include "gfx/common/video_mvp.h"

struct vk_texture
{
   VkImage image;
   VkImageView view;
   unsigned dims;
   VkImageLayout layout;
   VkFormat format;
};

struct vk_draw_quad
{
   struct vk_texture *texture;
   const math_matrix_4x4 *mvp;
   VkPipeline pipeline;
   VkSampler sampler;
   uint64_t color;
};

typedef struct
{
   struct { VkPhysicalDeviceLimits limits; } gpu_properties;
   VkDevice device;
   VkFormat swapchain_format;
   VkColorSpaceKHR swapchain_colour_space;
   struct { unsigned bit_depth; } swapchain_settings;
   uint32_t flags;
   unsigned num_swapchain_images;
   unsigned swapchain_dims;
   struct vulkan_openxr *xr;
} test_context_t;

typedef test_context_t vulkan_context_t;
/* video_screen_shaders.h's, which would bring video_driver.h in */
#define VIDEO_SCREEN_SHADERS_SLOTS RETRO_VIDEO_SCREENS_MAX
typedef struct video_screen_shaders_report
{
   retro_atomic_int_t built[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t failed[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t refused[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t released[VIDEO_SCREEN_SHADERS_SLOTS];
   retro_atomic_int_t wanted[VIDEO_SCREEN_SHADERS_SLOTS];
} video_screen_shaders_report_t;

typedef struct
{
   struct vk_image view_retired[2];
   struct vulkan_filter_chain *chain_retired[VULKAN_CHAINS_RETIRED];
   int own_retired_gen[VIDEO_SCREEN_SHADERS_SLOTS];
} test_chain_t;

struct retro_vulkan_image
{
   VkImageView image_view;
   VkImageLayout image_layout;
   VkImageViewCreateInfo create_info;
};

typedef struct vulkan_filter_chain vulkan_filter_chain_t;

struct vulkan_filter_chain_swapchain_info
{
   VkViewport vp;
   VkFormat format;
   VkRenderPass render_pass;
   unsigned num_indices;
};

struct vulkan_filter_chain_create_info
{
   struct vulkan_filter_chain_swapchain_info swapchain;
};

typedef VkRenderPass (*vulkan_output_pass_t)(void *data, VkFormat format);

typedef struct
{
   vulkan_output_pass_t pass_for;
   void *pass_data;
   PFN_vkSetHdrMetadataEXT set_hdr_metadata;
   VkRenderPass render_pass;
   VkFormat format;
   VkColorSpaceKHR color_space;
   unsigned dims;
   unsigned flags;
   float peak_nits;
   unsigned hdr_mode_wanted;
   unsigned hdr_outcome;
   uint8_t hdr_listed;
   bool sdr_10bit;
} vulkan_output_t;

struct vk_window
{
   video_window_native_t native;
   vulkan_output_t output;
   struct vk_image hdr;
   video_views_target_t hdr_target;
   struct vk_hdr_handles hdr_pass;
   VkFormat hdr_pass_format;
   void *surface;
   unsigned dims;
   unsigned passes_freed;
   unsigned hdr_wanted;
   uint16_t flags;
   uint8_t hdr_listed;
   bool hdr_fp16;
   bool hdr_unorm;
   bool hdr_want_unorm;
   video_views_layout_t *layout;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   unsigned imaged;
   unsigned shaded_members;
   unsigned shared;
};

typedef struct
{
   const gfx_ctx_window_driver_t *windows;
} gfx_ctx_driver_t;

typedef struct
{
   test_context_t *context;
   test_chain_t *chain;
   const gfx_ctx_driver_t *ctx_driver;
   void *ctx_data;
   uint32_t flags;
   struct vk_image offscreen_buffer;
   void *movie_texture;
   struct { const struct retro_vulkan_image *image; } hw;
   vulkan_filter_chain_t *filter_chain;
   vulkan_filter_chain_t *filter_chain_default;
   VkRenderPass render_pass;
   VkRenderPass sdr_render_pass;
   VkRenderPass keep_render_pass;
   float hdr_scanlines_latched;
   unsigned hdr_subpixel_latched;
   struct
   {
      struct
      {
         float paper_white_nits;
         unsigned expand_gamut;
         float inverse_tonemap;
         float hdr10;
      } ubo_values;
   } hdr;
   VkCommandBuffer cmd;
   struct video_viewport vp;
   VkViewport vk_vp;
   math_matrix_4x4 mvp, mvp_no_rot, mvp_menu;
   float rotation_cos, rotation_sin, translate_x, translate_y;
   struct { VkSampler linear, nearest; } samplers;
   struct { bool smooth, source_fp16; } video;
   struct vk_per_frame
   {
      struct vk_texture view_images[RETRO_VIDEO_VIEWS_MAX];
   } swapchain[2];
   struct
   {
      VkImageView view;
      VkSampler sampler;
      VkPipeline pipeline;
      unsigned dirty;
      struct { float data[16]; } mvp;
   } tracker;
   struct
   {
      video_views_chains_t chains;
      struct vk_image ui;
      struct vk_image canvas;
      struct vk_image stack_canvas;
      struct vk_image members[VIDEO_VIEWS_MAX_PLACEMENTS];
      VkFormat ui_format;
      VkRenderPass ui_render_pass;
      VkRenderPass render_pass;
      VkRenderPass compose_pass;
      char preset[64];
      unsigned last_index;
      unsigned copied;
      bool fp16;
      bool canvas_fp16;
      bool compose_ready;
      bool compose_unorm_ready;
      bool compose_direct;
      bool compose_failed;
      unsigned compose_output_dims;
      retro_atomic_int_t allowed;
      video_views_target_t stack_target;
      video_views_target_t member_targets[VIDEO_VIEWS_MAX_PLACEMENTS];
      unsigned member_images, shaded_members;
      bool scanlines_logged;
      bool preset_hdr_logged;
      struct vk_target_pass targets[VK_VIEWS_TARGETS];
      const video_views_map_t *map;
      unsigned passes_freed;
      VkPipeline stock_pipeline;
      VkPipeline blend_pipeline;
      VkPipeline fill_pipeline;
      bool target;
      bool on_unorm;
      unsigned alpha;
      video_views_own_t own;
      unsigned image_stock;
      unsigned image_drawn;
      unsigned view_drawn;
   } views;
   struct { struct vk_effect_template effect_tpl[2]; } display;
   struct
   {
      VkPipeline alpha_premult;
      VkPipeline stock_rect;
      VkPipeline hdr;
      VkPipeline hdr_opaque;
      VkPipeline stock_rect_hdr;
      VkPipelineCache cache;
   } pipelines;
   struct vk_image cached[3];
   struct vk_texture default_texture;
   unsigned rotation_raw;
   uint64_t media_shader_frame;
   struct
   {
      struct
      {
         VkImage images[VULKAN_OPENXR_MAX_IMAGES][2];
         VkImageView views[VULKAN_OPENXR_MAX_IMAGES][2];
         VkFramebuffer framebuffers[VULKAN_OPENXR_MAX_IMAGES][2];
         unsigned num_images;
         unsigned dims;
         unsigned layers;
         unsigned failed_dims;
         unsigned index[2];
         bool drawn;
         bool released;
         unsigned char stale;
         uint64_t stale_frame;
         video_xr_slot_t plan;
         video_xr_inset_t insets[RETRO_VIDEO_VIEWS_MAX];
         unsigned num_insets;
         unsigned stock;
         unsigned nearest;
         const void *main_chain;
         uint32_t preset_gen[RETRO_VIDEO_SCREENS_MAX][2];
      } slots[OPENXR_MAX_SLOTS];
      video_xr_quad_set_t set;
      unsigned ui_dims;
      unsigned proj_dims;
      math_matrix_4x4 mvp;
      VkFormat window_format;
      bool window_hdr;
      VkFormat format;
      bool mutable_format;
      VkFormat view_format;
      VkRenderPass render_pass;
      bool proj_shown;
      unsigned stock_insets;
      unsigned nearest;
      video_views_chains_t own;
      unsigned own_want_since[RETRO_VIDEO_VIEWS_MAX];
      unsigned image_want_since[RETRO_VIDEO_SCREENS_MAX];
      unsigned placed;
      unsigned images_placed;
      unsigned chained;
      vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
      vulkan_filter_chain_t *stock[RETRO_VIDEO_VIEWS_MAX];
      vulkan_filter_chain_t *shrink[RETRO_VIDEO_VIEWS_MAX];
      vulkan_filter_chain_t *frame_chain;
      vulkan_filter_chain_t *frame_stock;
      vulkan_filter_chain_t *frame_shrink;
   } xr;
   struct
   {
      struct vk_window win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
      unsigned copy;
      unsigned direct_views;
      bool hdr_seen;
   } windows;
   unsigned loads_open;
   unsigned loads_passes_count;
   VkRenderPass *loads_passes;
} vk_t;

typedef struct vulkan_openxr vulkan_openxr_t;

typedef struct video_window_layout
{
   video_views_layout_t layout;
   video_views_map_t core_map;
} video_window_layout_t;

typedef struct
{
   video_views_map_t views;
   video_views_layout_t views_layout;
   int headset_eye[2];
   bool shader_active;
   bool hdr_use_display_peak;
   float hdr_display_peak;
   unsigned shader_subframes;
   bool scan_subframes;
   video_views_layout_settings_t views_settings;
   const video_windows_frame_t *windows;
   bool windows_suppressed;
} video_frame_info_t;

static unsigned allocations, destructions, warnings, failures;
static unsigned fail_allocation;

/* The own chains whose last pass writes HDR10 or HDR16 by its format */
static vulkan_filter_chain_t *writes_hdr10, *writes_hdr16;

static unsigned retargets;

/* The waiting free, and the one that leaves the submissions be */
static unsigned chains_waited, chains_freed;

/* What reached the runtime's images: offscreen runs and the last one's
 * viewport, final passes, replays of the last frame's and those again,
 * the size of the last, the render passes into a swapchain framebuffer,
 * and frames the chains ended. */
static unsigned offscreen_passes, viewport_passes, replays, agains;
static unsigned replay_agains;
static VkViewport last_offscreen;
static unsigned last_pass_w, last_pass_h, last_pass_x, last_pass_y;
static unsigned fills;
static video_views_rect_t last_fill;
static unsigned render_passes, frames_ended;

struct vulkan_filter_chain_texture
{
   VkImage image;
   VkImageView view;
   VkImageLayout layout;
   unsigned dims;
   unsigned padded_dims;
   unsigned origin;
   VkFormat format;
};

/* The last chain given an input, and its image */
static vulkan_filter_chain_t *input_chain;
static VkImage input_image;

/* The blend each pipeline made was made with, and whether its blend
 * constants are dynamic, by its number */
static bool pipe_blends[64];
static bool pipe_constants[64];

static unsigned pictures;
static uintptr_t last_picture;
static video_views_rect_t last_picture_rect;
static bool picture_whole = true;
static bool picture_nearest;
/* The map's nearest for the headset's draws */
static unsigned xr_nearest;
/* Pictures drawn with views.target set, and views.stock_pipeline at
 * each */
static unsigned pictures_targeted;
static VkPipeline picture_stock[2];
static unsigned picture_alpha;

/* The last picture's screen and chain; chains' final passes, and those
 * drawn again as the real one's image_drawn picks */
static unsigned picture_screen;
static vulkan_filter_chain_t *picture_chain;
static unsigned picture_passes, picture_agains;

/* Fills, the last one's alpha and mvp and those with views.target set;
 * fills counts the solid ones */
static unsigned fill_calls, fill_alpha, fills_targeted;
static const math_matrix_4x4 *fill_mvp;

/* Stock draws, those with views.target set, and the last one's source,
 * views.alpha, sampler and viewport; whole: it took the source whole
 * with the headset's mvp */
static unsigned stock_draws, stock_targeted, stock_alpha;
static struct vk_texture *stock_src;
static VkSampler stock_sampler;
static VkViewport stock_vp;
static bool stock_whole;

/* Window 1's slots: one lent, one published */
static video_window_layout_t win_slots[2];
static unsigned win_next, win_last, win_publishes;
/* What a repeat lays the window out as */
static video_views_layout_t win_laid;

static void vulkan_init_render_target(struct vk_image *img, unsigned dims,
      VkFormat format, VkRenderPass pass, test_context_t *context)
{
   (void)dims;
   (void)format;
   (void)pass;
   (void)context;
   allocations++;
   img->image = (VkImage)(uintptr_t)allocations;
   img->memory = fail_allocation == 1 ? VK_NULL_HANDLE
      : (VkDeviceMemory)(uintptr_t)allocations;
   img->framebuffer = fail_allocation == 2 ? VK_NULL_HANDLE
      : (VkFramebuffer)(uintptr_t)allocations;
}

static void vulkan_destroy_hdr_buffer(VkDevice device, struct vk_image *img)
{
   (void)device;
   destructions++;
   memset(img, 0, sizeof(*img));
}

static void RARCH_WARN(const char *format, ...)
{
   (void)format;
   warnings++;
}

static unsigned logs;

static void RARCH_ERR(const char *format, ...)
{
   (void)format;
}

static void RARCH_LOG(const char *format, ...)
{
   (void)format;
   logs++;
}

/* What the main chain's preset writes */
static bool emits_hdr10, emits_hdr16;

static bool vulkan_chain_emits_hdr10(vk_t *vk, vulkan_filter_chain_t *chain)
{
   (void)vk;
   (void)chain;
   return emits_hdr10;
}

static bool vulkan_chain_emits_hdr16(vk_t *vk, vulkan_filter_chain_t *chain)
{
   (void)vk;
   (void)chain;
   return emits_hdr16;
}

static bool vulkan_filter_chain_emits_hdr10(vulkan_filter_chain_t *chain)
{
   return chain == writes_hdr10;
}

static bool vulkan_filter_chain_emits_hdr16(vulkan_filter_chain_t *chain)
{
   return chain == writes_hdr16;
}

static struct
{
   vulkan_filter_chain_t *chain;
   VkRenderPass pass;
} warmed_targets[32];
static unsigned warmed_count;
static bool require_warm_final_target;

static void warmed_clear(void)
{
   warmed_count = 0;
}

static void warmed_drop_chain(vulkan_filter_chain_t *chain)
{
   unsigned i = 0;
   while (i < warmed_count)
   {
      if (warmed_targets[i].chain == chain)
         warmed_targets[i] = warmed_targets[--warmed_count];
      else
         i++;
   }
}

static bool vulkan_filter_chain_update_swapchain_info(
      vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_swapchain_info *info)
{
   (void)info;
   warmed_drop_chain(chain);
   retargets++;
   return true;
}

static bool reject_final_target;
static unsigned published_caps;

static void video_driver_views_publish_caps(unsigned caps)
{
   published_caps = caps;
}

static bool vulkan_filter_chain_set_final_target(vulkan_filter_chain_t *chain,
      VkRenderPass render_pass)
{
   unsigned i;
   if (!render_pass)
      return true;
   if (reject_final_target)
      return false;
   for (i = 0; i < warmed_count; i++)
      if (warmed_targets[i].chain == chain && warmed_targets[i].pass == render_pass)
         return true;
   if (warmed_count < ARRAY_SIZE(warmed_targets))
   {
      warmed_targets[warmed_count].chain = chain;
      warmed_targets[warmed_count].pass  = render_pass;
      warmed_count++;
   }
   return true;
}

static bool vulkan_filter_chain_use_final_target(vulkan_filter_chain_t *chain,
      VkRenderPass render_pass)
{
   unsigned i;
   if (!render_pass)
      return true;
   if (reject_final_target)
      return false;
   if (!require_warm_final_target)
      return true;
   for (i = 0; i < warmed_count; i++)
      if (warmed_targets[i].chain == chain && warmed_targets[i].pass == render_pass)
         return true;
   return false;
}

#define VIDEO_NOINLINE

/* A view's stock chain, made whenever asked */
static vulkan_filter_chain_t *vulkan_views_create_stock(vk_t *vk,
      bool nearest)
{
   (void)vk;
   (void)nearest;
   return (vulkan_filter_chain_t*)(uintptr_t)0x51;
}

static void vulkan_views_sync_params(vk_t *vk, vulkan_filter_chain_t *fc)
{
   (void)vk;
   (void)fc;
}

/* The HDR values last given a chain */
static float set_paper_white, set_scanlines, set_inverse_tonemap, set_hdr10;
static unsigned set_expand_gamut, set_subpixel;

static void vulkan_filter_chain_set_paper_white_nits(
      vulkan_filter_chain_t *chain, float paper_white_nits)
{
   (void)chain;
   set_paper_white = paper_white_nits;
}

static void vulkan_filter_chain_set_expand_gamut(
      vulkan_filter_chain_t *chain, unsigned expand_gamut)
{
   (void)chain;
   set_expand_gamut = expand_gamut;
}

static void vulkan_filter_chain_set_scanlines(vulkan_filter_chain_t *chain,
      float scanlines)
{
   (void)chain;
   set_scanlines = scanlines;
}

static void vulkan_filter_chain_set_subpixel_layout(
      vulkan_filter_chain_t *chain, unsigned subpixel_layout)
{
   (void)chain;
   set_subpixel = subpixel_layout;
}

static void vulkan_filter_chain_set_inverse_tonemap(
      vulkan_filter_chain_t *chain, float inverse_tonemap)
{
   (void)chain;
   set_inverse_tonemap = inverse_tonemap;
}

/* The view chains whose final passes' other targets were forgotten */
static unsigned targets_forgotten;
void vulkan_filter_chain_free(vulkan_filter_chain_t *chain)
{
   (void)chain;
   chains_waited++;
}
void vulkan_filter_chain_free_retired(vulkan_filter_chain_t *chain)
{
   if (chain)
      chains_freed++;
}

/* The frame count the chains have, and had at the last offscreen run */
static uint64_t chain_frame, offscreen_frame;

static void vulkan_filter_chain_set_frame_count(vulkan_filter_chain_t *chain,
      uint64_t count)
{
   (void)chain;
   chain_frame = count;
}

static void vulkan_filter_chain_forget_final_targets(
      vulkan_filter_chain_t *chain)
{
   (void)chain;
   targets_forgotten++;
}

static void vulkan_filter_chain_set_hdr10(vulkan_filter_chain_t *chain,
      float hdr10)
{
   (void)chain;
   set_hdr10 = hdr10;
}

static void hdr_values_unset(void)
{
   set_paper_white  = set_scanlines = -1.0f;
   set_inverse_tonemap = set_hdr10  = -1.0f;
   set_expand_gamut = set_subpixel  = 99;
}

static video_xr_quad_set_t planned;
static unsigned acquire_fails;

static void vulkan_xr_plan(vk_t *vk, const video_frame_info_t *video_info,
      bool views, bool eyes, unsigned frame_dims, unsigned src_dims,
      unsigned ui_dims)
{
   (void)video_info;
   (void)views;
   (void)eyes;
   (void)frame_dims;
   (void)src_dims;
   (void)ui_dims;
   vk->xr.set = planned;
}

static void vulkan_openxr_slot_forget(vulkan_openxr_t *xr, unsigned slot)
{
   (void)xr;
   (void)slot;
}


static bool chain_drawn = true;
/* The pass the last one began, and how many began another before it */
static VkRenderPass began_pass;
static unsigned mixed_passes;

static void vulkan_filter_chain_build_offscreen_passes(
      vulkan_filter_chain_t *chain, VkCommandBuffer cmd, const VkViewport *vp)
{
   (void)chain;
   (void)cmd;
   offscreen_passes++;
   offscreen_frame = chain_frame;
   last_offscreen = *vp;
}

static bool vulkan_filter_chain_replay_ready(
      const vulkan_filter_chain_t *chain)
{
   (void)chain;
   return chain_drawn;
}

static void vulkan_filter_chain_build_viewport_pass_replay(
      vulkan_filter_chain_t *chain, VkCommandBuffer cmd,
      const VkViewport *vp, const float *mvp)
{
   (void)chain;
   (void)cmd;
   (void)mvp;
   replays++;
   last_pass_w = (unsigned)vp->width;
   last_pass_h = (unsigned)vp->height;
   last_pass_x = (unsigned)vp->x;
   last_pass_y = (unsigned)vp->y;
}

static void vulkan_filter_chain_build_viewport_pass_replay_again(
      vulkan_filter_chain_t *chain, VkCommandBuffer cmd,
      const VkViewport *vp, const float *mvp)
{
   (void)chain;
   (void)cmd;
   (void)mvp;
   replay_agains++;
   last_pass_w = (unsigned)vp->width;
   last_pass_h = (unsigned)vp->height;
   last_pass_x = (unsigned)vp->x;
   last_pass_y = (unsigned)vp->y;
}

static void vulkan_filter_chain_build_viewport_pass(
      vulkan_filter_chain_t *chain, VkCommandBuffer cmd,
      const VkViewport *vp, const float *mvp)
{
   (void)chain;
   (void)cmd;
   (void)mvp;
   viewport_passes++;
   last_pass_w = (unsigned)vp->width;
   last_pass_h = (unsigned)vp->height;
   last_pass_x = (unsigned)vp->x;
   last_pass_y = (unsigned)vp->y;
}

static void vulkan_filter_chain_build_viewport_pass_again(
      vulkan_filter_chain_t *chain, VkCommandBuffer cmd,
      const VkViewport *vp, const float *mvp)
{
   (void)chain;
   (void)cmd;
   (void)mvp;
   agains++;
   last_pass_w = (unsigned)vp->width;
   last_pass_h = (unsigned)vp->height;
   last_pass_x = (unsigned)vp->x;
   last_pass_y = (unsigned)vp->y;
}

static void vulkan_filter_chain_end_frame(vulkan_filter_chain_t *chain,
      VkCommandBuffer cmd)
{
   (void)chain;
   (void)cmd;
   frames_ended++;
}

static void vulkan_filter_chain_set_scissor(vulkan_filter_chain_t *chain,
      const VkRect2D *sci)
{
   (void)chain;
   (void)sci;
}

static void vulkan_views_begin_clear(vk_t *vk, const struct vk_image *img,
      unsigned dims, VkRenderPass render_pass, float alpha)
{
   (void)vk; (void)img; (void)dims; (void)render_pass; (void)alpha;
   render_passes++;
}

static void vulkan_views_begin(vk_t *vk, const struct vk_image *img,
      unsigned dims, VkRenderPass render_pass)
{
   vulkan_views_begin_clear(vk, img, dims, render_pass, 0.0f);
}

static void vulkan_views_end(vk_t *vk, const struct vk_image *img)
{
   (void)vk; (void)img;
}

static void vulkan_filter_chain_set_input_texture(
      vulkan_filter_chain_t *chain,
      const struct vulkan_filter_chain_texture *tex)
{
   input_chain = chain;
   input_image = tex->image;
}

static void test_begin_render_pass(VkCommandBuffer cmd,
      const VkRenderPassBeginInfo *rp, VkSubpassContents contents)
{
   (void)cmd;
   (void)contents;
   if (rp->framebuffer)
      render_passes++;
   if (began_pass && rp->renderPass != began_pass)
      mixed_passes++;
   began_pass = rp->renderPass;
}

static void test_end_render_pass(VkCommandBuffer cmd)
{
   (void)cmd;
}

#define vkCmdBeginRenderPass test_begin_render_pass
#define vkCmdEndRenderPass test_end_render_pass

static unsigned slot_creates[OPENXR_MAX_SLOTS];
static unsigned slot_refuses;

static void vulkan_wait_own_submissions(vk_t *vk)
{
   (void)vk;
}

static void vulkan_xr_slot_free_views(vk_t *vk, unsigned s)
{
   memset(vk->xr.slots[s].views, 0, sizeof(vk->xr.slots[s].views));
   memset(vk->xr.slots[s].framebuffers, 0,
         sizeof(vk->xr.slots[s].framebuffers));
}

static void vulkan_xr_slot_free(vk_t *vk, unsigned s)
{
   memset(&vk->xr.slots[s], 0, sizeof(vk->xr.slots[s]));
}

/* The runtime's swapchains: a refused slot is left with none. */
static bool vulkan_openxr_slot_create(vulkan_openxr_t *xr, unsigned slot,
      VkFormat format, bool mutable_format, unsigned dims, unsigned layers,
      VkImage (*images)[2], unsigned *num_images)
{
   (void)xr;
   (void)format;
   (void)mutable_format;
   (void)dims;
   (void)layers;
   slot_creates[slot]++;
   if (slot_refuses & (1u << slot))
      return false;
   images[0][0] = (VkImage)(uintptr_t)1;
   images[1][0] = (VkImage)(uintptr_t)2;
   *num_images  = 2;
   return true;
}

/* The format the last image view was made in, and the pass the last
 * framebuffer was made for */
static VkFormat view_format_made;
static unsigned views_made;
static bool fail_image_view;
static VkRenderPass framebuffer_pass;

static VkResult test_create_image_view(VkDevice device,
      const VkImageViewCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkImageView *view)
{
   (void)device;
   (void)alloc;
   if (fail_image_view)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   views_made++;
   view_format_made = info->format;
   *view = (VkImageView)(uintptr_t)views_made;
   return VK_SUCCESS;
}

static VkResult test_create_framebuffer(VkDevice device,
      const VkFramebufferCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkFramebuffer *framebuffer)
{
   (void)device;
   (void)alloc;
   framebuffer_pass = info->renderPass;
   *framebuffer = (VkFramebuffer)(uintptr_t)1;
   return VK_SUCCESS;
}

#define vkCreateImageView test_create_image_view
#define vkCreateFramebuffer test_create_framebuffer

static bool vulkan_openxr_slot_acquire(vulkan_openxr_t *xr, unsigned slot,
      unsigned *index)
{
   (void)xr;
   (void)index;
   return !(acquire_fails & (1u << slot));
}

/* The UI layer and the tracked eyes: quads drawn, and the pipeline the
 * last was drawn with and how many took another before it */
static unsigned quads_drawn, mixed_quads;
static VkPipeline quad_pipeline;
static unsigned eye_dims;

static void vulkan_views_texture(const struct vk_image *img,
      unsigned dims, VkFormat format, struct vk_texture *tex)
{
   (void)dims;
   (void)format;
   memset(tex, 0, sizeof(*tex));
   tex->image = img->image;
}

static void vulkan_draw_quad(vk_t *vk, const struct vk_draw_quad *quad)
{
   (void)vk;
   if (quads_drawn && quad->pipeline != quad_pipeline)
      mixed_quads++;
   quad_pipeline = quad->pipeline;
   quads_drawn++;
}

static unsigned vulkan_openxr_eye_dims(const vulkan_openxr_t *xr)
{
   (void)xr;
   return eye_dims;
}

/* The runtime's swapchain formats, and what the pick did on a change */
static VkFormat runtime_formats[4];
static unsigned xr_frees, xr_retargets;

static bool vulkan_openxr_supports_format(const vulkan_openxr_t *xr,
      VkFormat format)
{
   unsigned i;
   (void)xr;
   for (i = 0; i < 4; i++)
      if (runtime_formats[i] == format)
         return true;
   return false;
}

static void vulkan_xr_free(vk_t *vk)
{
   (void)vk;
   xr_frees++;
}

static void vulkan_xr_chain_info(vk_t *vk,
      struct vulkan_filter_chain_create_info *info)
{
   xr_retargets++;
   memset(info, 0, sizeof(*info));
   info->swapchain.render_pass = vk->xr.render_pass
      ? vk->xr.render_pass : vk->views.render_pass;
   info->swapchain.format      = vk->xr.render_pass
      ? vk->xr.view_format : vk->context->swapchain_format;
   info->swapchain.num_indices = vk->context->num_swapchain_images;
}

static void vulkan_xr_retarget(vk_t *vk);

/* The second outputs' render passes: what the device made and
 * destroyed */
static unsigned passes_made, passes_destroyed, pipes_made, pipes_destroyed;
static int modules_live;
static bool fail_pipeline;
static VkFormat pass_format;
/* Each pass's load op, by its number */
static VkAttachmentLoadOp pass_loads[16];
/* hdr.frag's and stock_rect_hdr.frag's modules while they live; the
 * pipelines made with them, each one's pass and kind (bit 0 blend,
 * bit 1 stock_rect_hdr), how many more may be made (-1 for any), and
 * whether stock_rect_hdr's fails */
static VkShaderModule hdr_module, stock_hdr_module;
static unsigned hdr_pipes_made;
static unsigned hdr_pipe_kinds[16];
static VkRenderPass hdr_pipe_passes[16];
static int hdr_pipes_left;
static bool fail_stock_hdr;

static const uint32_t spirv_alpha_blend_vert[] = { 0x07230203 };
static const uint32_t spirv_alpha_blend_frag[] = { 0x07230203 };
static const uint32_t spirv_stock_rect_frag[] = { 0x07230203 };
static const uint32_t spirv_hdr_frag[] = { 0x07230203 };
static const uint32_t stock_rect_hdr_frag[] = { 0x07230203 };
#define spirv_alpha_blend_vert_size sizeof(spirv_alpha_blend_vert)
#define spirv_alpha_blend_frag_size sizeof(spirv_alpha_blend_frag)
#define spirv_stock_rect_frag_size sizeof(spirv_stock_rect_frag)
#define spirv_hdr_frag_size sizeof(spirv_hdr_frag)

static VkResult test_create_render_pass(VkDevice device,
      const VkRenderPassCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkRenderPass *pass)
{
   (void)device;
   (void)alloc;
   pass_format = info->pAttachments[0].format;
   *pass       = (VkRenderPass)(uintptr_t)(0x100 + ++passes_made);
   if (passes_made < 16)
      pass_loads[passes_made] = info->pAttachments[0].loadOp;
   return VK_SUCCESS;
}

static void test_destroy_render_pass(VkDevice device, VkRenderPass pass,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   if (pass != VK_NULL_HANDLE)
      passes_destroyed++;
}

static VkResult test_create_shader_module(VkDevice device,
      const VkShaderModuleCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkShaderModule *module)
{
   (void)device;
   (void)alloc;
   *module = (VkShaderModule)(uintptr_t)(0x200 + ++modules_live);
   if (info->pCode == spirv_hdr_frag)
      hdr_module = *module;
   else if (info->pCode == stock_rect_hdr_frag)
      stock_hdr_module = *module;
   return VK_SUCCESS;
}

static void test_destroy_shader_module(VkDevice device,
      VkShaderModule module, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   if (module == hdr_module)
      hdr_module = VK_NULL_HANDLE;
   if (module == stock_hdr_module)
      stock_hdr_module = VK_NULL_HANDLE;
   modules_live--;
}

/* alpha_premult's state, or stock_rect's at the blend constants'
 * alpha, against the pass just made; or hdr.frag's and
 * stock_rect_hdr.frag's */
static VkResult test_create_graphics_pipelines(VkDevice device,
      VkPipelineCache cache, uint32_t count,
      const VkGraphicsPipelineCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipeline *pipe)
{
   const VkPipelineDynamicStateCreateInfo *dyn = info->pDynamicState;
   VkBlendFactor src =
      info->pColorBlendState->pAttachments->srcColorBlendFactor;
   uint32_t i;
   (void)device;
   (void)cache;
   (void)alloc;
   if (     count == 1 && info->stageCount == 2
         && info->pStages[1].module != VK_NULL_HANDLE
         && (     info->pStages[1].module == hdr_module
               || info->pStages[1].module == stock_hdr_module))
   {
      bool stock = info->pStages[1].module == stock_hdr_module;
      if (!hdr_pipes_left || (stock && fail_stock_hdr))
         return VK_ERROR_INITIALIZATION_FAILED;
      if (hdr_pipes_left > 0)
         hdr_pipes_left--;
      if (hdr_pipes_made < 16)
      {
         hdr_pipe_passes[hdr_pipes_made] = info->renderPass;
         hdr_pipe_kinds[hdr_pipes_made]  =
              (info->pColorBlendState->pAttachments->blendEnable ? 1u : 0u)
            | (stock ? 2u : 0u);
      }
      hdr_pipes_made++;
      *pipe = (VkPipeline)(uintptr_t)(0x300 + ++pipes_made);
      return VK_SUCCESS;
   }
   if (     fail_pipeline || count != 1
         || info->renderPass != (VkRenderPass)(uintptr_t)(0x100 + passes_made)
         || info->pInputAssemblyState->topology
            != VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
         || (src != VK_BLEND_FACTOR_ONE
            && src != VK_BLEND_FACTOR_CONSTANT_ALPHA))
      return VK_ERROR_INITIALIZATION_FAILED;
   *pipe = (VkPipeline)(uintptr_t)(0x300 + ++pipes_made);
   if (pipes_made < 64)
   {
      pipe_blends[pipes_made] =
         info->pColorBlendState->pAttachments->blendEnable != VK_FALSE;
      pipe_constants[pipes_made] = false;
      for (i = 0; dyn && i < dyn->dynamicStateCount; i++)
         if (dyn->pDynamicStates[i] == VK_DYNAMIC_STATE_BLEND_CONSTANTS)
            pipe_constants[pipes_made] = true;
   }
   return VK_SUCCESS;
}

static void test_destroy_pipeline(VkDevice device, VkPipeline pipe,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   if (pipe != VK_NULL_HANDLE)
      pipes_destroyed++;
}

#define vkCreateRenderPass test_create_render_pass
#define vkDestroyRenderPass test_destroy_render_pass
#define vkCreateShaderModule test_create_shader_module
#define vkDestroyShaderModule test_destroy_shader_module
#define vkCreateGraphicsPipelines test_create_graphics_pipelines
#define vkDestroyPipeline test_destroy_pipeline

/* A screen window's output: each build counted with the mode it was
 * asked for, on a surface listing surface_lists; each resize tried
 * counted, which fails while resize_fails as with an image the
 * presentation engine still holds */
typedef struct { int wsi_type; } test_ctx_data_t;
static test_ctx_data_t test_ctx_data;
#define VULKAN_CTX_DATA_FROM_CONTEXT(ctx) (&test_ctx_data)
static unsigned outputs_made, outputs_resized, output_built;
static uint8_t surface_lists;
static bool resize_fails;
/* The next acquire or present makes the swapchain again, as on
 * VK_ERROR_OUT_OF_DATE_KHR */
static bool output_rebuilds;

static VKAPI_ATTR void VKAPI_CALL test_set_hdr_metadata(VkDevice device,
      uint32_t count, const VkSwapchainKHR *swapchains,
      const VkHdrMetadataEXT *metadata)
{
   (void)device;
   (void)count;
   (void)swapchains;
   (void)metadata;
}

/* The device's entry, and the main swapchain's, which has none, as
 * under scRGB */
static PFN_vkSetHdrMetadataEXT vulkan_hdr_metadata_device_entry(
      test_ctx_data_t *data)
{
   (void)data;
   return test_set_hdr_metadata;
}

static PFN_vkSetHdrMetadataEXT vulkan_hdr_metadata_entry(
      test_ctx_data_t *data)
{
   (void)data;
   return NULL;
}

static bool vulkan_output_create(vulkan_output_t *output,
      test_context_t *owner, int type, void *display, void *surface,
      unsigned dims)
{
   (void)owner;
   (void)type;
   (void)display;
   (void)surface;
   outputs_made++;
   output_built       = output->hdr_mode_wanted;
   output->hdr_listed = surface_lists;
   output->dims       = dims;
   return true;
}

static bool vulkan_output_resize(vulkan_output_t *output, unsigned dims)
{
   outputs_resized++;
   if (resize_fails)
      return false;
   output_built       = output->hdr_mode_wanted;
   output->hdr_listed = surface_lists;
   output->dims       = dims;
   return true;
}

static bool vulkan_output_acquire(vulkan_output_t *output)
{
   if (output_rebuilds)
      vulkan_output_resize(output, output->dims);
   output_rebuilds = false;
   return true;
}

static bool vulkan_output_present(vulkan_output_t *output)
{
   return vulkan_output_acquire(output);
}

static bool output_retire_busy;

/* Done at once unless @output_retire_busy holds its swapchain fence */
static bool vulkan_output_retire(vulkan_output_t *output)
{
   if (output_retire_busy)
      return false;
   memset(output, 0, sizeof(*output));
   return true;
}

static void vulkan_views_draw_image(vk_t *vk, unsigned screen,
      uintptr_t image_tex, const video_views_rect_t *dst,
      const video_views_rect_t *cut, bool nearest, vulkan_filter_chain_t *fc)
{
   picture_screen = screen;
   picture_chain  = fc;
   if (fc)
   {
      if (vk->views.image_drawn & (1u << screen))
         picture_agains++;
      else
         picture_passes++;
      vk->views.image_drawn |= 1u << screen;
   }
   /* It binds the stock pipeline. */
   vk->tracker.pipeline = (VkPipeline)(uintptr_t)1;
   if (vk->views.target)
      pictures_targeted++;
   if (pictures < 2)
      picture_stock[pictures] = vk->views.stock_pipeline;
   picture_alpha = vk->views.alpha;
   pictures++;
   last_picture      = image_tex;
   last_picture_rect = *dst;
   picture_nearest   = nearest;
   /* Whole in its rect */
   if (cut->pos != dst->pos || cut->dims != dst->dims)
      picture_whole = false;
}

static void vulkan_views_fill(vk_t *vk, const video_views_rect_t *cut,
      const math_matrix_4x4 *mvp, unsigned alpha)
{
   fill_calls++;
   fill_alpha = alpha;
   fill_mvp   = mvp;
   if (vk->views.target)
      fills_targeted++;
   if (alpha >= 255)
   {
      fills++;
      last_fill = *cut;
   }
}

static void vulkan_views_draw_stock(vk_t *vk, struct vk_texture *src,
      const struct retro_video_view *v, const VkViewport *vp,
      const VkRect2D *sci, const math_matrix_4x4 *mvp, VkSampler sampler,
      const float *compose)
{
   (void)compose;
   stock_draws++;
   if (vk->views.target)
      stock_targeted++;
   stock_src     = src;
   stock_alpha   = vk->views.alpha;
   stock_sampler = sampler;
   stock_vp      = *vp;
   stock_whole   = v->x == 0 && v->y == 0
      && v->width  == VIDEO_SCALE_W(src->dims)
      && v->height == VIDEO_SCALE_H(src->dims)
      && mvp == &vk->xr.mvp
      && sci->offset.x == (int32_t)vp->x && sci->offset.y == (int32_t)vp->y
      && sci->extent.width  == (uint32_t)vp->width
      && sci->extent.height == (uint32_t)vp->height;
}

const video_window_layout_t *video_driver_published_window_layout(
      unsigned window)
{
   (void)window;
   return win_last ? &win_slots[win_last - 1] : NULL;
}

void video_driver_window_layout_screens(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{
   (void)frame;
   (void)settings;
   (void)screens;
   (void)dims;
   *out = win_laid;
}

video_views_layout_t *video_driver_lend_window_layout(unsigned window)
{
   (void)window;
   return &win_slots[win_next].layout;
}

/* The slot the next publish takes, laid out as the repeat asks */
video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims)
{
   video_views_layout_t *out = &win_slots[win_next].layout;
   (void)window;
   video_driver_window_layout_screens(frame, settings, screens, dims, out);
   return out;
}

video_views_layout_t *video_driver_window_layout_lent_caps(
      const video_windows_frame_t *frame,
      const video_views_layout_settings_t *settings, unsigned window,
      unsigned screens, unsigned dims, unsigned caps)
{
   (void)caps;
   return video_driver_window_layout_lent(frame, settings, window, screens,
         dims);
}

void video_driver_publish_window_layout(unsigned window,
      unsigned generation, unsigned display,
      const video_views_layout_t *layout,
      const video_views_map_t *core_map, unsigned core_dims,
      unsigned window_dims)
{
   video_window_layout_t *slot = &win_slots[win_next];
   (void)window;
   (void)generation;
   (void)display;
   (void)core_dims;
   (void)window_dims;
   win_publishes++;
   if (!layout || !core_map)
   {
      win_last = 0;
      return;
   }
   if (layout != &slot->layout)
      slot->layout = *layout;
   slot->core_map = *core_map;
   win_last       = win_next + 1;
   win_next      ^= 1;
}

static unsigned win_attached, win_closed, win_retired;
static unsigned win_creates, win_updates, win_keeps, win_gen_seq;
static unsigned win_close_restore;
static unsigned win_close_edit[RETRO_VIDEO_VIEWS_MAX];
static bool win_close_tag_check;
static video_window_event_t win_events[VK_WINDOW_EVENTS];
static unsigned win_event_count;

static void win_post_close(unsigned restore, const unsigned *edit,
      unsigned screens)
{
   unsigned i;
   if (!win_close_tag_check)
   {
      win_closed |= screens;
      return;
   }
   if (restore != win_close_restore)
      return;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if ((screens & (1u << i)) && edit[i] == win_close_edit[i])
         win_closed |= 1u << i;
}

void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   (void)retry;
   win_attached |= screens;
}

void video_driver_close_windows(const video_windows_frame_t *f,
      unsigned screens)
{
   unsigned i;
   unsigned edit[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      edit[i] = f->screen_edits ? f->screen_edit[i] : f->settings[i].edit;
   win_post_close(f->restore, edit, screens);
}

void video_driver_close_held_windows(const video_windows_held_t *held,
      unsigned screens)
{
   win_post_close(held->restore, held->closed_screen_edit, screens);
}

unsigned video_driver_window_generation(void)
{
   return ++win_gen_seq;
}

static int video_driver_get_screen_names(video_views_names_t *out)
{
   memset(out, 0, sizeof(*out));
   return 0;
}

void video_driver_publish_window_bounds(unsigned window, unsigned screens,
      unsigned edit, unsigned pos, unsigned dims, bool moved)
{
   (void)window; (void)screens; (void)edit;
   (void)pos; (void)dims; (void)moved;
}

void video_driver_publish_window_focus(unsigned window,
      unsigned generation, bool focused)
{
   (void)window; (void)generation; (void)focused;
}

static void video_driver_set_hdr_window_outcome(unsigned window,
      unsigned word)
{
   (void)window; (void)word;
}

static void video_driver_set_window_hdr_seen(bool seen)
{
   (void)seen;
}

static size_t test_strlcpy(char *dst, const char *src, size_t size)
{
   size_t len = strlen(src);
   if (size)
   {
      size_t n = (len < size) ? len : size - 1;
      memcpy(dst, src, n);
      dst[n] = '\0';
   }
   return len;
}
#define strlcpy test_strlcpy

static bool win_ctx_create(void *owner,
      const video_window_request_t *request, video_window_native_t *window)
{
   (void)owner;
   win_creates++;
   window->surface     = (void*)(uintptr_t)0x1234;
   window->generation  = request->generation;
   window->dims        = VIDEO_SCALE_PACK(320, 240);
   window->configured  = true;
   window->presentable = true;
   return true;
}

static void win_ctx_update(void *owner, video_window_native_t *window,
      const video_window_request_t *request)
{
   (void)owner; (void)window; (void)request;
   win_updates++;
}

static unsigned win_ctx_poll(void *owner, video_window_event_t *events,
      unsigned capacity)
{
   unsigned n = win_event_count < capacity ? win_event_count : capacity;
   (void)owner;
   if (n)
      memcpy(events, win_events, n * sizeof(*events));
   win_event_count = 0;
   return n;
}

static void win_ctx_destroy(void *owner, video_window_native_t *window)
{
   (void)owner; (void)window;
   win_retired++;
}

static void win_ctx_keep(void *owner, video_window_native_t *window)
{
   (void)owner; (void)window;
   win_keeps++;
}

static const gfx_ctx_window_driver_t win_ctx_windows = {
   win_ctx_create,
   win_ctx_update,
   win_ctx_poll,
   NULL,
   NULL,
   win_ctx_destroy,
   win_ctx_keep,
   NULL,
   NULL
};
static const gfx_ctx_driver_t win_ctx_driver = { &win_ctx_windows };

struct vulkan_views_draw_ctx
{
   const video_frame_info_t *video_info;
   const video_views_layout_t *layout;
   vulkan_filter_chain_t *const *chains;
   struct vk_texture *direct;
   unsigned shaded_members;
   bool compose_ready;
};

#include "driver_code.inc"

#define CHECK(cond) do { if (!(cond)) { \
   printf("FAIL line %u: %s\n", (unsigned)__LINE__, #cond); \
   failures++; } } while (0)

static void init(vk_t *vk, test_context_t *context, test_chain_t *chain)
{
   memset(vk, 0, sizeof(*vk));
   memset(context, 0, sizeof(*context));
   memset(chain, 0, sizeof(*chain));
   context->gpu_properties.limits.maxImageDimension2D = 1024;
   context->gpu_properties.limits.maxFramebufferWidth = 1024;
   context->gpu_properties.limits.maxFramebufferHeight = 1024;
   vk->context = context;
   vk->chain = chain;
   allocations = destructions = warnings = fail_allocation = 0;
   offscreen_passes = viewport_passes = replays = agains = 0;
   replay_agains = 0;
   memset(&last_offscreen, 0, sizeof(last_offscreen));
   last_pass_w = last_pass_h = last_pass_x = last_pass_y = 0;
   render_passes = frames_ended = fills = 0;
   began_pass = VK_NULL_HANDLE;
   mixed_passes = 0;
   view_format_made = VK_FORMAT_UNDEFINED;
   views_made = 0;
   fail_image_view = false;
   framebuffer_pass = VK_NULL_HANDLE;
   quads_drawn = mixed_quads = eye_dims = 0;
   quad_pipeline = VK_NULL_HANDLE;
   memset(runtime_formats, 0, sizeof(runtime_formats));
   xr_frees = xr_retargets = 0;
   chains_waited = chains_freed = 0;
   chain_drawn = true;
   memset(&last_fill, 0, sizeof(last_fill));
   pictures      = 0;
   last_picture  = 0;
   picture_screen = 0;
   picture_chain  = NULL;
   picture_passes = picture_agains = 0;
   input_chain    = NULL;
   input_image    = VK_NULL_HANDLE;
   picture_whole = true;
   picture_nearest = false;
   xr_nearest      = 0;
   pictures_targeted = 0;
   memset(picture_stock, 0, sizeof(picture_stock));
   picture_alpha = 0;
   fill_calls = fill_alpha = fills_targeted = 0;
   fill_mvp   = NULL;
   stock_draws = stock_targeted = stock_alpha = 0;
   stock_src     = NULL;
   stock_sampler = VK_NULL_HANDLE;
   memset(&stock_vp, 0, sizeof(stock_vp));
   stock_whole   = false;
   memset(&last_picture_rect, 0, sizeof(last_picture_rect));
   memset(slot_creates, 0, sizeof(slot_creates));
   slot_refuses = 0;
   logs = 0;
   passes_made = passes_destroyed = pipes_made = pipes_destroyed = 0;
   modules_live = 0;
   fail_pipeline = false;
   pass_format = VK_FORMAT_UNDEFINED;
   memset(pass_loads, 0, sizeof(pass_loads));
   hdr_module = stock_hdr_module = VK_NULL_HANDLE;
   hdr_pipes_made = 0;
   memset(hdr_pipe_kinds, 0, sizeof(hdr_pipe_kinds));
   memset(hdr_pipe_passes, 0, sizeof(hdr_pipe_passes));
   hdr_pipes_left = -1;
   fail_stock_hdr = false;
   emits_hdr10 = emits_hdr16 = false;
   writes_hdr10 = writes_hdr16 = NULL;
   retargets = 0;
   hdr_values_unset();
}

static void test_desktop_failure(bool ui)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_views_target_t target;
   struct vk_image *image;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   memset(&target, 0, sizeof(target));
   image = ui ? &vk.views.ui : &vk.views.canvas;
   fail_allocation = 1;
   CHECK(!vulkan_vv_target_ensure(&vk, &target, image, dims));
   CHECK(warnings == 1 && allocations == 1 && destructions == 1);
   CHECK(!vulkan_vv_target_ensure(&vk, &target, image, dims));
   CHECK(warnings == 1 && allocations == 1);
}

static void test_compose_setup_failure(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   init(&vk, &context, &chain);
   vk.pipelines.stock_rect = (VkPipeline)(uintptr_t)1;
   vk.views.compose_pass = (VkRenderPass)(uintptr_t)2;
   vk.views.compose_ready = true;
   context.swapchain_dims = VIDEO_SCALE_PACK(64, 32);
   vulkan_views_publish(&vk);
   CHECK(published_caps == (VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_BLENDS));
   reject_final_target = true;
   vulkan_views_warm_compose(&vk, (vulkan_filter_chain_t*)(uintptr_t)1);
   reject_final_target = false;
   vulkan_views_publish(&vk);
   CHECK(published_caps == VIDEO_VIEWS_CAP_UPRIGHT);

   vulkan_views_compose_reset(&vk);
   fail_allocation = 1;
   CHECK(!vulkan_views_stack_canvas(&vk, context.swapchain_dims));
   CHECK(published_caps == VIDEO_VIEWS_CAP_UPRIGHT);
   CHECK(allocations == 1 && warnings == 1);
   CHECK(!vulkan_views_stack_canvas(&vk, context.swapchain_dims));
   CHECK(allocations == 1 && warnings == 1);
   fail_allocation = 0;
   context.swapchain_dims = VIDEO_SCALE_PACK(80, 32);
   vulkan_views_compose_reset(&vk);
   CHECK(vulkan_views_stack_canvas(&vk, context.swapchain_dims));
   vulkan_views_publish(&vk);
   CHECK(published_caps == (VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_BLENDS));
   CHECK(allocations == 2 && warnings == 1);
}

static void test_compose_member_failure(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_views_picks_t picks;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(128, 64);
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(&picks, 0, sizeof(picks));
   memset(chains, 0, sizeof(chains));
   vk.views.compose_pass = (VkRenderPass)(uintptr_t)2;
   vk.views.compose_ready = vk.views.compose_direct = true;
   vk.pipelines.stock_rect = (VkPipeline)(uintptr_t)1;
   info.views.num_screens = info.views.num_views = 2;
   info.views.views[0].width = info.views.views[1].width = 128;
   info.views.views[0].height = info.views.views[1].height = 64;
   info.views.views[1].screen = 1;
   info.views.layer = 2;
   info.views.stack.caps = VIDEO_VIEWS_CAP_BLENDS;
   info.views.stack.bounds = 2;
   info.views.stack.count = 1;
   info.views.stack.order[0] = 1;
   info.views.stack.layers[1].blend = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   info.views.stack.layers[1].x = 1.0f;
   info.views.stack.layers[1].width = info.views.stack.layers[1].height = 1.0f;
   info.views_settings.stretch = true;
   video_driver_views_layout(&info.views_settings, &info.views, dims,
         VIDEO_STEREO_MODE_2D, true, 0, &info.views_layout);
   CHECK(info.views_layout.num_placements == 2);
   chains[1] = (vulkan_filter_chain_t*)(uintptr_t)2;
   fail_allocation = 2;
   CHECK(!vulkan_views_prepare_members_for(&vk, &info, &info.views_layout,
            chains, &picks, 1, true, dims, false, &vk.views.shaded_members));
   CHECK(!vk.views.shaded_members && allocations == 1);
   vulkan_views_compose_fail(&vk);
   video_driver_views_without_blends(&info, dims);
   CHECK(published_caps == VIDEO_VIEWS_CAP_UPRIGHT);
   CHECK(info.views_layout.num_placements == 1
         && info.views_layout.placements[0].view == 0
         && info.views_layout.placements[0].dst.dims == dims);
}

static void test_compose_hw_srgb(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_views_picks_t picks;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   struct retro_vulkan_image hw_img;
   int dummy_next = 0;
   unsigned dims = VIDEO_SCALE_PACK(128, 64);

   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(&picks, 0, sizeof(picks));
   memset(chains, 0, sizeof(chains));
   memset(&hw_img, 0, sizeof(hw_img));
   vk.flags = VK_FLAG_HW_ENABLE;
   vk.views.compose_pass = (VkRenderPass)(uintptr_t)2;
   vk.views.compose_ready = vk.views.compose_direct = true;
   vk.pipelines.stock_rect = (VkPipeline)(uintptr_t)1;
   hw_img.image_view = (VkImageView)(uintptr_t)0x99;
   hw_img.create_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   hw_img.create_info.image = (VkImage)(uintptr_t)0x88;
   hw_img.create_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
   hw_img.create_info.format = VK_FORMAT_B8G8R8A8_SRGB;
   /* The core's own chain: a UNORM view of its image is not ours to make */
   hw_img.create_info.pNext = &dummy_next;
   vk.hw.image = &hw_img;

   info.views.num_screens = 2;
   info.views.num_views = 1;
   info.views.views[0].width = 128;
   info.views.views[0].height = 64;
   info.views.layer = 2;
   info.views.image = 2;
   info.views.image_tex[1] = 1;
   info.views.stack.caps = VIDEO_VIEWS_CAP_BLENDS;
   info.views.stack.bounds = 2;
   info.views.stack.count = 1;
   info.views.stack.order[0] = 1;
   info.views.stack.layers[1].blend = RETRO_VIDEO_SCREEN_BLEND_MULTIPLY;
   info.views.stack.layers[1].width = info.views.stack.layers[1].height = 1.0f;
   info.views_settings.stretch = true;
   video_driver_views_layout(&info.views_settings, &info.views, dims,
         VIDEO_STEREO_MODE_2D, true, 0, &info.views_layout);
   CHECK(info.views_layout.num_placements == 2);

   /* A direct 8-bit sRGB root keeps the stack and makes no image view,
    * even where creating one would fail */
   fail_image_view = true;
   CHECK(vulkan_views_prepare_members_for(&vk, &info, &info.views_layout,
            chains, &picks, 1, true, dims, false, &vk.views.shaded_members));
   CHECK(views_made == 0 && !vk.views.shaded_members);
   fail_image_view = false;

   CHECK(vulkan_srgb_to_unorm(VK_FORMAT_B8G8R8A8_SRGB)
         == VK_FORMAT_B8G8R8A8_UNORM);
   CHECK(vulkan_srgb_to_unorm(VK_FORMAT_R8G8B8A8_SRGB)
         == VK_FORMAT_R8G8B8A8_UNORM);
   CHECK(vulkan_srgb_to_unorm(VK_FORMAT_A8B8G8R8_SRGB_PACK32)
         == VK_FORMAT_A8B8G8R8_UNORM_PACK32);
   CHECK(vulkan_srgb_to_unorm(VK_FORMAT_R8_SRGB) == VK_FORMAT_R8_UNORM);
   CHECK(vulkan_srgb_to_unorm(VK_FORMAT_B8G8R8A8_UNORM)
         == VK_FORMAT_UNDEFINED);
}

/* A screen load's chain is refused at its finalize once a new
 * swapchain moved the stock target's pass, format or image count, and
 * kept through a resize */
static void test_own_moved(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vulkan_filter_chain_swapchain_info made;
   init(&vk, &context, &chain);
   context.swapchain_format     = VK_FORMAT_B8G8R8A8_UNORM;
   context.num_swapchain_images = 3;
   vk.render_pass               = (VkRenderPass)(uintptr_t)0x10;
   vk.sdr_render_pass           = (VkRenderPass)(uintptr_t)0x20;
   memset(&made, 0, sizeof(made));
   vulkan_views_chain_target(&vk, &made, false);
   made.num_indices = 3;
   CHECK(!vulkan_views_own_moved(&vk, &made, false));
   made.vp.width    = 123.0f;
   CHECK(!vulkan_views_own_moved(&vk, &made, false));
   context.flags   |= VK_CTX_FLAG_HDR_ENABLE;
   CHECK(vulkan_views_own_moved(&vk, &made, false));
   context.flags   &= ~VK_CTX_FLAG_HDR_ENABLE;
   vk.render_pass   = (VkRenderPass)(uintptr_t)0x30;
   CHECK(vulkan_views_own_moved(&vk, &made, false));
   vk.render_pass   = (VkRenderPass)(uintptr_t)0x10;
   context.num_swapchain_images = 4;
   CHECK(vulkan_views_own_moved(&vk, &made, false));
}

static void test_retirement_saturation(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_views_target_t targets[3];
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 32);
   init(&vk, &context, &chain);
   memset(targets, 0, sizeof(targets));
   for (i = 0; i < 3; i++)
      CHECK(vulkan_vv_target_ensure(&vk, &targets[i], &vk.cached[i], dims));
   CHECK(vulkan_vv_target_ensure(&vk, &targets[0], &vk.cached[0], changed));
   CHECK(vulkan_vv_target_ensure(&vk, &targets[1], &vk.cached[1], changed));
   CHECK(chain.view_retired[0].image && chain.view_retired[1].image);
   CHECK(!vulkan_vv_target_ensure(&vk, &targets[2], &vk.cached[2], changed));
   CHECK(targets[2].dims == dims && targets[2].made);
   CHECK(allocations == 5 && warnings == 0);
   /* Model a completed frame slot freeing a retired image. */
   vulkan_destroy_hdr_buffer(context.device, &chain.view_retired[0]);
   CHECK(vulkan_vv_target_ensure(&vk, &targets[2], &vk.cached[2], changed));
   CHECK(targets[2].dims == changed && targets[2].made);
   CHECK(allocations == 6 && warnings == 0);
}

/* Second outputs' render passes: views.render_pass in the window's
 * format, one per other format, the same one when asked again, each with
 * alpha_premult's pipeline or neither, and each destroyed once */
static void test_target_passes(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   VkRenderPass a, b;
   VkPipeline blend;
   init(&vk, &context, &chain);
   context.swapchain_format       = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
   vk.views.render_pass           = (VkRenderPass)(uintptr_t)0x77;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.display.effect_tpl[0].valid = true;
   CHECK(vulkan_views_target_pass(&vk, context.swapchain_format, true)
         == vk.views.render_pass);
   CHECK(vulkan_views_target_premult(&vk, context.swapchain_format)
         == vk.pipelines.alpha_premult);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, false)
         == VK_NULL_HANDLE);
   CHECK(passes_made == 0);
   a = vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, true);
   CHECK(a != VK_NULL_HANDLE && pass_format == VK_FORMAT_B8G8R8A8_UNORM);
   b = vulkan_views_target_pass(&vk, VK_FORMAT_R8G8B8A8_UNORM, true);
   CHECK(b != VK_NULL_HANDLE && b != a
         && pass_format == VK_FORMAT_R8G8B8A8_UNORM);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, true) == a);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, false) == a);
   CHECK(passes_made == 2 && pipes_made == 6 && modules_live == 0);
   CHECK(vulkan_views_target_premult(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         != VK_NULL_HANDLE);
   /* Each with stock_rect beside alpha_premult, opaque */
   vk.pipelines.stock_rect = (VkPipeline)(uintptr_t)0x79;
   CHECK(vulkan_views_target_stock(&vk, context.swapchain_format)
         == vk.pipelines.stock_rect);
   CHECK(vulkan_views_target_stock(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_stock(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         != vulkan_views_target_premult(&vk, VK_FORMAT_B8G8R8A8_UNORM));
   CHECK(!pipe_blends[(uintptr_t)vulkan_views_target_stock(&vk,
            VK_FORMAT_B8G8R8A8_UNORM) - 0x300]);
   CHECK(pipe_blends[(uintptr_t)vulkan_views_target_premult(&vk,
            VK_FORMAT_B8G8R8A8_UNORM) - 0x300]);
   CHECK(vulkan_views_target_stock(&vk, VK_FORMAT_R16G16B16A16_SFLOAT)
         == VK_NULL_HANDLE);
   /* and its twin at the blend constants' alpha */
   CHECK(vk.views.targets[0].format == VK_FORMAT_B8G8R8A8_UNORM);
   blend = vk.views.targets[0].stock_rect_blend;
   CHECK(blend != VK_NULL_HANDLE && blend != vk.views.targets[0].stock_rect
         && blend != vk.views.targets[0].premult);
   CHECK(blend != VK_NULL_HANDLE && pipe_blends[(uintptr_t)blend - 0x300]
         && pipe_constants[(uintptr_t)blend - 0x300]);
   CHECK(vulkan_views_target_premult(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         != vulkan_views_target_premult(&vk, VK_FORMAT_R8G8B8A8_UNORM));
   /* The view chains' final passes made for them go first */
   vk.views.chains.preset[0] = (void*)&vk;
   vk.views.chains.stock[1]  = (void*)&vk;
   targets_forgotten         = 0;
   vulkan_views_targets_free(&vk);
   CHECK(targets_forgotten == 2);
   vk.views.chains.preset[0] = NULL;
   vk.views.chains.stock[1]  = NULL;
   CHECK(passes_destroyed == 2 && pipes_destroyed == 6);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, false)
         == VK_NULL_HANDLE);
   fail_pipeline = true;
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, true)
         == VK_NULL_HANDLE);
   CHECK(passes_made == 3 && passes_destroyed == 3 && modules_live == 0);
   CHECK(vulkan_views_target_premult(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         == VK_NULL_HANDLE);

   /* A full cache makes no more */
   fail_pipeline = false;
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, true)
         != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_R8G8B8A8_UNORM, true)
         != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_SRGB, true)
         != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
            true) != VK_NULL_HANDLE);
   CHECK(passes_made == 7);
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_R8G8B8A8_SRGB, true)
         == VK_NULL_HANDLE);
   CHECK(passes_made == 7);
   vulkan_views_targets_free(&vk);
   CHECK(passes_destroyed == 7 && pipes_destroyed == 18);

   /* Nor any without the menu effects' pipeline state */
   vk.display.effect_tpl[0].valid = false;
   CHECK(vulkan_views_target_pass(&vk, VK_FORMAT_B8G8R8A8_UNORM, true)
         == VK_NULL_HANDLE);
   CHECK(passes_made == 7 && pipes_made == 18 && modules_live == 0);
}

/* A screen window encodes HDR on an output in either HDR pair, whatever
 * the main window's format or mode; an SDR output takes the copy */
static void test_window_encodes(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_output_t out;
   unsigned mode = 0;
   init(&vk, &context, &chain);
   memset(&out, 0, sizeof(out));
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;

   out.format      = VK_FORMAT_R16G16B16A16_SFLOAT;
   out.color_space = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
   CHECK(vulkan_window_encodes(&out, &mode) && mode == 2);
   out.format      = VK_FORMAT_A2R10G10B10_UNORM_PACK32;
   out.color_space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   mode            = 0;
   CHECK(vulkan_window_encodes(&out, &mode) && mode == 1);
   out.format      = VK_FORMAT_B8G8R8A8_SRGB;
   out.color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   CHECK(!vulkan_window_encodes(&out, &mode));

   /* Beside an SDR main window */
   context.flags            = 0;
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   out.format               = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.color_space          = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   mode                     = 0;
   CHECK(vulkan_window_encodes(&out, &mode) && mode == 1);
}

/* A screen window's screens draw into its own image first with HDR
 * output, or where its output encodes; beside an SDR main window into an
 * SDR output, straight in */
static void test_window_needs_image(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_output_t out;
   init(&vk, &context, &chain);
   memset(&out, 0, sizeof(out));
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   out.format               = VK_FORMAT_B8G8R8A8_UNORM;
   out.color_space          = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   CHECK(!vulkan_window_needs_image(&vk, &out));
   out.format               = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.color_space          = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   CHECK(vulkan_window_needs_image(&vk, &out));

   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.format               = VK_FORMAT_B8G8R8A8_UNORM;
   out.color_space          = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   CHECK(vulkan_window_needs_image(&vk, &out));
   out.format               = VK_FORMAT_R16G16B16A16_SFLOAT;
   out.color_space          = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
   CHECK(vulkan_window_needs_image(&vk, &out));
}

/* Window UI goes straight into the window's pass only where its
 * screens do, and laid out at the window's size */
static void test_window_ui_direct_ok(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_output_t out;
   init(&vk, &context, &chain);
   memset(&out, 0, sizeof(out));
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   out.format               = VK_FORMAT_B8G8R8A8_UNORM;
   out.color_space          = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   out.dims                 = VIDEO_SCALE_PACK(800, 480);
   CHECK(vulkan_window_ui_direct_ok(&vk, &out, out.dims));
   CHECK(!vulkan_window_ui_direct_ok(&vk, &out, VIDEO_SCALE_PACK(640, 480)));
   out.format               = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.color_space          = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   CHECK(!vulkan_window_ui_direct_ok(&vk, &out, out.dims));

   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.format               = VK_FORMAT_B8G8R8A8_UNORM;
   out.color_space          = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   CHECK(!vulkan_window_ui_direct_ok(&vk, &out, out.dims));
}

/* A window that encodes draws its screens with the stock chains where
 * the views' preset writes HDR, also beside an SDR main window, which
 * does not swap that preset for stock; an SDR one as it is asked to */
static void test_window_stock(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_output_t out;
   init(&vk, &context, &chain);
   memset(&out, 0, sizeof(out));
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   strcpy(vk.views.preset, "pass.slangp");
   emits_hdr10              = true;
   out.format               = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.color_space          = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   CHECK(vulkan_window_stock(&vk, &out, false));
   CHECK(vulkan_window_stock(&vk, &out, true));
   emits_hdr10              = false;
   emits_hdr16              = true;
   CHECK(vulkan_window_stock(&vk, &out, false));
   emits_hdr16              = false;
   CHECK(!vulkan_window_stock(&vk, &out, false));
   emits_hdr10              = true;
   out.format               = VK_FORMAT_B8G8R8A8_UNORM;
   out.color_space          = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   CHECK(!vulkan_window_stock(&vk, &out, false));
   CHECK(vulkan_window_stock(&vk, &out, true));
   out.format               = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   out.color_space          = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   vk.views.preset[0]       = '\0';
   CHECK(!vulkan_window_stock(&vk, &out, false));

   /* Beside an HDR main window: scRGB encodes too */
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   strcpy(vk.views.preset, "pass.slangp");
   out.format               = VK_FORMAT_R16G16B16A16_SFLOAT;
   out.color_space          = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
   CHECK(vulkan_window_stock(&vk, &out, false));
   emits_hdr10              = false;
   CHECK(!vulkan_window_stock(&vk, &out, false));
}

/* The slot of @format, NULL for none */
static const struct vk_target_pass *target_slot(const vk_t *vk,
      VkFormat format)
{
   unsigned i;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
      if (     vk->views.targets[i].pass != VK_NULL_HANDLE
            && vk->views.targets[i].format == format)
         return &vk->views.targets[i];
   return NULL;
}

/* The HDR pass's render passes and pipelines for an output in a format
 * of its own: its slot's pass, a LOAD twin of it, and hdr.frag's pair
 * and stock_rect_hdr against the pass, made the first time and the same
 * ones after, until the slot is freed; the main window's own in its
 * format; none without HDR support or when an hdr.frag pipeline fails,
 * the slot then kept as the views made it; the rest when only
 * stock_rect_hdr fails */
static void test_target_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_hdr_handles h, h2;
   const struct vk_target_pass *slot;
   unsigned i;
   const VkFormat ten = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   init(&vk, &context, &chain);
   context.flags                  = VK_CTX_FLAG_HDR_SUPPORT;
   context.swapchain_format       = VK_FORMAT_R16G16B16A16_SFLOAT;
   vk.render_pass                 = (VkRenderPass)(uintptr_t)0x71;
   vk.keep_render_pass            = (VkRenderPass)(uintptr_t)0x72;
   vk.pipelines.hdr_opaque        = (VkPipeline)(uintptr_t)0x73;
   vk.pipelines.hdr               = (VkPipeline)(uintptr_t)0x74;
   vk.pipelines.stock_rect_hdr    = (VkPipeline)(uintptr_t)0x75;
   vk.views.render_pass           = (VkRenderPass)(uintptr_t)0x77;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.pipelines.stock_rect        = (VkPipeline)(uintptr_t)0x79;
   vk.display.effect_tpl[0].valid = true;

   memset(&h, 0, sizeof(h));
   CHECK(vulkan_views_target_hdr(&vk, ten, &h));
   CHECK(passes_made == 2 && pass_format == ten);
   CHECK(h.clear == vulkan_views_target_pass(&vk, ten, false));
   CHECK(h.clear != VK_NULL_HANDLE && h.keep != VK_NULL_HANDLE
         && h.keep != h.clear);
   CHECK(pass_loads[1] == VK_ATTACHMENT_LOAD_OP_CLEAR);
   CHECK(pass_loads[2] == VK_ATTACHMENT_LOAD_OP_LOAD);
   /* Opaque, blended, then stock_rect_hdr opaque, all against CLEAR */
   CHECK(hdr_pipes_made == 3);
   for (i = 0; i < 3; i++)
      CHECK(hdr_pipe_passes[i] == h.clear);
   CHECK(hdr_pipe_kinds[0] == 0 && hdr_pipe_kinds[1] == 1
         && hdr_pipe_kinds[2] == 2);
   CHECK(h.hdr_opaque != VK_NULL_HANDLE && h.hdr != VK_NULL_HANDLE
         && h.stock_rect_hdr != VK_NULL_HANDLE);
   CHECK(h.hdr_opaque != h.hdr && h.stock_rect_hdr != h.hdr_opaque
         && h.stock_rect_hdr != h.hdr);
   CHECK(h.stock_rect_hdr != vk.pipelines.stock_rect_hdr);
   CHECK(vulkan_views_target_premult(&vk, ten) != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_stock(&vk, ten) != VK_NULL_HANDLE);
   CHECK(pipes_made == 6 && modules_live == 0);

   /* Asked again: the same, nothing made */
   memset(&h2, 0, sizeof(h2));
   CHECK(vulkan_views_target_hdr(&vk, ten, &h2));
   CHECK(h2.clear == h.clear && h2.keep == h.keep
         && h2.hdr_opaque == h.hdr_opaque && h2.hdr == h.hdr
         && h2.stock_rect_hdr == h.stock_rect_hdr);
   CHECK(passes_made == 2 && pipes_made == 6);

   /* The main window's format: its own */
   CHECK(vulkan_views_target_hdr(&vk, context.swapchain_format, &h2));
   CHECK(h2.clear == vk.render_pass && h2.keep == vk.keep_render_pass
         && h2.hdr_opaque == vk.pipelines.hdr_opaque
         && h2.hdr == vk.pipelines.hdr
         && h2.stock_rect_hdr == vk.pipelines.stock_rect_hdr);
   CHECK(passes_made == 2 && pipes_made == 6);

   /* Freed with the slot, LOAD twin included; made anew when asked */
   vulkan_views_targets_free(&vk);
   CHECK(passes_destroyed == 2 && pipes_destroyed == 6);
   CHECK(vulkan_views_target_hdr(&vk, ten, &h2));
   CHECK(passes_made == 4 && pipes_made == 12 && hdr_pipes_made == 6);
   CHECK(h2.keep != VK_NULL_HANDLE && h2.hdr_opaque != VK_NULL_HANDLE
         && h2.hdr != VK_NULL_HANDLE && h2.stock_rect_hdr != VK_NULL_HANDLE);
   vulkan_views_targets_free(&vk);
   CHECK(passes_destroyed == 4 && pipes_destroyed == 12);

   /* Without HDR support */
   context.flags = 0;
   CHECK(!vulkan_views_target_hdr(&vk, ten, &h2));
   CHECK(!vulkan_views_target_hdr(&vk, context.swapchain_format, &h2));
   CHECK(passes_made == 4 && pipes_made == 12);

   /* The second hdr.frag pipeline fails */
   context.flags  = VK_CTX_FLAG_HDR_SUPPORT;
   hdr_pipes_left = 1;
   CHECK(!vulkan_views_target_hdr(&vk, ten, &h2));
   slot = target_slot(&vk, ten);
   CHECK(slot != NULL);
   if (slot)
      CHECK(     slot->premult != VK_NULL_HANDLE
            && slot->stock_rect != VK_NULL_HANDLE
            && slot->keep == VK_NULL_HANDLE
            && slot->hdr_opaque == VK_NULL_HANDLE
            && slot->hdr == VK_NULL_HANDLE
            && slot->stock_rect_hdr == VK_NULL_HANDLE);
   CHECK(passes_made == 6 && passes_destroyed == 5);
   CHECK(pipes_made == 16 && pipes_destroyed == 13 && modules_live == 0);
   vulkan_views_targets_free(&vk);
   CHECK(passes_destroyed == 6 && pipes_destroyed == 16);

   /* stock_rect_hdr alone fails: the rest, and it is not tried again
    * until the slot is freed */
   hdr_pipes_left = -1;
   fail_stock_hdr = true;
   CHECK(vulkan_views_target_hdr(&vk, ten, &h2));
   CHECK(h2.keep != VK_NULL_HANDLE && h2.hdr_opaque != VK_NULL_HANDLE
         && h2.hdr != VK_NULL_HANDLE
         && h2.stock_rect_hdr == VK_NULL_HANDLE);
   CHECK(passes_made == 8 && pipes_made == 21 && modules_live == 0);
   fail_stock_hdr = false;
   CHECK(vulkan_views_target_hdr(&vk, ten, &h2)
         && h2.stock_rect_hdr == VK_NULL_HANDLE);
   CHECK(passes_made == 8 && pipes_made == 21);
   vulkan_views_targets_free(&vk);
   CHECK(passes_destroyed == 8 && pipes_destroyed == 21);
}

/* stock_rect_hdr for an output in @format: the main window's in its
 * format, a slot's own once its HDR pass is made, none for a format
 * whose HDR pass was not asked for; looking makes nothing */
static void test_target_stock_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_hdr_handles h;
   const VkFormat fp16 = VK_FORMAT_R16G16B16A16_SFLOAT;
   init(&vk, &context, &chain);
   context.flags                  = VK_CTX_FLAG_HDR_SUPPORT;
   context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   vk.pipelines.hdr_opaque        = (VkPipeline)(uintptr_t)0x73;
   vk.pipelines.hdr               = (VkPipeline)(uintptr_t)0x74;
   vk.pipelines.stock_rect_hdr    = (VkPipeline)(uintptr_t)0x75;
   vk.views.render_pass           = (VkRenderPass)(uintptr_t)0x77;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.display.effect_tpl[0].valid = true;

   CHECK(vulkan_views_target_stock_hdr(&vk, context.swapchain_format)
         == vk.pipelines.stock_rect_hdr);
   CHECK(vulkan_views_target_stock_hdr(&vk, fp16) == VK_NULL_HANDLE);
   CHECK(passes_made == 0 && pipes_made == 0);

   /* A views slot whose HDR pass was not asked for */
   CHECK(vulkan_views_target_pass(&vk, fp16, true) != VK_NULL_HANDLE);
   CHECK(vulkan_views_target_stock_hdr(&vk, fp16) == VK_NULL_HANDLE);
   CHECK(passes_made == 1 && pipes_made == 3);

   memset(&h, 0, sizeof(h));
   CHECK(vulkan_views_target_hdr(&vk, fp16, &h));
   CHECK(passes_made == 2 && pipes_made == 6);
   CHECK(h.stock_rect_hdr != VK_NULL_HANDLE
         && h.stock_rect_hdr != vk.pipelines.stock_rect_hdr);
   CHECK(vulkan_views_target_stock_hdr(&vk, fp16) == h.stock_rect_hdr);
   CHECK(vulkan_views_target_stock_hdr(&vk, context.swapchain_format)
         == vk.pipelines.stock_rect_hdr);
   CHECK(vulkan_views_target_stock_hdr(&vk, VK_FORMAT_B8G8R8A8_UNORM)
         == VK_NULL_HANDLE);
   CHECK(passes_made == 2 && pipes_made == 6 && modules_live == 0);

   vulkan_views_targets_free(&vk);
   CHECK(vulkan_views_target_stock_hdr(&vk, fp16) == VK_NULL_HANDLE);
   CHECK(passes_made == 2 && pipes_made == 6);
}

/* A swapchain rebuild remakes a screen window's output, also when the
 * pass in the window's format comes back with the same handle */
static void test_window_output_stale(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   vk.views.render_pass           = (VkRenderPass)(uintptr_t)0x77;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.display.effect_tpl[0].valid = true;
   win.surface                    = &win;
   win.native.surface             = &win;
   win.output.format              = context.swapchain_format;
   win.output.render_pass         = vk.views.render_pass;
   CHECK(!vulkan_window_output_stale(&vk, &win));
   win.native.surface = &chain;
   CHECK(vulkan_window_output_stale(&vk, &win));
   win.native.surface = &win;

   /* Another mode makes the swapchain again, not the output */
   win.hdr_wanted = 1;
   CHECK(!vulkan_window_output_stale(&vk, &win));
   win.hdr_wanted = 0;

   vulkan_views_targets_free(&vk);
   CHECK(vulkan_window_output_stale(&vk, &win));

   /* One in a format of its own */
   memset(&win, 0, sizeof(win));
   win.surface            = &win;
   win.native.surface     = &win;
   win.passes_freed       = vk.views.passes_freed;
   win.output.format      = VK_FORMAT_B8G8R8A8_UNORM;
   win.output.render_pass = vulkan_views_target_pass(&vk,
         win.output.format, true);
   CHECK(win.output.render_pass != VK_NULL_HANDLE);
   CHECK(!vulkan_window_output_stale(&vk, &win));
   vulkan_views_targets_free(&vk);
   CHECK(vulkan_window_output_stale(&vk, &win));
}

/* What a window's surface is asked for: one value for each mode wanted
 * and each main window's output, never 0 nor a multiple of 8 */
static void test_window_buffers(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned i, hdr[3], sdr[3];
   init(&vk, &context, &chain);
   context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   context.swapchain_colour_space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
   context.flags                 |= VK_CTX_FLAG_HDR_ENABLE;
   for (i = 0; i < 3; i++)
      hdr[i] = vulkan_window_buffers(&vk, i);
   context.swapchain_colour_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
   context.flags                 &= ~VK_CTX_FLAG_HDR_ENABLE;
   for (i = 0; i < 3; i++)
      sdr[i] = vulkan_window_buffers(&vk, i);
   for (i = 0; i < 3; i++)
   {
      CHECK(hdr[i] && hdr[i] % 8);
      CHECK(sdr[i] && sdr[i] % 8);
      CHECK(hdr[i] != hdr[(i + 1) % 3]);
      CHECK(sdr[i] != sdr[(i + 1) % 3]);
      CHECK(hdr[i] != sdr[i]);
      CHECK(vulkan_window_buffers(&vk, i) == sdr[i]);
   }
}

/* The mode a window's output and buffers go by: the one it was made for
 * while its surface makes the same pair for the mode asked, so neither
 * changes; else the one asked */
static void test_window_kept_wanted(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   win.surface           = &win;
   win.native.surface    = &win;
   win.passes_freed      = vk.views.passes_freed;
   win.hdr_wanted        = 1;
   win.hdr_listed        = win.output.hdr_listed = VULKAN_OUTPUT_LISTS_SCRGB;
   /* No output: the one asked, for the one to be made */
   CHECK(vulkan_window_kept_wanted(&win, 2) == 2);

   /* Made for HDR10 on a surface with scRGB only: scRGB either way */
   win.flags = VK_WINDOW_FLAG_OUTPUT;
   CHECK(vulkan_window_kept_wanted(&win, 2) == 1);
   CHECK(vulkan_window_kept_wanted(&win, 1) == 1);
   CHECK(vulkan_window_kept_wanted(&win, 0) == 0);

   /* Both listed: each mode its own pair */
   win.hdr_listed        = win.output.hdr_listed = VULKAN_OUTPUT_LISTS_HDR10
                         | VULKAN_OUTPUT_LISTS_SCRGB;
   CHECK(vulkan_window_kept_wanted(&win, 2) == 2);
   CHECK(vulkan_window_kept_wanted(&win, 1) == 1);

   /* Neither listed: SDR whatever is asked */
   win.hdr_listed        = win.output.hdr_listed = 0;
   CHECK(vulkan_window_kept_wanted(&win, 2) == 1);
   CHECK(vulkan_window_kept_wanted(&win, 0) == 1);

   /* Dropped, its output cleared by a retire done at once: the list
    * the window keeps still decides */
   win.flags      = VK_WINDOW_FLAG_OUTPUT | VK_WINDOW_FLAG_DROP;
   win.hdr_listed = VULKAN_OUTPUT_LISTS_SCRGB;
   memset(&win.output, 0, sizeof(win.output));
   CHECK(vulkan_window_kept_wanted(&win, 0) == 0);
   CHECK(vulkan_window_kept_wanted(&win, 2) == 1);
}

/* One frame of window @win, whose display asks HDR mode @asked */
static int window_frame(vk_t *vk, struct vk_window *win, unsigned asked)
{
   video_frame_info_t info;
   memset(&info, 0, sizeof(info));
   return vulkan_window_output(vk, win, &info, asked);
}

/* A window's output, kept while the mode asked makes the same pair on
 * its surface, is built in the mode asked each time it is built. When
 * the pair changes its swapchain is made again on the same surface, on
 * the first frame that can; only a new surface or freed passes make the
 * output again, though the retire that drops it clears the output at
 * once */
static void test_window_output_kept(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   win.native.surface = &win;
   win.native.dims    = VIDEO_SCALE_PACK(800, 480);
   surface_lists      = VULKAN_OUTPUT_LISTS_SCRGB;
   outputs_made       = outputs_resized = 0;
   resize_fails       = false;

   /* Made for HDR10 on a surface with scRGB only */
   CHECK(window_frame(&vk, &win, 1) == 1);
   CHECK(outputs_made == 1 && output_built == 1);
   /* scRGB: kept, and built in scRGB from now on */
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_made == 1 && win.output.hdr_mode_wanted == 2);
   win.native.dims = VIDEO_SCALE_PACK(640, 480);
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_resized == 1 && output_built == 2);

   /* Off: its swapchain made again in SDR, on this frame */
   CHECK(window_frame(&vk, &win, 0) == 1);
   CHECK(outputs_made == 1 && outputs_resized == 2 && output_built == 0
         && win.hdr_wanted == 0);
   CHECK(window_frame(&vk, &win, 0) == 1);
   CHECK(outputs_resized == 2);

   /* HDR10 while the old swapchain can't be let go of: drawn as it is,
    * then made again on the next frame; then scRGB, kept */
   resize_fails = true;
   CHECK(window_frame(&vk, &win, 1) == 1);
   CHECK(outputs_resized == 3 && win.hdr_wanted == 0);
   resize_fails = false;
   CHECK(window_frame(&vk, &win, 1) == 1);
   CHECK(outputs_resized == 4 && output_built == 1 && win.hdr_wanted == 1);
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_made == 1 && outputs_resized == 4 && win.hdr_wanted == 1);

   /* Dropped for the views' passes: made again in scRGB, the mode
    * asked, while its buffers keep going by HDR10 */
   vk.views.passes_freed++;
   CHECK(window_frame(&vk, &win, 2) == 0);
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_made == 2 && output_built == 2 && win.hdr_wanted == 1);
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_made == 2);

   /* A new surface: made again on it */
   win.native.surface = &chain;
   CHECK(window_frame(&vk, &win, 2) == 0);
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_made == 3 && win.surface == (void*)&chain);
}

/* A swapchain an acquire or a present makes again reads its surface's
 * list anew, and the window's copy follows at once, so the next frame
 * goes by it */
static void test_window_list_rebuilt(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   win.native.surface = &win;
   win.native.dims    = VIDEO_SCALE_PACK(800, 480);
   surface_lists      = VULKAN_OUTPUT_LISTS_SCRGB;
   outputs_made       = outputs_resized = 0;
   resize_fails       = false;

   /* Made for HDR10 on a surface with scRGB only */
   CHECK(window_frame(&vk, &win, 1) == 1);
   /* The surface lists HDR10 too when an acquire makes it again */
   surface_lists   = VULKAN_OUTPUT_LISTS_HDR10 | VULKAN_OUTPUT_LISTS_SCRGB;
   output_rebuilds = true;
   CHECK(vulkan_window_acquire(&win));
   CHECK(win.hdr_listed == surface_lists);
   /* scRGB is then a pair of its own: made again on the next frame */
   CHECK(window_frame(&vk, &win, 2) == 1);
   CHECK(outputs_resized == 2 && output_built == 2 && win.hdr_wanted == 2);

   /* scRGB only again when a present makes it again: HDR10 asked then
    * keeps it */
   surface_lists   = VULKAN_OUTPUT_LISTS_SCRGB;
   output_rebuilds = true;
   CHECK(vulkan_window_present(&win));
   CHECK(win.hdr_listed == surface_lists);
   CHECK(window_frame(&vk, &win, 1) == 1);
   CHECK(outputs_resized == 3 && win.hdr_wanted == 2);
}

/* A window's output sends its HDR10 metadata through the device's
 * entry, also where the main swapchain's has none */
static void test_window_output_metadata(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   win.native.surface = &win;
   win.native.dims    = VIDEO_SCALE_PACK(800, 480);
   surface_lists      = VULKAN_OUTPUT_LISTS_HDR10;
   CHECK(!vulkan_hdr_metadata_entry(
         VULKAN_CTX_DATA_FROM_CONTEXT(vk.context)));
   CHECK(window_frame(&vk, &win, 1) == 1);
   CHECK(win.output.set_hdr_metadata == test_set_hdr_metadata);
}

/* @screens screens drawn whole, then the menu. */
static void xr_plan(unsigned dims, unsigned screens)
{
   unsigned s;
   memset(&planned, 0, sizeof(planned));
   for (s = 0; s < screens; s++)
   {
      planned.slots[s].dims    = dims;
      planned.slots[s].layers  = 1;
      planned.slots[s].view[0] = -1;
      planned.quads[s].slot    = s;
   }
   planned.slots[VIDEO_XR_MENU_SLOT].dims   = dims;
   planned.slots[VIDEO_XR_MENU_SLOT].layers = 1;
   planned.quads[s].slot                    = VIDEO_XR_MENU_SLOT;
   planned.num_quads                        = screens + 1;
}

/* Any chain: the pass steps are stubbed. */
#define XR_FRAME_CHAIN ((vulkan_filter_chain_t*)(uintptr_t)1)

/* @chains: each view's, for a plan that draws views. The UI is drawn
 * into its slot too, each time, in a render pass of its own. */
static void xr_draw_views(vk_t *vk, unsigned src_dims, bool new_frame,
      vulkan_filter_chain_t **chains)
{
   video_frame_info_t info;
   memset(&info, 0, sizeof(info));
   info.views.nearest = xr_nearest;
   vulkan_xr_draw(vk, &info, new_frame, true, false, chains, XR_FRAME_CHAIN,
         NULL, src_dims, src_dims, src_dims, true);
}

static void xr_draw_frame(vk_t *vk, unsigned src_dims, bool new_frame)
{
   xr_draw_views(vk, src_dims, new_frame, NULL);
}

/* View @view over slot 0's bottom right quarter each way. */
static void xr_plan_inset(int view)
{
   video_xr_inset_t *in = &planned.insets[planned.num_insets++];
   in->rect.x  = 0.75;
   in->rect.y  = 0.75;
   in->rect.w  = 0.25;
   in->rect.h  = 0.25;
   in->view[0] = view;
   in->view[1] = (planned.slots[0].layers > 1) ? view : -1;
   in->slot    = 0;
   in->screen  = 1;
   in->alpha   = 255;
}

static void xr_draw(vk_t *vk, unsigned src_dims)
{
   xr_draw_frame(vk, src_dims, true);
}

/* After the frame's submit, as vulkan_xr_release. */
static void xr_release(vk_t *vk)
{
   unsigned s;
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      if (vk->xr.slots[s].drawn)
      {
         vk->xr.slots[s].drawn    = false;
         vk->xr.slots[s].released = true;
      }
}

/* A slot whose image isn't ready keeps its quads: the headset shows its
 * last image, or the swapchains a resize keeps until the new ones have
 * one. */
static void test_xr_draw_unready(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   xr_plan(dims, 3);
   acquire_fails = (1u << 0) | (1u << VIDEO_XR_MENU_SLOT);
   xr_draw(&vk, dims);
   CHECK(vk.xr.set.num_quads == 4);
   CHECK(!vk.xr.slots[0].drawn && vk.xr.slots[1].drawn);
   CHECK(!vk.xr.slots[VIDEO_XR_MENU_SLOT].drawn);
   acquire_fails = 0;
   xr_draw(&vk, dims);
   CHECK(vk.xr.set.num_quads == 4);
   CHECK(vk.xr.slots[0].drawn && vk.xr.slots[1].drawn);
}

/* A screen is drawn straight into the runtime's image: one final pass
 * per layer, no image of the driver's own between, and no allocation.
 * A new frame ends the chain's frame; a repeat whose image the runtime
 * has draws nothing. */
static void test_xr_draw_direct(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 2);
   xr_draw(&vk, dims);
   CHECK(vk.xr.slots[0].drawn && vk.xr.slots[1].drawn);
   CHECK(offscreen_passes == 2 && viewport_passes == 2);
   /* and the UI layer drawn into its slot */
   CHECK(render_passes == 3 && frames_ended == 2 && replays == 0);
   CHECK(allocations == 0);
   xr_release(&vk);
   xr_draw_frame(&vk, dims, false);
   CHECK(!vk.xr.slots[0].drawn && !vk.xr.slots[1].drawn);
   CHECK(viewport_passes == 2 && frames_ended == 2);
}

/* A new frame with no frame data - a movie frame the driver imported -
 * reaches the headset, as a core frame does. */
static void test_xr_draw_movie_frame(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   xr_release(&vk);
   viewport_passes = frames_ended = 0;
   xr_draw_frame(&vk, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   CHECK(viewport_passes == 1 && frames_ended == 1 && replays == 0);
}

/* Resized while paused: the last frame's final pass is replayed at the
 * new size straight into the new image. No other pass runs and no frame
 * ends, so shader feedback and history stay where that frame left them. */
static void test_xr_draw_resize_repeat(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   xr_release(&vk);
   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   xr_plan(changed, 1);
   xr_draw_frame(&vk, dims, false);
   CHECK(vk.xr.slots[0].drawn && vk.xr.slots[0].dims == changed);
   /* The screen's, and the UI's drawn to the menu's new size */
   CHECK(replays == 1 && render_passes == 2);
   CHECK(offscreen_passes == 0 && viewport_passes == 0);
   CHECK(frames_ended == 0 && allocations == 0);
   CHECK(last_pass_w == 80 && last_pass_h == 40);
   CHECK(slot_creates[0] == 2);
}

/* A slot whose image missed a new frame - none free, or its screen
 * hidden - runs its chains again, once, on the repeat that shows it, with
 * the frame count of the first repeat that tried. */
static void test_xr_draw_repeat_missed(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   unsigned hidden;
   memset(chains, 0, sizeof(chains));
   for (hidden = 0; hidden < 2; hidden++)
   {
      init(&vk, &context, &chain);
      acquire_fails = 0;
      xr_plan(dims, 1);
      xr_draw_views(&vk, dims, true, chains);
      xr_release(&vk);
      if (hidden)
         planned.slots[0].dims = 0;
      else
         acquire_fails = 1u << 0;
      xr_draw_views(&vk, dims, true, chains);
      CHECK(!vk.xr.slots[0].drawn);
      xr_release(&vk);
      planned.slots[0].dims = dims;
      acquire_fails         = 1u << 0;
      offscreen_passes = viewport_passes = replays = frames_ended = 0;
      vk.media_shader_frame = chain_frame = 7;
      xr_draw_views(&vk, dims, false, chains);
      CHECK(!vk.xr.slots[0].drawn && offscreen_passes == 0);
      xr_release(&vk);
      acquire_fails         = 0;
      vk.media_shader_frame = chain_frame = 9;
      xr_draw_views(&vk, dims, false, chains);
      CHECK(vk.xr.slots[0].drawn);
      CHECK(offscreen_passes == 1 && viewport_passes == 1 && replays == 0);
      CHECK(offscreen_frame == 7 && chain_frame == 9);
      xr_release(&vk);
      xr_draw_views(&vk, dims, false, chains);
      CHECK(!vk.xr.slots[0].drawn && offscreen_passes == 1);
   }
}

/* A chain with no frame drawn since it was built - a preset loaded while
 * paused - has nothing to replay: its passes run, and no frame ends. */
static void test_xr_draw_repeat_unready(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   xr_release(&vk);
   offscreen_passes = viewport_passes = frames_ended = 0;
   chain_drawn = false;
   xr_plan(changed, 1);
   xr_draw_frame(&vk, dims, false);
   CHECK(offscreen_passes == 1 && viewport_passes == 1);
   CHECK(replays == 0 && frames_ended == 0);
}

/* A blank screen's image is cleared and no more: no pass runs and no
 * frame ends. Going blank makes no new swapchain. */
static void test_xr_draw_blank(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 2);
   xr_draw(&vk, dims);
   xr_release(&vk);
   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   planned.slots[1].blank = true;
   xr_draw(&vk, dims);
   CHECK(vk.xr.slots[0].drawn && vk.xr.slots[1].drawn);
   CHECK(offscreen_passes == 1 && viewport_passes == 1);
   CHECK(frames_ended == 1 && replays == 0);
   CHECK(render_passes == 3 && slot_creates[1] == 1);
}

/* Model completed frame slots freeing the retire ring. */
static void xr_retired(vk_t *vk)
{
   unsigned i;
   for (i = 0; i < 2; i++)
      if (vk->chain->view_retired[i].image)
         vulkan_destroy_hdr_buffer(vk->context->device,
               &vk->chain->view_retired[i]);
}

/* A size the runtime refused is not tried again. A resize back to it
 * keeps the quad: the slot still has the swapchain it had. */
static void test_xr_draw_slot_refused(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   CHECK(vk.xr.set.num_quads == 2 && vk.xr.slots[0].drawn);
   slot_refuses = 1u << 0;
   xr_plan(changed, 1);
   xr_draw(&vk, changed);
   xr_retired(&vk);
   CHECK(vk.xr.set.num_quads == 1);
   CHECK(vk.xr.set.quads[0].slot == VIDEO_XR_MENU_SLOT);
   CHECK(slot_creates[0] == 2);
   slot_refuses = 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   xr_retired(&vk);
   CHECK(vk.xr.set.num_quads == 2 && vk.xr.slots[0].drawn);
   CHECK(slot_creates[0] == 3);
   xr_plan(changed, 1);
   xr_draw(&vk, changed);
   xr_retired(&vk);
   CHECK(vk.xr.set.num_quads == 2 && !vk.xr.slots[0].drawn);
   CHECK(vk.xr.slots[0].dims == dims && slot_creates[0] == 3);
}

/* A slot the runtime never made is left out, and not tried again every
 * frame. */
static void test_xr_draw_slot_unmade(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   slot_refuses  = 1u << 0;
   xr_plan(dims, 1);
   xr_draw(&vk, dims);
   CHECK(vk.xr.set.num_quads == 1);
   CHECK(vk.xr.set.quads[0].slot == VIDEO_XR_MENU_SLOT);
   xr_draw(&vk, dims);
   CHECK(vk.xr.set.num_quads == 1 && slot_creates[0] == 1);
}

/* Render passes the tests tell apart */
#define TEST_RENDER_PASS     ((VkRenderPass)(uintptr_t)0x10)
#define TEST_SDR_RENDER_PASS ((VkRenderPass)(uintptr_t)0x20)
#define TEST_FP16            VK_FORMAT_R16G16B16A16_SFLOAT

static bool chain_targets(vk_t *vk, bool preset, VkRenderPass pass,
      VkFormat format)
{
   struct vulkan_filter_chain_swapchain_info info;
   memset(&info, 0, sizeof(info));
   vulkan_views_chain_target(vk, &info, preset);
   return info.render_pass == pass && info.format == format;
}

/* With HDR output a view chain draws into FP16 for the HDR game pass to
 * encode, unless it is a preset's and the preset writes the output's
 * encoding, by the main window's rule. */
static void test_view_chain_target(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   init(&vk, &context, &chain);
   vk.render_pass     = TEST_RENDER_PASS;
   vk.sdr_render_pass = TEST_SDR_RENDER_PASS;
   vk.filter_chain    = XR_FRAME_CHAIN;

   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   strcpy(vk.views.preset, "pass.slangp");
   CHECK(chain_targets(&vk, true, TEST_RENDER_PASS,
            VK_FORMAT_B8G8R8A8_UNORM));
   CHECK(chain_targets(&vk, false, TEST_RENDER_PASS,
            VK_FORMAT_B8G8R8A8_UNORM));

   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   vk.views.preset[0]       = '\0';
   CHECK(chain_targets(&vk, false, TEST_SDR_RENDER_PASS, TEST_FP16));
   strcpy(vk.views.preset, "pass.slangp");
   CHECK(chain_targets(&vk, true, TEST_SDR_RENDER_PASS, TEST_FP16));
   emits_hdr10 = true;
   CHECK(chain_targets(&vk, true, TEST_RENDER_PASS,
            VK_FORMAT_A2B10G10R10_UNORM_PACK32));
   CHECK(chain_targets(&vk, false, TEST_SDR_RENDER_PASS, TEST_FP16));

   context.flags            = VK_CTX_FLAG_HDR_ENABLE | VK_CTX_FLAG_HDR_SCRGB;
   context.swapchain_format = VK_FORMAT_R16G16B16A16_SFLOAT;
   CHECK(chain_targets(&vk, true, TEST_SDR_RENDER_PASS, TEST_FP16));
   emits_hdr10 = false;
   emits_hdr16 = true;
   CHECK(chain_targets(&vk, true, TEST_RENDER_PASS,
            VK_FORMAT_R16G16B16A16_SFLOAT));
}

#define TEST_VIEWS_PASS ((VkRenderPass)(uintptr_t)0x40)

/* A screen window's image: FP16 under sdr_render_pass with HDR output,
 * as the windows' chains are built for, also where the views' preset
 * writes HDR; else the main window's format under views.render_pass.
 * Made again when that changes, unless the old one can't be let go of
 * yet. */
static void test_window_image_format(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_window win;
   VkFormat format;
   VkRenderPass pass;
   unsigned dims = VIDEO_SCALE_PACK(800, 480);
   init(&vk, &context, &chain);
   memset(&win, 0, sizeof(win));
   vk.render_pass           = TEST_RENDER_PASS;
   vk.sdr_render_pass       = TEST_SDR_RENDER_PASS;
   vk.views.render_pass     = TEST_VIEWS_PASS;
   vk.filter_chain          = XR_FRAME_CHAIN;
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;

   format = VK_FORMAT_UNDEFINED;
   pass   = VK_NULL_HANDLE;
   CHECK(vulkan_window_image_target(&vk, &format, &pass));
   CHECK(format == TEST_FP16 && pass == TEST_SDR_RENDER_PASS);
   strcpy(vk.views.preset, "pass.slangp");
   emits_hdr10 = true;
   vulkan_views_fp16_update(&vk);
   CHECK(!vk.views.fp16);
   format = VK_FORMAT_UNDEFINED;
   pass   = VK_NULL_HANDLE;
   CHECK(vulkan_window_image_target(&vk, &format, &pass));
   CHECK(format == TEST_FP16 && pass == TEST_SDR_RENDER_PASS);
   emits_hdr10        = false;
   vk.views.preset[0] = '\0';

   context.flags            = 0;
   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   CHECK(!vulkan_window_image_target(&vk, &format, &pass));
   CHECK(format == VK_FORMAT_B8G8R8A8_UNORM && pass == TEST_VIEWS_PASS);

   CHECK(vulkan_window_image_ensure(&vk, &win, dims, false));
   CHECK(!win.hdr_fp16 && !win.hdr_unorm && allocations == 1);
   CHECK(vulkan_window_image_ensure(&vk, &win, dims, false));
   CHECK(allocations == 1);
   context.flags = VK_CTX_FLAG_HDR_ENABLE;
   CHECK(vulkan_window_image_ensure(&vk, &win, dims, false));
   CHECK(win.hdr_fp16 && !win.hdr_unorm && allocations == 2);
   CHECK(chain.view_retired[0].image != VK_NULL_HANDLE);
   CHECK(vulkan_window_image_ensure(&vk, &win, dims, false));
   CHECK(allocations == 2);

   chain.view_retired[1] = chain.view_retired[0];
   context.flags         = 0;
   CHECK(!vulkan_window_image_ensure(&vk, &win, dims, false));
   CHECK(win.hdr_fp16 && win.hdr_target.made && allocations == 2);
}

/* A view chain takes the main chain's HDR values but no scanlines, which
 * views do not draw, and the log says so once. */
static void test_view_chain_hdr_semantics(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   init(&vk, &context, &chain);
   context.flags                      = VK_CTX_FLAG_HDR_ENABLE;
   vk.hdr.ubo_values.paper_white_nits = 203.0f;
   vk.hdr.ubo_values.expand_gamut     = 0;
   vk.hdr_subpixel_latched            = 1;
   vk.hdr.ubo_values.inverse_tonemap  = 1.0f;
   vk.hdr.ubo_values.hdr10            = 1.0f;
   vk.hdr_scanlines_latched           = 1.0f;
   vulkan_views_hdr_semantics(&vk, XR_FRAME_CHAIN);
   CHECK(set_paper_white == 203.0f);
   CHECK(set_expand_gamut == 0);
   CHECK(set_scanlines == 0.0f);
   CHECK(set_subpixel == 1);
   CHECK(set_inverse_tonemap == 1.0f);
   CHECK(set_hdr10 == 1.0f);
   CHECK(logs == 1);
   vulkan_views_hdr_semantics(&vk, XR_FRAME_CHAIN);
   CHECK(logs == 1);

   /* Without HDR output the chain is left alone */
   context.flags = 0;
   hdr_values_unset();
   vulkan_views_hdr_semantics(&vk, XR_FRAME_CHAIN);
   CHECK(set_paper_white == -1.0f && set_hdr10 == -1.0f);
}


#define TEST_XR_PASS ((VkRenderPass)(uintptr_t)0x30)

/* Under HDR output the headset stays SDR: its slots' image views take
 * its own format, and their framebuffers its own pass. */
static void test_xr_slots_sdr_under_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   vk.views.render_pass     = TEST_RENDER_PASS;
   vk.xr.view_format        = VK_FORMAT_B8G8R8A8_UNORM;
   vk.xr.render_pass        = TEST_XR_PASS;
   CHECK(vulkan_xr_slot_ensure(&vk, 0, dims, 1));
   CHECK(view_format_made == VK_FORMAT_B8G8R8A8_UNORM);
   CHECK(framebuffer_pass == TEST_XR_PASS);
}

/* Everything the headset draws begins its own pass: the screens, the UI
 * layer and the tracked eyes, the last two with the premultiplied
 * pipeline made against it. */
static void test_xr_draw_in_xr_pass(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   VkRenderPass pass;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   context.flags                  = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   vk.views.render_pass           = TEST_RENDER_PASS;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.display.effect_tpl[0].valid = true;
   vk.xr.view_format              = VK_FORMAT_B8G8R8A8_UNORM;
   vk.xr.render_pass = pass       = vulkan_views_target_pass(&vk,
         VK_FORMAT_B8G8R8A8_UNORM, true);
   CHECK(pass != VK_NULL_HANDLE && pass != TEST_RENDER_PASS);
   acquire_fails = 0;
   xr_plan(dims, 2);
   eye_dims       = dims;
   vk.views.copied = 3;
   memset(&info, 0, sizeof(info));
   info.views.views[0].width  = info.views.views[1].width  = 64;
   info.views.views[0].height = info.views.views[1].height = 32;
   info.headset_eye[0] = 0;
   info.headset_eye[1] = 1;
   vulkan_xr_draw(&vk, &info, true, true, true, NULL, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   /* Two screens, the UI and two eyes */
   CHECK(render_passes == 5);
   CHECK(began_pass == pass && mixed_passes == 0);
   CHECK(quads_drawn == 3 && mixed_quads == 0);
   CHECK(quad_pipeline == vulkan_views_target_premult(&vk,
            VK_FORMAT_B8G8R8A8_UNORM));
   CHECK(quad_pipeline != vk.pipelines.alpha_premult);
}

/* A preset that writes HDR draws the headset's screens with its stock
 * chains under HDR output, which its SDR images can't show, and with
 * its own without. */
static void test_xr_hdr_preset_falls_back(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   info.shader_active = true;
   vk.filter_chain    = XR_FRAME_CHAIN;
   strcpy(vk.views.preset, "hdr10.slangp");
   emits_hdr10        = true;
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   CHECK(vulkan_xr_stock(&vk, &info));
   context.flags = 0;
   CHECK(!vulkan_xr_stock(&vk, &info));
   /* Under scRGB too, though the window decodes it */
   context.flags = VK_CTX_FLAG_HDR_ENABLE | VK_CTX_FLAG_HDR_SCRGB;
   CHECK(vulkan_xr_stock(&vk, &info));
   /* A preset that writes SDR keeps its own under HDR */
   emits_hdr10   = false;
   CHECK(!vulkan_xr_stock(&vk, &info));
   context.flags = VK_CTX_FLAG_HDR_ENABLE;
   CHECK(!vulkan_xr_stock(&vk, &info));
}

/* Beside a preset the headset's None screens take its stock chains;
 * without one, or for a preset that writes HDR, every screen does. */
static void test_xr_stock_screens(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   info.shader_active  = true;
   info.views.unshaded = 0x2;
   vk.filter_chain     = XR_FRAME_CHAIN;
   CHECK(vulkan_xr_stock_screens(&vk, &info) == 0x2);
   info.views.unshaded = 0;
   CHECK(vulkan_xr_stock_screens(&vk, &info) == 0);
   info.shader_active  = false;
   CHECK(vulkan_xr_stock_screens(&vk, &info) == ~0u);
   info.shader_active  = true;
   strcpy(vk.views.preset, "hdr10.slangp");
   emits_hdr10              = true;
   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   CHECK(vulkan_xr_stock_screens(&vk, &info) == ~0u);
   emits_hdr10 = false;
}

/* Screen windows and the headset take the stock chains for a preset
 * that writes HDR in either encoding under HDR output, though under
 * scRGB the main window draws an HDR10 preset in FP16 and decodes it;
 * the log is armed again only once the preset stops. */
static void test_views_preset_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   init(&vk, &context, &chain);
   vk.filter_chain = XR_FRAME_CHAIN;
   strcpy(vk.views.preset, "hdr10.slangp");
   emits_hdr10     = true;
   CHECK(!vulkan_views_preset_hdr(&vk));
   context.flags   = VK_CTX_FLAG_HDR_ENABLE;
   CHECK(vulkan_views_preset_hdr(&vk));

   context.flags   = VK_CTX_FLAG_HDR_ENABLE | VK_CTX_FLAG_HDR_SCRGB;
   CHECK(vulkan_views_preset_hdr(&vk));
   vk.views.preset_hdr_logged = true;
   vulkan_views_fp16_update(&vk);
   CHECK(vk.views.fp16 && vk.views.preset_hdr_logged);
   emits_hdr10     = false;
   emits_hdr16     = true;
   CHECK(vulkan_views_preset_hdr(&vk));
   emits_hdr16     = false;
   CHECK(!vulkan_views_preset_hdr(&vk));
   vulkan_views_fp16_update(&vk);
   CHECK(vk.views.fp16 && !vk.views.preset_hdr_logged);

   /* Under an SDR main window too, where each resize runs the update */
   context.flags              = 0;
   emits_hdr10                = true;
   vk.views.preset_hdr_logged = true;
   vulkan_views_fp16_update(&vk);
   CHECK(!vk.views.fp16 && vk.views.preset_hdr_logged);

   /* No preset: the stock chains anyway */
   context.flags      = VK_CTX_FLAG_HDR_ENABLE;
   vk.views.preset[0] = '\0';
   CHECK(!vulkan_views_preset_hdr(&vk));
   vulkan_views_fp16_update(&vk);
   CHECK(!vk.views.preset_hdr_logged);
}

/* A stock chain let go of goes to the frame slot, to be freed when the
 * slot comes round; a full slot refuses it, and nothing waits */
static void test_retire_chain(void)
{
   unsigned i;
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   init(&vk, &context, &chain);
   for (i = 0; i < VULKAN_CHAINS_RETIRED; i++)
      CHECK(vulkan_views_retire_chain(&vk,
            (vulkan_filter_chain_t*)(uintptr_t)(0x10 + i)));
   CHECK(!vulkan_views_retire_chain(&vk,
         (vulkan_filter_chain_t*)(uintptr_t)0x99));
   for (i = 0; i < VULKAN_CHAINS_RETIRED; i++)
      CHECK(chain.chain_retired[i]
            == (vulkan_filter_chain_t*)(uintptr_t)(0x10 + i));
   chain.chain_retired[3] = NULL;
   CHECK(vulkan_views_retire_chain(&vk,
         (vulkan_filter_chain_t*)(uintptr_t)0x99));
   CHECK(chain.chain_retired[3] == (vulkan_filter_chain_t*)(uintptr_t)0x99);
   /* The slot come round frees them all without waiting */
   vulkan_views_free_retired(chain.chain_retired);
   CHECK(chains_freed == VULKAN_CHAINS_RETIRED && !chains_waited);
   for (i = 0; i < VULKAN_CHAINS_RETIRED; i++)
      CHECK(!chain.chain_retired[i]);
}

/* With no map, a map is reported drawn whole where HDR output would
 * refuse it, as vulkan_views_prepare() does. */
static void test_views_whole_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   /* HDR, fp16, no offscreen image, stock chains made */
   context.flags = VK_CTX_FLAG_HDR_ENABLE;
   vk.views.fp16 = true;
   CHECK(vulkan_views_whole(&vk, &info));
   vk.offscreen_buffer.image = (VkImage)(uintptr_t)1;
   CHECK(!vulkan_views_whole(&vk, &info));
   /* fp16 false (a preset writing HDR), stock: straight from the frame,
    * encoded, but not through the stock chains, as without stock_rect
    * or for a rolling scanline */
   vk.views.fp16 = false;
   CHECK(vulkan_views_whole(&vk, &info));
   vk.pipelines.stock_rect = (VkPipeline)(uintptr_t)0x79;
   CHECK(!vulkan_views_whole(&vk, &info));
   CHECK(!vulkan_views_hdr_drawable(&vk, true)
         && vulkan_views_hdr_drawable(&vk, false));
   info.shader_subframes = 2;
   info.scan_subframes   = true;
   CHECK(vulkan_views_whole(&vk, &info));
   info.shader_subframes = 1;
   CHECK(!vulkan_views_whole(&vk, &info));
   info.shader_active = true;
   vk.filter_chain    = XR_FRAME_CHAIN;
   CHECK(!vulkan_views_whole(&vk, &info));
   /* A preset chain that could not be made, once a view was picked to
    * draw it */
   vk.views.chains.preset_failed = true;
   CHECK(!vulkan_views_whole(&vk, &info));
   vk.views.chains.drew_preset = 0x2;
   CHECK(vulkan_views_whole(&vk, &info));
   vk.views.chains.preset_failed = false;
   vk.views.chains.drew_preset   = 0;
   /* A stock chain that could not be made, under a preset too */
   vk.views.chains.stock_failed = true;
   CHECK(vulkan_views_whole(&vk, &info));
   vk.views.chains.stock_failed = false;
   /* No HDR */
   info.shader_active = false;
   context.flags      = 0;
   CHECK(!vulkan_views_whole(&vk, &info));
   /* An HDR10 source */
   vk.flags = VK_FLAG_SOURCE_HDR10;
   CHECK(vulkan_views_whole(&vk, &info));
}

/* Under scRGB a preset writing HDR10 leaves PQ in FP16, which the HDR
 * game pass decodes: a None screen's view can't go there through its
 * stock chain, which writes SDR, only straight from the frame, encoded */
static void test_views_prepare_pq(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   bool stock;
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   context.flags             = VK_CTX_FLAG_HDR_ENABLE | VK_CTX_FLAG_HDR_SCRGB;
   vk.views.fp16             = true;
   vk.offscreen_buffer.image = (VkImage)(uintptr_t)1;
   vk.filter_chain           = XR_FRAME_CHAIN;
   info.shader_active        = true;
   /* Two screens side by side, screen 1 None */
   info.views.num_views      = 2;
   info.views.unshaded       = 1u << 1;
   for (i = 0; i < 2; i++)
   {
      video_views_placement_t *p = &info.views_layout.placements[i];
      info.views.views[i].x      = i * 16;
      info.views.views[i].width  = 16;
      info.views.views[i].height = 16;
      info.views.views[i].screen = i;
      p->view                    = i;
      p->dst.pos                 = VIDEO_POS_PACK(i * 32, 0);
      p->dst.dims                = VIDEO_SCALE_PACK(32, 32);
      vk.views.chains.preset[i]  = XR_FRAME_CHAIN;
   }
   info.views_layout.num_placements = 2;
   info.views_layout.num_areas      = 1;
   info.views_layout.areas[0].dims  = dims;
   vk.views.chains.count            = 2;

   emits_hdr10 = true;
   CHECK(!vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(!chains[0] && !chains[1]);
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, true, chains, rects,
         &picks, &stock));
   CHECK(!stock && picks.stocked == 0x2 && chains[0] == XR_FRAME_CHAIN);
   /* An SDR preset's pass encodes the SDR the stock chain writes */
   emits_hdr10 = false;
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   /* Shaders off: the game's stock chain writes SDR too */
   emits_hdr10        = true;
   info.shader_active = false;
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(stock && picks.stocked == 0x3);
}

/* With HDR output an own chain draws where a stock chain may: into FP16
 * that the HDR game pass encodes. Elsewhere its view draws stock, its
 * chain kept */
static void test_views_prepare_own_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   bool stock;
   unsigned i;
   unsigned dims              = VIDEO_SCALE_PACK(64, 32);
   vulkan_filter_chain_t *own = (vulkan_filter_chain_t*)(uintptr_t)0x0d;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   context.flags             = VK_CTX_FLAG_HDR_ENABLE;
   vk.views.fp16             = true;
   vk.offscreen_buffer.image = (VkImage)(uintptr_t)1;
   vk.filter_chain           = XR_FRAME_CHAIN;
   info.shader_active        = true;
   /* Two screens side by side, screen 1's own file built */
   info.views.num_views      = 2;
   info.views.own            = 1u << 1;
   info.views.own_gen[0]     = 1;
   for (i = 0; i < 2; i++)
   {
      video_views_placement_t *p = &info.views_layout.placements[i];
      info.views.views[i].x      = i * 16;
      info.views.views[i].width  = 16;
      info.views.views[i].height = 16;
      info.views.views[i].screen = i;
      p->view                    = i;
      p->dst.pos                 = VIDEO_POS_PACK(i * 32, 0);
      p->dst.dims                = VIDEO_SCALE_PACK(32, 32);
      vk.views.chains.preset[i]  = XR_FRAME_CHAIN;
   }
   info.views_layout.num_placements = 2;
   info.views_layout.num_areas      = 1;
   info.views_layout.areas[0].dims  = dims;
   vk.views.chains.count            = 2;
   vk.views.chains.own[1]           = own;
   vk.views.chains.own_gen[1]       = 1;

   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(chains[1] == own && !picks.stocked && !picks.wanted);
   /* scRGB under a preset writing HDR10: FP16 decoded as PQ */
   context.flags |= VK_CTX_FLAG_HDR_SCRGB;
   emits_hdr10    = true;
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, true, chains, rects,
         &picks, &stock));
   CHECK(chains[1] != own && picks.stocked == 0x2 && !picks.wanted);
   CHECK(!vulkan_views_prepare(&vk, &info, true, dims, false, chains,
         rects, &picks, &stock));
   /* A preset writing HDR straight into the swapchain */
   context.flags = VK_CTX_FLAG_HDR_ENABLE;
   vk.views.fp16 = false;
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, true, chains, rects,
         &picks, &stock));
   CHECK(chains[1] != own && picks.stocked == 0x2);
   CHECK(!vulkan_views_prepare(&vk, &info, true, dims, false, chains,
         rects, &picks, &stock));
   /* Drawn again once it can be; nothing left for the windows' picks */
   emits_hdr10   = false;
   vk.views.fp16 = true;
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(chains[1] == own && !picks.stocked
         && !vk.views.chains.own_stock);
}

/* A new swapchain turns HDR output on under own chains built in SDR whose
 * last passes write HDR by their formats: each fails its generation, a
 * pending one is freed, and their views draw stock, one already built
 * too. One writing SDR is kept; an old one of an earlier generation
 * draws no more. */
static void test_views_own_retarget_hdr(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_screen_shaders_report_t report;
   struct vulkan_filter_chain_swapchain_info target;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   bool stock;
   unsigned i;
   unsigned dims                = VIDEO_SCALE_PACK(64, 32);
   vulkan_filter_chain_t *own   = (vulkan_filter_chain_t*)(uintptr_t)0x0d;
   vulkan_filter_chain_t *sharp = (vulkan_filter_chain_t*)(uintptr_t)0x0e;
   vulkan_filter_chain_t *sdr   = (vulkan_filter_chain_t*)(uintptr_t)0x0f;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(&report, 0, sizeof(report));
   memset(&target, 0, sizeof(target));
   vk.views.fp16             = true;
   vk.offscreen_buffer.image = (VkImage)(uintptr_t)1;
   vk.filter_chain           = XR_FRAME_CHAIN;
   vk.views.own.report       = &report;
   info.shader_active        = true;
   /* Both screens on slot 0's generation 3, Bottom Sharp: Top's chain
    * built, Bottom's pending, and one for slot 1 */
   info.views.num_views      = 2;
   info.views.own            = 0x3;
   info.views.nearest        = 0x2;
   info.views.own_gen[0]     = 3;
   info.views.own_report     = &report;
   for (i = 0; i < 2; i++)
   {
      video_views_placement_t *p = &info.views_layout.placements[i];
      info.views.views[i].x      = i * 16;
      info.views.views[i].width  = 16;
      info.views.views[i].height = 16;
      info.views.views[i].screen = i;
      p->view                    = i;
      p->dst.pos                 = VIDEO_POS_PACK(i * 32, 0);
      p->dst.dims                = VIDEO_SCALE_PACK(32, 32);
      vk.views.chains.preset[i]  = XR_FRAME_CHAIN;
   }
   info.views_layout.num_placements = 2;
   info.views_layout.num_areas      = 1;
   info.views_layout.areas[0].dims  = dims;
   vk.views.chains.count            = 2;
   vk.views.chains.own[0]           = own;
   vk.views.chains.own_gen[0]       = 3;
   vk.views.chains.drew_own         = 0x1;
   vk.views.own.pending[0].chain    = sharp;
   vk.views.own.pending[0].gen      = 3;
   vk.views.own.pending[0].nearest  = true;
   vk.views.own.pending[1].chain    = sdr;
   vk.views.own.pending[1].gen      = 2;
   vk.views.own.pending[1].slot     = 1;
   vk.views.own.pending_count       = 2;
   writes_hdr10                     = own;
   writes_hdr16                     = sharp;

   /* SDR: retargeted, all kept */
   vulkan_views_own_retarget(&vk, &target);
   CHECK(retargets == 3 && !chains_freed
         && !retro_atomic_load_acquire_int(&report.failed[0]));
   CHECK(vk.views.own.pending_count == 2 && vk.views.chains.drew_own == 0x1);

   context.flags = VK_CTX_FLAG_HDR_ENABLE;
   vulkan_views_own_retarget(&vk, &target);
   CHECK(retro_atomic_load_acquire_int(&report.failed[0]) == 3
         && !retro_atomic_load_acquire_int(&report.failed[1]));
   CHECK(chains_freed == 1 && !chains_waited);
   CHECK(vk.views.own.pending_count == 1
         && vk.views.own.pending[0].chain == sdr);
   CHECK(vk.views.chains.own[0] == own && !vk.views.chains.drew_own);
   vk.views.image_stock = vulkan_vv_own_take(&vk, &vk.views.own,
         &vk.views.chains, &info.views, 0x3, 0);
   CHECK(vk.views.chains.own_failed == 0x3
         && vk.views.chains.own[0] == own && !vk.views.chains.own[1]);
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(chains[0] && chains[0] != own && chains[1]);
   CHECK(picks.stocked == 0x3);

   /* Generation 3's chain an old one under generation 4's load */
   memset(&report, 0, sizeof(report));
   info.views.own_gen[0]      = 4;
   vk.views.chains.drew_own   = 0x1;
   vk.views.own.pending_count = 0;
   vulkan_views_own_retarget(&vk, &target);
   CHECK(retro_atomic_load_acquire_int(&report.failed[0]) == 3
         && !vk.views.chains.drew_own);
   vk.views.image_stock = vulkan_vv_own_take(&vk, &vk.views.own,
         &vk.views.chains, &info.views, 0x3, 0);
   CHECK(!vk.views.chains.own_failed);
   CHECK(vulkan_views_prepare(&vk, &info, true, dims, false, chains, rects,
         &picks, &stock));
   CHECK(chains[0] && chains[0] != own && picks.stocked == 0x3);
   CHECK(picks.wanted == 0x3);
}

/* The headset's format: the window's without HDR output, its sRGB twin
 * first; with it 8-bit SDR of its own, sRGB first, in a pass of its own
 * format. A new pass retargets the chains, a new format makes the
 * swapchains again, and HDR turned off on the same format picks again. */
static void test_xr_pick_format(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   VkRenderPass pass;
   init(&vk, &context, &chain);
   vk.views.render_pass           = TEST_RENDER_PASS;
   vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
   vk.display.effect_tpl[0].valid = true;
   runtime_formats[0]             = VK_FORMAT_B8G8R8A8_SRGB;
   runtime_formats[1]             = VK_FORMAT_B8G8R8A8_UNORM;
   runtime_formats[2]             = VK_FORMAT_R8G8B8A8_UNORM;
   runtime_formats[3]             = VK_FORMAT_A2B10G10R10_UNORM_PACK32;

   context.swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
   CHECK(vulkan_xr_pick_format(&vk));
   CHECK(vk.xr.format == VK_FORMAT_B8G8R8A8_SRGB && vk.xr.mutable_format);
   CHECK(vk.xr.view_format == VK_FORMAT_B8G8R8A8_UNORM);
   CHECK(vk.xr.render_pass == TEST_RENDER_PASS);
   CHECK(xr_retargets == 0 && xr_frees == 0);

   context.flags            = VK_CTX_FLAG_HDR_ENABLE;
   context.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
   CHECK(vulkan_xr_pick_format(&vk));
   CHECK(vk.xr.format == VK_FORMAT_B8G8R8A8_SRGB && vk.xr.mutable_format);
   CHECK(vk.xr.view_format == VK_FORMAT_B8G8R8A8_UNORM);
   pass = vk.xr.render_pass;
   CHECK(pass != VK_NULL_HANDLE && pass != TEST_RENDER_PASS);
   CHECK(pass_format == VK_FORMAT_B8G8R8A8_UNORM);
   CHECK(xr_retargets == 1 && xr_frees == 0);
   CHECK(vulkan_xr_pick_format(&vk) && xr_retargets == 1);

   /* No sRGB format: the first 8-bit one, as it is */
   runtime_formats[0]   = VK_FORMAT_UNDEFINED;
   runtime_formats[1]   = VK_FORMAT_UNDEFINED;
   vk.xr.window_format  = VK_FORMAT_UNDEFINED;
   CHECK(vulkan_xr_pick_format(&vk));
   CHECK(vk.xr.format == VK_FORMAT_R8G8B8A8_UNORM && !vk.xr.mutable_format);
   CHECK(vk.xr.view_format == VK_FORMAT_R8G8B8A8_UNORM);
   CHECK(vk.xr.render_pass != pass && vk.xr.render_pass != TEST_RENDER_PASS);
   CHECK(xr_retargets == 2 && xr_frees == 1);

   /* HDR off with the same window format */
   context.flags = 0;
   CHECK(vulkan_xr_pick_format(&vk));
   CHECK(vk.xr.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
   CHECK(vk.xr.view_format == VK_FORMAT_A2B10G10R10_UNORM_PACK32);
   CHECK(vk.xr.render_pass == TEST_RENDER_PASS);
   CHECK(xr_retargets == 3 && xr_frees == 2);
   vulkan_views_targets_free(&vk);
}

/* An inset is drawn into its base's image, in the base's render pass
 * after it, by its view's chain at its rect; its frame ends too. A blank
 * one's rect is cleared with no pass, and one with a zero rect is not
 * drawn. */
static void test_xr_draw_inset(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_plan_inset(1);
   xr_draw_views(&vk, dims, true, chains);
   CHECK(offscreen_passes == 2 && viewport_passes == 2 && agains == 0);
   CHECK(render_passes == 2 && frames_ended == 2 && replays == 0);
   CHECK(last_pass_x == 48 && last_pass_y == 24);
   CHECK(last_pass_w == 16 && last_pass_h == 8 && fills == 0);

   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   planned.insets[0].blank = true;
   xr_draw_views(&vk, dims, true, chains);
   CHECK(offscreen_passes == 1 && viewport_passes == 1 && frames_ended == 1);
   CHECK(render_passes == 2 && fills == 1);
   CHECK(last_fill.pos == VIDEO_POS_PACK(48, 24));
   CHECK(last_fill.dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(last_pass_w == 64 && last_pass_h == 32);

   offscreen_passes = viewport_passes = frames_ended = fills = 0;
   planned.insets[0].blank  = false;
   planned.insets[0].rect.h = 0.0;
   xr_draw_views(&vk, dims, true, chains);
   CHECK(offscreen_passes == 1 && viewport_passes == 1 && frames_ended == 1);
   CHECK(fills == 0 && last_pass_w == 64 && last_pass_h == 32);
}

/* A view over a stereo base is in both layers: its passes run and its
 * frame ends once, and the second layer draws its final pass again. */
static void test_xr_draw_inset_stereo(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[0] = chains[1] = chains[2] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   planned.slots[0].layers  = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   xr_plan_inset(2);
   xr_draw_views(&vk, dims, true, chains);
   CHECK(offscreen_passes == 3 && viewport_passes == 3 && agains == 1);
   CHECK(render_passes == 3 && frames_ended == 3 && replays == 0);
   CHECK(last_pass_w == 16 && last_pass_h == 8);
}

/* A slot made again on a repeat replays its inset's last final pass as
 * its own, at the inset's rect of the new image. */
static void test_xr_draw_inset_repeat(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   memset(chains, 0, sizeof(chains));
   chains[1] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   xr_plan_inset(1);
   xr_draw_views(&vk, dims, true, chains);
   xr_release(&vk);
   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   xr_plan(changed, 1);
   xr_plan_inset(1);
   xr_draw_views(&vk, dims, false, chains);
   CHECK(replays == 2 && render_passes == 2);
   CHECK(offscreen_passes == 0 && viewport_passes == 0 && frames_ended == 0);
   CHECK(last_pass_x == 60 && last_pass_y == 30);
   CHECK(last_pass_w == 20 && last_pass_h == 10);
}

/* A repeat of a stereo base replays its view over it for the first eye
 * and replays that again for the second, which must not write what the
 * first bound. */
static void test_xr_draw_inset_stereo_repeat(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims    = VIDEO_SCALE_PACK(64, 32);
   unsigned changed = VIDEO_SCALE_PACK(80, 40);
   memset(chains, 0, sizeof(chains));
   chains[0] = chains[1] = chains[2] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   planned.slots[0].layers  = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   xr_plan_inset(2);
   xr_draw_views(&vk, dims, true, chains);
   xr_release(&vk);
   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   agains = 0;
   xr_plan(changed, 1);
   planned.slots[0].layers  = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   xr_plan_inset(2);
   xr_draw_views(&vk, dims, false, chains);
   CHECK(replays == 3 && replay_agains == 1 && render_passes == 3);
   CHECK(offscreen_passes == 0 && viewport_passes == 0 && agains == 0);
   CHECK(frames_ended == 0);
   CHECK(last_pass_x == 60 && last_pass_y == 30);
   CHECK(last_pass_w == 20 && last_pass_h == 10);
}

/* A repeat draws a slot again where its plan changed since it was last
 * drawn - the screen or an inset gone blank - and nowhere else. */
static void test_xr_draw_repeat_changed(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 2);
   xr_plan_inset(1);
   xr_draw_views(&vk, dims, true, chains);
   xr_release(&vk);
   offscreen_passes = viewport_passes = render_passes = frames_ended = 0;
   planned.slots[1].blank = true;
   xr_draw_views(&vk, dims, false, chains);
   CHECK(!vk.xr.slots[0].drawn && vk.xr.slots[1].drawn);
   CHECK(render_passes == 2 && replays == 0 && viewport_passes == 0);
   CHECK(offscreen_passes == 0 && frames_ended == 0);
   xr_release(&vk);
   render_passes = 0;
   xr_draw_views(&vk, dims, false, chains);
   CHECK(!vk.xr.slots[0].drawn && !vk.xr.slots[1].drawn);
   CHECK(render_passes == 1);
   render_passes = 0;
   planned.insets[0].blank = true;
   xr_draw_views(&vk, dims, false, chains);
   CHECK(vk.xr.slots[0].drawn && !vk.xr.slots[1].drawn);
   CHECK(render_passes == 2 && replays == 1 && fills == 1);
   CHECK(frames_ended == 0 && slot_creates[0] == 1);
}

/* A repeat redraws a slot whose screen, or an inset's, changed Filter or
 * Shader while its plan stayed, as a menu over paused content does, and
 * no other. */
static void test_xr_draw_repeat_choice(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   unsigned i;
   static const unsigned nearest[] = { 0, 1u << 2, 1u << 2, 1u << 2, 1u << 2 };
   static const unsigned unshaded[] = { 0, 0, 1u << 1, 1u << 1, 0x6 };
   static const bool drawn0[] = { false, false, true, false, false };
   static const bool drawn2[] = { false, true, false, false, true };
   memset(chains, 0, sizeof(chains));
   chains[1] = XR_FRAME_CHAIN;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   info.shader_active = true;
   vk.filter_chain    = XR_FRAME_CHAIN;
   acquire_fails = 0;
   /* Slots 0 and 2, screen 1 over slot 0 */
   xr_plan(dims, 3);
   planned.slots[1].dims = 0;
   xr_plan_inset(1);
   vulkan_xr_draw(&vk, &info, true, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn && vk.xr.slots[2].drawn);
   xr_release(&vk);
   for (i = 0; i < sizeof(drawn0) / sizeof(drawn0[0]); i++)
   {
      info.views.nearest  = nearest[i];
      info.views.unshaded = unshaded[i];
      vulkan_xr_draw(&vk, &info, false, true, false, chains, XR_FRAME_CHAIN,
            NULL, dims, dims, dims, true);
      CHECK(vk.xr.slots[0].drawn == drawn0[i]);
      CHECK(vk.xr.slots[2].drawn == drawn2[i]);
      xr_release(&vk);
   }
}

/* Without a map, a repeat leaves the whole frame's slot as it was
 * whatever a screen's Filter: the whole frame's filter is no screen's. */
static void test_xr_draw_repeat_no_map(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   acquire_fails = 0;
   xr_plan(dims, 1);
   vulkan_xr_draw(&vk, &info, true, false, false, NULL, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   xr_release(&vk);
   info.views.nearest = 0x1;
   vulkan_xr_draw(&vk, &info, false, false, false, NULL, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(!vk.xr.slots[0].drawn);
}

/* A repeat that changes only screen 1's NO_INPUT publishes the window's
 * layout again with the new map, without drawing it */
static void test_window_repeat_no_input(void)
{
   vk_t vk;
   video_frame_info_t info;
   video_windows_frame_t f;
   struct vk_window *win = &vk.windows.win[1];
   unsigned publishes;
   memset(&vk, 0, sizeof(vk));
   memset(&info, 0, sizeof(info));
   memset(&f, 0, sizeof(f));
   memset(win_slots, 0, sizeof(win_slots));
   memset(&win_laid, 0, sizeof(win_laid));
   win_next = win_last = win_publishes = 0;
   win_laid.num_placements          = 1;
   win_laid.placements[0].view      = 1;
   win_laid.placements[0].dst.dims  = VIDEO_SCALE_PACK(64, 32);
   win_laid.canvas_dims             = VIDEO_SCALE_PACK(64, 32);
   f.window_screens[1]              = 0x2;
   f.window_places[1]               = 0x2;
   info.windows                     = &f;
   /* The frame with data, as vulkan_windows_present publishes it */
   win->layout  = &win_slots[win_next].layout;
   *win->layout = win_laid;
   video_driver_publish_window_layout(1, 1, 0, win->layout, &f.core, 0, 0);
   f.core.no_input = 0x2;
   win->layout     = &win_slots[win_next].layout;
   CHECK(!vulkan_window_repeat(&vk, &info, 1));
   CHECK(win_publishes == 2);
   CHECK(video_driver_published_window_layout(1)->core_map.no_input == 0x2);
   CHECK(video_views_layout_same(
         &video_driver_published_window_layout(1)->layout, &win_laid));
   /* Unchanged, and another window's screen: nothing published */
   publishes       = win_publishes;
   f.core.no_input = 0x6;
   win->layout     = &win_slots[win_next].layout;
   CHECK(!vulkan_window_repeat(&vk, &info, 1));
   CHECK(win_publishes == publishes);
   /* Laid out otherwise: drawn, and published by its present */
   win_laid.placements[0].flags = VIDEO_VIEWS_PLACEMENT_BLANK;
   win->layout                  = &win_slots[win_next].layout;
   CHECK(vulkan_window_repeat(&vk, &info, 1));
   CHECK(win_publishes == publishes);
}

/* Swapped, screen 1's window shows screen 0: a failure and a close are
 * still screen 1's */
static void test_window_attach_swapped(void)
{
   vk_t vk;
   video_windows_frame_t f;
   memset(&vk, 0, sizeof(vk));
   memset(&f, 0, sizeof(f));
   vk.ctx_driver       = &win_ctx_driver;
   win_close_tag_check = false;
   win_attached        = win_closed = win_retired = 0;
   f.settings[1].edit  = 7;
   f.window_screens[1] = 1u << 0;
   f.window_places[1]  = 1u << 1;
   vk.windows.held.live = 1u << 1;
   vulkan_window_attach(&vk, &f, 1, false);
   CHECK(win_attached == 1u << 1 && !win_closed);
   CHECK(vk.windows.held.failed == 1u << 1);
   vk.windows.held.live = 1u << 1;
   vulkan_window_attach(&vk, &f, 1, true);
   CHECK(win_closed == 1u << 1);
   CHECK(vk.windows.held.closed == 1u << 1);
   CHECK(vk.windows.held.closed_edit[1] == 7);
   CHECK(win_retired == 2);
}

/* An image screen's slot is cleared and its picture drawn whole, with
 * no chain: not the whole frame. One not landed is only cleared. */
static void test_xr_draw_image(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = 77;
   xr_draw(&vk, dims);
   CHECK(vk.xr.slots[0].drawn && render_passes == 2);
   CHECK(offscreen_passes == 0 && viewport_passes == 0 && frames_ended == 0);
   CHECK(pictures == 1 && picture_whole && last_picture == 77);
   CHECK(last_picture_rect.pos == 0 && last_picture_rect.dims == dims);
   CHECK(vk.tracker.pipeline == VK_NULL_HANDLE && !picture_nearest);

   /* Sampled as its screen's Filter says */
   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = 77;
   xr_nearest                 = 0x1;
   xr_draw(&vk, dims);
   CHECK(pictures == 1 && picture_nearest);

   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   planned.slots[0].image = true;
   xr_draw(&vk, dims);
   CHECK(vk.xr.slots[0].drawn && render_passes == 2);
   CHECK(offscreen_passes == 0 && viewport_passes == 0 && pictures == 0);
}

/* An image inset's picture is drawn into its rect, with no chain; one
 * not landed leaves the base there, and a blank one is filled. */
static void test_xr_draw_image_inset(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   for (i = 0; i < 3; i++)
   {
      init(&vk, &context, &chain);
      acquire_fails = 0;
      xr_plan(dims, 1);
      xr_plan_inset(-1);
      planned.insets[0].screen    = 2;
      planned.insets[0].image     = true;
      planned.insets[0].image_tex = (i == 1) ? 0 : 77;
      planned.insets[0].blank     = (i == 2);
      xr_draw(&vk, dims);
      CHECK(offscreen_passes == 1 && viewport_passes == 1);
      CHECK(frames_ended == 1 && render_passes == 2);
      CHECK(last_pass_w == 64 && last_pass_h == 32);
      CHECK(pictures == (i ? 0u : 1u) && picture_whole);
      CHECK(fills == ((i == 2) ? 1u : 0u));
   }
   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   xr_plan_inset(-1);
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = 77;
   xr_draw(&vk, dims);
   CHECK(last_picture == 77);
   CHECK(last_picture_rect.pos == VIDEO_POS_PACK(48, 24));
   CHECK(last_picture_rect.dims == VIDEO_SCALE_PACK(16, 8));
   CHECK(!picture_nearest);

   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   xr_plan_inset(-1);
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = 77;
   xr_nearest                  = 1u << planned.insets[0].screen;
   xr_draw(&vk, dims);
   CHECK(pictures == 1 && picture_nearest);
}

/* Under HDR output the headset's image screens and insets draw with
 * its own pass's pipelines, and what draws after with the window's; in
 * the window's format with the window's own. */
static void test_xr_draw_image_target(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   VkPipeline stock;
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   for (i = 0; i < 2; i++)
   {
      init(&vk, &context, &chain);
      context.flags                  = VK_CTX_FLAG_HDR_ENABLE;
      context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
      vk.views.render_pass           = TEST_RENDER_PASS;
      vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
      vk.pipelines.stock_rect        = (VkPipeline)(uintptr_t)0x79;
      vk.display.effect_tpl[0].valid = true;
      vk.xr.view_format              = i ? context.swapchain_format
         : VK_FORMAT_B8G8R8A8_UNORM;
      vk.xr.render_pass              = vulkan_views_target_pass(&vk,
            vk.xr.view_format, true);
      stock = vulkan_views_target_stock(&vk, VK_FORMAT_B8G8R8A8_UNORM);
      acquire_fails = 0;
      xr_plan(dims, 1);
      xr_plan_inset(-1);
      planned.slots[0].image      = true;
      planned.slots[0].image_tex  = 77;
      planned.insets[0].screen    = 2;
      planned.insets[0].image     = true;
      planned.insets[0].image_tex = 78;
      xr_draw(&vk, dims);
      CHECK(pictures == 2 && last_picture == 78);
      if (i)
         CHECK(pictures_targeted == 0 && picture_stock[0] == VK_NULL_HANDLE
               && picture_stock[1] == VK_NULL_HANDLE);
      else
      {
         CHECK(pictures_targeted == 2);
         CHECK(stock != VK_NULL_HANDLE && stock != vk.pipelines.stock_rect
               && picture_stock[0] == stock && picture_stock[1] == stock);
      }
      CHECK(!vk.views.target && vk.views.stock_pipeline == VK_NULL_HANDLE
            && vk.views.blend_pipeline == VK_NULL_HANDLE
            && vk.views.fill_pipeline == VK_NULL_HANDLE);
   }
}

/* Insets below 255 at their opacity: a blank one filled, an image one
 * and, with the stock chains, a view one from its copy whole, each
 * through a blend; a preset's view inset stays solid through its chain.
 * The blank one takes the headset's projection, not the menu's. Under
 * HDR output each draws with the headset pass's pipelines, and the view
 * one solid through its chain where that pass has no stock_rect. */
static void test_xr_draw_inset_alpha(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned i;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);
   memset(chains, 0, sizeof(chains));
   chains[1] = XR_FRAME_CHAIN;
   /* 0 stock, 1 a preset, 2 and 3 under HDR10, 4 a preset beside the
    * inset's screen drawn without one and sampled nearest, 5 beside
    * another screen drawn without one */
   for (i = 0; i < 6; i++)
   {
      init(&vk, &context, &chain);
      memset(&info, 0, sizeof(info));
      if (i == 1 || i >= 4)
      {
         info.shader_active = true;
         vk.filter_chain    = XR_FRAME_CHAIN;
         if (i == 4)
            info.views.unshaded = info.views.nearest = 1u << 3;
         else if (i == 5)
            info.views.unshaded = info.views.nearest = 1u << 1;
      }
      else if (i >= 2)
      {
         context.flags                  = VK_CTX_FLAG_HDR_ENABLE;
         context.swapchain_format       = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
         vk.views.render_pass           = TEST_RENDER_PASS;
         vk.pipelines.alpha_premult     = (VkPipeline)(uintptr_t)0x78;
         vk.pipelines.stock_rect        = (VkPipeline)(uintptr_t)0x79;
         vk.display.effect_tpl[0].valid = true;
         vk.xr.view_format              = VK_FORMAT_B8G8R8A8_UNORM;
         vk.xr.render_pass              = vulkan_views_target_pass(&vk,
               vk.xr.view_format, true);
         if (i == 3)
         {
            vk.views.targets[0].stock_rect       = VK_NULL_HANDLE;
            vk.views.targets[0].stock_rect_blend = VK_NULL_HANDLE;
         }
      }
      vk.views.last_index                 = 1;
      vk.swapchain[1].view_images[1].dims = VIDEO_SCALE_PACK(20, 10);
      vk.samplers.linear                  = (VkSampler)(uintptr_t)0x51;
      vk.samplers.nearest                 = (VkSampler)(uintptr_t)0x52;
      vk.video.smooth                     = true;
      acquire_fails = 0;
      xr_plan(dims, 1);
      planned.slots[0].blank      = true;
      xr_plan_inset(-1);
      planned.insets[0].blank     = true;
      xr_plan_inset(-1);
      planned.insets[1].screen    = 2;
      planned.insets[1].image     = true;
      planned.insets[1].image_tex = 78;
      xr_plan_inset(1);
      planned.insets[2].screen    = 3;
      planned.insets[0].alpha     = 128;
      planned.insets[1].alpha     = 128;
      planned.insets[2].alpha     = 128;
      vulkan_xr_draw(&vk, &info, true, true, false, chains, XR_FRAME_CHAIN,
            NULL, dims, dims, dims, true);
      CHECK(fill_calls == 1 && fill_alpha == 128 && fills == 0);
      CHECK(fill_mvp == &vk.xr.mvp);
      CHECK(pictures == 1 && last_picture == 78 && picture_alpha == 128);
      CHECK(offscreen_passes == 1 && frames_ended == 1);
      if (i == 1 || i == 5)
      {
         CHECK(vk.xr.stock_insets == (i == 5 ? 1u << 1 : 0u));
         CHECK(viewport_passes == 1 && stock_draws == 0);
      }
      else if (i == 3)
      {
         CHECK(vk.xr.stock_insets && vk.views.targets[0].pass);
         CHECK(viewport_passes == 1 && stock_draws == 0);
      }
      else
      {
         CHECK(vk.xr.stock_insets);
         CHECK(viewport_passes == 0 && stock_draws == 1);
         CHECK(stock_src == &vk.swapchain[1].view_images[1]
               && stock_alpha == 128);
         CHECK(stock_whole && stock_sampler == (i == 4
               ? vk.samplers.nearest : vk.samplers.linear));
         CHECK(stock_vp.x == 48.0f && stock_vp.y == 24.0f
               && stock_vp.width == 16.0f && stock_vp.height == 8.0f);
      }
      if (i == 2 || i == 3)
         CHECK(fills_targeted == 1 && pictures_targeted == 1
               && stock_targeted == (i == 2 ? 1u : 0u));
      CHECK(vk.views.alpha == 0);
   }
}

/* An image screen's chain runs for the placements the draw draws: its
 * offscreen passes sized for the first of them, not one in an area
 * left out or outside its own; a screen drawn nowhere runs none */
static void test_views_imaged(void)
{
   video_views_layout_t layout;
   video_views_map_t map;
   video_views_picks_t picks;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_SCREENS_MAX];
   unsigned imaged;
   unsigned i;
   static const unsigned at[4][4] = {
      /* screen, area, x, y */
      { 2, 1, 32,  0 },
      { 2, 0, 96,  0 },
      { 2, 0,  8,  8 },
      { 3, 1, 48, 16 }
   };
   memset(&layout, 0, sizeof(layout));
   memset(&map, 0, sizeof(map));
   memset(&picks, 0, sizeof(picks));
   for (i = 0; i < 4; i++)
   {
      video_views_placement_t *p = &layout.placements[i];
      p->view     = at[i][0];
      p->area     = at[i][1];
      p->flags    = VIDEO_VIEWS_PLACEMENT_IMAGE;
      p->dst.pos  = VIDEO_POS_PACK(at[i][2], at[i][3]);
      p->dst.dims = VIDEO_SCALE_PACK(16, 16);
   }
   layout.num_placements = 4;
   layout.num_areas      = 2;
   layout.areas[0].dims  = VIDEO_SCALE_PACK(32, 32);
   layout.areas[1].pos   = VIDEO_POS_PACK(32, 0);
   layout.areas[1].dims  = VIDEO_SCALE_PACK(32, 32);
   for (i = 2; i < 4; i++)
   {
      picks.image[i]   = XR_FRAME_CHAIN;
      map.image_tex[i] = 1;
   }

   memset(rects, 0, sizeof(rects));
   imaged = vulkan_vv_imaged(&layout, &map, false,
         VIDEO_SCALE_PACK(64, 32), &picks, chains, rects);
   CHECK(imaged == 1u << 2 && chains[2] == XR_FRAME_CHAIN);
   CHECK(rects[2].pos == VIDEO_POS_PACK(8, 8));

   memset(rects, 0, sizeof(rects));
   imaged = vulkan_vv_imaged(&layout, &map, true,
         VIDEO_SCALE_PACK(64, 32), &picks, chains, rects);
   CHECK(imaged == ((1u << 2) | (1u << 3)));
   CHECK(rects[2].pos == VIDEO_POS_PACK(32, 0)
         && rects[3].pos == VIDEO_POS_PACK(48, 16));
}

/* An image screen's slot or inset with a chain of the headset's draws
 * its picture through it, read whole and sized for its rect, ending a
 * frame each time; without one, the stock quad. An own screen draws
 * stock until its chain is ready. */
static void test_xr_draw_image_chain(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_texture tex;
   unsigned dims                  = VIDEO_SCALE_PACK(64, 32);
   vulkan_filter_chain_t *chain_a = (vulkan_filter_chain_t*)(uintptr_t)5;
   memset(&tex, 0, sizeof(tex));
   tex.image = (VkImage)(uintptr_t)9;
   tex.dims  = VIDEO_SCALE_PACK(8, 8);

   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 3);
   planned.slots[0].dims      = 0;
   planned.slots[1].dims      = 0;
   planned.slots[2].image     = true;
   planned.slots[2].image_tex = (uintptr_t)&tex;
   vk.xr.own.image[2]         = chain_a;
   vk.xr.chained              = 1u << 2;
   vk.views.image_drawn       = 1u << 2;
   xr_draw(&vk, dims);
   CHECK(pictures == 1 && picture_chain == chain_a && picture_screen == 2);
   CHECK(offscreen_passes == 1 && input_chain == chain_a
         && input_image == tex.image);
   CHECK(last_offscreen.width == 64.0f && last_offscreen.height == 32.0f);
   CHECK(last_picture_rect.dims == dims && frames_ended == 1);
   CHECK(picture_passes == 1 && picture_agains == 0);
   CHECK(vk.views.image_drawn == 1u << 2);

   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   xr_plan_inset(-1);
   planned.insets[0].screen    = 2;
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = (uintptr_t)&tex;
   vk.xr.own.image[2]          = chain_a;
   vk.xr.chained               = 1u << 2;
   xr_draw(&vk, dims);
   CHECK(pictures == 1 && picture_chain == chain_a && picture_screen == 2);
   CHECK(offscreen_passes == 2 && input_chain == chain_a);
   CHECK(last_offscreen.x == 48.0f && last_offscreen.y == 24.0f);
   CHECK(last_offscreen.width == 16.0f && last_offscreen.height == 8.0f);
   CHECK(last_pass_w == 64 && frames_ended == 2);
   CHECK(last_picture_rect.pos == VIDEO_POS_PACK(48, 24));

   init(&vk, &context, &chain);
   xr_plan(dims, 1);
   xr_plan_inset(-1);
   planned.insets[0].screen    = 2;
   planned.insets[0].image     = true;
   planned.insets[0].image_tex = (uintptr_t)&tex;
   vk.xr.own.image[2]          = chain_a;
   xr_draw(&vk, dims);
   CHECK(pictures == 1 && picture_chain == NULL && offscreen_passes == 1);
}

/* The screens the headset draws through its chains, drawing the main
 * preset when @shaded */
static unsigned xr_chained(vk_t *vk, const video_frame_info_t *info,
      bool shaded)
{
   return vulkan_vv_xr_chained(&info->views, &vk->xr.own, shaded,
         info->shader_active);
}

/* The headset's views and image screens its plan places take the chains
 * built for the headset, drawn once built and not failed; a Same as Game
 * image screen's only while the headset draws the main preset */
static void test_xr_own_take(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_screen_shaders_report_t report;
   vulkan_filter_chain_t *window = (vulkan_filter_chain_t*)(uintptr_t)5;
   vulkan_filter_chain_t *own    = (vulkan_filter_chain_t*)(uintptr_t)6;
   vulkan_filter_chain_t *image  = (vulkan_filter_chain_t*)(uintptr_t)7;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(&report, 0, sizeof(report));
   info.shader_active          = true;
   info.views.num_views        = 1;
   info.views.num_screens      = 2;
   info.views.views[0].screen  = 0;
   info.views.own              = (1u << 0) | (1u << 1);
   info.views.image            = 1u << 1;
   info.views.own_slot         = 1u << 4;
   info.views.own_gen[0]       = 3;
   info.views.own_gen[1]       = 2;
   info.views.own_report       = &report;
   vk.views.chains.count       = 1;
   vk.views.own.pending[0].chain = window;
   vk.views.own.pending[0].gen   = 3;
   vk.views.own.pending[1].chain = own;
   vk.views.own.pending[1].gen   = 3;
   vk.views.own.pending[1].xr    = true;
   vk.views.own.pending[2].chain = image;
   vk.views.own.pending[2].gen   = 2;
   vk.views.own.pending[2].slot  = 1;
   vk.views.own.pending[2].xr    = true;
   vk.views.own.pending_count    = 3;
   planned.num_insets            = 0;
   xr_plan(VIDEO_SCALE_PACK(64, 32), 2);
   planned.slots[0].view[0] = 0;
   planned.slots[1].image   = true;
   vk.xr.set                = planned;

   video_xr_placed(&vk.xr.set, &vk.xr.placed, &vk.xr.images_placed);
   CHECK(vk.xr.placed == 1u && vk.xr.images_placed == 1u << 1);
   CHECK(xr_chained(&vk, &info, true) == 0);
   vulkan_xr_own_take(&vk, &info.views);
   CHECK(vk.xr.own.own[0] == own && vk.xr.own.image[1] == image);
   CHECK(vk.views.own.pending_count == 1
         && vk.views.own.pending[0].chain == window);
   CHECK(xr_chained(&vk, &info, true) == ((1u << 0) | (1u << 1)));
   retro_atomic_store_release_int(&report.failed[0], 3);
   CHECK(xr_chained(&vk, &info, true) == 1u << 1);
   info.shader_active = false;
   CHECK(xr_chained(&vk, &info, true) == 0);
   info.shader_active     = true;
   info.views.own         = 1u << 0;
   vk.xr.own.image_gen[1] = 0;
   CHECK(xr_chained(&vk, &info, true) == 1u << 1);
   CHECK(xr_chained(&vk, &info, false) == 0);
}

/* A two-layer image slot runs its chain's passes once, draws its final
 * pass again on the second layer and ends the chain's frame once */
static void test_xr_draw_image_layers(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   struct vk_texture tex;
   unsigned dims                  = VIDEO_SCALE_PACK(64, 32);
   vulkan_filter_chain_t *chain_a = (vulkan_filter_chain_t*)(uintptr_t)5;
   memset(&tex, 0, sizeof(tex));
   tex.image = (VkImage)(uintptr_t)9;
   tex.dims  = VIDEO_SCALE_PACK(8, 8);

   init(&vk, &context, &chain);
   acquire_fails = 0;
   xr_plan(dims, 1);
   planned.slots[0].layers    = 2;
   planned.slots[0].image     = true;
   planned.slots[0].image_tex = (uintptr_t)&tex;
   vk.xr.own.image[0]         = chain_a;
   vk.xr.chained              = 1u << 0;
   xr_draw(&vk, dims);
   CHECK(render_passes == 3 && pictures == 2 && picture_chain == chain_a);
   CHECK(offscreen_passes == 1 && input_chain == chain_a);
   CHECK(picture_passes == 1 && picture_agains == 1);
   CHECK(frames_ended == 1 && vk.views.image_drawn == 0);
}

static void xr_settle(vk_t *vk, const video_views_map_t *map,
      unsigned *count, int *held, unsigned *claimed)
{
   video_views_own_tally_t tally;
   memset(&tally, 0, sizeof(tally));
   vulkan_xr_own_settle(vk, map, &tally);
   memcpy(count, tally.count, sizeof(tally.count));
   memcpy(held, tally.held, sizeof(tally.held));
   *claimed = tally.claimed;
}

/* The headset's placed own view and image screen want loads of the
 * headset's kind, a window's load not counting; the loads built for it
 * are claimed, then taken and held at their generation; a refused
 * retire stays held, and once no longer placed they are retired */
static void test_xr_own_settle(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_views_map_t map;
   video_screen_shaders_report_t report;
   unsigned count[VIDEO_SCREEN_SHADERS_SLOTS];
   int held[VIDEO_SCREEN_SHADERS_SLOTS];
   unsigned claimed, i;
   vulkan_filter_chain_t *window = (vulkan_filter_chain_t*)(uintptr_t)5;
   vulkan_filter_chain_t *own    = (vulkan_filter_chain_t*)(uintptr_t)6;
   vulkan_filter_chain_t *image  = (vulkan_filter_chain_t*)(uintptr_t)7;
   init(&vk, &context, &chain);
   memset(&map, 0, sizeof(map));
   memset(&report, 0, sizeof(report));
   map.num_views                 = 1;
   map.num_screens               = 2;
   map.views[0].screen           = 0;
   map.own                       = (1u << 0) | (1u << 1);
   map.image                     = 1u << 1;
   map.nearest                   = 1u << 1;
   map.own_slot                  = 1u << 4;
   map.own_gen[0]                = 3;
   map.own_gen[1]                = 2;
   map.own_report                = &report;
   vk.views.chains.count         = 1;
   vk.xr.own.count               = 1;
   vk.xr.placed                  = 1u << 0;
   vk.xr.images_placed           = 1u << 1;
   vk.views.own.pending[0].chain = window;
   vk.views.own.pending[0].gen   = 3;
   vk.views.own.pending_count    = 1;

   xr_settle(&vk, &map, count, held, &claimed);
   CHECK(count[0] == 1 && count[1] == 1 && claimed == 0);
   CHECK(vk.views.own.want_known == 3 && vk.views.own.want_xr == 3);
   CHECK(vk.views.own.want_image == 0 && vk.views.own.want_nearest == 2);
   CHECK(vk.xr.own_want_since[0] && vk.xr.image_want_since[1]);

   vk.views.own.pending[1].chain   = own;
   vk.views.own.pending[1].gen     = 3;
   vk.views.own.pending[1].xr      = true;
   vk.views.own.pending[2].chain   = image;
   vk.views.own.pending[2].gen     = 2;
   vk.views.own.pending[2].slot    = 1;
   vk.views.own.pending[2].nearest = true;
   vk.views.own.pending[2].xr      = true;
   vk.views.own.pending_count      = 3;
   xr_settle(&vk, &map, count, held, &claimed);
   CHECK(count[0] == 0 && count[1] == 0);
   CHECK(claimed == ((1u << 1) | (1u << 2)));

   vulkan_xr_own_take(&vk, &map);
   CHECK(vk.xr.own.own[0] == own && vk.xr.own.image[1] == image);
   CHECK(vk.views.own.pending_count == 1);
   xr_settle(&vk, &map, count, held, &claimed);
   CHECK(count[0] == 0 && count[1] == 0 && claimed == 0);
   CHECK(held[0] == 3 && held[1] == 2);
   CHECK(!vk.xr.own_want_since[0] && !vk.xr.image_want_since[1]);

   vk.xr.placed        = 0;
   vk.xr.images_placed = 0;
   for (i = 0; i < VULKAN_CHAINS_RETIRED; i++)
      chain.chain_retired[i] = window;
   xr_settle(&vk, &map, count, held, &claimed);
   CHECK(vk.xr.own.own[0] == own && vk.xr.own.image[1] == image);
   CHECK(held[0] == 3 && held[1] == 2);

   memset(chain.chain_retired, 0, sizeof(chain.chain_retired));
   xr_settle(&vk, &map, count, held, &claimed);
   CHECK(!vk.xr.own.own[0] && !vk.xr.own.image[1]);
   CHECK(chain.chain_retired[0] == own && chain.chain_retired[1] == image);
   CHECK(chain.own_retired_gen[0] == 3 && chain.own_retired_gen[1] == 2);
   CHECK(held[0] == 0 && held[1] == 0 && count[0] == 0 && count[1] == 0);
}

/* A window that kept its image wants again what its last pick wanted:
 * only for screens it holds that still want an image chain */
static void test_windows_images_wanted(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_windows_frame_t windows;
   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(&windows, 0, sizeof(windows));
   info.windows                         = &windows;
   windows.window_screens[2]            = 1u << 3;
   windows.window_places[2]             = 1u << 3;
   vk.windows.win[2].picks.images_wanted = (1u << 3) | (1u << 5);
   info.views.image                     = (1u << 3) | (1u << 5);
   CHECK(vulkan_views_windows_images_wanted(&vk, &info) == 1u << 3);
   info.views.unshaded = 1u << 3;
   CHECK(vulkan_views_windows_images_wanted(&vk, &info) == 0);
   info.views.unshaded = 0;
   info.views.image    = 1u << 5;
   CHECK(vulkan_views_windows_images_wanted(&vk, &info) == 0);
}

static void test_window_drop_view_clears_shaded_members(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_views_layout_t layout;
   vulkan_filter_chain_t *fc0 = (vulkan_filter_chain_t*)(uintptr_t)0x10;
   vulkan_filter_chain_t *fc1 = (vulkan_filter_chain_t*)(uintptr_t)0x20;
   struct vk_window *win;

   init(&vk, &context, &chain);
   memset(&layout, 0, sizeof(layout));
   /* Slot 0: packed view 1; slot 1: image screen 1 (same view index!);
    * slot 2: packed view 2; slot 3: second placement of packed view 1. */
   layout.num_placements = 4;
   layout.placements[0].view  = 1;
   layout.placements[0].flags = VIDEO_VIEWS_PLACEMENT_STACK_ROOT;
   layout.placements[1].view  = 1;
   layout.placements[1].flags = VIDEO_VIEWS_PLACEMENT_LAYER
      | VIDEO_VIEWS_PLACEMENT_IMAGE;
   layout.placements[2].view  = 2;
   layout.placements[2].flags = VIDEO_VIEWS_PLACEMENT_LAYER;
   layout.placements[3].view  = 1;
   layout.placements[3].flags = VIDEO_VIEWS_PLACEMENT_STACK_ROOT;

   win                 = &vk.windows.win[1];
   win->flags          = VK_WINDOW_FLAG_SCREENS;
   win->layout         = &layout;
   win->chains[1]      = fc0;
   win->chains[2]      = fc1;
   win->shaded_members = 0xfu;

   CHECK(vulkan_windows_drop_view(&vk, 1, fc0));
   CHECK(win->chains[1] == NULL);
   CHECK(win->chains[2] == fc1);
   /* Packed placements of view 1 (slots 0 and 3) cleared; image slot 1
    * and packed view 2 (slot 2) preserved. */
   CHECK(win->shaded_members == 0x6u);
   /* Dropping again returns false and leaves remaining bits untouched. */
   CHECK(!vulkan_windows_drop_view(&vk, 1, fc0));
   CHECK(win->shaded_members == 0x6u);
}

/* Stereo right-eye view[1] preset_gen changes invalidate a paused slot
 * for both a stereo root and a stereo packed layer, and failed staging
 * in vulkan_xr_draw_stack skips vulkan_filter_chain_end_frame. */
static void test_xr_stack_stereo_preset_gen_and_gate(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   unsigned dims = VIDEO_SCALE_PACK(64, 32);

   memset(chains, 0, sizeof(chains));
   chains[0] = XR_FRAME_CHAIN;
   chains[1] = XR_FRAME_CHAIN;
   chains[2] = XR_FRAME_CHAIN;
   chains[3] = XR_FRAME_CHAIN;

   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   info.shader_active             = true;
   vk.filter_chain                = XR_FRAME_CHAIN;
   vk.views.compose_direct        = true;
   vk.views.compose_ready         = true;
   vk.xr.view_format              = context.swapchain_format;
   acquire_fails                  = 0;

   xr_plan(dims, 1);
   planned.slots[0].layers  = 2;
   planned.slots[0].view[0] = 0;
   planned.slots[0].view[1] = 1;
   planned.slots[0].stack   = true;
   planned.slots[0].rect.x  = 0.0;
   planned.slots[0].rect.y  = 0.0;
   planned.slots[0].rect.w  = 1.0;
   planned.slots[0].rect.h  = 1.0;
   planned.num_insets       = 1;
   memset(&planned.insets[0], 0, sizeof(planned.insets[0]));
   planned.insets[0].slot    = 0;
   planned.insets[0].screen  = 1;
   planned.insets[0].layer   = true;
   planned.insets[0].blend   = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   planned.insets[0].opacity = 1.0f;
   planned.insets[0].rect.x  = 0.25;
   planned.insets[0].rect.y  = 0.25;
   planned.insets[0].rect.w  = 0.5;
   planned.insets[0].rect.h  = 0.5;
   planned.insets[0].view[0] = 2;
   planned.insets[0].view[1] = 3;

   vk.xr.own.own[0]     = XR_FRAME_CHAIN;
   vk.xr.own.own_gen[0] = 1;
   vk.xr.own.own[1]     = XR_FRAME_CHAIN;
   vk.xr.own.own_gen[1] = 1;
   vk.xr.own.own[2]     = XR_FRAME_CHAIN;
   vk.xr.own.own_gen[2] = 1;
   vk.xr.own.own[3]     = XR_FRAME_CHAIN;
   vk.xr.own.own_gen[3] = 1;

   /* Ensure slot 0 swapchain exists before failing member staging. */
   planned.slots[0].stack = false;
   vulkan_xr_draw(&vk, &info, true, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   xr_release(&vk);

   /* Staging fails (fail_allocation): neither root nor layer calls end_frame. */
   planned.slots[0].stack = true;
   fail_allocation        = 1;
   allocations            = 0;
   frames_ended           = 0;
   vulkan_xr_draw(&vk, &info, true, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   CHECK(frames_ended == 0);
   fail_allocation = 0;
   xr_release(&vk);

   /* Same paused frame stays cached. */
   vulkan_xr_draw(&vk, &info, false, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(!vk.xr.slots[0].drawn);

   /* Right-eye preset_gen change on stereo root view[1] invalidates slot 0. */
   vk.xr.own.own_gen[1] = 2;
   vulkan_xr_draw(&vk, &info, false, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   xr_release(&vk);

   /* Right-eye preset_gen change on stereo packed layer view[1] invalidates slot 0. */
   vk.xr.own.own_gen[3] = 2;
   vulkan_xr_draw(&vk, &info, false, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   xr_release(&vk);

   /* Clearing right-eye own chain on view[1] also invalidates slot 0. */
   vk.xr.own.own[1] = NULL;
   vulkan_xr_draw(&vk, &info, false, true, false, chains, XR_FRAME_CHAIN,
         NULL, dims, dims, dims, true);
   CHECK(vk.xr.slots[0].drawn);
   xr_release(&vk);
}

/* Shaded XR stack members and on_unorm shaded OVER insets require
 * vk->views.compose_pass to be warmed on XR chains (including after
 * vulkan_xr_retarget clears prior cached final targets). */
static void test_xr_warm_compose(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_views_rect_t dst;
   vulkan_filter_chain_t *xr_chains[RETRO_VIDEO_VIEWS_MAX];
   vulkan_filter_chain_t *fc_root  = (vulkan_filter_chain_t*)(uintptr_t)0x301;
   vulkan_filter_chain_t *fc_layer = (vulkan_filter_chain_t*)(uintptr_t)0x302;
   vulkan_filter_chain_t *fc_inset = (vulkan_filter_chain_t*)(uintptr_t)0x303;
   vulkan_filter_chain_t *fc_pend  = (vulkan_filter_chain_t*)(uintptr_t)0x304;
   unsigned dims = VIDEO_SCALE_PACK(64, 32);

   memset(xr_chains, 0, sizeof(xr_chains));
   init(&vk, &context, &chain);
   warmed_clear();
   require_warm_final_target    = true;
   vk.views.compose_pass        = (VkRenderPass)(uintptr_t)0x77;
   vk.views.compose_ready       = true;
   vk.views.compose_unorm_ready = true;
   vk.views.compose_direct      = false; /* forces on_unorm == true */
   vk.xr.view_format            = VK_FORMAT_R8G8B8A8_SRGB;
   vk.xr.render_pass            = (VkRenderPass)(uintptr_t)0x88;
   vk.xr.chains[0]              = fc_root;
   vk.xr.own.own[1]             = fc_layer;
   vk.xr.own.own_slot[1]        = 1;
   vk.xr.own.own_gen[1]         = 1;
   vk.xr.stock[2]               = fc_inset;
   vk.views.own.pending[0].chain = fc_pend;
   vk.views.own.pending[0].xr    = true;
   vk.views.own.pending_count    = 1;
   xr_chains[0]                  = fc_root;
   xr_chains[1]                  = fc_layer;
   xr_chains[2]                  = fc_inset;

   dst.pos  = 0;
   dst.dims = dims;

   /* Unwarmed XR chain fails use_final_target in vulkan_xr_stage_member. */
   CHECK(!vulkan_xr_stage_member(&vk, fc_root, 0, &dst, 0, false, 0, true));

   /* vulkan_xr_retarget updates swapchain info and warms compose_pass on
    * all XR chains (preset, own, stock, pending). */
   vulkan_xr_retarget(&vk);
   CHECK(vulkan_filter_chain_use_final_target(fc_pend, vk.views.compose_pass));
   CHECK(vulkan_xr_stage_member(&vk, fc_root, 0, &dst, 0, false, 0, true));

   /* Full vulkan_xr_draw_stack with on_unorm == true draws staged shaded
    * root + layer AND a shaded OVER inset through compose_pass. */
   vk.xr.set.slots[0].dims      = dims;
   vk.xr.set.slots[0].layers    = 1;
   vk.xr.set.slots[0].view[0]   = 0;
   vk.xr.set.slots[0].stack     = true;
   vk.xr.set.slots[0].rect.w    = 1.0;
   vk.xr.set.slots[0].rect.h    = 1.0;
   vk.xr.slots[0].dims          = dims;
   vk.xr.slots[0].layers        = 1;
   vk.xr.slots[0].images[0][0]  = (VkImage)(uintptr_t)1;
   vk.xr.slots[0].framebuffers[0][0] = (VkFramebuffer)(uintptr_t)1;
   vk.xr.set.num_insets         = 2;
   memset(vk.xr.set.insets, 0, sizeof(vk.xr.set.insets));
   vk.xr.set.insets[0].slot     = 0;
   vk.xr.set.insets[0].screen   = 1;
   vk.xr.set.insets[0].layer    = true;
   vk.xr.set.insets[0].blend    = RETRO_VIDEO_SCREEN_BLEND_ALPHA;
   vk.xr.set.insets[0].opacity  = 1.0f;
   vk.xr.set.insets[0].rect.w   = 0.5;
   vk.xr.set.insets[0].rect.h   = 0.5;
   vk.xr.set.insets[0].view[0]  = 1;
   vk.xr.set.insets[1].slot     = 0;
   vk.xr.set.insets[1].screen   = 2;
   vk.xr.set.insets[1].layer    = false;
   vk.xr.set.insets[1].alpha    = 255;
   vk.xr.set.insets[1].rect.x   = 0.5;
   vk.xr.set.insets[1].rect.w   = 0.5;
   vk.xr.set.insets[1].rect.h   = 0.5;
   vk.xr.set.insets[1].view[0]  = 2;

   viewport_passes = 0;
   stock_draws     = 0;
   CHECK(vulkan_xr_draw_stack(&vk, 0, xr_chains, true));
   /* Root staged (1) + layer staged (1) + shaded OVER inset on_unorm (1). */
   CHECK(viewport_passes == 3);
   /* Staged root + staged layer + final on_unorm blit to XR swapchain. */
   CHECK(stock_draws == 3);

   /* When on_unorm canvas preparation is unavailable, vulkan_xr_draw_stack
    * declines so vulkan_xr_draw_screen can transition/draw the slot instead. */
   vk.views.compose_unorm_ready = false;
   CHECK(!vulkan_xr_draw_stack(&vk, 0, xr_chains, true));
   vk.views.compose_unorm_ready = true;

   require_warm_final_target = false;
   warmed_clear();
}

static void test_member_projection(void)
{
   static const float xy[4][2] = {{1,0}, {0,1}, {-1,0}, {0,-1}};
   static vk_t vk;
   video_views_placement_t p = {0};
   math_matrix_4x4 expected, scratch;
   unsigned turn, i;
   video_mvp_unit(vk.mvp_no_rot.data, 0);
   vk.mvp_menu = vk.mvp_no_rot;
   vk.vp.dims = VIDEO_SCALE_PACK(64, 32);
   CHECK(vulkan_views_turn_mvp(&vk, 0) == &vk.mvp_no_rot);
   for (turn = 0; turn < 4; turn++)
   {
      float c = xy[turn][0], s = xy[turn][1];
      const math_matrix_4x4 *mvp;
      vk.translate_x = vk.translate_y = 0;
      vulkan_set_rotation(&vk, turn);
      CHECK(vk.rotation_raw == turn);
      vk.translate_x = -16;
      vk.translate_y = -4;
      vulkan_set_projection(&vk, false);
      CHECK(vk.mvp.data[12] == -1.25f && vk.mvp.data[13] == -1.125f);
      CHECK(vk.mvp.data[10] == -1.0f);
      vulkan_set_projection(&vk, true);
      video_mvp_affine(expected.data, vk.mvp_no_rot.data,
            c, s, -s, c, -0.25f, -0.125f, 0);
      for (i = 0; i < 16; i++)
         CHECK(fabs(vk.mvp.data[i] - expected.data[i]) < 0.00001);
      p.flags = VIDEO_VIEWS_PLACEMENT_TURN_BITS(turn);
      mvp = vulkan_views_member_mvp(&vk, &p, &scratch);
      CHECK(mvp == vulkan_views_turn_mvp(&vk, turn + 4));
      video_mvp_affine(expected.data, vk.mvp_no_rot.data,
            c, s, -s, c, 0, 0, 1);
      for (i = 0; i < 16; i++)
         CHECK(mvp->data[i] == expected.data[i]);

      p.flags |= VIDEO_VIEWS_PLACEMENT_CUT;
      p.src.width = 0.5f;
      p.src.height = 0.25f;
      p.src.x = 0.25f;
      p.src.y = 0.125f;
      mvp = vulkan_views_member_mvp(&vk, &p, &scratch);
      CHECK(mvp == &scratch);
      video_mvp_affine(expected.data, vk.mvp_no_rot.data,
            2*c, 2*s, -4*s, 4*c, 0, 2, 1);
      for (i = 0; i < 16; i++)
         CHECK(mvp->data[i] == expected.data[i]);
   }
}

static void vk_run_windows_prepare(vk_t *vk, const video_frame_info_t *info)
{
   vulkan_filter_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   vulkan_filter_chain_t *image_chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t image_rects[RETRO_VIDEO_SCREENS_MAX];
   unsigned direct = 0;
   unsigned imaged = 0;
   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   memset(image_chains, 0, sizeof(image_chains));
   memset(image_rects, 0, sizeof(image_rects));
   vulkan_windows_prepare(vk, info, true, true, true, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
}

static void vk_queue_close(unsigned screen, unsigned gen, bool user)
{
   memset(&win_events[0], 0, sizeof(win_events[0]));
   win_events[0].screen     = screen;
   win_events[0].generation = gen;
   win_events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   win_events[0].user       = user;
   win_event_count          = 1;
}

static void test_windows_prepare_mapping_close(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_windows_frame_t f;
   unsigned gen, out_creates_was;

   init(&vk, &context, &chain);
   vk.ctx_driver       = &win_ctx_driver;
   output_retire_busy  = false;
   win_close_tag_check = true;
   win_attached = win_closed = win_retired = win_creates = win_updates = 0;
   win_gen_seq  = 0;
   win_event_count = 0;
   memset(&info, 0, sizeof(info));
   memset(&f, 0, sizeof(f));
   memset(win_close_edit, 0, sizeof(win_close_edit));

   f.monitors          = true;
   f.monitors_present  = 3u;
   f.restore           = 5;
   f.retry             = 1;
   f.settings[1].mode  = VIDEO_WINDOW_SEPARATE;
   f.settings[1].edit  = 3;
   f.window_places[1]  = 1u << 1;
   f.window_screens[1] = 1u << 1;
   win_close_restore   = 5;
   win_close_edit[1]   = 3;
   info.windows        = &f;

   vk_run_windows_prepare(&vk, &info);
   gen = vk.windows.win[1].native.generation;
   CHECK(win_creates == 1 && vk.windows.held.live == (1u << 1) && gen != 0);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_OUTPUT) != 0);

   /* User close during f == NULL while the swapchain fence is busy:
    * VK_WINDOW_FLAG_CLOSE keeps held.live until the fence clears, clears
    * places[1], ignores events on the closing window, and survives
    * swap-interval subframes and drain passes. */
   output_retire_busy      = true;
   out_creates_was         = outputs_made;
   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(1, gen, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == (1u << 1) && !win_attached);
   CHECK(vk.windows.held.live == (1u << 1) && win_retired == 0);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_CLOSE) != 0);
   CHECK(vk.windows.held.places[1] == 0 && outputs_made == out_creates_was);

   /* Recursive BFI / shader-subframe pass within the same vulkan_frame, plus
    * a stale close event while VK_WINDOW_FLAG_CLOSE is draining. */
   win_closed = 0;
   vk_queue_close(1, gen, true);
   context.flags |= VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
   vk_run_windows_prepare(&vk, &info);
   context.flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
   CHECK(win_closed == 0 && vk.windows.held.live == (1u << 1));

   /* Next suppressed f == NULL pass finishes swapchain fence retirement. */
   output_retire_busy = false;
   vk_run_windows_prepare(&vk, &info);
   CHECK(vk.windows.held.live == 0 && win_retired == 1);

   /* In-flight pre-fold frame on the new mapping keeps Screen 1 closed. */
   info.windows_suppressed = false;
   info.windows            = &f;
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_creates == 1 && vk.windows.held.live == 0);

   /* Close during f == NULL followed by a UI-only frame while Screen 1 is
    * absent from window_places and edited: the UI window opens, and
    * Screen 1 reopens on return without a second edit. */
   init(&vk, &context, &chain);
   vk.ctx_driver      = &win_ctx_driver;
   output_retire_busy = false;
   win_creates = win_retired = win_closed = 0;
   memset(&f, 0, sizeof(f));
   f.monitors          = true;
   f.monitors_present  = 3u;
   f.restore           = 5;
   f.settings[1].mode  = VIDEO_WINDOW_SEPARATE;
   f.settings[1].edit  = 3;
   f.window_places[1]  = 1u << 1;
   f.window_screens[1] = 1u << 1;
   win_close_restore   = 5;
   win_close_edit[1]   = 3;
   info.windows        = &f;
   vk_run_windows_prepare(&vk, &info);
   gen = vk.windows.win[1].native.generation;
   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(1, gen, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == (1u << 1) && vk.windows.held.live == 0);
   info.windows_suppressed = false;
   info.windows            = &f;
   f.window_places[1]  = 0;
   f.window_screens[1] = 0;
   f.window_ui[1]      = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   f.settings[1].edit  = 4;
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_creates == 2 && vk.windows.held.live == (1u << 1));
   f.window_ui[1]      = 0;
   f.window_places[1]  = 1u << 1;
   f.window_screens[1] = 1u << 1;
   vk_run_windows_prepare(&vk, &info);
   CHECK(vk.windows.held.live == (1u << 1));

   /* Spare window shift for Game Screen 1 (w = 2 to 3 before fold):
    * closing screen 0 on window 2 suppresses pre-fold window 3. */
   init(&vk, &context, &chain);
   vk.ctx_driver       = &win_ctx_driver;
   win_creates = win_retired = win_closed = 0;
   memset(&f, 0, sizeof(f));
   f.monitors          = true;
   f.monitors_present  = 3u;
   f.restore           = 2;
   f.settings[0].mode  = VIDEO_WINDOW_SEPARATE;
   f.settings[0].edit  = 9;
   f.settings[2]       = f.settings[0];
   f.window_places[2]  = 1u << 0;
   f.window_screens[2] = 1u << 0;
   win_close_restore   = 2;
   win_close_edit[0]   = 9;
   info.windows        = &f;
   vk_run_windows_prepare(&vk, &info);
   gen = vk.windows.win[2].native.generation;
   CHECK(win_creates == 1 && vk.windows.held.live == (1u << 2));

   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(2, gen, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == (1u << 0) && vk.windows.held.live == 0);

   f.window_places[2]      = 0;
   f.window_screens[2]     = 0;
   f.settings[3]           = f.settings[0];
   f.window_places[3]      = 1u << 0;
   f.window_screens[3]     = 1u << 0;
   info.windows_suppressed = false;
   info.windows            = &f;
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_creates == 1 && vk.windows.held.live == 0);

   /* Restore reopens on spare window 3. */
   f.restore         = 3;
   win_close_restore = 3;
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_creates == 2 && vk.windows.held.live == (1u << 3));

   /* Stale native generation, edit or restore during f == NULL. */
   gen                     = vk.windows.win[3].native.generation;
   win_closed              = 0;
   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(3, gen + 1, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == 0);
   info.windows_suppressed = false;
   info.windows            = &f;
   vk_run_windows_prepare(&vk, &info);
   CHECK(vk.windows.held.live == (1u << 3));

   gen                     = vk.windows.win[3].native.generation;
   win_close_edit[0]       = 10;
   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(3, gen, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == 0);
   f.settings[0].edit      = 10;
   f.settings[3]           = f.settings[0];
   info.windows_suppressed = false;
   info.windows            = &f;
   vk_run_windows_prepare(&vk, &info);
   CHECK(vk.windows.held.live == (1u << 3));

   gen                     = vk.windows.win[3].native.generation;
   win_close_restore       = 4;
   info.windows            = NULL;
   info.windows_suppressed = true;
   vk_queue_close(3, gen, true);
   vk_run_windows_prepare(&vk, &info);
   CHECK(win_closed == 0);
   f.restore               = 4;
   info.windows_suppressed = false;
   info.windows            = &f;
   vk_run_windows_prepare(&vk, &info);
   CHECK(vk.windows.held.live == (1u << 3));
   vulkan_window_retire(&vk, 3, false);
   win_close_tag_check = false;
}

static void test_windows_prepare_shared_views(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   video_windows_frame_t f;
   vulkan_filter_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   vulkan_filter_chain_t *image_chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t image_rects[RETRO_VIDEO_SCREENS_MAX];
   vulkan_filter_chain_t *stock0  = (vulkan_filter_chain_t*)(uintptr_t)0x301;
   vulkan_filter_chain_t *stock1  = (vulkan_filter_chain_t*)(uintptr_t)0x302;
   vulkan_filter_chain_t *preset0 = (vulkan_filter_chain_t*)(uintptr_t)0x401;
   vulkan_filter_chain_t *preset1 = (vulkan_filter_chain_t*)(uintptr_t)0x402;
   video_views_rect_t main_rect;
   unsigned direct, imaged;

   main_rect.pos  = VIDEO_POS_PACK(10, 20);
   main_rect.dims = VIDEO_SCALE_PACK(160, 120);

   /* Case 1: Display = Both with stock/direct views (Android Presentation
    * and desktop multi-window default). Main owns view 1; secondary window
    * must keep win->chains[1] so it draws instead of staying black. */
   init(&vk, &context, &chain);
   vk.ctx_driver = &win_ctx_driver;
   vk.views.chains.count    = 2;
   vk.views.chains.stock[0] = stock0;
   vk.views.chains.stock[1] = stock1;
   win_creates = win_retired = win_closed = win_updates = 0;
   win_event_count = 0;
   memset(&info, 0, sizeof(info));
   memset(&f, 0, sizeof(f));
   info.views.num_views       = 2;
   info.views.views[0].screen = 0;
   info.views.views[0].width  = 256;
   info.views.views[0].height = 192;
   info.views.views[1].screen = 1;
   info.views.views[1].width  = 256;
   info.views.views[1].height = 192;
   f.core                     = info.views;
   f.monitors                 = true;
   f.monitors_present         = 3u;
   f.settings[1].mode         = VIDEO_WINDOW_SEPARATE;
   f.window_places[1]         = 1u << 1;
   f.window_screens[1]        = 1u << 1;
   info.windows               = &f;

   memset(&win_laid, 0, sizeof(win_laid));
   win_laid.num_areas              = 1;
   win_laid.areas[0].dims          = VIDEO_SCALE_PACK(320, 240);
   win_laid.num_placements         = 1;
   win_laid.placements[0].view     = 1;
   win_laid.placements[0].dst.dims = VIDEO_SCALE_PACK(320, 240);

   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   memset(image_chains, 0, sizeof(image_chains));
   memset(image_rects, 0, sizeof(image_rects));
   view_chains[0] = stock0;
   view_chains[1] = stock1;
   view_rects[1]  = main_rect;
   direct         = (1u << 0) | (1u << 1);
   imaged         = 0;

   vulkan_windows_prepare(&vk, &info, true, true, true, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_SCREENS) != 0);
   CHECK(vk.windows.win[1].chains[1] == stock1);
   CHECK(vulkan_window_shown(&vk.windows.win[1]) == (1u << 1));
   CHECK(view_chains[1] == stock1 && view_rects[1].dims == main_rect.dims);
   CHECK(direct == ((1u << 0) | (1u << 1)));

   /* Case 2: Display = Both with a shared preset chain (non-direct).
    * Secondary window keeps the chain so it draws from main's offscreen
    * run, main keeps ownership of view_rects[1] and HDR peak, and
    * vulkan_windows_drop_view does not drop a main-owned view. */
   vk.views.chains.preset[0]       = preset0;
   vk.views.chains.preset[1]       = preset1;
   vk.windows.win[1].output.peak_nits = 800.0f;
   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   view_chains[0] = preset0;
   view_chains[1] = preset1;
   view_rects[1]  = main_rect;
   direct         = 0;
   imaged         = 0;

   vulkan_windows_prepare(&vk, &info, true, true, false, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_SCREENS) != 0);
   CHECK(vk.windows.win[1].chains[1] == preset1);
   CHECK(view_chains[1] == preset1 && view_rects[1].dims == main_rect.dims);
   CHECK(direct == 0);
   CHECK(vulkan_windows_view_peak(&vk, 1) == 0.0f);
   CHECK(!vulkan_windows_drop_view(&vk, 1, preset1));
   CHECK(vk.windows.win[1].chains[1] == preset1);

   /* Case 3: Display = Both with a stacked screen (win_stack). Both stock
    * direct and shaded preset stack members stay non-NULL and shaded
    * members record their placement slot. */
   vk.views.compose_ready        = true;
   vk.views.compose_direct       = true;
   vk.views.compose_pass         = (VkRenderPass)(uintptr_t)0x901;
   f.core.stack.count            = 1;
   f.core.layer                  = 1u << 1;
   info.views.stack.count        = 1;
   info.views.layer              = 1u << 1;
   win_laid.placements[0].flags  = VIDEO_VIEWS_PLACEMENT_STACK_ROOT;

   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   view_chains[1] = preset1;
   view_rects[1]  = main_rect;
   direct         = 0;
   imaged         = 0;
   vulkan_windows_prepare(&vk, &info, true, true, false, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_STACK) != 0);
   CHECK(vk.windows.win[1].chains[1] == preset1);
   CHECK(vk.windows.win[1].shaded_members == (1u << 0));

   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   view_chains[1] = stock1;
   view_rects[1]  = main_rect;
   direct         = 1u << 1;
   imaged         = 0;
   vulkan_windows_prepare(&vk, &info, true, true, true, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK((vk.windows.win[1].flags & VK_WINDOW_FLAG_STACK) != 0);
   CHECK(vk.windows.win[1].chains[1] == stock1);
   CHECK(vk.windows.win[1].shared == (1u << 1));
   CHECK(vk.windows.win[1].shaded_members == 0);
   CHECK(vk.windows.direct_views == (1u << 1));

   /* Case 4: Main owns HDR preset (chained) while secondary forces stock
    * direct (own_stock): secondary keeps stock1 without setting *direct
    * for view 1 (so main stays chained), and records windows.direct_views.
    * Without direct_ok (rolling scanline), mismatched stock1 != preset1
    * is dropped safely. */
   f.core.stack.count           = 0;
   f.core.layer                 = 0;
   info.views.stack.count       = 0;
   info.views.layer             = 0;
   win_laid.placements[0].flags = 0;
   vk.filter_chain              = preset0;
   emits_hdr10                  = true;
   vk.pipelines.alpha_premult   = (VkPipeline)(uintptr_t)0x501;
   vk.pipelines.stock_rect      = (VkPipeline)(uintptr_t)0x502;
   strcpy(vk.views.preset, "hdr.slangp");
   context.flags               |= VK_CTX_FLAG_HDR_ENABLE;

   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   view_chains[1] = preset1;
   view_rects[1]  = main_rect;
   direct         = 0;
   imaged         = 0;
   vulkan_windows_prepare(&vk, &info, true, true, false, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK(vk.windows.win[1].chains[1] == stock1);
   CHECK((vk.windows.win[1].shared & (1u << 1)) != 0);
   CHECK(view_chains[1] == preset1);
   CHECK((direct & (1u << 1)) == 0);
   CHECK(vk.windows.direct_views == (1u << 1));

   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   view_chains[1] = preset1;
   view_rects[1]  = main_rect;
   direct         = 0;
   imaged         = 0;
   vulkan_windows_prepare(&vk, &info, true, true, false, false,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   CHECK(vk.windows.win[1].chains[1] == NULL);
   CHECK(view_chains[1] == preset1);
   CHECK(vk.windows.direct_views == 0);

   /* Case 5: Two secondary windows share view 1 while main omits it:
    * window 1 owns view 1 (peak and rect), window 2 shares it, and
    * vulkan_windows_drop_view clears both windows. */
   emits_hdr10            = false;
   vk.views.preset[0]     = '\0';
   context.flags         &= ~VK_CTX_FLAG_HDR_ENABLE;
   f.settings[2].mode     = VIDEO_WINDOW_SEPARATE;
   f.window_places[2]     = 1u << 1;
   f.window_screens[2]    = 1u << 1;
   memset(view_chains, 0, sizeof(view_chains));
   memset(view_rects, 0, sizeof(view_rects));
   direct                 = 0;
   imaged                 = 0;
   vulkan_windows_prepare(&vk, &info, true, true, false, true,
         view_chains, view_rects, &direct,
         image_chains, image_rects, &imaged);
   vk.windows.win[1].output.peak_nits = 500.0f;
   vk.windows.win[2].output.peak_nits = 900.0f;
   CHECK(view_chains[1] == preset1);
   CHECK(vk.windows.win[1].chains[1] == preset1);
   CHECK(vk.windows.win[2].chains[1] == preset1);
   CHECK(vk.windows.win[1].shared == 0);
   CHECK(vk.windows.win[2].shared == (1u << 1));
   CHECK(vulkan_windows_view_peak(&vk, 1) == 500.0f);
   CHECK(vulkan_windows_drop_view(&vk, 1, preset1));
   CHECK(vk.windows.win[1].chains[1] == NULL);
   CHECK(vk.windows.win[2].chains[1] == NULL);

   vulkan_window_retire(&vk, 1, false);
   vulkan_window_retire(&vk, 2, false);
}

static void test_views_draw_shared_again(void)
{
   vk_t vk;
   test_context_t context;
   test_chain_t chain;
   video_frame_info_t info;
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_layout_t win_layout;
   video_views_picks_t picks;
   struct vulkan_views_draw_ctx d_main, d_win;
   vulkan_filter_chain_t *fc0 = (vulkan_filter_chain_t*)(uintptr_t)0x601;
   vulkan_filter_chain_t *fc1 = (vulkan_filter_chain_t*)(uintptr_t)0x602;
   video_views_rect_t dst;

   init(&vk, &context, &chain);
   memset(&info, 0, sizeof(info));
   memset(chains, 0, sizeof(chains));
   memset(rects, 0, sizeof(rects));
   memset(&win_layout, 0, sizeof(win_layout));
   memset(&picks, 0, sizeof(picks));
   memset(&d_main, 0, sizeof(d_main));
   memset(&d_win, 0, sizeof(d_win));

   info.views.num_views = 2;
   chains[0]            = fc0;
   chains[1]            = fc1;
   dst.pos              = 0;
   dst.dims             = VIDEO_SCALE_PACK(320, 240);
   rects[0]             = dst;
   rects[1]             = dst;

   /* Offscreen runs once per chained view and resets view_drawn. */
   vk.views.view_drawn = 0xffu;
   vulkan_views_offscreen(&vk, &info, chains, rects, 0);
   CHECK(offscreen_passes == 2 && vk.views.view_drawn == 0);

   /* First draw (main window) runs the primary viewport pass; second draw
    * (secondary window) uses _again even when its local again flag is false. */
   d_main.video_info = &info;
   d_main.chains     = chains;
   d_win.video_info  = &info;
   d_win.chains      = chains;

   vulkan_views_draw_pass(&vk, &d_main, fc1, &dst, &dst, false);
   CHECK(viewport_passes == 1 && agains == 0);
   CHECK(vk.views.view_drawn == (1u << 1));

   vulkan_views_draw_pass(&vk, &d_win, fc1, &dst, &dst, false);
   CHECK(viewport_passes == 1 && agains == 1);
   CHECK(vk.views.view_drawn == (1u << 1));

   /* Shaded stack members share view_drawn across main and secondary
    * windows too: first shade runs viewport pass, second uses _again. */
   vk.views.compose_pass                = (VkRenderPass)(uintptr_t)0x902;
   win_layout.num_placements            = 1;
   win_layout.placements[0].view        = 0;
   win_layout.placements[0].dst         = dst;
   win_layout.placements[0].flags       = VIDEO_VIEWS_PLACEMENT_STACK_ROOT;

   vulkan_views_shade_members_for(&vk, &info, &win_layout, chains, &picks,
         1u << 0);
   CHECK(viewport_passes == 2 && agains == 1);
   CHECK(vk.views.view_drawn == ((1u << 0) | (1u << 1)));

   vulkan_views_shade_members_for(&vk, &info, &win_layout, chains, &picks,
         1u << 0);
   CHECK(viewport_passes == 2 && agains == 2);
}

int main(void)
{
   test_member_projection();
   test_desktop_failure(false);
   test_desktop_failure(true);
   test_compose_setup_failure();
   test_compose_member_failure();
   test_compose_hw_srgb();
   test_retirement_saturation();
   test_own_moved();
   test_xr_draw_unready();
   test_xr_draw_direct();
   test_xr_draw_movie_frame();
   test_xr_draw_resize_repeat();
   test_xr_draw_repeat_missed();
   test_xr_draw_repeat_unready();
   test_xr_draw_blank();
   test_xr_draw_slot_refused();
   test_xr_draw_slot_unmade();
   test_view_chain_target();
   test_window_image_format();
   test_view_chain_hdr_semantics();
   test_target_passes();
   test_window_encodes();
   test_window_needs_image();
   test_window_ui_direct_ok();
   test_window_stock();
   test_target_hdr();
   test_target_stock_hdr();
   test_window_output_stale();
   test_window_buffers();
   test_window_kept_wanted();
   test_window_output_kept();
   test_window_output_metadata();
   test_window_list_rebuilt();
   test_xr_slots_sdr_under_hdr();
   test_xr_draw_in_xr_pass();
   test_xr_hdr_preset_falls_back();
   test_xr_stock_screens();
   test_views_preset_hdr();
   test_views_whole_hdr();
   test_views_prepare_pq();
   test_views_prepare_own_hdr();
   test_views_own_retarget_hdr();
   test_retire_chain();
   test_xr_pick_format();
   test_xr_draw_inset();
   test_xr_draw_inset_stereo();
   test_xr_draw_inset_repeat();
   test_xr_draw_inset_stereo_repeat();
   test_xr_draw_repeat_changed();
   test_xr_draw_repeat_choice();
   test_xr_draw_repeat_no_map();
   test_window_repeat_no_input();
   test_window_attach_swapped();
   test_xr_draw_image();
   test_xr_draw_image_inset();
   test_xr_draw_image_target();
   test_xr_draw_inset_alpha();
   test_views_imaged();
   test_windows_images_wanted();
   test_xr_draw_image_chain();
   test_xr_own_take();
   test_xr_draw_image_layers();
   test_xr_own_settle();
   test_window_drop_view_clears_shaded_members();
   test_xr_stack_stereo_preset_gen_and_gate();
   test_xr_warm_compose();
   test_windows_prepare_mapping_close();
   test_windows_prepare_shared_views();
   test_views_draw_shared_again();
   printf("%u failed (67 Vulkan target cases)\n", failures);
   return failures ? 1 : 0;
}
