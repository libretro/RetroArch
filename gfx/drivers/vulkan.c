/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2016-2017 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#include "../common/hdr_readback.h"
#include "../common/media_history.h"
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include <string.h>

#include <retro_assert.h>
#include <encodings/utf.h>
#include <compat/strl.h>
#include <gfx/scaler/scaler.h>
#include <gfx/scaler/pixconv.h>
#include <gfx/video_frame.h>
#include <formats/image.h>
#include "../common/video_mvp.h"
#include <formats/image_yuv_blit.h>
#include "../common/vulkan_video_import.h"
#include <retro_inline.h>
#include <retro_miscellaneous.h>
#include <math/float16.h>
#include <queues/mpsc_stack.h>
#include <queues/task_queue.h>
#include <retro_math.h>
#include <string/stdstring.h>
#include <libretro.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../common/menu_bloom.h"
#include "../font_driver.h"
#include "../video_backdrop.h"
#include "../video_driver.h"
#include "../gfx_instrument.h"
#include "../gfx_menu_mask.h"
#include "../video_frame_held.h"
#include "../common/record_ring.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

#include "../common/vulkan_common.h"
#include "../common/vulkan_surface_format.h"
#include "../common/spirv_shaders.h"
#ifdef HAVE_VAAPI
#include "../common/vaapi_hevc_vulkan_cache.h"
#include "../common/vaapi_hevc_backend.h"
#ifdef HAVE_RVP9
#include "../common/vaapi_vp9_backend.h"
#endif
#ifdef HAVE_RAV1
#include "../common/vaapi_av1_backend.h"
#endif
#include "../common/vulkan_android_queue.h"
#endif
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../common/vulkan_upscaler.h"
#include "../video_upscaler.h"
#endif
#if defined(_WIN32) && !defined(__WINRT__)
#include "../common/win_vulkan_dxgi.h"
#ifdef HAVE_D3DKMT
#include "../common/win32_common.h"
#endif
#endif
#include "../common/vulkan_memory_type.h"
#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
#include "../common/vulkan_video_decode.h"
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
#include "../common/vulkan_android_cache.h"
#include "../common/vulkan_android_queue.h"
#endif
#include "../common/rgba16_pack.h"
#include <memalign.h>
#ifdef HAVE_OPENXR
#include "../common/vulkan_openxr.h"
#endif

#include "../../configuration.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif

#include "../../record/record_driver.h"
#include "../../record/drivers/record_vulkan.h"
#ifdef HAVE_PYROWAVE
#include "../../record/drivers/record_pyrowave.h"
#include "../../record/record_pyrowave_vulkan.h"
#include "../../record/record_pyrowave_receiver.h"
#endif
#if defined(ANDROID) && defined(HAVE_RECORD_MEDIACODEC)
#include "../../record/record_android_capture_renderer.h"
#endif
#include "../../retroarch.h"
#include "../../verbosity.h"

/* Write 4 unique vertices per quad for use with indexed drawing.
 * Vertex layout:  0(TL)---2(TR)
 *                  |  / |
 *                 1(BL)---3(BR)
 * Index pattern:  0,1,2, 2,1,3  (provided by shared quad_ibo). */
#define VULKAN_WRITE_QUAD_VBO(pv, _x, _y, _width, _height, _tex_x, _tex_y, _tex_width, _tex_height, vulkan_color) \
{ \
   uint64_t c     = (vulkan_color); \
   pv[0].x        = (_x); \
   pv[0].y        = (_y); \
   pv[0].tex_x    = (_tex_x); \
   pv[0].tex_y    = (_tex_y); \
   pv[0].color    = c; \
   pv[1].x        = (_x); \
   pv[1].y        = (_y) + (_height); \
   pv[1].tex_x    = (_tex_x); \
   pv[1].tex_y    = (_tex_y) + (_tex_height); \
   pv[1].color    = c; \
   pv[2].x        = (_x) + (_width); \
   pv[2].y        = (_y); \
   pv[2].tex_x    = (_tex_x) + (_tex_width); \
   pv[2].tex_y    = (_tex_y); \
   pv[2].color    = c; \
   pv[3].x        = (_x) + (_width); \
   pv[3].y        = (_y) + (_height); \
   pv[3].tex_x    = (_tex_x) + (_tex_width); \
   pv[3].tex_y    = (_tex_y) + (_tex_height); \
   pv[3].color    = c; \
}


#define VK_REMAP_TO_TEXFMT(fmt) ((fmt == VK_FORMAT_R5G6B5_UNORM_PACK16) ? VK_FORMAT_R8G8B8A8_UNORM : fmt)

/* Maps a texture's whole allocation, so the whole-size flushes and
 * invalidates issued from offset 0 lie inside the mapping, and points
 * at its texels, which a linear image may place past offset 0. NULL
 * when the map fails. */
#define VULKAN_MAP_TEXTURE(device, tex, out) \
   do \
   { \
      void *vk_map_base_ = NULL; \
      if (vkMapMemory((device), (tex)->memory, 0, VK_WHOLE_SIZE, 0, \
               &vk_map_base_) == VK_SUCCESS) \
         (out) = (uint8_t*)vk_map_base_ + (tex)->offset; \
      else \
         (out) = NULL; \
   } while (0)

/* Pick a 10-bit (XRGB2101010) sampled-image format the GPU can actually use.
 *
 * Frames/thumbnails are packed XRGB2101010 in memory: R in bits [29:20],
 * G in [19:10], B in [9:0]. A2R10G10B10_UNORM_PACK32 maps that 1:1, so it is
 * the zero-cost choice - but it is not universally supported: notably some
 * NVIDIA drivers do not expose the ARGB-ordered 2-10-10-10 format for image
 * use, while the BGR-ordered A2B10G10R10 is supported essentially everywhere.
 *
 * So: prefer A2R10G10B10 when the GPU reports it usable as a sampled image;
 * otherwise fall back to A2B10G10R10 and set *swizzle to a red<->blue view
 * swizzle. Feeding the same XRGB2101010 bytes to an A2B10G10R10 image reads R
 * and B swapped (R lands in the low 10 bits it now calls "R" but which hold
 * our B, and vice versa); swapping R<->B in the image view corrects that, so
 * the shader sees identical RGBA either way. Returns the chosen format and
 * writes a swizzle (identity when none is needed) to *swizzle. */
static VkFormat vulkan_pick_10bit_sampled_format(
      VkPhysicalDevice gpu, VkComponentMapping *swizzle)
{
   VkFormatProperties props;
   const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;

   swizzle->r = VK_COMPONENT_SWIZZLE_R;
   swizzle->g = VK_COMPONENT_SWIZZLE_G;
   swizzle->b = VK_COMPONENT_SWIZZLE_B;
   swizzle->a = VK_COMPONENT_SWIZZLE_A;

   vkGetPhysicalDeviceFormatProperties(gpu,
         VK_FORMAT_A2R10G10B10_UNORM_PACK32, &props);
   if ((props.optimalTilingFeatures & need) == need)
      return VK_FORMAT_A2R10G10B10_UNORM_PACK32;

   /* Fallback: BGR-ordered format read through a red<->blue view swizzle. */
   swizzle->r = VK_COMPONENT_SWIZZLE_B;
   swizzle->b = VK_COMPONENT_SWIZZLE_R;
   return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* Purely for HDR read back */
#ifndef VKALIGN
#ifdef _MSC_VER
#define VKALIGN(x) __declspec(align(x))
#else
#define VKALIGN(x) __attribute__((aligned(x)))
#endif
#endif

typedef struct VKALIGN(16)
{
   math_matrix_4x4   mvp;
   struct
   {
      float width;
      float height;
      float pad0;
      float pad1;
   } not_used1;
   struct
   {
      float width;
      float height;
      float pad0;
      float pad1;
   } not_used2;
   float             paper_white_nits; /* 200.0f  */
   unsigned          subpixel_layout;  /* 0       */
   float             scanlines;        /* 0.0f    */
   unsigned          expand_gamut;     /* 0       */
   float             inverse_tonemap;  /* 1.0f    */
   float             hdr10;            /* 1.0f    */
   unsigned          hdr_mode;         /* 0       */
} vulkan_hdr_uniform_t;
#endif

struct vk_vertex
{
   float x, y;
   float tex_x, tex_y;
   uint64_t color;               /* R16G16B16A16_UNORM, rgba16_pack */
};

struct vk_image
{
   VkImage image;                /* ptr alignment */
   VkImageView view;             /* ptr alignment */
   VkFramebuffer framebuffer;    /* ptr alignment */
   VkDeviceMemory memory;        /* ptr alignment */
};

struct vk_texture
{
   VkDeviceSize memory_size;     /* uint64_t alignment */
   uint64_t planar_draw_serial;
   unsigned *mask_refs;

   struct vk_texture *media_owner;
   struct vk_media_pool *media_pool;
   struct vk_media_version *media_version;
   struct vk_planar_atlas *planar_atlas;
   void *mapped;
   VkImage image;                /* ptr alignment */
   VkImageView view;             /* ptr alignment */
   VkImageView history_view;     /* Immutable level-zero view */
   VkBuffer buffer;              /* ptr alignment */
   VkDeviceMemory memory;        /* ptr alignment */
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   vulkan_android_cache_t *android_cache;
   struct vk_texture *android_next;
#endif

   size_t offset;
   size_t stride;
   size_t size;
   uint32_t memory_type;
   unsigned dims;                /* VIDEO_SCALE_PACK */

   /* The link and countdown for a texture parked for destruction
    * (vulkan_deferred_textures_push). In the texture itself so that
    * parking one allocates nothing and cannot fail. */
   mpsc_stack_node_t park;
   unsigned park_frames;
   unsigned history_refs;
   unsigned levels;

   VkImageLayout layout;         /* enum alignment */
   VkFormat format;              /* enum alignment */
   enum vk_texture_type type;
   uint8_t flags;
   bool immutable;
   bool planar_source;
#ifdef HAVE_VAAPI
   vaapi_hevc_vulkan_cache_t *vaapi_cache;
   struct vk_texture *vaapi_next;
#endif
};

struct vk_media_version
{
   struct vk_texture texture;
   struct vk_media_version *next;
   void *driver;
   uint64_t read_serial;
};

struct vk_media_pool
{
   struct vk_media_version *versions;
   struct vk_media_version *current;
   unsigned count;
   bool storage;
};

struct vk_per_frame
{
   struct vk_texture texture;          /* uint64_t alignment */
   struct vk_texture texture_optimal;
   /* Each view's rectangle, copied out of the frame. */
   struct vk_texture view_images[RETRO_VIDEO_VIEWS_MAX];
   /* View targets replaced while this slot's last frame may still have
    * used them, destroyed when the slot next comes round. */
   struct vk_image view_retired[2 + VIDEO_VIEWS_MAX_PLACEMENTS];
   /* View chains let go of likewise */
   vulkan_filter_chain_t *chain_retired[RETRO_VIDEO_VIEWS_MAX];
   /* Each screen preset slot's lowest generation among them, 0 none */
   int own_retired_gen[VIDEO_SCREEN_SHADERS_SLOTS];
   struct vk_image bloom_retired[2];
   struct vk_image blur_retired[3];
   /* The top level of a core's mipmapped image, which this slot's
    * frame read its views in place through; destroyed when the slot
    * next comes round, as the image may not outlive the frame */
   VkImageView hw_level_view;
   struct vk_buffer_chain vbo;         /* uint64_t alignment */
   struct vk_buffer_chain ubo;
   struct vk_descriptor_manager descriptor_manager;

   VkCommandPool cmd_pool; /* ptr alignment */
   VkCommandBuffer cmd;    /* ptr alignment */
   /* A redraw samples the last frame from the texture of the slot that
    * took it, and its own slot's fence is the only one that covers
    * that read. The slot whose texture this slot's submission sampled,
    * and the last slot whose submission sampled this one's; each one
    * more than the slot, 0 for none. */
   uint8_t texture_read;
   uint8_t texture_reader;
};

struct vk_draw_quad
{
   struct vk_texture *texture;
   const math_matrix_4x4 *mvp;
   VkPipeline pipeline;          /* ptr alignment */
   VkSampler sampler;            /* ptr alignment */
   uint64_t color;               /* rgba16_pack */
};

struct vk_draw_triangles
{
   const void *uniform;
   const struct vk_buffer_range *vbo;
   struct vk_texture *texture;
   VkPipeline pipeline;          /* ptr alignment */
   VkSampler sampler;            /* ptr alignment */
   size_t uniform_size;
   unsigned vertices;
};

/* Batched descriptor writes; defined here because vk_t holds one. */
#define VK_DESC_BATCH_MAX_WRITES  64
#define VK_DESC_BATCH_MAX_BUFFERS 32
#define VK_DESC_BATCH_MAX_IMAGES  32

struct vk_descriptor_batch
{
   VkWriteDescriptorSet    writes[VK_DESC_BATCH_MAX_WRITES];
   VkDescriptorBufferInfo  buffer_infos[VK_DESC_BATCH_MAX_BUFFERS];
   VkDescriptorImageInfo   image_infos[VK_DESC_BATCH_MAX_IMAGES];
   unsigned write_count;
   unsigned buffer_count;
   unsigned image_count;
};

/* The pipeline state a menu effect is made from */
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

#define VK_EFFECTS_MAX 16

/* A menu effect's pipelines, made from its desc: [0] under
 * render_pass, [1] under sdr_render_pass. Made when installed and
 * whenever the render passes are made again. */
struct vk_effect
{
   const gfx_display_effect_desc_t *desc;
   VkPipeline pipe[2];
   /* Which of pipe[] were asked for since the passes were made */
   uint8_t tried;
};

#ifdef HAVE_VIDEO_WINDOWS
enum vk_window_flags
{
   /* output holds a surface: made, or being let go of */
   VK_WINDOW_FLAG_OUTPUT   = (1 << 0),
   /* the output goes, for a new surface; the window stays */
   VK_WINDOW_FLAG_DROP     = (1 << 1),
   /* the window goes, once its output has */
   VK_WINDOW_FLAG_CLOSE    = (1 << 2),
   /* this frame: an image free, the views' chains picked */
   VK_WINDOW_FLAG_PREPARED = (1 << 3),
   /* this frame: drawn, presented after the submission */
   VK_WINDOW_FLAG_DRAWN    = (1 << 4),
   /* this frame: its screens are drawn too */
   VK_WINDOW_FLAG_SCREENS  = (1 << 5),
   /* this frame: made, shown and its output kept, an image free or
    * not; the UI drawn there needs no fallback */
   VK_WINDOW_FLAG_UP       = (1 << 6),
   /* this frame, under HDR output: its screens' chains draw their final
    * passes straight into its SDR swapchain */
   VK_WINDOW_FLAG_CHAINS      = (1 << 7),
   /* this frame: its screens compose a layer stack */
   VK_WINDOW_FLAG_STACK       = (1 << 8),
   /* this frame: its stack composes into win->hdr (RGBA8 UNORM) */
   VK_WINDOW_FLAG_STACK_UNORM = (1 << 9)
};

/* The HDR pass for one output format: the pass its framebuffers are
 * made for, a LOAD twin of it, and its pipelines against them */
struct vk_hdr_handles
{
   VkRenderPass clear, keep;
   VkPipeline hdr_opaque, hdr, stock_rect_hdr;
};

/* A screen window: the context's record and the output drawn into it */
struct vk_window
{
   video_window_native_t native;
   vulkan_output_t output;
   /* Laid out in the slot it is published in, from its prepare to its
    * present */
   video_views_layout_t *layout;
   /* The views it draws this frame, each with its own chain */
   vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t picks;
   unsigned imaged;    /* image screens it draws through their chains */
   unsigned shaded_members; /* placements shaded into views.members[] */
   /* Its screens draw here first with HDR output, or where its own
    * output encodes, in the target the view chains are built for
    * (vulkan_window_image_target()) */
   struct vk_image hdr;
   video_views_target_t hdr_target;
   void *surface;      /* native.surface the output was made from */
   unsigned dims;      /* native.dims the output was made at */
   unsigned passes_freed; /* views.passes_freed the output was made at */
   unsigned hdr_wanted; /* the HDR mode the output is kept for */
   uint16_t flags;     /* VK_WINDOW_FLAG_* */
   uint8_t hdr_listed; /* output.hdr_listed, which a retire clears */
   bool hdr_fp16;      /* hdr was made in FP16 */
   bool hdr_unorm;     /* hdr was made in RGBA8 UNORM for stack compose */
   bool hdr_want_unorm; /* target request for vulkan_views_make() */
   /* Its output's HDR pass as this frame's prepare found it, for an
    * output in hdr_pass_format; VK_FORMAT_UNDEFINED for none */
   struct vk_hdr_handles hdr_pass;
   VkFormat hdr_pass_format;
};
#endif

#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
/* views.render_pass in a second output's or the headset's own format,
 * and alpha_premult made against it; for an output that encodes HDR,
 * made the first time it does, a LOAD twin and the HDR pass's pipelines */
struct vk_target_pass
{
   VkRenderPass pass;
   VkPipeline premult;
   /* stock_rect against it, and its twin at the blend constants' alpha;
    * VK_NULL_HANDLE when it could not be made */
   VkPipeline stock_rect;
   VkPipeline stock_rect_blend;
   VkFormat format;
   VkRenderPass keep;
   VkPipeline hdr_opaque, hdr;
   /* VK_NULL_HANDLE when it could not be made */
   VkPipeline stock_rect_hdr;
};


#define VK_VIEWS_TARGETS 4
#endif

/* Frame buffers lent to the threaded wrapper at once: what it takes
 * (VIDEO_THREAD_FRAME_MEM_DRIVER), the menu pool, and resize headroom. */
#define VK_FRAME_MEM_MAX 20

#define VK_VIEWS_SETUP_MAX (RETRO_VIDEO_VIEWS_MAX * 2 \
      + RETRO_VIDEO_SCREENS_MAX * 2 + 1)

enum vulkan_texture_support
{
   VULKAN_TEXTURE_SUPPORT_YUV420 = 1,
   VULKAN_TEXTURE_SUPPORT_SCRGB  = 2
};

typedef struct vk
{
#ifdef HAVE_PYROWAVE
   retro_atomic_int_t pyrowave_format;
   bool pyrowave_quiescing;
#endif
   retro_time_t presented_at;
   /* The frame the time vulkan_get_last_present_time() last gave is
    * of, 0 when its source does not say */
   uint32_t present_time_frame;
#if defined(_WIN32) && !defined(__WINRT__)
   /* The swapchain whose window's output was last asked whether it
    * flips a fullscreen window itself, and the one it said so for
    * (vulkan_present_immediate) */
   VkSwapchainKHR flips_asked;
   VkSwapchainKHR flips_for;
   /* and win32_d3dkmt_generation() as it was asked */
   unsigned flips_generation;
#endif
   vulkan_filter_chain_t *filter_chain;
   vulkan_filter_chain_t *filter_chain_default;
   /* Views: one chain per view for the preset, one for the stock
    * shader, and the preset they were made from. canvas holds both
    * eyes for a blend, ui the UI drawn once for both eyes. count is
    * what set_view_count last asked for; copied has a bit per view
    * whose image in frame last_index holds a copy. */
   struct
   {
      video_views_chains_t chains;
      /* Scaled views for an upscaled frame (&views.scaled), or NULL. */
      const video_views_map_t *map;
      video_views_map_t scaled;
      char preset[PATH_MAX_LENGTH];
      struct vk_image canvas;
      struct vk_image stack_canvas;
      struct vk_image ui;
      struct vk_image members[VIDEO_VIEWS_MAX_PLACEMENTS];
      video_views_target_t member_targets[VIDEO_VIEWS_MAX_PLACEMENTS];
      unsigned shaded_members;
      unsigned member_images;
      VkRenderPass render_pass;
      VkRenderPass ui_render_pass;
      VkRenderPass compose_pass;
      VkPipeline compose[4];
      VkPipeline compose_unorm[4];
      VkPipeline compose_stock;
      VkPipeline compose_inset;
      VkPipeline compose_fill;
      VkFormat ui_format;
      video_views_target_t canvas_target;
      video_views_target_t stack_target;
      video_views_target_t ui_target;
      video_views_ui_dims_t saved;
      unsigned last_index;
      unsigned copied;
      /* While stock views draw straight into an HDR swapchain, or an
       * image screen into a target holding encoded values, hdr_stock: the
       * HDR pass mode plus one; 0 otherwise. hdr_stock_logged: the last
       * value the stock views logged. */
      unsigned hdr_stock;
      unsigned hdr_stock_logged;
      /* A screen window's direct encode: its display's paper white over
       * the HDR pass's, which is the main window's; 0 for the pass's */
      float hdr_stock_nits;
      /* While the main window's views and canvas draw into a target that
       * holds encoded values (a views preset that writes HDR): the HDR
       * pass mode an SDR picture is encoded with there, plus one; 0
       * otherwise */
      unsigned encoded;
      /* While views draw into a second output's or the headset's pass in
       * another format than the window's: that pass's stock_rect, its
       * blend twin and premult, each VK_NULL_HANDLE where it could not be
       * made; target is set then. stock_rect_hdr, made against its pass,
       * while stock views are encoded straight into a second output */
      VkPipeline stock_pipeline;
      VkPipeline blend_pipeline;
      VkPipeline fill_pipeline;
      bool target;
      /* VV_ALPHA's alpha below 255, which stock views are drawn at;
       * 0 draws them solid */
      unsigned alpha;
      /* Whether views may be drawn, for get_flags on the main thread.
       * Written only on the video thread, where HDR output and the
       * source format are settled. */
      retro_atomic_int_t allowed;
#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
      /* For second outputs and the headset in other formats than the
       * window's */
      struct vk_target_pass targets[VK_VIEWS_TARGETS];
      /* Bumped each time those and views.render_pass are freed */
      unsigned passes_freed;
#endif
      /* Whether a map is drawn whole: the last frame's, or with none
       * whether one would be. For get_flags on the main thread. */
      retro_atomic_int_t fallback;
      bool active;
      bool upscaled;
      /* Whether the frame's pass had it set, for the layer to leave it
       * as it found it */
      bool ui_outer_sdr;
      /* With HDR output the views draw into FP16 under sdr_render_pass
       * for the HDR game pass to encode, unless their preset writes the
       * output's encoding (vulkan_views_chain_target()). canvas_fp16:
       * what the canvas was made for. */
      bool fp16;
      bool canvas_fp16;
      bool on_unorm;
      bool compose_ready;
      bool compose_unorm_ready;
      bool compose_direct;
      bool compose_failed;
      unsigned compose_output_dims;
      bool scanlines_logged;
      /* The "Views' preset writes HDR" line was logged */
      bool preset_hdr_logged;
      /* Stock views have been drawn straight from the frame, and
       * presets' views read where they lie in it. */
      bool direct_seen;
      bool in_place_seen;
      bool written_seen;
      /* Screens' own chains built and not yet taken, and the wants */
      video_views_own_t own;
      /* Image screens: drawn with the stock quad though their chain is
       * held; whose chain's final pass ran this frame */
      unsigned image_stock;
      unsigned image_drawn;
      /* vulkan_frame()'s working data, with a separate slot for redraws
       * it calls recursively. setup_views uses -1 for the whole frame
       * and -2 - s for image screen s. */
      vulkan_filter_chain_t *view_chains[2][RETRO_VIDEO_VIEWS_MAX];
      video_views_rect_t view_rects[2][RETRO_VIDEO_VIEWS_MAX];
      video_views_picks_t picks[2];
      vulkan_filter_chain_t *image_chains[2][RETRO_VIDEO_SCREENS_MAX];
      video_views_rect_t image_rects[2][RETRO_VIDEO_SCREENS_MAX];
      struct vk_texture direct_src[2];
      struct vk_texture deferred_src[2];
      vulkan_filter_chain_t *setup_chains[2][VK_VIEWS_SETUP_MAX];
      int setup_views[2][VK_VIEWS_SETUP_MAX];
   } views;
#ifdef HAVE_VIDEO_WINDOWS
   /* The screens' own windows (video_windows.h), by window id; [0],
    * the main window's, stays unused */
   struct
   {
      struct vk_window win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
      /* The views' mvp as the frame set it, and the frame's texture
       * where stock views draw straight from it */
      math_matrix_4x4 mvp;
      struct vk_texture *direct;
      /* The UI layers drawn in another window, in one image, only
       * while they cannot be drawn in that window's own pass */
      struct vk_image ui;
      video_views_target_t ui_target;
      /* This frame: the window the UI is still to go in, 0 for none */
      unsigned ui_window;
      /* While the UI is drawn off the swapchain: its target's size,
       * which display draws place against; 0 otherwise */
      unsigned ui_pass_dims;
      /* This frame: the layers drawn straight in ui_window's pass, 0
       * when the image goes there */
      unsigned ui_direct;
      const char *ui_msg;
      /* This frame: views an up window with no free image shows,
       * copied all the same for a later repeat */
      unsigned copy;
#ifdef VULKAN_HDR_SWAPCHAIN
      /* What video_driver_set_window_hdr_seen() was last told */
      bool hdr_seen;
#endif
      /* Their views have been drawn straight from the frame */
      bool direct_seen;
   } windows;
#endif
#ifdef HAVE_OPENXR
   /* Headset output: each slot's swapchain images, with a view and a
    * framebuffer per image and layer, and this frame's quads. Each view
    * and the whole frame have chains of their own, as views.chains and
    * views.stock are the window's, so every headset image is its chain's
    * first draw at the image's size. */
   struct
   {
      vulkan_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
      vulkan_filter_chain_t *stock[RETRO_VIDEO_VIEWS_MAX];
      /* The stock chains' form for a source larger than its image. */
      vulkan_filter_chain_t *shrink[RETRO_VIDEO_VIEWS_MAX];
      unsigned stock_nearest;  /* stock[i] samples nearest */
      vulkan_filter_chain_t *frame_chain;
      vulkan_filter_chain_t *frame_stock;
      vulkan_filter_chain_t *frame_shrink;
      /* Screens' own chains and image screens' chains of the headset's
       * own, read whole, kept while its last plan placed their views
       * and screens; chained: the screens they draw this frame */
      video_views_chains_t own;
      unsigned own_want_since[RETRO_VIDEO_VIEWS_MAX];
      unsigned image_want_since[RETRO_VIDEO_SCREENS_MAX];
      unsigned placed;
      unsigned images_placed;
      unsigned chained;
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
         bool drawn;      /* acquired and drawn; released after submit */
         bool released;   /* the runtime has had an image of it */
         /* Its image missed a new frame - the screen hidden, the
          * headset not drawn, no image free: 1, and 2 once a repeat
          * has tried to draw it, in frame stale_frame */
         unsigned char stale;
         uint64_t stale_frame;
         /* The plan its last image was drawn from, kept as it changes */
         video_xr_slot_t plan;
         video_xr_inset_t insets[RETRO_VIDEO_VIEWS_MAX];
         unsigned num_insets;
         /* stock_insets, nearest and preset generations as it was drawn */
         unsigned stock;
         unsigned nearest;
         const void *main_chain;
         uint32_t preset_gen[RETRO_VIDEO_SCREENS_MAX][2];
      } slots[OPENXR_MAX_SLOTS];
      video_xr_quad_set_t set;
      /* The screens the stock chains draw: an inset of one below 255 is
       * drawn from its view's copy, as the window draws a stock view */
      unsigned stock_insets;
      unsigned nearest;   /* screens sampled nearest */
      math_matrix_4x4 mvp;
      /* What the pick was made for: the window's format and HDR output */
      VkFormat window_format;
      bool window_hdr;
      VkFormat format;
      bool mutable_format;
      /* The format the chains and image views draw in, and the render
       * pass for it; VK_NULL_HANDLE until a pick */
      VkFormat view_format;
      VkRenderPass render_pass;
      bool hdr_warned;
      bool recenter_seen;
      /* A shrinking chain could not be made: the stock one draws. */
      bool shrink_failed;
      unsigned recenter;   /* the request count last seen */
      /* The headset paces frames, so the window presents without
       * waiting; window_interval is what set_nonblock_state asked. */
      bool paced;
      int window_interval;
      /* The UI's size the last frame the window drew: only those draw
       * the UI, so the others keep showing the last. */
      unsigned ui_dims;
      /* The tracked eyes' size in their images, and whether the headset
       * was given a projection to show. */
      unsigned proj_dims;
      bool proj_shown;
   } xr;
#endif
   vulkan_context_t *context;
#ifdef HAVE_RECORD_VULKAN
   record_vulkan_device_t record_device;
#endif
   void *ctx_data;
   const gfx_ctx_driver_t *ctx_driver;
   struct vk_per_frame *chain;
   struct vk_image *backbuffer;
#ifdef VULKAN_HDR_SWAPCHAIN
   VkRenderPass readback_render_pass;
   struct vk_image offscreen_buffer;
   /* the size offscreen_buffer and readback_image were made at */
   unsigned hdr_buffers_dims;
   /* Copy of the last presented backbuffer, taken at the end of a
    * frame() that asked for it (retain_output), sized to the swapchain
    * it was copied from. Lives in TRANSFER_SRC_OPTIMAL between uses. */
   struct vk_image retained;
   /* In VIDEO_SCALE_PACK's layout. */
   unsigned retained_dims;
   /* What the frame that filled 'retained' put on screen: light
    * presents of it, then dark ones. present_last() replays that. */
   unsigned retained_light;
   unsigned retained_dark;
   struct vk_image readback_image;
#endif /* VULKAN_HDR_SWAPCHAIN */

   /* The output size, the streaming texture's size and the viewport
    * the last frame went out at, each in VIDEO_SCALE_PACK's layout. */
   unsigned video_dims;
   unsigned tex_dims;
   unsigned out_vp_dims;
   float rotation_cos, rotation_sin;
   unsigned rotation_raw;
   /* The main window's HDR mode, latched at init for the chain builds
    * on the video thread; a mode the swapchain serves as made is taken
    * live and leaves this at the init's. */
   unsigned hdr_mode_latched;
   /* The HDR mode last asked of the swapchain: made, or made again, for
    * it, or serving it as made. */
   unsigned hdr_mode_asked;
   /* The scanlines/subpixel pokes only pushed into the live chains;
    * a chain rebuilt on swapchain recreate re-read live settings for
    * them (and forgot nothing only by that accident). Latched here
    * by the pokes - blocking commands - and consumed by the rebuild
    * along with hdr_mode_latched and the ubo_values latches. */
   float    hdr_scanlines_latched;
   unsigned hdr_subpixel_latched;
   unsigned num_swapchain_images;
   unsigned num_frame_resources;
   unsigned last_valid_index;
   /* The software frame the texture at last_valid_index holds: a
    * redraw of it is drawn from there, not uploaded again. */
   struct
   {
      video_frame_held_t held;
      VkFormat    fmt;
   } upload;
   /* Format and HDR state of retained renderer resources. */
   VkFormat built_format;
   uint32_t built_hdr_flags;
   /* built_hdr_flags' HDR output, for get_flags() on the main thread
    * (atomic: the video thread rebuilds) */
   retro_atomic_int_t built_hdr_output;
   retro_atomic_int_t texture_format_support;
   VkPhysicalDevice mask_gpu;
   bool mask_supported;
   bool     built;

   video_info_t video;

   VkFormat tex_fmt;
   /* Component swizzle for the source-frame texture view. Identity for the
    * 8-bit formats; a red<->blue swap when tex_fmt is the A2B10G10R10 10-bit
    * fallback (see vulkan_pick_10bit_sampled_format). */
   VkComponentMapping tex_swizzle;
   math_matrix_4x4 mvp, mvp_no_rot, mvp_menu; /* float alignment */
   /* Dynamic state for command recording. gfx_display_vk_draw()
    * rewrites this for every element it draws, so after a menu or
    * widget pass it holds the last quad, not the video viewport. */
   VkViewport vk_vp;
   /* The viewport the emulated frame is presented in. Written only by
    * vulkan_set_viewport(), never by a draw call, so it stays valid for
    * everything that outlives command recording -- in particular the
    * slang filter chain, whose SCALE_VIEWPORT passes size their
    * framebuffers from it. */
   VkViewport video_vp;
   VkRenderPass render_pass;
   VkRenderPass sdr_render_pass;
   VkRenderPass keep_render_pass;
   struct video_viewport vp;
   float translate_x;
   float translate_y;
   struct vk_per_frame swapchain[VULKAN_MAX_SWAPCHAIN_IMAGES];
   struct vk_image backbuffers[VULKAN_MAX_SWAPCHAIN_IMAGES];
   struct vk_texture default_texture;

   /* Currently active command buffer. */
   VkCommandBuffer cmd;
   /* Submission scratch for the frame and its recursive redraws. */
   struct
   {
      VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
      VkSemaphore signal_sems[2 + RETRO_VIDEO_VIEWS_MAX];
      VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   } submit_scratch[2];
   /* Staging pool for doing buffer transfers on GPU. */
   VkCommandPool staging_pool;

   struct
   {
#if defined(HAVE_THREADS) && defined(VK_EXT_external_memory_host) && defined(RETRO_ATOMIC_LOCK_FREE)
#define VK_RECORD_HOST
      PFN_vkGetMemoryHostPointerPropertiesEXT host_query;
      size_t host_alignment;
      bool host_checked;
#endif
      /* A GPU recording's copies, apart from the swapchain's frames: a
       * new swapchain counts those from the start again */
      struct
      {
         struct vk_texture staging;
#ifdef VK_RECORD_HOST
         struct vk_record_host *host;
#endif
         /* The extent the copy was made at, packed. */
         unsigned dims;
         VkFormat format;
         /* The frame whose fence says it is there, until it is known */
         unsigned frame;
         bool busy;
      } record[RECORD_RING_SLOTS];
      record_ring_t ring;
      unsigned record_dims;
      struct vk_texture staging[VULKAN_MAX_SWAPCHAIN_IMAGES];
      /* Extent actually copied by the last vulkan_readback(). May be
       * smaller than the staging texture when the copy region had to be
       * clamped; the remainder of the staging buffer is never written. */
      unsigned copied_dims;
   } readback;

   struct
   {
      struct vk_texture *images;
      struct vk_vertex *vertex;
      unsigned count;
      /* images are copies of the overlay pack's textures
       * (load_textures): drawn from, never destroyed here. */
      bool borrowed;
      /* What a batch of overlays is staged into before it is written and
       * drawn. Here rather than on the stack of the function that fills
       * it: the batch alone is better than four kilobytes, and a frame
       * that size is past what this tree allows. Overlays are drawn
       * from the thread that draws, one batch at a time. */
      VkDescriptorSet            sets[16];
      struct vk_descriptor_batch batch;
   } overlay;

   struct
   {
      VkPipeline alpha_blend;
      VkPipeline xmb_font;
      VkPipeline font;
      VkPipeline rgb565_to_rgba8888;
      VkPipeline yuv420_to_rgba8888;
      VkPipeline yuv_image_to_rgba8888;
      VkPipeline yuv_atlas_to_rgba8888;
      VkPipeline yuv420_to_rgba16f;
      VkPipeline yuv_image_to_rgba16f;
#if defined(_WIN32) && !defined(__WINRT__)
      VkPipeline yuv_packed_to_rgba8888;
      VkPipeline yuv_packed_to_rgba16f;
#endif
      VkPipeline stereo_anaglyph;
      VkPipeline stereo_interlaced;
      VkPipeline stock_rect;
      VkPipeline stock_rect_blend; /* at the blend constants' alpha */
      VkPipeline alpha_premult;
#ifdef VULKAN_HDR_SWAPCHAIN
      VkPipeline hdr; /* UI composition preserves source alpha. */
      VkPipeline hdr_opaque; /* Game RGB is opaque, as in SDR. */
      /* Stock views straight into the swapchain, encoded */
      VkPipeline stock_rect_hdr;
      VkPipeline hdr_to_sdr; /* for readback */
      VkPipeline alpha_blend_sdr; /* for SDR offscreen compositing */
      VkPipeline xmb_font_sdr;
      VkPipeline font_sdr;        /* for SDR offscreen compositing */
      /* The views' pipelines under sdr_render_pass */
      VkPipeline stereo_anaglyph_sdr;
      VkPipeline stereo_interlaced_sdr;
      VkPipeline stock_rect_sdr;
      VkPipeline stock_rect_sdr_blend;
      VkPipeline stock_rect_hdr_sdr;
      VkPipeline alpha_premult_sdr;
#endif /* VULKAN_HDR_SWAPCHAIN */
      VkDescriptorSetLayout set_layout;
      VkPipelineLayout layout;
      VkPipelineCache cache;
      /* Bytes of cache data last read from or written to disk, so an
       * unchanged cache is not written again on deinit */
      size_t cache_disk_size;
   } pipelines;

   struct
   {
      /* Layout: every menu draw uses a triangle-strip topology, so this
       * driver only keeps STRIP variants:
       *   [0] alpha_blend, no blend
       *   [1] alpha_blend, blend
       *   [2] XMB icon plastic
       * All entries are TRIANGLE_STRIP topology. */
      VkPipeline pipelines[3];
#ifdef VULKAN_HDR_SWAPCHAIN
      VkPipeline pipelines_sdr[3]; /* SDR offscreen variants, same layout */
      /* The HDR UI layer's blended strip for an RGBA16F texture, linear
       * scRGB: alpha_blend_linear.frag, under sdr_render_pass */
      VkPipeline pipeline_linear_sdr;
#endif
      /* The state the menu effects are made with: [0] for
       * render_pass, [1] for sdr_render_pass */
      struct vk_effect_template effect_tpl[2];
      struct vk_effect effects[VK_EFFECTS_MAX];
      float effect_params[4];
      unsigned effect_count;
      /* gfx_display meshes: [0] triangle list, [1] strip, blended */
      VkPipeline mesh_pipelines[2];
      VkPipeline music_pipeline;
#ifdef VULKAN_HDR_SWAPCHAIN
      VkPipeline mesh_pipelines_sdr[2];
      VkPipeline music_pipeline_sdr;
#endif
      struct vk_texture blank_texture;
   } display;
   struct
   {
      const struct vk_image *target;
      struct vk_image images[2];
      VkPipeline pipelines[2][2];
      VkRenderPass keep_sdr_pass;
      VkRect2D scissor;
      VkFormat format;
      unsigned dims;
      unsigned passes;
      menu_bloom_pass_t plan[MENU_BLOOM_PASSES];
      /* Whether the GPU can blend and filter RGBA16F targets:
       * 0 not asked yet, 1 no, 2 yes. Asked once, not per frame. */
      uint8_t float_target;
      bool active;
      bool use_scissor;
      bool failed;
   } bloom;

   /* The menu's backdrop blur: the drawn rect halved into images[2],
    * blurred down into images[1], blurred between [1] and [0] at a
    * quarter of the rect, and laid back over it. */
   struct
   {
      struct vk_image images[3];
      /* The blurred image faded over the rect and dimmed with it, by
       * the blend constants: [0] under render_pass, [1] under
       * sdr_render_pass */
      VkPipeline mix[2];
      VkFormat format;
      unsigned dims;
      bool failed;
   } blur;

   /* gfx_display meshes kept on the GPU, by mesh id: vertices, then
    * indices at index_offset. An entry not drawn for longer than a
    * frame can still be in flight is the first to give way. */
   struct
   {
      VkBuffer buffer;
      VkDeviceMemory memory;
      VkDeviceSize index_offset;
      uint64_t last_frame;
      uint32_t id;
   } meshes[8];
   uint64_t mesh_frame;

   /* Shared index buffer for quad rendering (fix #8).
    * Contains repeating [0,1,2,2,1,3] patterns so quads
    * can be drawn with 4 vertices instead of 6, reducing
    * VBO bandwidth by 33% for text-heavy frames. */
   struct
   {
      VkBuffer buffer;               /* ptr alignment */
      VkDeviceMemory memory;         /* ptr alignment */
      unsigned num_quads;            /* max quads this IBO can index */
   } quad_ibo;

   /* Static vertex buffer for the per-pixel menu effects (snow,
    * bokeh, snowflake): the quad they shade over, baked once rather
    * than into the per-frame chain, and rebuilt only when the source
    * array or its size changes. The ribbons draw from the ribbon
    * mesh's own buffer (meshes). */
   struct
   {
      VkBuffer buffer;               /* ptr alignment */
      VkDeviceMemory memory;         /* ptr alignment */
      const float *src;              /* vertex array it was baked from */
      unsigned vertices;
      float head[4], tail[4];        /* first/last floats, to catch a rebuilt array at the same address */
   } effect_vbo;

#ifdef VULKAN_HDR_SWAPCHAIN
   struct
   {
      vulkan_hdr_uniform_t ubo_values;
      float                menu_nits;
      float                max_output_nits;
      float                min_output_nits;
      float                max_cll;
      float                max_fall;
   } hdr;
#endif /* VULKAN_HDR_SWAPCHAIN */

   struct
   {
      struct vk_texture textures[VULKAN_MAX_SWAPCHAIN_IMAGES];
      struct vk_texture textures_optimal[VULKAN_MAX_SWAPCHAIN_IMAGES];
      struct vk_texture upload_tex;
      void *loan;
      unsigned upload;
      unsigned loan_dims;
      unsigned loan_index;
      unsigned last_index;
      float alpha;
      bool loan_rgb32;
      bool dirty[VULKAN_MAX_SWAPCHAIN_IMAGES];
   } menu;

   struct
   {
      VkSampler linear;
      VkSampler nearest;
      VkSampler mipmap_nearest;
      VkSampler mipmap_linear;
   } samplers;

   struct
   {
      const struct retro_vulkan_image *image;
      VkPipelineStageFlags *wait_dst_stages;
      VkCommandBuffer *cmd;
      VkSemaphore *semaphores;
      VkSemaphore signal_semaphore; /* ptr alignment */

      /* The interface the core is handed, and the handle in it,
       * are not here: see vulkan_hw_iface. */

      unsigned capacity_cmd;
      unsigned capacity_semaphores; /* of semaphores and wait_dst_stages */
      unsigned last_dims;
      uint32_t num_semaphores;
      uint32_t num_cmd;
      uint32_t src_queue_family;

   } hw;

#ifdef HAVE_TEMPORAL_UPSCALER
   /* The temporal upscaler's session on this device, up while a
    * hardware core runs with the setting on; its output of the last
    * frame it took, which a repeated frame shows again. */
   vulkan_upscaler_t *ngx;
   vulkan_upscaler_image_t ngx_out;
   unsigned ngx_in_dims;
#endif

   /* Textures released through vulkan_unload_texture, kept alive
    * until enough frames have been submitted that neither the GPU
    * nor a concurrently recorded or observed reference can still
    * touch them. See vulkan_deferred_textures_tick(). Any thread
    * parks one by pushing it on deferred_textures_in; the list proper
    * belongs to the thread that records frames. */
   mpsc_stack_t deferred_textures_in;
   mpsc_stack_node_t *deferred_textures;

   /* One-shot staging command buffers submitted without a CPU wait
    * (texture and glyph atlas uploads), each released once its own
    * fence signals, plus the pool those fences return to. See
    * vulkan_deferred_cmds_tick(). */
   struct vk_deferred_cmd *deferred_cmds;
   /* The batch open for recording, until the frame submits it */
   struct vk_deferred_cmd *upload_batch;
   struct vk_deferred_fence *deferred_fences;
   /* The fence an upload is waited on when it has to be finished
    * before returning (no node or no fence of its own to defer it
    * with). One is enough: the wait is synchronous, on the thread that
    * records frames. */
   VkFence sync_fence;
   /* Textures updated in place (vulkan_update_texture): the staging
    * pair and fences each one streams through. Frame-recording thread
    * only, like the two lists above. */
   struct vk_stream_state *stream_states;
   uint64_t media_submit_serial;
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   vulkan_android_queue_t android_submissions;
   struct vk_texture *android_textures;
   unsigned android_device_support;
#endif
#ifdef HAVE_VAAPI
   struct vk_texture *vaapi_textures;
   vulkan_android_queue_t vaapi_submissions;
#endif
   gfx_media_history_t media_history[2];
   uintptr_t media_history_texture[2];
   uintptr_t media_last_texture;
   vulkan_filter_chain_t *media_shader_chain[2];
   vulkan_filter_chain_t *media_planar_chain[2];
   bool media_planar_tried[2];
   bool media_shader_tried[2]; /* built, or failed, for views.preset */
   uint64_t media_shader_frame;
   bool media_shader_enabled;
   uintptr_t movie_texture;
   bool movie_pending;
   bool movie_cpu;      /* movie_texture holds frames from memory */
   /* The threaded wrapper's frame buffers (frame_mem_alloc): mapped
    * host buffers a frame is copied out of on the GPU, never by the
    * CPU. index is the frame fence the last copy out of one was
    * submitted under, -2 while a menu copy is pending, -1 when retired. Frame-
    * recording thread only. */
   struct vk_frame_mem
   {
      struct vk_texture tex;
      int index;
      bool menu;
   } frame_mem[VK_FRAME_MEM_MAX];

   struct
   {
      uint64_t dirty;
      VkPipeline pipeline; /* ptr alignment */
      VkImageView view;    /* ptr alignment */
      VkSampler sampler;   /* ptr alignment */
      math_matrix_4x4 mvp;
      VkRect2D scissor;    /* int32_t alignment */
   } tracker;
   uint32_t flags;
} vk_t;

#ifdef HAVE_VAAPI
#include "vulkan_vaapi_backend.h"
#ifdef HAVE_RVP9
#include "vulkan_vaapi_vp9_backend.h"
#endif
#ifdef HAVE_RAV1
#include "vulkan_vaapi_av1_backend.h"
#endif
#endif

#if defined(ANDROID) && defined(HAVE_THREADS) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
#include "vulkan_android_backend.h"
#endif

typedef struct
{
   vk_t *vk;
   void *font_data;
   struct font_atlas *atlas;
   const font_renderer_driver_t *font_driver;
   struct vk_vertex *pv;
   /* Glyph quads gathered while a raster block is bound, drawn as one
    * batch by vulkan_font_flush_block(). */
   struct vk_vertex *acc;
   video_font_raster_block_t *block;
   struct vk_texture texture;
   struct vk_texture texture_optimal;
   struct vk_buffer_range range;
   unsigned vertices;
   unsigned acc_count;
   unsigned acc_cap;

   /* The staging texture's regions not yet sent to the sampled one:
    * each its corners, the second exclusive, in VIDEO_SCALE_PACK's
    * layout (font_dirty_rects_add() keeps them) */
   unsigned dirty_rect[FONT_ATLAS_DIRTY_MAX][2];
   unsigned dirty_rects;

   bool needs_update;
} vulkan_raster_t;

#ifdef VULKAN_DEBUG_TEXTURE_ALLOC
static VkImage vk_images[4 * 1024];
static unsigned vk_count;
static unsigned track_seq;
#endif

/*
 * VULKAN COMMON
 */


static enum video_texture_update vulkan_import_movie_frame(void *data,
      const video_frame_import_t *f);
static enum video_texture_update vulkan_update_texture_internal(vk_t *vk,
      uintptr_t texture, const struct texture_image *image);

#ifdef VULKAN_DEBUG_TEXTURE_ALLOC
static void vulkan_track_alloc(VkImage image)
{
   vk_images[vk_count++] = image;
   RARCH_DBG("[Vulkan] Alloc %llu (%u).\n",
         (unsigned long long)image, track_seq);
   track_seq++;
}

static void vulkan_track_dealloc(VkImage image)
{
   unsigned i;
   for (i = 0; i < vk_count; i++)
   {
      if (image == vk_images[i])
      {
         vk_count--;
         memmove(vk_images + i, vk_images + 1 + i,
               sizeof(VkImage) * (vk_count - i));
         return;
      }
   }
   retro_assert(0 && "Couldn't find VkImage in dealloc!");
}
#endif

static INLINE unsigned vulkan_format_to_bpp(VkFormat format)
{
   switch (format)
   {
      case VK_FORMAT_R16G16B16A16_SFLOAT:
         return 8;
      case VK_FORMAT_R8G8B8A8_UNORM:
      case VK_FORMAT_B8G8R8A8_UNORM:
      case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
      case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
         return 4;
      case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
      case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
      case VK_FORMAT_R5G6B5_UNORM_PACK16:
         return 2;
      case VK_FORMAT_R16_UNORM:
         return 2;
      case VK_FORMAT_R8_UNORM:
         return 1;
      default: /* Unknown format */
         break;
   }

   return 0;
}

static unsigned vulkan_num_miplevels(unsigned width, unsigned height)
{
   unsigned size   = MAX(width, height);
   unsigned levels = 0;
   while (size)
   {
      levels++;
      size >>= 1;
   }
   return levels;
}

static struct vk_buffer vulkan_create_buffer(
      const struct vulkan_context *context,
      size_t len, VkBufferUsageFlags usage)
{
   VkResult res;
   struct vk_buffer buffer;
   VkMemoryRequirements mem_reqs;
   VkBufferCreateInfo info;
   VkMemoryAllocateInfo alloc;

   memset(&buffer, 0, sizeof(buffer));

   info.sType                 = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.pNext                 = NULL;
   info.flags                 = 0;
   info.size                  = len;
   info.usage                 = usage;
   info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   info.queueFamilyIndexCount = 0;
   info.pQueueFamilyIndices   = NULL;
   res = vkCreateBuffer(context->device, &info, NULL, &buffer.buffer);
   if (res != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to create buffer (VkResult: %d).\n", res);
      return buffer;
   }
   vulkan_debug_mark_buffer(context->device, buffer.buffer);

   vkGetBufferMemoryRequirements(context->device, buffer.buffer, &mem_reqs);

   alloc.sType                = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext                = NULL;
   alloc.allocationSize       = mem_reqs.size;
   if (usage == VK_BUFFER_USAGE_TRANSFER_SRC_BIT)
   {
      /* Short-lived staging writes need no device-local BAR allocation. */
      const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                       | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
            &context->memory_properties, mem_reqs.memoryTypeBits,
            host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, host);
      if ((context->memory_properties.memoryTypes[alloc.memoryTypeIndex].propertyFlags
               & host) != host)
      {
         vkDestroyBuffer(context->device, buffer.buffer, NULL);
         memset(&buffer, 0, sizeof(buffer));
         return buffer;
      }
      res = vkAllocateMemory(context->device, &alloc, NULL, &buffer.memory);
   }
   else
   {
      alloc.memoryTypeIndex = vulkan_find_memory_type(
            &context->memory_properties, mem_reqs.memoryTypeBits,
              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
            | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
      res = vulkan_allocate_cpu_write_memory(context->device,
            &context->memory_properties, mem_reqs.memoryTypeBits,
            &alloc, &buffer.memory);
   }
   if (res != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to allocate buffer memory (VkResult: %d).\n", res);
      vkDestroyBuffer(context->device, buffer.buffer, NULL);
      memset(&buffer, 0, sizeof(buffer));
      return buffer;
   }
   vulkan_debug_mark_memory(context->device, buffer.memory);
   if (vkBindBufferMemory(context->device, buffer.buffer, buffer.memory, 0) != VK_SUCCESS)
   {
      vkDestroyBuffer(context->device, buffer.buffer, NULL);
      vkFreeMemory(context->device, buffer.memory, NULL);
      memset(&buffer, 0, sizeof(buffer));
      return buffer;
   }

   buffer.size                = len;

   res = vkMapMemory(context->device,
         buffer.memory, 0, buffer.size, 0, &buffer.mapped);
   if (res != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to map buffer memory (VkResult: %d).\n", res);
      buffer.mapped = NULL;
   }
   return buffer;
}

static void vulkan_destroy_buffer(VkDevice device, struct vk_buffer *buffer);

static struct vk_buffer_node *vulkan_buffer_chain_alloc_node(
      const struct vulkan_context *context,
      size_t len, VkBufferUsageFlags usage)
{
   struct vk_buffer_node *node = (struct vk_buffer_node*)
      malloc(sizeof(*node));
   if (!node)
      return NULL;
   node->buffer = vulkan_create_buffer(
         context, len, usage);
   /* A buffer that could not be created or mapped has nothing to
    * suballocate from, so do not hand it to the chain. */
   if (!node->buffer.mapped)
   {
      vulkan_destroy_buffer(context->device, &node->buffer);
      free(node);
      return NULL;
   }
   node->next   = NULL;
   return node;
}

static bool vulkan_buffer_chain_suballoc(struct vk_buffer_chain *chain,
      size_t len, struct vk_buffer_range *range)
{
   VkDeviceSize next_offset = chain->offset + len;
   if (next_offset <= chain->current->buffer.size)
   {
      range->data   = (uint8_t*)chain->current->buffer.mapped + chain->offset;
      range->buffer = chain->current->buffer.buffer;
      range->offset = chain->offset;
      chain->offset = (next_offset + chain->alignment - 1)
         & ~(chain->alignment - 1);
      return true;
   }
   return false;
}


static bool vulkan_buffer_chain_alloc(const struct vulkan_context *context,
      struct vk_buffer_chain *chain,
      size_t len, struct vk_buffer_range *range)
{
   if (!chain->head)
   {
      if (!(chain->head = vulkan_buffer_chain_alloc_node(context,
            chain->block_size, chain->usage)))
         return false;

      chain->current = chain->head;
      chain->offset  = 0;
   }

   if (!vulkan_buffer_chain_suballoc(chain, len, range))
   {
      /* We've exhausted the current chain, traverse list until we
       * can find a block we can use. Usually, we just step once. */
      while (chain->current->next)
      {
         chain->current = chain->current->next;
         chain->offset  = 0;
         if (vulkan_buffer_chain_suballoc(chain, len, range))
            return true;
      }

      /* We have to allocate a new node, might allocate larger
       * buffer here than block_size in case we have
       * a very large allocation. */
      if (!(chain->current->next = vulkan_buffer_chain_alloc_node(
                  context, MAX(len, chain->block_size), chain->usage)))
         return false;

      chain->current = chain->current->next;
      chain->offset  = 0;
      return vulkan_buffer_chain_suballoc(chain, len, range);
   }
   return true;
}

static void vulkan_write_quad_descriptors(
      VkDevice device,
      VkDescriptorSet set,
      VkBuffer buffer,
      VkDeviceSize offset,
      VkDeviceSize range,
      const struct vk_texture *texture,
      VkSampler sampler)
{
   VkWriteDescriptorSet writes[2];
   VkDescriptorBufferInfo buffer_info;
   VkDescriptorImageInfo image_info;
   uint32_t write_count                = 1;

   buffer_info.buffer                  = buffer;
   buffer_info.offset                  = offset;
   buffer_info.range                   = range;

   writes[0].sType                     = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   writes[0].pNext                     = NULL;
   writes[0].dstSet                    = set;
   writes[0].dstBinding                = 0;
   writes[0].dstArrayElement           = 0;
   writes[0].descriptorCount           = 1;
   writes[0].descriptorType            = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   writes[0].pImageInfo                = NULL;
   writes[0].pBufferInfo               = &buffer_info;
   writes[0].pTexelBufferView          = NULL;

   if (texture)
   {
      image_info.sampler               = sampler;
      image_info.imageView             = texture->view;
      image_info.imageLayout           = texture->layout;

      writes[1].sType                  = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].pNext                  = NULL;
      writes[1].dstSet                 = set;
      writes[1].dstBinding             = 1;
      writes[1].dstArrayElement        = 0;
      writes[1].descriptorCount        = 1;
      writes[1].descriptorType         = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[1].pImageInfo             = &image_info;
      writes[1].pBufferInfo            = NULL;
      writes[1].pTexelBufferView       = NULL;
      write_count                      = 2;
   }

   vkUpdateDescriptorSets(device, write_count, writes, 0, NULL);
}

/* Batched descriptor write infrastructure.
 * Instead of calling vkUpdateDescriptorSets per draw, callers can
 * stage writes into a batch and flush once. This reduces Vulkan
 * driver overhead when issuing many draws with different descriptors
 * (e.g. overlay rendering, menu display draws). */

#ifdef HAVE_OVERLAY
static INLINE void vulkan_descriptor_batch_init(
      struct vk_descriptor_batch *batch)
{
   batch->write_count  = 0;
   batch->buffer_count = 0;
   batch->image_count  = 0;
}

/* Stage descriptor writes for one draw call into the batch.
 * Returns false if the batch is full and needs flushing first. */
static bool vulkan_descriptor_batch_add(
      struct vk_descriptor_batch *batch,
      VkDescriptorSet set,
      VkBuffer buffer,
      VkDeviceSize offset,
      VkDeviceSize range,
      const struct vk_texture *texture,
      VkSampler sampler)
{
   unsigned writes_needed = texture ? 2 : 1;
   unsigned bufs_needed   = 1;
   unsigned imgs_needed   = texture ? 1 : 0;
   VkDescriptorBufferInfo *buf_info;
   VkDescriptorImageInfo  *img_info;

   if (     batch->write_count  + writes_needed > VK_DESC_BATCH_MAX_WRITES
         || batch->buffer_count + bufs_needed   > VK_DESC_BATCH_MAX_BUFFERS
         || batch->image_count  + imgs_needed   > VK_DESC_BATCH_MAX_IMAGES)
      return false;

   buf_info                                 = &batch->buffer_infos[batch->buffer_count++];
   buf_info->buffer                         = buffer;
   buf_info->offset                         = offset;
   buf_info->range                          = range;

   {
      VkWriteDescriptorSet *w               = &batch->writes[batch->write_count++];
      w->sType                              = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w->pNext                              = NULL;
      w->dstSet                             = set;
      w->dstBinding                         = 0;
      w->dstArrayElement                    = 0;
      w->descriptorCount                    = 1;
      w->descriptorType                     = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      w->pImageInfo                         = NULL;
      w->pBufferInfo                        = buf_info;
      w->pTexelBufferView                   = NULL;
   }

   if (texture)
   {
      img_info                              = &batch->image_infos[batch->image_count++];
      img_info->sampler                     = sampler;
      img_info->imageView                   = texture->view;
      img_info->imageLayout                 = texture->layout;

      {
         VkWriteDescriptorSet *w            = &batch->writes[batch->write_count++];
         w->sType                           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
         w->pNext                           = NULL;
         w->dstSet                          = set;
         w->dstBinding                      = 1;
         w->dstArrayElement                 = 0;
         w->descriptorCount                 = 1;
         w->descriptorType                  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
         w->pImageInfo                      = img_info;
         w->pBufferInfo                     = NULL;
         w->pTexelBufferView                = NULL;
      }
   }

   return true;
}

static INLINE void vulkan_descriptor_batch_flush(
      VkDevice device,
      struct vk_descriptor_batch *batch)
{
   if (batch->write_count > 0)
   {
      vkUpdateDescriptorSets(device, batch->write_count,
            batch->writes, 0, NULL);
      batch->write_count  = 0;
      batch->buffer_count = 0;
      batch->image_count  = 0;
   }
}
#endif


static void vulkan_transition_texture(vk_t *vk, VkCommandBuffer cmd, struct vk_texture *texture)
{
   /* Transition to GENERAL layout for linear streamed textures.
    * We're using linear textures here, so only GENERAL layout is
    * supported. vulkan_create_texture() makes that move for every
    * streamed texture ahead of the frames, so this is reached only
    * for one it could not (no staging pool yet). Already in GENERAL
    * there is nothing to do: host writes made before the submission
    * are visible to it, and a barrier here would land inside the
    * render pass, where an image barrier on a sampled texture is
    * not allowed. */
   if (texture->layout != VK_IMAGE_LAYOUT_PREINITIALIZED)
      return;

   switch (texture->type)
   {
      case VULKAN_TEXTURE_STREAMED:
         VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, texture->image,
               texture->layout, VK_IMAGE_LAYOUT_GENERAL,
               VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_HOST_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
         break;

      default:
         retro_assert(0 && "Attempting to transition invalid texture type.\n");
         break;
   }
   texture->layout = VK_IMAGE_LAYOUT_GENERAL;
}

static struct vk_descriptor_pool *vulkan_alloc_descriptor_pool(
      VkDevice device,
      const struct vk_descriptor_manager *manager)
{
   unsigned i;
   VkDescriptorPoolCreateInfo pool_info;
   VkDescriptorSetAllocateInfo alloc_info;
   struct vk_descriptor_pool *pool =
      (struct vk_descriptor_pool*)malloc(sizeof(*pool));
   if (!pool)
      return NULL;

   pool_info.sType                 = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool_info.pNext                 = NULL;
   /* No per-set free, so no per-set allocator. */
   pool_info.flags                 = 0;
   pool_info.maxSets               = VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS;
   pool_info.poolSizeCount         = manager->num_sizes;
   pool_info.pPoolSizes            = manager->sizes;

   pool->pool                      = VK_NULL_HANDLE;
   for (i = 0; i < VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS; i++)
      pool->sets[i]                = VK_NULL_HANDLE;
   pool->next                      = NULL;

   if (vkCreateDescriptorPool(device, &pool_info, NULL, &pool->pool)
         != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to create descriptor pool.\n");
      free(pool);
      return NULL;
   }

   /* Just allocate all descriptor sets up front. */
   alloc_info.sType                = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   alloc_info.pNext                = NULL;
   alloc_info.descriptorPool       = pool->pool;
   alloc_info.descriptorSetCount   = 1;
   alloc_info.pSetLayouts          = &manager->set_layout;

   /* A partially populated block is unusable: the manager hands out
    * sets by index, so a VK_NULL_HANDLE hole would be written to and
    * bound as if it were live. Tear the whole block down instead. */
   for (i = 0; i < VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS; i++)
   {
      if (vkAllocateDescriptorSets(device, &alloc_info, &pool->sets[i])
            != VK_SUCCESS)
      {
         RARCH_ERR("[Vulkan] Failed to allocate descriptor set %u/%u.\n",
               i, (unsigned)VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS);
         vkDestroyDescriptorPool(device, pool->pool, NULL);
         free(pool);
         return NULL;
      }
   }

   return pool;
}


static VkDescriptorSet vulkan_descriptor_manager_alloc(
      VkDevice device, struct vk_descriptor_manager *manager)
{
   if (!manager->current)
      return VK_NULL_HANDLE;

   if (manager->count >= VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS)
   {
      if (!manager->current->next)
      {
         struct vk_descriptor_pool *block =
            vulkan_alloc_descriptor_pool(device, manager);
         /* Out of descriptor memory. Report the failure upwards so the
          * caller can drop the draw; handing back a stale or null set
          * leaves the driver writing through a dangling descriptor. */
         if (!block)
            return VK_NULL_HANDLE;
         manager->current->next = block;
      }

      manager->current = manager->current->next;
      manager->count   = 0;
   }
   return manager->current->sets[manager->count++];
}

/* Hands the sets the slot's last frame took back to their pools and
 * allocates them again, so no set this frame takes still names what an
 * earlier frame wrote into a binding it leaves alone. Only the blocks
 * that frame reached. A block whose sets can't be allocated again hands
 * out VK_NULL_HANDLE, which callers drop the draw on, and is tried again
 * at the next reset. */
static void vulkan_descriptor_manager_reset(
      VkDevice device, struct vk_descriptor_manager *manager)
{
   unsigned i;
   VkDescriptorSetAllocateInfo alloc_info;
   VkDescriptorSetLayout layouts[VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS];
   struct vk_descriptor_pool *node;
   struct vk_descriptor_pool *last = manager->current;

   if (!manager->head || (last == manager->head && !manager->count))
   {
      manager->current = manager->head;
      manager->count   = 0;
      return;
   }

   for (i = 0; i < VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS; i++)
      layouts[i]                 = manager->set_layout;
   alloc_info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   alloc_info.pNext              = NULL;
   alloc_info.descriptorSetCount = VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS;
   alloc_info.pSetLayouts        = layouts;

   for (node = manager->head; node; node = node->next)
   {
      vkResetDescriptorPool(device, node->pool, 0);
      alloc_info.descriptorPool  = node->pool;
      if (vkAllocateDescriptorSets(device, &alloc_info, node->sets)
            != VK_SUCCESS)
         for (i = 0; i < VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS; i++)
            node->sets[i]        = VK_NULL_HANDLE;
      if (node == last)
         break;
   }

   manager->current = manager->head;
   manager->count   = 0;
}

/* The VBO needs to be written to before calling this.
 * Use vulkan_buffer_chain_alloc. */
/* Everything a draw sets up before its vertices: the pipeline, the
 * dynamic state it invalidates, the UBO and the descriptor set. False
 * when the UBO or the set could not be had. */
static void vulkan_planar_materialize(struct vk_texture *texture);
static void vulkan_planar_atlas_free(VkDevice device, struct vk_texture *texture);
static struct vk_texture *vulkan_media_sample_texture(struct vk_texture *texture);
static void vulkan_media_read(void *owner);
static bool vulkan_media_pool_held(const struct vk_texture *texture);
static void vulkan_media_pool_free(vk_t *vk, struct vk_texture *texture);
static void vulkan_media_pool_destroy(VkDevice device, struct vk_texture *texture);

/* @lent: the call's uniforms, already written into the UBO chain by
 * the caller; NULL copies them from call->uniform */
static bool vulkan_draw_bind_lent(vk_t *vk,
      const struct vk_draw_triangles *call,
      const struct vk_buffer_range *lent)
{
   struct vk_texture *texture = vulkan_media_sample_texture(call->texture);
   if (texture && texture->media_version)
      vulkan_media_read(&texture->media_version->texture);
   if (texture && texture->image)
      vulkan_transition_texture(vk, vk->cmd, texture);

   if (call->pipeline != vk->tracker.pipeline)
   {
      VkRect2D sci;
      vkCmdBindPipeline(vk->cmd,
            VK_PIPELINE_BIND_POINT_GRAPHICS, call->pipeline);
      vk->tracker.pipeline = call->pipeline;

      /* Changing pipeline invalidates dynamic state. */
      vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;

      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         /* No scissor -> viewport */
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);

      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }
   else if (vk->tracker.dirty & VULKAN_DIRTY_DYNAMIC_BIT)
   {
      VkRect2D sci;
      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         /* No scissor -> viewport */
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);

      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }

   /* Upload descriptors */
   {
      VkDescriptorSet set;
      struct vk_buffer_range range;

      if (lent)
         range = *lent;
      else
      {
         if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
                  call->uniform_size, &range))
            return false;
         memcpy(range.data, call->uniform, call->uniform_size);
      }

      set = vulkan_descriptor_manager_alloc(
            vk->context->device,
            &vk->chain->descriptor_manager);
      if (set == VK_NULL_HANDLE)
         return false;

      vulkan_write_quad_descriptors(
            vk->context->device,
            set,
            range.buffer,
            range.offset,
            call->uniform_size,
            texture,
            call->sampler);

      vkCmdBindDescriptorSets(vk->cmd,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            vk->pipelines.layout, 0,
            1, &set, 0, NULL);

      vk->tracker.view    = VK_NULL_HANDLE;
      vk->tracker.sampler = VK_NULL_HANDLE;
      memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
   }

   return true;
}

static bool vulkan_draw_bind(vk_t *vk, const struct vk_draw_triangles *call)
{
   return vulkan_draw_bind_lent(vk, call, NULL);
}

static void vulkan_draw_triangles(vk_t *vk, const struct vk_draw_triangles *call,
      const struct vk_buffer_range *lent)
{
   if (!vulkan_draw_bind_lent(vk, call, lent))
      return;
   /* VBO is already uploaded. */
   vkCmdBindVertexBuffers(vk->cmd, 0, 1,
         &call->vbo->buffer, &call->vbo->offset);

   vkCmdDraw(vk->cmd, call->vertices, 1, 0, 0);
}


static void vulkan_destroy_texture(
      VkDevice device,
      struct vk_texture *tex)
{
   vulkan_planar_atlas_free(device, tex);
   if (tex->mapped && tex->memory)
      vkUnmapMemory(device, tex->memory);
   if (tex->history_view && tex->history_view != tex->view)
      vkDestroyImageView(device, tex->history_view, NULL);
   tex->history_view = VK_NULL_HANDLE;
   if (tex->view)
      vkDestroyImageView(device, tex->view, NULL);
   if (tex->image)
      vkDestroyImage(device, tex->image, NULL);
   if (tex->buffer)
      vkDestroyBuffer(device, tex->buffer, NULL);
   if (tex->memory && (!tex->mask_refs || !--*tex->mask_refs))
   {
      vkFreeMemory(device, tex->memory, NULL);
      free(tex->mask_refs);
   }
   tex->mask_refs = NULL;

#ifdef VULKAN_DEBUG_TEXTURE_ALLOC
   if (tex->image)
      vulkan_track_dealloc(tex->image);
#endif
   tex->type                          = VULKAN_TEXTURE_STREAMED;
   tex->flags                         = 0;
   tex->immutable                     = false;
   tex->media_owner                   = NULL;
   tex->media_pool                    = NULL;
   tex->media_version                 = NULL;
   tex->levels                        = 0;
   tex->history_refs                  = 0;
   tex->memory_type                   = 0;
   tex->dims                          = 0;
   tex->offset                        = 0;
   tex->stride                        = 0;
   tex->size                          = 0;
   tex->mapped                        = NULL;
   tex->image                         = VK_NULL_HANDLE;
   tex->view                          = VK_NULL_HANDLE;
   tex->memory                        = VK_NULL_HANDLE;
   tex->buffer                        = VK_NULL_HANDLE;
   tex->format                        = VK_FORMAT_UNDEFINED;
   tex->memory_size                   = 0;
   tex->layout                        = VK_IMAGE_LAYOUT_UNDEFINED;
}

/* Textures released through vulkan_unload_texture are parked here
 * instead of being destroyed immediately. Immediate destruction is
 * unsafe on two fronts: vkQueueWaitIdle only covers submitted work,
 * not command buffers still being recorded, and menu code running on
 * another thread can observe a texture handle for a short window
 * after the unload (the handle is zeroed by the caller only after
 * the unload returns). Keeping the texture alive for a full
 * swapchain cycle of subsequent submissions closes both windows.
 *
 * List discipline: no lock. The enqueue normally runs on the thread
 * that records frames (the threaded wrapper marshals unloads there),
 * but driver-reinit fallbacks can enqueue from the main thread while a
 * frame ticks the list. So parking a texture is a push onto
 * deferred_textures_in, an mpsc_stack, and the list the frames count
 * down is private to the thread that records them: each tick drains
 * everything pushed since the last and then walks a list nobody else
 * can reach.
 *
 * The link is in the texture (park, park_frames), so parking a texture
 * allocates nothing and cannot fail. */
#define VK_PARKED_TEXTURE(node) ((struct vk_texture*)((char*)(node) \
      - offsetof(struct vk_texture, park)))
static void vulkan_texture_retire(vk_t *vk, struct vk_texture *texture);

/* Any thread. The list owns the texture from here. */
static void vulkan_deferred_textures_push(vk_t *vk,
      struct vk_texture *texture)
{
   texture->park_frames = vk->context->num_swapchain_images + 1;
   mpsc_stack_push(&vk->deferred_textures_in, &texture->park);
}

/* The thread that records frames. Moves what was pushed since the
 * last call onto the private list. */
static void vulkan_deferred_textures_collect(vk_t *vk)
{
   mpsc_stack_node_t *node = mpsc_stack_drain(&vk->deferred_textures_in);
   while (node)
   {
      mpsc_stack_node_t *next = node->next;
      node->next              = vk->deferred_textures;
      vk->deferred_textures   = node;
      node                    = next;
   }
}

/* Retire textures whose deferral window has elapsed. Called once per
 * submitted frame. */
static void vulkan_deferred_textures_tick(vk_t *vk)
{
   mpsc_stack_node_t **cur;
   mpsc_stack_node_t *expired = NULL;

   vk->media_submit_serial++;
   vulkan_deferred_textures_collect(vk);
   cur = &vk->deferred_textures;
   while (*cur)
   {
      mpsc_stack_node_t *node    = *cur;
      struct vk_texture *texture = VK_PARKED_TEXTURE(node);
      if (vulkan_media_pool_held(texture))
      {
         texture->park_frames = vk->context->num_swapchain_images + 1;
         cur = &node->next;
         continue;
      }
      if (texture->park_frames > 1)
      {
         texture->park_frames--;
         cur        = &node->next;
      }
      else
      {
         *cur       = node->next;
         node->next = expired;
         expired    = node;
      }
   }

   while (expired)
   {
      mpsc_stack_node_t *next = expired->next;
      vulkan_texture_retire(vk, VK_PARKED_TEXTURE(expired));
      expired = next;
   }
}

/* Destroy unleased deferred textures at a queue-idle recording point. */
static void vulkan_deferred_textures_flush(vk_t *vk)
{
   mpsc_stack_node_t *node;

   vulkan_deferred_textures_collect(vk);
   node                  = vk->deferred_textures;
   vk->deferred_textures = NULL;

   while (node)
   {
      mpsc_stack_node_t *next = node->next;
      struct vk_texture *texture = VK_PARKED_TEXTURE(node);
      if (vulkan_media_pool_held(texture))
      {
         texture->park_frames = vk->context->num_swapchain_images + 1;
         node->next = vk->deferred_textures;
         vk->deferred_textures = node;
      }
      else
         vulkan_texture_retire(vk, texture);
      node = next;
   }
}

/* One-shot staging command buffers, each submitted with its own fence
 * and released once that fence has signalled. Nothing here depends on
 * the swapchain: an upload made before a swapchain exists, or across
 * a swapchain recreation, retires on its own completion like any
 * other. Queue submission order still places the upload ahead of the
 * frame being recorded, so the frame can consume the result. The
 * list and the fence pool are owned by the frame-recording thread:
 * enqueue, tick and flush all run there, which is also what keeps
 * the externally synchronised staging pool on one thread. */
struct vk_deferred_staging
{
   struct vk_texture tex;            /* uint64_t alignment; .memory
                                        is VK_NULL_HANDLE when unused */
   struct vk_deferred_staging *next;
   VkBuffer buffer;                  /* VK_NULL_HANDLE when unused */
   VkDeviceMemory memory;
};

/* The uploads and layout transitions recorded between two frames go
 * on one command buffer (vulkan_upload_batch_cmd), submitted once
 * ahead of the frame with one fence (vulkan_upload_batch_submit),
 * rather than a command buffer, a submit and a fence each. */
struct vk_deferred_cmd
{
   struct vk_buffer_chain uploads;
   struct vk_deferred_staging *staging;
   VkFence fence;
   struct vk_deferred_cmd *next;
   VkCommandBuffer cmd;
};

/* In-place update state for one texture, see vulkan_update_texture.
 * Two slots, each a mapped staging buffer and the command buffer that
 * copies it into the texture, both guarded by the fence that copy
 * signals; an update goes to a slot whose fence has signalled, and
 * when neither has, the frame is dropped rather than waited for. A
 * slot is re-recorded and resubmitted in place, so a streamed frame
 * allocates nothing. Created on the first update, destroyed with the
 * texture. */
#define VK_STREAM_SLOTS 2
#if defined(_WIN32) && !defined(__WINRT__)
#include "vulkan_win32_video.h"
#endif
#define VK_PLANAR_ATLAS_SLOTS 4
struct vk_planar_atlas_slot
{
   struct vk_texture texture;
   uint64_t readers, serial;
   uint64_t layout_serial; /* first GENERAL transition, until submitted */
   VkFence conversion;    /* borrowed from this texture's stream state */
};
struct vk_planar_atlas
{
   struct vk_planar_atlas_slot slots[VK_PLANAR_ATLAS_SLOTS];
   void *driver;
   unsigned current;
   unsigned flags;
   bool tried, ready, pending, resolving;
};

struct vk_stream_state
{
   struct vk_texture staging[VK_STREAM_SLOTS];
   struct vk_stream_state *next;
   struct vk_texture *texture;
   VkCommandBuffer cmd[VK_STREAM_SLOTS];
   VkFence fence[VK_STREAM_SLOTS];
#if defined(_WIN32) && !defined(__WINRT__)
   vk_win32_video_import_t win32_import[VK_STREAM_SLOTS][VK_WIN32_VIDEO_IMPORTS];
   unsigned win32_next[VK_STREAM_SLOTS];
#endif
   unsigned next_slot;
   /* Slots whose staging memory a producer writes itself
    * (vulkan_texture_lend): an update from elsewhere never uses them. */
   unsigned lent;
   /* A planar texture's: each slot's staging buffer holds a header and
    * the planes, which yuv420_to_rgba8888 reads through the slot's set
    * into the texture. VK_NULL_HANDLE for any other. */
   VkDescriptorPool pool;
   VkDescriptorSet set[VK_STREAM_SLOTS];
   VkImageView media_target[VK_STREAM_SLOTS];
   /* GPU-owned staging for copied imports, allocated on demand. */
   bool import;
};

/* Signalled fences go back here for the next upload. */
struct vk_deferred_fence
{
   struct vk_deferred_fence *next;
   VkFence fence;
};

static VkFence vulkan_deferred_fence_acquire(vk_t *vk)
{
   VkFence fence = VK_NULL_HANDLE;
   struct vk_deferred_fence *pool = vk->deferred_fences;
   if (pool)
   {
      vk->deferred_fences = pool->next;
      fence               = pool->fence;
      free(pool);
      vkResetFences(vk->context->device, 1, &fence);
   }
   else
   {
      VkFenceCreateInfo fence_info;
      fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fence_info.pNext = NULL;
      fence_info.flags = 0;
      if (vkCreateFence(vk->context->device,
               &fence_info, NULL, &fence) != VK_SUCCESS)
         fence = VK_NULL_HANDLE;
   }
   return fence;
}

static void vulkan_deferred_fence_recycle(vk_t *vk, VkFence fence)
{
   struct vk_deferred_fence *pool =
      (struct vk_deferred_fence*)malloc(sizeof(*pool));
   if (!pool)
   {
      vkDestroyFence(vk->context->device, fence, NULL);
      return;
   }
   pool->fence         = fence;
   pool->next          = vk->deferred_fences;
   vk->deferred_fences = pool;
}

static void vulkan_buffer_chain_free(
      VkDevice device,
      struct vk_buffer_chain *chain);

static void vulkan_deferred_cmd_release(vk_t *vk,
      struct vk_deferred_cmd *node)
{
   VkDevice device                   = vk->context->device;
   struct vk_deferred_staging *stage = node->staging;
   vkFreeCommandBuffers(device, vk->staging_pool, 1, &node->cmd);
   vulkan_buffer_chain_free(device, &node->uploads);
   while (stage)
   {
      struct vk_deferred_staging *next = stage->next;
      if (stage->tex.memory != VK_NULL_HANDLE)
         vulkan_destroy_texture(device, &stage->tex);
      if (stage->buffer != VK_NULL_HANDLE)
         vkDestroyBuffer(device, stage->buffer, NULL);
      if (stage->memory != VK_NULL_HANDLE)
         vkFreeMemory(device, stage->memory, NULL);
      free(stage);
      stage = next;
   }
   if (node->fence != VK_NULL_HANDLE)
      vulkan_deferred_fence_recycle(vk, node->fence);
   free(node);
}

/* A submission that came back VK_ERROR_DEVICE_LOST: the device is gone
 * for good - a TDR, a GPU reset - and every frame after would fail the
 * same way while the window keeps the last good present. The runloop
 * rebuilds the video driver on its own thread when it sees the flag;
 * this is the video thread under the wrapper, and can only ask. */
static void vulkan_check_device_lost(vk_t *vk, VkResult res)
{
   if (res != VK_ERROR_DEVICE_LOST)
      return;
   if (!(vk->flags & VK_FLAG_DEVICE_LOST_REPORTED))
   {
      vk->flags |= VK_FLAG_DEVICE_LOST_REPORTED;
      RARCH_ERR("[Vulkan] The device was lost (VK_ERROR_DEVICE_LOST).\n");
      video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
   }
}

/* The batch's command buffer, open for recording; a new one is begun
 * when none is. VK_NULL_HANDLE when one could not be made. */
static VkCommandBuffer vulkan_upload_batch_cmd(vk_t *vk)
{
   VkCommandBufferAllocateInfo cmd_info;
   VkCommandBufferBeginInfo begin_info;
   struct vk_deferred_cmd *node;

   if (vk->upload_batch)
      return vk->upload_batch->cmd;
   if (vk->staging_pool == VK_NULL_HANDLE)
      return VK_NULL_HANDLE;
   if (!(node = (struct vk_deferred_cmd*)calloc(1, sizeof(*node))))
      return VK_NULL_HANDLE;

   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.pNext              = NULL;
   cmd_info.commandPool        = vk->staging_pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = 1;
   if (vkAllocateCommandBuffers(vk->context->device, &cmd_info,
            &node->cmd) != VK_SUCCESS)
   {
      free(node);
      return VK_NULL_HANDLE;
   }

   begin_info.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext            = NULL;
   begin_info.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo = NULL;
   if (vkBeginCommandBuffer(node->cmd, &begin_info) != VK_SUCCESS)
   {
      vkFreeCommandBuffers(vk->context->device, vk->staging_pool, 1,
            &node->cmd);
      free(node);
      return VK_NULL_HANDLE;
   }
   node->uploads.block_size = 1024 * 1024;
   node->uploads.alignment  = 8;
   node->uploads.usage      = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   vk->upload_batch         = node;
   return node->cmd;
}

/* A place on the open batch for what an upload will read from,
 * taken before the copy is recorded: a command that names a
 * resource the batch cannot keep is never recorded. NULL when there
 * is none, with no batch command buffer handed out. */
static struct vk_deferred_staging *vulkan_upload_batch_reserve(vk_t *vk,
      VkCommandBuffer *cmd)
{
   struct vk_deferred_staging *stage;
   if ((*cmd = vulkan_upload_batch_cmd(vk)) == VK_NULL_HANDLE)
      return NULL;
   if (!(stage = (struct vk_deferred_staging*)calloc(1, sizeof(*stage))))
   {
      *cmd = VK_NULL_HANDLE;
      return NULL;
   }
   stage->tex.memory = VK_NULL_HANDLE;
   return stage;
}

/* What the recorded copy reads from goes on the place reserved for
 * it, released with the batch once its fence has signalled. */
static void vulkan_upload_batch_keep(vk_t *vk,
      struct vk_deferred_staging *stage, const struct vk_texture *tex,
      VkBuffer buffer, VkDeviceMemory memory)
{
   if (tex)
      stage->tex = *tex;
   stage->buffer             = buffer;
   stage->memory             = memory;
   stage->next               = vk->upload_batch->staging;
   vk->upload_batch->staging = stage;
}

/* Submits the open batch ahead of whatever the caller submits next;
 * it is released once its fence has signalled. With no fence to be
 * had the upload is waited for here, on the driver's own fence, and
 * released before returning. */
static void vulkan_upload_batch_submit(vk_t *vk)
{
   VkSubmitInfo submit_info;
   struct vk_deferred_cmd *node = vk->upload_batch;
   VkFence fence;
   VkResult res;

   if (!node)
      return;
   vk->upload_batch = NULL;
   if (vkEndCommandBuffer(node->cmd) != VK_SUCCESS)
   {
      /* Never submitted: nothing on the GPU reads what it kept */
      node->fence = VK_NULL_HANDLE;
      vulkan_deferred_cmd_release(vk, node);
      return;
   }

   fence = vulkan_deferred_fence_acquire(vk);
   if (fence == VK_NULL_HANDLE && vk->sync_fence != VK_NULL_HANDLE)
   {
      fence = vk->sync_fence;
      /* A fence still signalled is no fence to submit with */
      if (vkResetFences(vk->context->device, 1, &fence) != VK_SUCCESS)
         fence = VK_NULL_HANDLE;
   }

   submit_info.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                = NULL;
   submit_info.waitSemaphoreCount   = 0;
   submit_info.pWaitSemaphores      = NULL;
   submit_info.pWaitDstStageMask    = NULL;
   submit_info.commandBufferCount   = 1;
   submit_info.pCommandBuffers      = &node->cmd;
   submit_info.signalSemaphoreCount = 0;
   submit_info.pSignalSemaphores    = NULL;

#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   res = vkQueueSubmit(vk->context->queue, 1, &submit_info, fence);
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
   GFX_INSTR_INC(GFX_INSTR_UPLOAD_SUBMIT);
   if (res != VK_SUCCESS)
   {
      /* Refused, so nothing waits on the fence: the batch goes now,
       * and a lost device is noted as the frame's submit notes it */
      vulkan_check_device_lost(vk, res);
      if (fence != VK_NULL_HANDLE && fence != vk->sync_fence)
         vulkan_deferred_fence_recycle(vk, fence);
      node->fence = VK_NULL_HANDLE;
      vulkan_deferred_cmd_release(vk, node);
      return;
   }

   if (fence == VK_NULL_HANDLE || fence == vk->sync_fence)
   {
      /* Not even the driver's fence (it could not be created): there
       * is nothing to wait on, and freeing these under the GPU is
       * worse than leaving them to the device teardown. */
      if (fence == VK_NULL_HANDLE)
         return;
      /* A wait that failed has the device lost, or knows nothing of the
       * upload: released only once it is known to have run, or the GPU
       * is gone and reads nothing */
      res = vkWaitForFences(vk->context->device, 1, &fence, VK_TRUE,
            UINT64_MAX);
      if (res != VK_SUCCESS)
      {
         vulkan_check_device_lost(vk, res);
         if (res != VK_ERROR_DEVICE_LOST)
            return;
      }
      node->fence = VK_NULL_HANDLE;
      vulkan_deferred_cmd_release(vk, node);
      return;
   }

   node->fence       = fence;
   node->next        = vk->deferred_cmds;
   vk->deferred_cmds = node;
}

/* @st and what it holds, its last submissions known to have run */
static void vulkan_stream_state_free(vk_t *vk, struct vk_stream_state *st)
{
   unsigned i;
   VkDevice device = vk->context->device;
   if (st->cmd[0] != VK_NULL_HANDLE)
      vkFreeCommandBuffers(device, vk->staging_pool, VK_STREAM_SLOTS,
            st->cmd);
   for (i = 0; i < VK_STREAM_SLOTS; i++)
   {
#if defined(_WIN32) && !defined(__WINRT__)
      {
         unsigned j;
         for (j = 0; j < VK_WIN32_VIDEO_IMPORTS; j++)
            vulkan_win32_video_free(device, &st->win32_import[i][j]);
      }
#endif
      if (st->fence[i] != VK_NULL_HANDLE)
         vkDestroyFence(device, st->fence[i], NULL);
      if (st->staging[i].memory != VK_NULL_HANDLE)
         vulkan_destroy_texture(device, &st->staging[i]);
   }
   if (st->pool != VK_NULL_HANDLE)
      vkDestroyDescriptorPool(device, st->pool, NULL);
   free(st);
}

/* Retire device resources; the frontend retains the handle allocation. */
static void vulkan_stream_states_flush(vk_t *vk)
{
   struct vk_stream_state *st = vk->stream_states;
   vk->stream_states          = NULL;
   while (st)
   {
      struct vk_stream_state *next = st->next;
      struct vk_texture *texture = st->texture;
      vulkan_stream_state_free(vk, st);
      vulkan_media_pool_destroy(vk->context->device, texture);
      st = next;
   }
}

/* Destroy a texture the deferral window has closed on, and with it
 * the stream state its updates went through, if it had one. */
static void vulkan_texture_retire(vk_t *vk, struct vk_texture *texture)
{
   struct vk_stream_state **cur = &vk->stream_states;
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   if (texture->android_cache)
   {
      struct vk_texture **link = &vk->android_textures;
      while (*link && *link != texture)
         link = &(*link)->android_next;
      if (*link)
         *link = texture->android_next;
      texture->android_next = NULL;
      vulkan_android_cache_close(texture->android_cache);
      if (!vulkan_android_cache_free(texture->android_cache))
      {
         vulkan_android_cache_defer(texture->android_cache);
         return;
      }
      texture->android_cache = NULL;
   }
#endif
#ifdef HAVE_VAAPI
   if (texture->vaapi_cache)
   {
      struct vk_texture **link = &vk->vaapi_textures;
      vaapi_hevc_vulkan_cache_t *cache = texture->vaapi_cache;
      while (*link && *link != texture)
         link = &(*link)->vaapi_next;
      if (*link)
         *link = texture->vaapi_next;
      texture->vaapi_next  = NULL;
      texture->vaapi_cache = NULL;
      vaapi_hevc_vulkan_cache_close(cache);
      if (!vaapi_hevc_vulkan_cache_free(cache))
      {
         vaapi_hevc_vulkan_cache_defer(cache);
         return;
      }
   }
#endif
   while (*cur)
   {
      struct vk_stream_state *st = *cur;
      if (st->texture == texture)
      {
         *cur = st->next;
         /* The deferral window has closed on the texture, so the last
          * copies its slots recorded have run. */
         vulkan_stream_state_free(vk, st);
         break;
      }
      cur = &st->next;
   }
   if (texture->media_pool)
      vulkan_media_pool_free(vk, texture);
   else
      vulkan_destroy_texture(vk->context->device, texture);
   free(texture);
}

/* Release staging command buffers whose fence has signalled. Called
 * once per submitted frame from the recording thread; never waits. */
static void vulkan_deferred_cmds_tick(vk_t *vk)
{
   struct vk_deferred_cmd **cur = &vk->deferred_cmds;
#ifdef HAVE_VAAPI
   {
      struct vk_texture *texture;
      for (texture = vk->vaapi_textures; texture; texture = texture->vaapi_next)
         vaapi_hevc_vulkan_cache_poll(texture->vaapi_cache);
   }
#endif
   while (*cur)
   {
      struct vk_deferred_cmd *node = *cur;
      if (vkGetFenceStatus(vk->context->device, node->fence)
            == VK_SUCCESS)
      {
         *cur = node->next;
         vulkan_deferred_cmd_release(vk, node);
      }
      else
         cur = &node->next;
   }
}

/* Release every deferred staging command buffer immediately. Callers
 * must guarantee the graphics queue is idle and no other thread is
 * recording. */
static void vulkan_deferred_cmds_flush(vk_t *vk)
{
   struct vk_deferred_cmd *node = vk->deferred_cmds;
   vk->deferred_cmds            = NULL;
   while (node)
   {
      struct vk_deferred_cmd *next = node->next;
      vulkan_deferred_cmd_release(vk, node);
      node = next;
   }
}

/* Destroy the fence pool. Only at driver teardown, after a flush. */
static void vulkan_deferred_fences_free(vk_t *vk)
{
   struct vk_deferred_fence *pool = vk->deferred_fences;
   vk->deferred_fences            = NULL;
   while (pool)
   {
      struct vk_deferred_fence *next = pool->next;
      vkDestroyFence(vk->context->device, pool->fence, NULL);
      free(pool);
      pool = next;
   }
}

/* Park a heap-allocated texture on the deferred list, to be destroyed
 * once a full swapchain cycle of submissions has passed. The list
 * owns the pointer from here. Used by the sites that used to drain
 * the queue and destroy in place; parking costs nothing, cannot fail,
 * and the frames in flight keep what they were recorded with. With no
 * device there is nothing of the texture's left to destroy. */
static void vulkan_wait_own_submissions(vk_t *vk);

static void vulkan_texture_defer(vk_t *vk, struct vk_texture *texture)
{
   if (!texture)
      return;
   if (vk->context && vk->context->device)
   {
      vulkan_deferred_textures_push(vk, texture);
      return;
   }
   free(texture);
}

/* Park an embedded texture: its handles move to a heap copy that the
 * deferred list owns, and the embedded one is cleared. */
static void vulkan_texture_defer_copy(vk_t *vk, struct vk_texture *texture)
{
   struct vk_texture *copy;
   if (texture->memory == VK_NULL_HANDLE && texture->image == VK_NULL_HANDLE
         && texture->buffer == VK_NULL_HANDLE)
      return;
   if (!(copy = (struct vk_texture*)malloc(sizeof(*copy))))
   {
      vulkan_wait_own_submissions(vk);
      if (vk->context && vk->context->device)
         vulkan_destroy_texture(vk->context->device, texture);
      return;
   }
   *copy = *texture;
   memset(texture, 0, sizeof(*texture));
   texture->type = VULKAN_TEXTURE_STREAMED;
   vulkan_texture_defer(vk, copy);
}

/* Wait for every submission this driver has made - the frames in
 * flight and the one-shot uploads - and nothing else. Every
 * vkQueueWaitIdle and vkDeviceWaitIdle in this file used to stand
 * here, and they were wrong twice over: they drained the core's
 * work as well as this driver's, which a hardware core running
 * ahead on its own thread pays for at every shader change, overlay
 * load, font reload and swapchain resize; and they had to run under
 * queue_lock, so a hardware core parked in lock_queue - whose
 * unsubmitted work the queue may be waiting on - could never make
 * the queue idle, and the frontend stopped. This driver's objects
 * are only ever used by this driver's submissions, and each of those
 * carries a fence: the frame fences, and one per staging upload.
 * Waiting on those needs no lock and no drain, and it retires the
 * uploads on the way, so a flush after this has nothing pending. */
static void vulkan_wait_own_submissions(vk_t *vk)
{
   VkFence fences[VULKAN_MAX_SWAPCHAIN_IMAGES];
   unsigned count = 0;
   unsigned i;
   struct vk_deferred_cmd *node;

   if (!vk->context || !vk->context->device)
      return;

   for (i = 0; i < VULKAN_MAX_SWAPCHAIN_IMAGES; i++)
   {
      if (     vk->context->swapchain_fences_signalled[i]
            && vk->context->swapchain_fences[i] != VK_NULL_HANDLE)
         fences[count++] = vk->context->swapchain_fences[i];
   }
   if (count)
      vkWaitForFences(vk->context->device, count, fences, VK_TRUE,
            UINT64_MAX);

   /* A batch still open goes now, so what it uploads is whole */
   vulkan_upload_batch_submit(vk);
   for (node = vk->deferred_cmds; node; node = node->next)
      vkWaitForFences(vk->context->device, 1, &node->fence, VK_TRUE,
            UINT64_MAX);
   vulkan_deferred_cmds_tick(vk);
}

/* Only immutable masks use this allocation. Every image has a distinct
 * aligned range and its own mip chain. The upload loop keeps earlier
 * textures alive until the batch finishes or aborts. */
struct vk_mask_batch
{
   VkDeviceMemory memory;
   VkDeviceSize stride;
   unsigned *refs;
   unsigned count;
   unsigned type;
};

static bool vulkan_bind_mask_range(VkDevice device, struct vk_mask_batch *batch,
      struct vk_texture *tex, const VkMemoryAllocateInfo *alloc,
      VkDeviceSize alignment, VkDeviceSize *offset)
{
   if (batch->count < 2 || !alignment || !alloc->allocationSize)
      return false;
   if (!batch->memory)
   {
      VkMemoryAllocateInfo pool = *alloc;
      if (alloc->allocationSize > UINT64_MAX - (alignment - 1))
         return false;
      batch->stride = (alloc->allocationSize + alignment - 1) & ~(alignment - 1);
      if (batch->stride > UINT64_MAX / batch->count)
         return false;
      pool.allocationSize = batch->stride * batch->count;
      batch->refs = (unsigned*)calloc(1, sizeof(unsigned));
      if (!batch->refs || vkAllocateMemory(device, &pool, NULL, &batch->memory) != VK_SUCCESS)
      {
         free(batch->refs);
         batch->count = 0;
         return false;
      }
      batch->type = alloc->memoryTypeIndex;
      vulkan_debug_mark_memory(device, batch->memory);
   }
   if (batch->type != alloc->memoryTypeIndex || batch->stride < alloc->allocationSize
         || batch->stride % alignment || *batch->refs >= batch->count)
      return false;
   *offset          = batch->stride * (*batch->refs)++;
   tex->memory      = batch->memory;
   tex->mask_refs   = batch->refs;
   tex->memory_size = alloc->allocationSize;
   tex->memory_type = batch->type;
   return true;
}

static struct vk_texture vulkan_create_texture_ex(vk_t *vk,
      struct vk_texture *old,
      unsigned width, unsigned height,
      VkFormat format,
      const void *initial,
      const VkComponentMapping *swizzle,
      enum vk_texture_type type, bool mipmaps, struct vk_mask_batch *batch)
{
   VkDeviceSize bind_offset = 0;
   unsigned i;
   uint64_t buffer_size_64;
   uint32_t buffer_width;
   struct vk_texture tex;
   VkImageCreateInfo info;
   VkFormat remap_tex_fmt;
   VkMemoryRequirements mem_reqs;
   VkSubresourceLayout layout;
   VkMemoryAllocateInfo alloc;
   VkBufferCreateInfo buffer_info;
   VkDevice device                      = vk->context->device;
   VkImageSubresource subresource       = { VK_IMAGE_ASPECT_COLOR_BIT };

   memset(&tex, 0, sizeof(tex));

   info.sType                 = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.pNext                 = NULL;
   info.flags                 = 0;
   info.imageType             = VK_IMAGE_TYPE_2D;
   info.format                = format;
   info.extent.width          = width;
   info.extent.height         = height;
   info.extent.depth          = 1;
   info.mipLevels             = 1;
   info.arrayLayers           = 1;
   info.samples               = VK_SAMPLE_COUNT_1_BIT;
   info.tiling                = VK_IMAGE_TILING_OPTIMAL;
   info.usage                 = 0;
   info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   info.queueFamilyIndexCount = 0;
   info.pQueueFamilyIndices   = NULL;
   info.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED;

   /* A lent RGB565 staging buffer is addressed in pixels. Keep rows
    * tight for the core, padding only the allocation's final word. */
   buffer_width                      = width * vulkan_format_to_bpp(format);
   if (!(vk->flags & VK_FLAG_TEXTURE_FOR_LEND)
         || format != VK_FORMAT_R5G6B5_UNORM_PACK16
         || type != VULKAN_TEXTURE_STREAMED)
      buffer_width                   = (buffer_width + 3u) & ~3u;
   /* Compute the buffer size in 64-bit. width*bpp*height as a 32-bit
    * unsigned would wrap for sufficiently large dimensions (e.g. an
    * upscaled shader render target chain), leaving the staging buffer
    * underallocated relative to the upload memcpy loop further down
    * and producing a heap overflow on the host side. VkDeviceSize is
    * 64-bit; widen the math to match. */
   buffer_size_64                    = (uint64_t)buffer_width * (uint64_t)height;

   buffer_info.sType                 = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.pNext                 = NULL;
   buffer_info.flags                 = 0;
   buffer_info.size                  = (buffer_size_64 + 3) & ~UINT64_C(3);
   buffer_info.usage                 = 0;
   buffer_info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   buffer_info.queueFamilyIndexCount = 0;
   buffer_info.pQueueFamilyIndices   = NULL;

   remap_tex_fmt                     = VK_REMAP_TO_TEXFMT(format);

   /* Compatibility concern. Some Apple hardware does not support rgb565.
    * Use compute shader uploads instead.
    * If we attempt to use streamed texture, force staging path.
    * If we're creating fallback dynamic texture, force RGBA8888. */
   if (remap_tex_fmt != format)
   {
      if (type == VULKAN_TEXTURE_STREAMED)
         type        = VULKAN_TEXTURE_STAGING;
      else if (type == VULKAN_TEXTURE_DYNAMIC)
      {
         format      = remap_tex_fmt;
         info.format = format;
         info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
      }
   }

   if (type == VULKAN_TEXTURE_STREAMED)
   {
      VkFormatProperties format_properties;
      const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
                                          | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

      vkGetPhysicalDeviceFormatProperties(
            vk->context->gpu, format, &format_properties);

      if ((format_properties.linearTilingFeatures & required) != required)
      {
#ifdef VULKAN_DEBUG
         RARCH_DBG("[Vulkan] GPU does not support using linear images as textures. Falling back to copy path.\n");
#endif
         type = VULKAN_TEXTURE_STAGING;
      }
   }

   switch (type)
   {
      case VULKAN_TEXTURE_STATIC:
         /* Build a chain only for samplers that can use it and
          * formats that support linear blits. */
         if (mipmaps)
         {
            VkFormatProperties fp;
            const VkFormatFeatureFlags blit =
                 VK_FORMAT_FEATURE_BLIT_SRC_BIT
               | VK_FORMAT_FEATURE_BLIT_DST_BIT
               | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
            vkGetPhysicalDeviceFormatProperties(vk->context->gpu,
                  format, &fp);
            if ((fp.optimalTilingFeatures & blit) == blit)
            {
               info.mipLevels = vulkan_num_miplevels(width, height);
               tex.flags     |= VK_TEX_FLAG_MIPMAP;
            }
         }
         retro_assert(initial && "Static textures must have initial data.\n");
         info.tiling        = VK_IMAGE_TILING_OPTIMAL;
         info.usage         = VK_IMAGE_USAGE_SAMPLED_BIT
                            | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                            | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
         info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
         break;

      case VULKAN_TEXTURE_DYNAMIC:
         retro_assert(!initial && "Dynamic textures must not have initial data.\n");
         info.tiling        = VK_IMAGE_TILING_OPTIMAL;
         if (vk->flags & VK_FLAG_TEXTURE_FOR_STORAGE)
            info.usage     |= VK_IMAGE_USAGE_STORAGE_BIT;
         info.usage        |= VK_IMAGE_USAGE_SAMPLED_BIT
                            | VK_IMAGE_USAGE_TRANSFER_DST_BIT
                            | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
         info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
         break;

      case VULKAN_TEXTURE_STREAMED:
         info.usage         = VK_IMAGE_USAGE_SAMPLED_BIT
                            | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
         info.tiling        = VK_IMAGE_TILING_LINEAR;
         info.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
         break;

      case VULKAN_TEXTURE_STAGING:
         buffer_info.usage  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                            | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
         info.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
         info.tiling        = VK_IMAGE_TILING_LINEAR;
         break;

      case VULKAN_TEXTURE_READBACK:
         buffer_info.usage  = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
         info.initialLayout = VK_IMAGE_LAYOUT_GENERAL;
         info.tiling        = VK_IMAGE_TILING_LINEAR;
         break;
   }

   if (     (type != VULKAN_TEXTURE_STAGING)
         && (type != VULKAN_TEXTURE_READBACK))
   {
      VkResult res = vkCreateImage(device, &info, NULL, &tex.image);
      if (res != VK_SUCCESS)
      {
         RARCH_ERR("[Vulkan] Failed to create image %ux%u (VkResult: %d).\n",
               width, height, res);
         memset(&tex, 0, sizeof(tex));
         return tex;
      }
      vulkan_debug_mark_image(device, tex.image);
#if 0
      vulkan_track_alloc(tex.image);
#endif
      vkGetImageMemoryRequirements(device, tex.image, &mem_reqs);
   }
   else
   {
      /* Linear staging textures are not guaranteed to be supported,
       * use buffers instead. */
      VkResult res = vkCreateBuffer(device, &buffer_info, NULL, &tex.buffer);
      if (res != VK_SUCCESS)
      {
         RARCH_ERR("[Vulkan] Failed to create staging buffer %ux%u (VkResult: %d).\n",
               width, height, res);
         memset(&tex, 0, sizeof(tex));
         return tex;
      }
      vulkan_debug_mark_buffer(device, tex.buffer);
      vkGetBufferMemoryRequirements(device, tex.buffer, &mem_reqs);
   }

   alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext           = NULL;
   alloc.allocationSize  = mem_reqs.size;
   alloc.memoryTypeIndex = 0;

   switch (type)
   {
      case VULKAN_TEXTURE_STATIC:
      case VULKAN_TEXTURE_DYNAMIC:
         alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
               &vk->context->memory_properties,
               mem_reqs.memoryTypeBits,
               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
         break;

      default:
         /* Try to find a memory type which is cached,
          * even if it means manual cache management. */
         alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
               &vk->context->memory_properties,
               mem_reqs.memoryTypeBits,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
               | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
               | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

         /* Where that type is not device local and the device maps all
          * of its memory host visible (resizable BAR), a streamed
          * texture the frontend copies frames into lives in video
          * memory instead: the frame is written there and sampled where
          * it was written, with no staging buffer and no GPU copy.
          * Taken here, so that a refusal still leaves the copy path
          * below. Unified-memory devices, whose host-visible type is
          * already device local, keep it, and so does a texture made to
          * lend the core. */
         if (      type == VULKAN_TEXTURE_STREAMED
               && !(vk->flags & VK_FLAG_TEXTURE_FOR_LEND)
               && (vk->context->memory_properties.memoryTypes[
                     alloc.memoryTypeIndex].propertyFlags
                   & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)
         {
            uint32_t types[2];
            if (vulkan_cpu_write_memory_types(&vk->context->memory_properties,
                     mem_reqs.memoryTypeBits, alloc.memoryTypeIndex, types) == 2)
            {
               VkMemoryAllocateInfo bar = alloc;
               bar.memoryTypeIndex      = types[0];
               if (vkAllocateMemory(device, &bar, NULL, &tex.memory) == VK_SUCCESS)
               {
                  alloc.memoryTypeIndex = types[0];
                  tex.flags            |= VK_TEX_FLAG_BAR_MAPPED;
               }
               else
                  tex.memory            = VK_NULL_HANDLE;
            }
         }

         if ((vk->context->memory_properties.memoryTypes
                  [ alloc.memoryTypeIndex].propertyFlags
                  & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0)
            tex.flags |= VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT;

         /* If the texture is STREAMED and it's not DEVICE_LOCAL, we expect to hit a slower path,
          * so fallback to copy path. */
         if (      type == VULKAN_TEXTURE_STREAMED
               && (vk->context->memory_properties.memoryTypes[
                     alloc.memoryTypeIndex].propertyFlags
                   & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) == 0)
         {
            /* Recreate texture but for STAGING this time ... */
#ifdef VULKAN_DEBUG
            RARCH_DBG("[Vulkan] GPU supports linear images as textures, but not DEVICE_LOCAL. Falling back to copy path.\n");
#endif
            type                  = VULKAN_TEXTURE_STAGING;
            vkDestroyImage(device, tex.image, NULL);
            tex.image             = VK_NULL_HANDLE;
            info.initialLayout    = VK_IMAGE_LAYOUT_GENERAL;

            buffer_info.usage     = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            vkCreateBuffer(device, &buffer_info, NULL, &tex.buffer);
            vulkan_debug_mark_buffer(device, tex.buffer);
            vkGetBufferMemoryRequirements(device, tex.buffer, &mem_reqs);

            alloc.allocationSize  = mem_reqs.size;
            alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
                    &vk->context->memory_properties,
                    mem_reqs.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                  | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                  | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
         }
         break;
   }

   /* The old texture is not destroyed here and its memory is not
    * reused: a frame in flight may still be reading it - the frame
    * textures are per swapchain index, but a size change replaces
    * one while the frame that last sampled it can still be pending,
    * and the validation layer reports exactly that on a geometry
    * change (destroy of an image, and of a view a descriptor set
    * still holds, while their command buffer runs). The whole old
    * texture is parked on the deferred list instead and retires with
    * the frames that could reference it. A size change is rare; the
    * allocation it costs is not per frame. */
   if (old)
      vulkan_texture_defer_copy(vk, old);

   if (tex.flags & VK_TEX_FLAG_BAR_MAPPED)
   {
      vulkan_debug_mark_memory(device, tex.memory);
      tex.memory_size = alloc.allocationSize;
      tex.memory_type = alloc.memoryTypeIndex;
   }
   else if (!batch || !vulkan_bind_mask_range(device, batch, &tex,
            &alloc, mem_reqs.alignment, &bind_offset))
   {
      VkResult res = vkAllocateMemory(device, &alloc, NULL, &tex.memory);
      if (res != VK_SUCCESS)
      {
         RARCH_ERR("[Vulkan] Failed to allocate texture memory (VkResult: %d).\n", res);
         if (tex.image)
            vkDestroyImage(device, tex.image, NULL);
         if (tex.buffer)
            vkDestroyBuffer(device, tex.buffer, NULL);
         memset(&tex, 0, sizeof(tex));
         return tex;
      }
      vulkan_debug_mark_memory(device, tex.memory);
      tex.memory_size = alloc.allocationSize;
      tex.memory_type = alloc.memoryTypeIndex;
   }

   if (tex.image && vkBindImageMemory(device, tex.image, tex.memory, bind_offset) != VK_SUCCESS
         && type == VULKAN_TEXTURE_STATIC)
   {
      vulkan_destroy_texture(device, &tex);
      memset(&tex, 0, sizeof(tex));
      return tex;
   }
   if (tex.buffer)
      vkBindBufferMemory(device, tex.buffer, tex.memory, 0);

   if (     type != VULKAN_TEXTURE_STAGING
         && type != VULKAN_TEXTURE_READBACK)
   {
      VkImageViewCreateInfo view;
      view.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      view.pNext                           = NULL;
      view.flags                           = 0;
      view.image                           = tex.image;
      view.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
      view.format                          = format;
      if (swizzle)
         view.components                   = *swizzle;
      else
      {
         view.components.r                 = VK_COMPONENT_SWIZZLE_R;
         view.components.g                 = VK_COMPONENT_SWIZZLE_G;
         view.components.b                 = VK_COMPONENT_SWIZZLE_B;
         view.components.a                 = VK_COMPONENT_SWIZZLE_A;
      }
      view.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      view.subresourceRange.baseMipLevel   = 0;
      view.subresourceRange.levelCount     = info.mipLevels;
      view.subresourceRange.baseArrayLayer = 0;
      view.subresourceRange.layerCount     = 1;

      if (vkCreateImageView(device, &view, NULL, &tex.view) != VK_SUCCESS
            && type == VULKAN_TEXTURE_STATIC)
      {
         tex.view = VK_NULL_HANDLE;
         vulkan_destroy_texture(device, &tex);
         memset(&tex, 0, sizeof(tex));
         return tex;
      }
   }
   else
      tex.view        = VK_NULL_HANDLE;

   if (     tex.image
         && info.tiling == VK_IMAGE_TILING_LINEAR)
      vkGetImageSubresourceLayout(device, tex.image, &subresource, &layout);
   else if (tex.buffer)
   {
      layout.offset   = 0;
      layout.size     = buffer_info.size;
      layout.rowPitch = buffer_width;
   }
   else
   {
      layout.offset   = 0;
      layout.size     = 0;
      layout.rowPitch = 0;
   }

   tex.stride = layout.rowPitch;
   tex.offset = layout.offset;
   tex.size   = layout.size;
   tex.layout = info.initialLayout;

   tex.levels = info.mipLevels;
   tex.dims   = VIDEO_SCALE_PACK(width, height);
   tex.format = format;
   tex.type   = type;

   if (initial)
   {
      switch (type)
      {
         case VULKAN_TEXTURE_STREAMED:
         case VULKAN_TEXTURE_STAGING:
            {
               unsigned y;
               uint8_t *dst       = NULL;
               const uint8_t *src = NULL;
               void *ptr          = NULL;
               unsigned bpp       = vulkan_format_to_bpp(tex.format);
               /* Source stride and per-row copy size in size_t to keep
                * the pointer math and memcpy length safe even when
                * width*bpp would otherwise wrap a 32-bit unsigned. */
               size_t stride      = (size_t)VIDEO_SCALE_W(tex.dims) * (size_t)bpp;
               size_t row_bytes   = (size_t)width     * (size_t)bpp;

               VULKAN_MAP_TEXTURE(device, &tex, ptr);
               if (!ptr)
                  break;

               dst                = (uint8_t*)ptr;
               src                = (const uint8_t*)initial;
               for (y = 0; y < VIDEO_SCALE_H(tex.dims); y++, dst += tex.stride, src += stride)
                  memcpy(dst, src, row_bytes);

               if (     (tex.flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
                     && (tex.memory != VK_NULL_HANDLE))
               {
                  VkMappedMemoryRange range;
                  range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
                  range.pNext  = NULL;
                  range.memory = tex.memory;
                  range.offset = 0;
                  range.size   = VK_WHOLE_SIZE;
                  vkFlushMappedMemoryRanges(vk->context->device, 1, &range);
               }
               vkUnmapMemory(device, tex.memory);
            }
            break;
         case VULKAN_TEXTURE_STATIC:
            {
               VkBufferImageCopy region;
               VkCommandBuffer staging;
               enum VkImageLayout layout_fmt =
                  (tex.flags & VK_TEX_FLAG_MIPMAP)
                  ? VK_IMAGE_LAYOUT_GENERAL
                  : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
               struct vk_buffer_range range;

               /* Small packed images share coherent transfer storage until
                * this batch retires. Larger uploads keep their own buffer. */
               if (     vk->upload_batch
                     && (format == VK_FORMAT_B8G8R8A8_UNORM
                        || (format == VK_FORMAT_R8_UNORM && !(width & 3)))
                     && width <= 256 && height <= 256
                     && vulkan_buffer_chain_alloc(vk->context, &vk->upload_batch->uploads,
                        (size_t)buffer_size_64, &range))
               {
                  staging = vk->upload_batch->cmd;
                  memcpy(range.data, initial, (size_t)buffer_size_64);
               }
               else
               {
                  struct vk_deferred_staging *keep;
                  struct vk_texture tmp = vulkan_create_texture_ex(vk, NULL,
                        width, height, format, initial, NULL, VULKAN_TEXTURE_STAGING, false, NULL);
                  if (     tmp.buffer == VK_NULL_HANDLE
                        || !(keep = vulkan_upload_batch_reserve(vk, &staging)))
                  {
                     vulkan_destroy_texture(vk->context->device, &tmp);
                     vulkan_destroy_texture(vk->context->device, &tex);
                     memset(&tex, 0, sizeof(tex));
                     return tex;
                  }
                  range.buffer = tmp.buffer;
                  range.offset = 0;
                  vulkan_upload_batch_keep(vk, keep, &tmp, VK_NULL_HANDLE,
                        VK_NULL_HANDLE);
               }

               /* If doing mipmapping on upload, keep in general
                * so we can easily do transfers to
                * and transfers from the images without having to
                * mess around with lots of extra transitions at
                * per-level granularity.
                */
               VULKAN_IMAGE_LAYOUT_TRANSITION(
                     staging,
                     tex.image,
                     VK_IMAGE_LAYOUT_UNDEFINED,
                     layout_fmt,
                     0, VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT);

               region.bufferOffset                    = range.offset;
               region.bufferRowLength                 = 0;
               region.bufferImageHeight               = 0;
               region.imageSubresource.mipLevel       = 0;
               region.imageSubresource.baseArrayLayer = 0;
               region.imageOffset.x                   = 0;
               region.imageOffset.y                   = 0;
               region.imageOffset.z                   = 0;
               region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
               region.imageSubresource.layerCount     = 1;
               region.imageExtent.width               = width;
               region.imageExtent.height              = height;
               region.imageExtent.depth               = 1;

               vkCmdCopyBufferToImage(staging, range.buffer,
                     tex.image, layout_fmt, 1, &region);

               if (tex.flags & VK_TEX_FLAG_MIPMAP)
               {
                  for (i = 1; i < info.mipLevels; i++)
                  {
                     VkImageBlit blit_region;
                     unsigned src_width                        = MAX(width >> (i - 1), 1);
                     unsigned src_height                       = MAX(height >> (i - 1), 1);
                     unsigned target_width                     = MAX(width >> i, 1);
                     unsigned target_height                    = MAX(height >> i, 1);
                     blit_region.srcOffsets[0].x               = 0;
                     blit_region.srcOffsets[0].y               = 0;
                     blit_region.srcOffsets[0].z               = 0;
                     blit_region.dstOffsets[0].x               = 0;
                     blit_region.dstOffsets[0].y               = 0;
                     blit_region.dstOffsets[0].z               = 0;
                     blit_region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
                     blit_region.srcSubresource.mipLevel       = i - 1;
                     blit_region.srcSubresource.baseArrayLayer = 0;
                     blit_region.srcSubresource.layerCount     = 1;
                     blit_region.dstSubresource                = blit_region.srcSubresource;
                     blit_region.dstSubresource.mipLevel       = i;
                     blit_region.srcOffsets[1].x               = src_width;
                     blit_region.srcOffsets[1].y               = src_height;
                     blit_region.srcOffsets[1].z               = 1;
                     blit_region.dstOffsets[1].x               = target_width;
                     blit_region.dstOffsets[1].y               = target_height;
                     blit_region.dstOffsets[1].z               = 1;

                     /* Only injects execution and memory barriers,
                      * not actual transition. */
                     VULKAN_IMAGE_LAYOUT_TRANSITION(
                           staging,
                           tex.image,
                           VK_IMAGE_LAYOUT_GENERAL,
                           VK_IMAGE_LAYOUT_GENERAL,
                           VK_ACCESS_TRANSFER_WRITE_BIT,
                           VK_ACCESS_TRANSFER_READ_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT);

                     GFX_INSTR_INC(GFX_INSTR_UPLOAD_MIP_BLIT);
                     vkCmdBlitImage(
                           staging,
                           tex.image,
                           VK_IMAGE_LAYOUT_GENERAL,
                           tex.image,
                           VK_IMAGE_LAYOUT_GENERAL,
                           1,
                           &blit_region,
                           VK_FILTER_LINEAR);
                  }
               }

               /* Complete our texture. */
               VULKAN_IMAGE_LAYOUT_TRANSITION(
                     staging,
                     tex.image,
                     layout_fmt,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT,
                     VK_ACCESS_SHADER_READ_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT,
                     VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

               tex.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            }
            break;
         case VULKAN_TEXTURE_DYNAMIC:
         case VULKAN_TEXTURE_READBACK:
            /* TODO/FIXME - stubs */
            break;
      }
   }

   /* A streamed texture leaves here already in GENERAL layout, moved
    * there by a one-shot submission that the queue runs ahead of any
    * frame that samples it. It used to be moved lazily by the draw
    * that first sampled it, with a host-to-shader image barrier on
    * every draw after that - and those draws are inside the frame's
    * render pass, where an image barrier on anything but an
    * attachment is not allowed at all. Host writes made before a
    * submission are visible to it without a barrier, so no per-draw
    * barrier is needed either. */
   if (     type == VULKAN_TEXTURE_STREAMED
         && tex.image != VK_NULL_HANDLE
         && tex.layout == VK_IMAGE_LAYOUT_PREINITIALIZED
         && vk->staging_pool != VK_NULL_HANDLE)
   {
      VkCommandBuffer staging = vulkan_upload_batch_cmd(vk);
      if (staging != VK_NULL_HANDLE)
      {
         /* Transfer too: a shader preset's frame history copies the
          * frame out of this texture with no barrier of its own */
         VULKAN_IMAGE_LAYOUT_TRANSITION(staging, tex.image,
               VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL,
               VK_ACCESS_HOST_WRITE_BIT,
               VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_HOST_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
               | VK_PIPELINE_STAGE_TRANSFER_BIT);
         tex.layout = VK_IMAGE_LAYOUT_GENERAL;
      }
   }

   return tex;
}

static struct vk_texture vulkan_create_texture(vk_t *vk,
      struct vk_texture *old,
      unsigned width, unsigned height,
      VkFormat format,
      const void *initial,
      const VkComponentMapping *swizzle,
      enum vk_texture_type type)
{
   return vulkan_create_texture_ex(vk, old, width, height, format,
         initial, swizzle, type, true, NULL);
}

#include "../common/vulkan_media_pool.h"

/* Dynamic texture type should be set to : VULKAN_TEXTURE_DYNAMIC
 * Staging texture type should be set to : VULKAN_TEXTURE_STAGING
 */
/* Fill @dynamic from the staging buffer, starting @src_x, @src_y texels
 * into it: (0, 0) for a frame that fills the buffer, the window's
 * origin for a frame pushed as a window into a lent buffer. The
 * staging buffer's row pitch is @staging->stride either way. */
static void vulkan_copy_staging_to_dynamic(vk_t *vk, VkCommandBuffer cmd,
      struct vk_texture *dynamic, struct vk_texture *staging,
      unsigned src_x, unsigned src_y)
{
   bool compute_upload = dynamic->format != staging->format;
   unsigned bpp        = vulkan_format_to_bpp(staging->format);

   if (compute_upload)
   {
      uint32_t ubo[4];
      VkWriteDescriptorSet write;
      VkDescriptorBufferInfo buffer_info;
      VkDescriptorImageInfo image_info;
      struct vk_buffer_range range;
      VkDescriptorSet set;

      ubo[0] = VIDEO_SCALE_W(dynamic->dims);
      ubo[1] = VIDEO_SCALE_H(dynamic->dims);
      /* RGB565 pixel units preserve both halves of a storage word. */
      ubo[2] = (uint32_t)(staging->stride / bpp);
      ubo[3] = (uint32_t)((src_y * staging->stride + (size_t)src_x * bpp) / bpp);

      VULKAN_IMAGE_LAYOUT_TRANSITION(
            cmd,
            dynamic->image,
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_GENERAL,
            0,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

      /* staging->format is always RGB565 here.
       * Can be expanded as needed if more cases are added to VK_REMAP_TO_TEXFMT. */
      retro_assert(staging->format == VK_FORMAT_R5G6B5_UNORM_PACK16);

      set = vulkan_descriptor_manager_alloc(
            vk->context->device,
            &vk->chain->descriptor_manager);
      if (set == VK_NULL_HANDLE)
         return;

      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
            sizeof(ubo), &range))
         return;

      memcpy(range.data, ubo, sizeof(ubo));
      VULKAN_SET_UNIFORM_BUFFER(vk->context->device,
            set,
            0,
            range.buffer,
            range.offset,
            sizeof(ubo));

      image_info.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      image_info.imageView   = dynamic->view;
      image_info.sampler     = VK_NULL_HANDLE;

      buffer_info.buffer     = staging->buffer;
      buffer_info.offset     = 0;
      buffer_info.range      = VK_WHOLE_SIZE;

      write.sType            = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      write.pNext            = NULL;
      write.dstSet           = set;
      write.dstBinding       = 3;
      write.dstArrayElement  = 0;
      write.descriptorCount  = 1;
      write.descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      write.pImageInfo       = &image_info;
      write.pBufferInfo      = NULL;
      write.pTexelBufferView = NULL;

      vkUpdateDescriptorSets(vk->context->device, 1, &write, 0, NULL);

      write.descriptorType   = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      write.dstBinding       = 4;
      write.pImageInfo       = NULL;
      write.pBufferInfo      = &buffer_info;

      vkUpdateDescriptorSets(vk->context->device, 1, &write, 0, NULL);

      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk->pipelines.rgb565_to_rgba8888);
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk->pipelines.layout, 0, 1, &set, 0, NULL);
      /* Each of the 16 lanes across writes up to two pixels. */
      vkCmdDispatch(cmd, (VIDEO_SCALE_W(dynamic->dims) + 31) / 32,
            (VIDEO_SCALE_H(dynamic->dims) + 7) / 8, 1);

      VULKAN_IMAGE_LAYOUT_TRANSITION(
            cmd,
            dynamic->image,
            VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   }
   else
   {
      VkBufferImageCopy region;

      VULKAN_IMAGE_LAYOUT_TRANSITION(
            cmd,
            dynamic->image,
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
      region.bufferOffset                    =
         src_y * staging->stride + (size_t)src_x * bpp;
      /* The buffer's row pitch in texels. 0 means tightly packed at
       * the image width, which a window into a wider buffer is not. */
      region.bufferRowLength                 =
         (uint32_t)(staging->stride / bpp);
      region.bufferImageHeight               = 0;
      region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.imageSubresource.mipLevel       = 0;
      region.imageSubresource.baseArrayLayer = 0;
      region.imageSubresource.layerCount     = 1;
      region.imageOffset.x                   = 0;
      region.imageOffset.y                   = 0;
      region.imageOffset.z                   = 0;
      region.imageExtent.width               = VIDEO_SCALE_W(dynamic->dims);
      region.imageExtent.height              = VIDEO_SCALE_H(dynamic->dims);
      region.imageExtent.depth               = 1;
      vkCmdCopyBufferToImage(
            cmd,
            staging->buffer,
            dynamic->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1,
            &region);
      VULKAN_IMAGE_LAYOUT_TRANSITION(
            cmd,
            dynamic->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   }
   dynamic->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* Fill @dynamic from a window into the streamed (linear, host-mapped)
 * image @linear, starting @src_x, @src_y texels in. Both are images of
 * the same format, so this is a plain transfer; the host's writes to
 * the loan were made before this submission, and queue submission
 * makes them visible to it. */
static void vulkan_copy_linear_to_dynamic(vk_t *vk, VkCommandBuffer cmd,
      struct vk_texture *dynamic, struct vk_texture *linear,
      unsigned src_x, unsigned src_y)
{
   VkImageCopy region;

   /* A streamed image is sampled in GENERAL, and is read as a
    * transfer source in GENERAL as well. */
   vulkan_transition_texture(vk, cmd, linear);

   VULKAN_IMAGE_LAYOUT_TRANSITION(
         cmd,
         dynamic->image,
         VK_IMAGE_LAYOUT_UNDEFINED,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0,
         VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);

   region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.mipLevel       = 0;
   region.srcSubresource.baseArrayLayer = 0;
   region.srcSubresource.layerCount     = 1;
   region.srcOffset.x                   = (int32_t)src_x;
   region.srcOffset.y                   = (int32_t)src_y;
   region.srcOffset.z                   = 0;
   region.dstSubresource                = region.srcSubresource;
   region.dstOffset.x                   = 0;
   region.dstOffset.y                   = 0;
   region.dstOffset.z                   = 0;
   region.extent.width                  = VIDEO_SCALE_W(dynamic->dims);
   region.extent.height                 = VIDEO_SCALE_H(dynamic->dims);
   region.extent.depth                  = 1;
   vkCmdCopyImage(cmd,
         linear->image,  VK_IMAGE_LAYOUT_GENERAL,
         dynamic->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         1, &region);

   VULKAN_IMAGE_LAYOUT_TRANSITION(
         cmd,
         dynamic->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   dynamic->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* Where a pushed frame lies in a lent texture.
 *
 * A core that renders into the buffer GET_CURRENT_SOFTWARE_FRAMEBUFFER
 * lent it may push back a pointer partway into that buffer, at the
 * buffer's pitch, with the size of the window it wants shown: that is
 * how an overscan crop is done by offset (beetle-psx renders its
 * whole 700x480 scanout surface into the loan and pushes the visible
 * part). The threaded wrapper accepts that as a lend since
 * 9ed0db58c3; this is the same test for the driver's own loan.
 *
 * True, with the window's texel origin, when @frame at @pitch with
 * the size @dims is such a window into @tex: inside its mapping, on
 * the mapping's pitch, whole, and aligned for the upload. Frames outside this
 * window use the upload copy path. */
static bool vulkan_frame_window(const struct vk_texture *tex,
      const void *frame, unsigned dims, size_t pitch,
      unsigned *x, unsigned *y)
{
   uintptr_t base   = (uintptr_t)tex->mapped;
   uintptr_t p      = (uintptr_t)frame;
   size_t off, row;
   unsigned bpp;

   if (!tex->mapped || !tex->stride || p < base || p - base >= tex->size)
      return false;
   if (pitch != tex->stride)
      return false;
   bpp = vulkan_format_to_bpp(tex->format);
   off = (size_t)(p - base);
   row = off % tex->stride;
   if (row % bpp)
      return false;
   if ((off & 3) && (tex->type != VULKAN_TEXTURE_STAGING
            || tex->format != VK_FORMAT_R5G6B5_UNORM_PACK16))
      return false;
   *y  = (unsigned)(off / tex->stride);
   *x  = (unsigned)(row / bpp);
   if (     *x + VIDEO_SCALE_W(dims) > VIDEO_SCALE_W(tex->dims)
         || *y + VIDEO_SCALE_H(dims) > VIDEO_SCALE_H(tex->dims))
      return false;
   return true;
}

/* Permanently mapped uploads. Prefer CPU-cached memory because software
 * cores may read their frame back before the GPU copies it out. */
static void *vulkan_upload_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   unsigned i;
   VkBufferCreateInfo info;
   VkMemoryRequirements reqs;
   VkMemoryAllocateInfo alloc;
   VkMemoryPropertyFlags props;
   struct vk_texture *tex;
   vk_t *vk = (vk_t*)data;

   if (!vk || !vk->context || !vk->context->device || !size)
      return NULL;
   for (i = 0; i < VK_FRAME_MEM_MAX; i++)
      if (!vk->frame_mem[i].tex.buffer)
         break;
   if (i == VK_FRAME_MEM_MAX)
      return NULL;
   tex                         = &vk->frame_mem[i].tex;

   info.sType                  = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.pNext                  = NULL;
   info.flags                  = 0;
   info.size                   = size;
   /* Storage too: an RGB565 frame on a device that cannot sample it is
    * converted by a compute pass that reads the buffer */
   info.usage                  = VK_BUFFER_USAGE_TRANSFER_SRC_BIT
                               | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
   info.sharingMode            = VK_SHARING_MODE_EXCLUSIVE;
   info.queueFamilyIndexCount  = 0;
   info.pQueueFamilyIndices    = NULL;
   if (vkCreateBuffer(vk->context->device, &info, NULL, &tex->buffer)
         != VK_SUCCESS)
   {
      tex->buffer = VK_NULL_HANDLE;
      return NULL;
   }
   vulkan_debug_mark_buffer(vk->context->device, tex->buffer);
   vkGetBufferMemoryRequirements(vk->context->device, tex->buffer, &reqs);

   alloc.sType                 = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext                 = NULL;
   alloc.allocationSize        = reqs.size;
   alloc.memoryTypeIndex       = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties, reqs.memoryTypeBits,
           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   props                       = vk->context->memory_properties.memoryTypes[
      alloc.memoryTypeIndex].propertyFlags;
   if (     vkAllocateMemory(vk->context->device, &alloc, NULL,
               &tex->memory) != VK_SUCCESS
         || vkBindBufferMemory(vk->context->device, tex->buffer,
               tex->memory, 0) != VK_SUCCESS
         || vkMapMemory(vk->context->device, tex->memory, 0, VK_WHOLE_SIZE,
               0, &tex->mapped) != VK_SUCCESS)
   {
      tex->mapped = NULL;
      vulkan_destroy_texture(vk->context->device, tex);
      return NULL;
   }
   tex->type                   = VULKAN_TEXTURE_STAGING;
   tex->size                   = size;
   tex->memory_size            = reqs.size;
   if (!(props & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
      tex->flags              |= VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT;
   vk->frame_mem[i].index      = -1;
   vk->frame_mem[i].menu       = false;
   *id                         = (uintptr_t)i + 1;
   *cached                     = (props & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
      ? true : false;
   /* A word, as the RGB565 conversion reads (vulkan_frame_mem_find) */
   *pitch_align                = 4;
   return tex->mapped;
}

static void *vulkan_frame_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || (vk->flags & VK_FLAG_HW_ENABLE))
      return NULL;
   return vulkan_upload_mem_alloc(data, size, id, cached, pitch_align);
}

static void *vulkan_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   vk_t *vk = (vk_t*)data;
   bool cached;
   unsigned align;
   void *ptr = vulkan_upload_mem_alloc(data, size, id, &cached, &align);
   if (ptr)
      vk->frame_mem[*id - 1].menu = true;
   return ptr;
}

/* Never waits: the fence of the frame that last copied out of the
 * buffer is polled. A fence the acquire has since waited out and reset
 * says the copy is done; one submitted again since says nothing
 * either way, and the buffer is reported busy until it signals. */
static bool vulkan_frame_mem_ready(void *data, uintptr_t id)
{
   vk_t *vk = (vk_t*)data;
   struct vk_frame_mem *fm;
   int idx;

   if (!vk || !id || id > VK_FRAME_MEM_MAX)
      return true;
   fm  = &vk->frame_mem[id - 1];
   if ((idx = fm->index) == -2)
      return false;
   if (idx < 0)
      return true;
   if (     idx < VULKAN_MAX_SWAPCHAIN_IMAGES
         && vk->context->swapchain_fences_signalled[idx]
         && vk->context->swapchain_fences[idx] != VK_NULL_HANDLE
         && vkGetFenceStatus(vk->context->device,
            vk->context->swapchain_fences[idx]) != VK_SUCCESS)
      return false;
   fm->index = -1;
   return true;
}

/* Parked with the textures a frame in flight may still read, and
 * destroyed once nothing can */
static void vulkan_frame_mem_free(void *data, uintptr_t id)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !id || id > VK_FRAME_MEM_MAX)
      return;
   if (vk->menu.upload == id)
   {
      vk->menu.dirty[vk->menu.last_index] = false;
      vk->menu.upload = 0;
   }
   if (vk->frame_mem[id - 1].menu && vk->frame_mem[id - 1].index < 0)
      vulkan_destroy_texture(vk->context->device, &vk->frame_mem[id - 1].tex);
   else
      vulkan_texture_defer_copy(vk, &vk->frame_mem[id - 1].tex);
   vk->frame_mem[id - 1].index = -1;
}

/* The frame buffer @frame lies in, with the frame's texel origin in it,
 * when the GPU can copy the frame out of it where it is: whole rows
 * inside the buffer, a pitch and an origin on a texel, and for a frame
 * the compute pass converts, on a word. -1 otherwise. */
static int vulkan_frame_mem_find(vk_t *vk, const void *frame,
      unsigned dims, size_t pitch, unsigned *x, unsigned *y)
{
   unsigned i;
   uintptr_t p   = (uintptr_t)frame;
   unsigned bpp  = vulkan_format_to_bpp(vk->tex_fmt);
   unsigned w    = VIDEO_SCALE_W(dims);
   unsigned h    = VIDEO_SCALE_H(dims);
   bool convert = VK_REMAP_TO_TEXFMT(vk->tex_fmt) != vk->tex_fmt;

   if (!p || !bpp || !pitch || pitch % bpp || pitch < (size_t)w * bpp)
      return -1;
   for (i = 0; i < VK_FRAME_MEM_MAX; i++)
   {
      const struct vk_texture *tex = &vk->frame_mem[i].tex;
      uintptr_t base               = (uintptr_t)tex->mapped;
      /* The conversion reads uint words, including the word containing
       * the last pixel. A trailing partial word cannot be addressed. */
      size_t readable = convert ? tex->size & ~(size_t)3 : tex->size;
      size_t off;
      if (!base || p < base || p - base >= readable)
         continue;
      off = (size_t)(p - base);
      if (     off % bpp
            || readable - off < (size_t)w * bpp
            || (readable - off - (size_t)w * bpp) / pitch < (size_t)h - 1)
         return -1;
      *y = (unsigned)(off / pitch);
      *x = (unsigned)((off % pitch) / bpp);
      return (int)i;
   }
   return -1;
}

/* The frame out of frame buffer @i into this frame index's texture, on
 * the GPU, which reads it where the wrapper's push or the core put it.
 * The texture is made once at the frame's size. With @defer the copy is
 * left to the caller, from the buffer put there. */
static void vulkan_frame_mem_upload(vk_t *vk, struct vk_per_frame *chain,
      unsigned frame_index, int i, unsigned dims, size_t pitch,
      unsigned x, unsigned y, struct vk_texture *defer)
{
   struct vk_texture local;
   struct vk_texture *src = defer ? defer : &local;
   struct vk_frame_mem *fm = &vk->frame_mem[i];

   if (     chain->texture_optimal.memory == VK_NULL_HANDLE
         || chain->texture_optimal.dims   != dims
         || chain->texture_optimal.format != VK_REMAP_TO_TEXFMT(vk->tex_fmt))
   {
      GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
      chain->texture_optimal = vulkan_create_texture(vk,
            &chain->texture_optimal,
            VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims), vk->tex_fmt,
            NULL, NULL, VULKAN_TEXTURE_DYNAMIC);
   }

   if (fm->tex.flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = fm->tex.memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkFlushMappedMemoryRanges(vk->context->device, 1, &range);
   }

   src->type   = VULKAN_TEXTURE_STAGING;
   src->image  = VK_NULL_HANDLE;
   src->buffer = fm->tex.buffer;
   src->offset = 0;
   src->stride = pitch;
   src->format = vk->tex_fmt;
   src->dims   = dims;
   if (!defer)
      vulkan_copy_staging_to_dynamic(vk, vk->cmd, &chain->texture_optimal,
            src, x, y);
   fm->index  = (int)frame_index;
}

/**
 * FORWARD DECLARATIONS
 */
static void vulkan_set_viewport(void *data, unsigned dims,
      bool force_full, bool allow_rotate);

static void vulkan_lock_queue(void *handle);
static void vulkan_unlock_queue(void *handle);
static void vulkan_chain_wait_submissions(void *handle);

#ifdef HAVE_OVERLAY
static void vulkan_overlay_free(vk_t *vk);
static void vulkan_render_overlay(vk_t *vk, unsigned dims);
#endif
static void vulkan_viewport_info(void *data, struct video_viewport *vp);

/**
 * DISPLAY DRIVER
 */

/* Will do Y-flip later, but try to make it similar to GL. */
static const float vk_vertexes[8] = {
   0, 0,
   1, 0,
   0, 1,
   1, 1
};

static const float vk_tex_coords[8] = {
   0, 1,
   1, 1,
   0, 0,
   1, 0
};

static const float vk_colors[16] = {
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
   1.0f, 1.0f, 1.0f, 1.0f,
};

static void *gfx_display_vk_get_default_mvp(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return NULL;
   return &vk->mvp_no_rot;
}

static const float *gfx_display_vk_get_default_vertices(void)
{
   return &vk_vertexes[0];
}

static const float *gfx_display_vk_get_default_tex_coords(void)
{
   return &vk_tex_coords[0];
}

/* The size display draws are placed in: the swapchain's, or the window
 * UI image's while it is drawn */
static unsigned vulkan_display_dims(const vk_t *vk)
{
   if (vk->bloom.active)
      return vk->bloom.dims;
#ifdef HAVE_VIDEO_WINDOWS
   if (vk->windows.ui_pass_dims)
      return vk->windows.ui_pass_dims;
#endif
   return vk->context->swapchain_dims;
}

#ifdef HAVE_SHADERPIPELINE
static VkPipeline vulkan_effect_pipeline(vk_t *vk, struct vk_effect *fx,
      bool sdr);

static void gfx_display_vk_draw_pipeline(
      gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   static struct video_coords blank_coords;
   static struct video_coords mesh_coords;
   unsigned flags;
   float *params;
   vk_t *vk = (vk_t*)data;

   if (!vk || !draw || !draw->effect)
      return;

   draw->pos         = VIDEO_POS_PACK(0, 0);
   draw->matrix_data = NULL;
   params            = vk->display.effect_params;
   flags             = ((struct vk_effect*)draw->effect)->desc->flags;
   if (flags & GFX_EFFECT_MESH)
   {
      if (!p_disp || !p_disp->effect_mesh)
         return;
      mesh_coords.vertices = p_disp->effect_vertices;
      draw->coords         = &mesh_coords;
      /* The ribbons compute clip-space Y without the VBO's Y flip. */
      if (flags & GFX_EFFECT_RIBBON)
      {
         draw->backend_data = (void*)gfx_display_ribbon_ubo(p_disp, -1.0f);
         draw->backend_data_size = 51 * 4 * sizeof(float);
         return;
      }
      params[0] = p_disp->effect_time;
      params[1] = -1.0f;
      params[2] = draw->color ? draw->color[3] : 1.0f;
      draw->backend_data_size = 3 * sizeof(float);
   }
   else
   {
      unsigned dims = vulkan_display_dims(vk);
      params[0] = (float)VIDEO_SCALE_W(dims);
      params[1] = (float)VIDEO_SCALE_H(dims);
      params[2] = p_disp ? p_disp->effect_time : 0.0f;
      params[3] = (flags & GFX_EFFECT_YFLIP) ? -1.0f : 1.0f;
      draw->backend_data_size = sizeof(vk->display.effect_params);
      draw->coords          = &blank_coords;
      blank_coords.vertices = 4;
   }
   draw->backend_data = params;
}
#endif

/* Interleave one draw's streams into the vk_vertex layout. The static
 * fallback arrays vk_tex_coords and vk_colors only hold data for four
 * vertices, so past those the affected pipelines (which never read the
 * attributes) get constant defaults. */
static void gfx_display_vk_bake_vertices(struct vk_vertex *pv,
      const float *vertex, const float *tex_coord, const float *color,
      unsigned vertices, int use_default_tc, int use_default_color)
{
   unsigned i;
   for (i = 0; i < vertices; i++, pv++)
   {
      pv->x       = *vertex++;
      /* Y-flip. Vulkan is top-left clip space */
      pv->y       = 1.0f - (*vertex++);

      if (use_default_tc && i >= 4)
      {
         pv->tex_x = 0.0f;
         pv->tex_y = 0.0f;
      }
      else
      {
         pv->tex_x = *tex_coord++;
         pv->tex_y = *tex_coord++;
      }

      if (use_default_color && i >= 4)
         pv->color = RGBA16_WHITE;
      else
      {
         pv->color = rgba16_pack(color);
         color    += 4;
      }
   }
}

static void vulkan_deinit_effect_vbo(vk_t *vk)
{
   VkDevice device = vk->context->device;
   if (vk->effect_vbo.buffer != VK_NULL_HANDLE)
      vkDestroyBuffer(device, vk->effect_vbo.buffer, NULL);
   if (vk->effect_vbo.memory != VK_NULL_HANDLE)
      vkFreeMemory(device, vk->effect_vbo.memory, NULL);
   vk->effect_vbo.buffer   = VK_NULL_HANDLE;
   vk->effect_vbo.memory   = VK_NULL_HANDLE;
   vk->effect_vbo.src      = NULL;
   vk->effect_vbo.vertices = 0;
}

/* True when the effects' static VBO holds this exact vertex array. */
static bool vulkan_effect_vbo_matches(const vk_t *vk,
      const float *vertex, unsigned vertices)
{
   if (vk->effect_vbo.buffer == VK_NULL_HANDLE
         || vk->effect_vbo.src != vertex
         || vk->effect_vbo.vertices != vertices
         || vertices < 4)
      return false;
   return    !memcmp(vk->effect_vbo.head, vertex, sizeof(vk->effect_vbo.head))
          && !memcmp(vk->effect_vbo.tail, vertex + 2 * vertices - 4,
                sizeof(vk->effect_vbo.tail));
}

/* Bake an effect's interleaved vertices into a buffer of their own,
 * host-visible like the quad IBO, so the per-frame draw only binds it.
 * On any failure the buffer is left absent and the draw falls back to
 * the per-frame chain bake. */
static void vulkan_init_effect_vbo(vk_t *vk,
      const float *vertex, const float *tex_coord, const float *color,
      unsigned vertices, int use_default_tc, int use_default_color)
{
   VkResult res;
   void *mapped                            = NULL;
   VkDevice device                         = vk->context->device;
   VkDeviceSize vbo_size                   = (VkDeviceSize)vertices * sizeof(struct vk_vertex);
   VkBufferCreateInfo buffer_info;
   VkMemoryRequirements mem_reqs;
   VkMemoryAllocateInfo alloc;

   /* A submitted frame may still read the old buffer: it goes on the
    * deferred list, as a buffer-only texture, and retires once the
    * frames that could reference it have. */
   if (vk->effect_vbo.buffer != VK_NULL_HANDLE)
   {
      struct vk_texture *old = (struct vk_texture*)calloc(1, sizeof(*old));
      if (old)
      {
         old->buffer = vk->effect_vbo.buffer;
         old->memory = vk->effect_vbo.memory;
         old->type   = VULKAN_TEXTURE_STAGING;
         vk->effect_vbo.buffer = VK_NULL_HANDLE;
         vk->effect_vbo.memory = VK_NULL_HANDLE;
         vulkan_texture_defer(vk, old);
      }
      else
         vulkan_wait_own_submissions(vk);
      vulkan_deinit_effect_vbo(vk);
   }
   if (vertices < 4)
      return;

   buffer_info.sType                       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.pNext                       = NULL;
   buffer_info.flags                       = 0;
   buffer_info.size                        = vbo_size;
   buffer_info.usage                       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
   buffer_info.sharingMode                 = VK_SHARING_MODE_EXCLUSIVE;
   buffer_info.queueFamilyIndexCount       = 0;
   buffer_info.pQueueFamilyIndices         = NULL;

   res = vkCreateBuffer(device, &buffer_info, NULL, &vk->effect_vbo.buffer);
   if (res != VK_SUCCESS)
   {
      vk->effect_vbo.buffer = VK_NULL_HANDLE;
      return;
   }
   vkGetBufferMemoryRequirements(device, vk->effect_vbo.buffer, &mem_reqs);

   alloc.sType                             = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext                             = NULL;
   alloc.allocationSize                    = mem_reqs.size;
   alloc.memoryTypeIndex                   = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties,
         mem_reqs.memoryTypeBits,
           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);

   res = vulkan_allocate_cpu_write_memory(device,
         &vk->context->memory_properties, mem_reqs.memoryTypeBits,
         &alloc, &vk->effect_vbo.memory);
   if (res != VK_SUCCESS)
   {
      vkDestroyBuffer(device, vk->effect_vbo.buffer, NULL);
      vk->effect_vbo.buffer = VK_NULL_HANDLE;
      vk->effect_vbo.memory = VK_NULL_HANDLE;
      return;
   }
   vkBindBufferMemory(device, vk->effect_vbo.buffer, vk->effect_vbo.memory, 0);

   res = vkMapMemory(device, vk->effect_vbo.memory, 0, vbo_size, 0, &mapped);
   if (res != VK_SUCCESS || !mapped)
   {
      vulkan_deinit_effect_vbo(vk);
      return;
   }
   gfx_display_vk_bake_vertices((struct vk_vertex*)mapped,
         vertex, tex_coord, color, vertices,
         use_default_tc, use_default_color);
   vkUnmapMemory(device, vk->effect_vbo.memory);

   vk->effect_vbo.src      = vertex;
   vk->effect_vbo.vertices = vertices;
   memcpy(vk->effect_vbo.head, vertex, sizeof(vk->effect_vbo.head));
   memcpy(vk->effect_vbo.tail, vertex + 2 * vertices - 4,
         sizeof(vk->effect_vbo.tail));
}

/* Hands a mesh buffer to the deferred list, which retires it once no
 * frame that could read it is in flight. False if it cannot be listed;
 * the buffer then stays where it is. */
static bool vulkan_mesh_retire(vk_t *vk, unsigned slot)
{
   struct vk_texture *old = (struct vk_texture*)calloc(1, sizeof(*old));
   if (!old)
      return false;
   old->buffer = vk->meshes[slot].buffer;
   old->memory = vk->meshes[slot].memory;
   old->type   = VULKAN_TEXTURE_STAGING;
   vulkan_texture_defer(vk, old);
   vk->meshes[slot].buffer = VK_NULL_HANDLE;
   vk->meshes[slot].memory = VK_NULL_HANDLE;
   vk->meshes[slot].id     = 0;
   return true;
}

/* At teardown, with the device idle */
static void vulkan_deinit_meshes(vk_t *vk)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(vk->meshes); i++)
   {
      if (vk->meshes[i].buffer != VK_NULL_HANDLE)
         vkDestroyBuffer(vk->context->device, vk->meshes[i].buffer, NULL);
      if (vk->meshes[i].memory != VK_NULL_HANDLE)
         vkFreeMemory(vk->context->device, vk->meshes[i].memory, NULL);
      vk->meshes[i].buffer = VK_NULL_HANDLE;
      vk->meshes[i].memory = VK_NULL_HANDLE;
      vk->meshes[i].id     = 0;
   }
}

/* The slot whose buffer holds @mesh, made the first time it is drawn:
 * a free slot, or the one drawn longest ago once no frame in flight can
 * still read it. -1 when there is none to be had, and the mesh is
 * streamed instead. */
static int vulkan_mesh_slot(vk_t *vk, const gfx_display_mesh_t *mesh)
{
   VkResult res;
   VkBufferCreateInfo buffer_info;
   VkMemoryRequirements mem_reqs;
   VkMemoryAllocateInfo alloc;
   void *mapped                = NULL;
   VkDevice device             = vk->context->device;
   VkDeviceSize vbytes         = (VkDeviceSize)mesh->vertex_count
      * sizeof(gfx_display_mesh_vertex_t);
   VkDeviceSize ibytes         = (VkDeviceSize)mesh->index_count
      * sizeof(uint16_t);
   uint64_t oldest             = (uint64_t)-1;
   int slot                    = -1;
   int old                     = -1;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(vk->meshes); i++)
   {
      if (vk->meshes[i].buffer == VK_NULL_HANDLE)
      {
         if (slot < 0)
            slot = (int)i;
      }
      else if (vk->meshes[i].id == mesh->id)
         return (int)i;
      else if (vk->meshes[i].last_frame < oldest)
      {
         oldest = vk->meshes[i].last_frame;
         old    = (int)i;
      }
   }
   if (slot < 0)
   {
      if (     old < 0
            || vk->mesh_frame - oldest
               <= (uint64_t)vk->context->num_swapchain_images + 1
            || !vulkan_mesh_retire(vk, (unsigned)old))
         return -1;
      slot = old;
   }

   buffer_info.sType                 = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.pNext                 = NULL;
   buffer_info.flags                 = 0;
   buffer_info.size                  = vbytes + ibytes;
   buffer_info.usage                 = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT
                                     | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
   buffer_info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   buffer_info.queueFamilyIndexCount = 0;
   buffer_info.pQueueFamilyIndices   = NULL;
   if (vkCreateBuffer(device, &buffer_info, NULL,
            &vk->meshes[slot].buffer) != VK_SUCCESS)
   {
      vk->meshes[slot].buffer = VK_NULL_HANDLE;
      return -1;
   }
   vkGetBufferMemoryRequirements(device, vk->meshes[slot].buffer, &mem_reqs);
   alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext           = NULL;
   alloc.allocationSize  = mem_reqs.size;
   alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties,
         mem_reqs.memoryTypeBits,
           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
   res = vulkan_allocate_cpu_write_memory(device,
         &vk->context->memory_properties, mem_reqs.memoryTypeBits,
         &alloc, &vk->meshes[slot].memory);
   if (res != VK_SUCCESS)
   {
      vkDestroyBuffer(device, vk->meshes[slot].buffer, NULL);
      vk->meshes[slot].buffer = VK_NULL_HANDLE;
      vk->meshes[slot].memory = VK_NULL_HANDLE;
      return -1;
   }
   vkBindBufferMemory(device, vk->meshes[slot].buffer,
         vk->meshes[slot].memory, 0);
   res = vkMapMemory(device, vk->meshes[slot].memory, 0,
         vbytes + ibytes, 0, &mapped);
   if (res != VK_SUCCESS || !mapped)
   {
      vkDestroyBuffer(device, vk->meshes[slot].buffer, NULL);
      vkFreeMemory(device, vk->meshes[slot].memory, NULL);
      vk->meshes[slot].buffer = VK_NULL_HANDLE;
      vk->meshes[slot].memory = VK_NULL_HANDLE;
      return -1;
   }
   /* Stored as the mesh holds it: no conversion, no second copy */
   memcpy(mapped, mesh->vertices, (size_t)vbytes);
   if (ibytes)
      memcpy((uint8_t*)mapped + vbytes, mesh->indices, (size_t)ibytes);
   vkUnmapMemory(device, vk->meshes[slot].memory);

   vk->meshes[slot].id           = mesh->id;
   vk->meshes[slot].index_offset = vbytes;
   return slot;
}

static bool gfx_display_vk_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   /* The vertex stage's UBO, std140, written into the UBO chain */
   struct mesh_ubo
   {
      math_matrix_4x4 mvp;
      float tint[4];
      float music[8];
   } *ubo;
   struct vk_draw_triangles call;
   VkDeviceSize offset      = 0;
   VkBuffer buffer;
   struct vk_buffer_range range;
   struct vk_buffer_range ubo_range;
   vk_t *vk                 = (vk_t*)data;
   struct vk_texture *tex   = (struct vk_texture*)texture;
   bool strip;
   int slot;

   if (!vk || !mesh || !tex)
      return false;
   if (!mesh->id)
   {
      const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
      if (!stream || !stream->write || !vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
               (size_t)mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t), &range)) return false;
      if (!gfx_display_mesh_stream_fill(stream, mesh->vertex_count, (gfx_display_mesh_vertex_t*)range.data))
         return false;
      buffer = range.buffer; offset = range.offset;
      slot = -1;
   }
   else
   {
      if ((slot = vulkan_mesh_slot(vk, mesh)) < 0) return false;
      vk->meshes[slot].last_frame = vk->mesh_frame;
      buffer = vk->meshes[slot].buffer;
   }
   if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
            sizeof(*ubo), &ubo_range))
      return false;
   ubo = (struct mesh_ubo*)ubo_range.data;

   /* The display's 0..1 space is bottom-up, as draw() bakes it: y
    * becomes w - y, the homogeneous 1 - y, before the display's MVP */
   video_mvp_unit_mesh(ubo->mvp.data, mvp, 1);

   /* The whole display, as draw() sets it for a strip at the origin;
    * the viewport a quad before this one left is its own */
   vk->vk_vp.x        = 0;
   vk->vk_vp.y        = (int)VIDEO_SCALE_H(vulkan_display_dims(vk))
      - (int)VIDEO_SCALE_H(video_dims);
   vk->vk_vp.width    = VIDEO_SCALE_W(video_dims);
   vk->vk_vp.height   = VIDEO_SCALE_H(video_dims);
   vk->vk_vp.minDepth = 0.0f;
   vk->vk_vp.maxDepth = 1.0f;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   memcpy(ubo->tint, tint, sizeof(ubo->tint));
   memset(ubo->music, 0, sizeof(ubo->music));
   if (mesh->music)
   {
      memcpy(ubo->music, mesh->music, sizeof(ubo->music));
      ubo->music[7] = tex->format == VK_FORMAT_B8G8R8A8_UNORM ? 1.0f : 0.0f;
   }

   strip             = (mesh->topology == GFX_MESH_TRIANGLE_STRIP);
#ifdef VULKAN_HDR_SWAPCHAIN
   call.pipeline     = (vk->flags & VK_FLAG_SDR_PIPELINE)
      ? vk->display.mesh_pipelines_sdr[strip]
      : vk->display.mesh_pipelines[strip];
#else
   call.pipeline     = vk->display.mesh_pipelines[strip];
#endif
   if (mesh->music)
   {
#ifdef VULKAN_HDR_SWAPCHAIN
      call.pipeline = (vk->flags & VK_FLAG_SDR_PIPELINE) ? vk->display.music_pipeline_sdr : vk->display.music_pipeline;
#else
      call.pipeline = vk->display.music_pipeline;
#endif
   }
   if (call.pipeline == VK_NULL_HANDLE)
      return false;
   call.texture      = tex;
   call.sampler      = (tex->flags & VK_TEX_FLAG_MIPMAP)
      ? vk->samplers.mipmap_linear
      : ((tex->flags & VK_TEX_FLAG_DEFAULT_SMOOTH)
      ? vk->samplers.linear
      : vk->samplers.nearest);
   call.uniform      = ubo;
   call.uniform_size = sizeof(*ubo);
   call.vbo          = NULL;
   call.vertices     = 0;
   if (!vulkan_draw_bind_lent(vk, &call, &ubo_range))
      return true;

   vkCmdBindVertexBuffers(vk->cmd, 0, 1, &buffer, &offset);
   if (mesh->id && mesh->indices)
   {
      vkCmdBindIndexBuffer(vk->cmd, vk->meshes[slot].buffer,
            vk->meshes[slot].index_offset, VK_INDEX_TYPE_UINT16);
      vkCmdDrawIndexed(vk->cmd, mesh->index_count, 1, 0, 0, 0);
   }
   else
      vkCmdDraw(vk->cmd, mesh->vertex_count, 1, 0, 0);
   return true;
}

#if defined(HAVE_SHADERPIPELINE) || defined(VULKAN_HDR_SWAPCHAIN)
/* Fullscreen effects and linear UI textures share an MVP plus one vec4. */
static float *vulkan_display_map_params(vk_t *vk, struct vk_draw_triangles *call,
      struct vk_buffer_range *uniform, const void *mvp)
{
   call->uniform_size = sizeof(math_matrix_4x4) + 4 * sizeof(float);
   if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
            call->uniform_size, uniform))
      return NULL;
   memcpy(uniform->data, mvp, sizeof(math_matrix_4x4));
   call->uniform = NULL;
   return (float*)((uint8_t*)uniform->data + sizeof(math_matrix_4x4));
}
#endif

/* Unclipped display quads belong to the display target, not the core's
 * letterboxed viewport. Keep an explicit menu clip when one is active,
 * and leave the core's default clip unchanged after this draw. */
static void vulkan_display_draw_triangles(vk_t *vk,
      const struct vk_draw_triangles *call, const struct vk_buffer_range *lent)
{
   bool clipped = (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR) != 0;
   VkRect2D saved = vk->tracker.scissor;
   if (!clipped)
   {
      unsigned dims = vulkan_display_dims(vk);
      vk->tracker.scissor.offset.x = 0;
      vk->tracker.scissor.offset.y = 0;
      vk->tracker.scissor.extent.width = VIDEO_SCALE_W(dims);
      vk->tracker.scissor.extent.height = VIDEO_SCALE_H(dims);
      vk->flags |= VK_FLAG_TRACKER_USE_SCISSOR;
      vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   }
   vulkan_draw_triangles(vk, call, lent);
   if (!clipped)
   {
      vk->tracker.scissor = saved;
      vk->flags &= ~VK_FLAG_TRACKER_USE_SCISSOR;
      vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   }
}

static void gfx_display_vk_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   int use_default_tc, use_default_color;
   bool is_effect;
#ifdef HAVE_SHADERPIPELINE
   bool is_mesh;
#endif
   struct vk_buffer_range range;
   struct vk_texture *texture    = NULL;
   const float *vertex           = NULL;
   const float *tex_coord        = NULL;
   const float *color            = NULL;
   vk_t *vk                      = (vk_t*)data;

   if (!vk || !draw)
      return;

   texture                        = (struct vk_texture*)draw->texture;
   vertex                         = draw->coords->vertex;
   tex_coord                      = draw->coords->tex_coord;
   color                          = draw->coords->color;

   if (!vertex)
      vertex                      = &vk_vertexes[0];
   if (!tex_coord)
      tex_coord                   = &vk_tex_coords[0];
   if (!texture)
      texture                     = &vk->display.blank_texture;
   if (!color)
      color                       = &vk_colors[0];

   /* The static fallback arrays vk_tex_coords and vk_colors only
    * contain data for 4 vertices.  When a pipeline (e.g. the ribbon
    * menu shader) submits thousands of vertices without providing its
    * own tex_coord/color arrays, iterating past the 4th element would
    * read out of bounds.  The affected shaders never consume these
    * attributes, so fill constant defaults instead. */
   use_default_tc    = (tex_coord == vk_tex_coords);
   use_default_color = (color     == vk_colors);

   /* Per-element dynamic state, not the video viewport. Anything that
    * outlives this draw wants vk->video_vp. */
   vk->vk_vp.x                    = VIDEO_POS_X(draw->pos);
   vk->vk_vp.y                    = VIDEO_POS_FLIP_Y(
         VIDEO_SCALE_H(vulkan_display_dims(vk)), draw->pos, draw->dims);
   vk->vk_vp.width                = VIDEO_SCALE_W(draw->dims);
   vk->vk_vp.height               = VIDEO_SCALE_H(draw->dims);
   vk->vk_vp.minDepth             = 0.0f;
   vk->vk_vp.maxDepth             = 1.0f;

   vk->tracker.dirty             |= VULKAN_DIRTY_DYNAMIC_BIT;

   /* The menu effects draw the same vertices every frame: the ribbons
    * from the ribbon mesh's buffer, the others from a quad baked once
    * (see effect_vbo). Everything else is interleaved into this
    * frame's chain. */
   is_effect = false;
#ifdef HAVE_SHADERPIPELINE
   is_effect = draw->effect != NULL;
   /* The mesh effects read the mesh as it is stored, from the buffer
    * the mesh keeps; without one there is nothing they can be given,
    * and no effect this frame */
   is_mesh = is_effect && (((struct vk_effect*)draw->effect)->desc->flags
         & GFX_EFFECT_MESH);
   if (is_mesh)
   {
      const gfx_display_mesh_t *mesh = disp_get_ptr()->effect_mesh;
      int slot;
      if (!mesh || (slot = vulkan_mesh_slot(vk, mesh)) < 0)
         return;
      vk->meshes[slot].last_frame = vk->mesh_frame;
      range.buffer = vk->meshes[slot].buffer;
      range.offset = 0;
      range.data   = NULL;
   }
   else
#endif
   if (is_effect)
   {
      if (!vulkan_effect_vbo_matches(vk, vertex, draw->coords->vertices))
         vulkan_init_effect_vbo(vk, vertex, tex_coord, color,
               draw->coords->vertices, use_default_tc, use_default_color);
      if (vk->effect_vbo.buffer != VK_NULL_HANDLE)
      {
         range.buffer = vk->effect_vbo.buffer;
         range.offset = 0;
         range.data   = NULL;
         is_effect    = true;
      }
      else
         is_effect    = false;
   }
   if (!is_effect)
   {
      /* Bake interleaved VBO. Kinda ugly, we should probably try to move to
       * an interleaved model to begin with ... */
      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
               draw->coords->vertices * sizeof(struct vk_vertex), &range))
         return;
      gfx_display_vk_bake_vertices((struct vk_vertex*)range.data,
            vertex, tex_coord, color, draw->coords->vertices,
            use_default_tc, use_default_color);
   }

   switch (draw->effect ? 1 : 0)
   {
#ifdef HAVE_SHADERPIPELINE
      case 1:
         {
            struct vk_draw_triangles call;
            struct vk_buffer_range uniform;
            const struct vk_buffer_range *lent = NULL;

            call.pipeline = vulkan_effect_pipeline(vk,
                  (struct vk_effect*)draw->effect,
                  vk->bloom.active
                     ? vk->bloom.format == VK_FORMAT_R16G16B16A16_SFLOAT
                     : (vk->flags & VK_FLAG_SDR_PIPELINE) != 0);
            if (call.pipeline == VK_NULL_HANDLE)
               return;
            call.texture      = NULL;
            call.sampler      = VK_NULL_HANDLE;
            call.uniform      = draw->backend_data;
            call.uniform_size = draw->backend_data_size;
            call.vbo          = &range;
            call.vertices     = draw->coords->vertices;

            if (!is_mesh)
            {
               float *params = vulkan_display_map_params(vk, &call,
                     &uniform, &vk->mvp_no_rot);
               if (!params)
                  return;
               memcpy(params, draw->backend_data, 4 * sizeof(float));
               lent = &uniform;
            }
            vulkan_display_draw_triangles(vk, &call, lent);
         }
         break;
#endif

      default:
         {
            struct vk_draw_triangles call;
            /* Slot 0 = no blend, slot 1 = blend.  Both are TRIANGLE_STRIP
             * (every menu draw is a tristrip; see the comment on
             * display.pipelines for the layout). */
            unsigned
               disp_pipeline  = ((vk->flags & VK_FLAG_DISPLAY_BLEND) > 0);
#ifdef VULKAN_HDR_SWAPCHAIN
            call.pipeline     = (vk->flags & VK_FLAG_SDR_PIPELINE)
               ? vk->display.pipelines_sdr[disp_pipeline]
               : vk->display.pipelines[disp_pipeline];
#else
            call.pipeline     = vk->display.pipelines[disp_pipeline];
#endif
            if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC)
            {
#ifdef VULKAN_HDR_SWAPCHAIN
               VkPipeline plastic = (vk->flags & VK_FLAG_SDR_PIPELINE)
                  ? vk->display.pipelines_sdr[2] : vk->display.pipelines[2];
#else
               VkPipeline plastic = vk->display.pipelines[2];
#endif
               if (plastic != VK_NULL_HANDLE)
                  call.pipeline = plastic;
            }
            call.texture      = texture;
            call.sampler      = (texture->flags & VK_TEX_FLAG_MIPMAP)
               ? vk->samplers.mipmap_linear
               : ((texture->flags & VK_TEX_FLAG_DEFAULT_SMOOTH)
               ? vk->samplers.linear
               : vk->samplers.nearest);
            call.uniform      = draw->matrix_data
               ? draw->matrix_data : &vk->mvp_no_rot;
            call.uniform_size = sizeof(math_matrix_4x4);
            call.vbo          = &range;
            call.vertices     = draw->coords->vertices;
#ifdef VULKAN_HDR_SWAPCHAIN
            /* A half-float texture is linear scRGB: into the HDR UI layer
             * through the inverse of the composite's encode, which takes
             * the menu nits and the composite's gamut after the MVP. */
            if (     (vk->flags & VK_FLAG_SDR_PIPELINE)
                  && texture->format == VK_FORMAT_R16G16B16A16_SFLOAT
                  && vk->display.pipeline_linear_sdr != VK_NULL_HANDLE)
            {
               struct vk_buffer_range uniform;
               float *params = vulkan_display_map_params(vk, &call,
                     &uniform, call.uniform);
               if (!params)
                  return;
               params[0] = vk->hdr.menu_nits;
               params[1] = (float)vk->hdr.ubo_values.expand_gamut;
               params[2] = params[3] = 0.0f;
               call.pipeline = vk->display.pipeline_linear_sdr;
               vulkan_display_draw_triangles(vk, &call, &uniform);
               break;
            }
#endif

            vulkan_display_draw_triangles(vk, &call, NULL);
         }
         break;
   }
}

static void gfx_display_vk_blend_begin(void *data)
{
   vk_t *vk = (vk_t*)data;

   if (vk)
      vk->flags |=  VK_FLAG_DISPLAY_BLEND;
}

static void gfx_display_vk_blend_end(void *data)
{
   vk_t *vk = (vk_t*)data;

   if (vk)
      vk->flags &= ~VK_FLAG_DISPLAY_BLEND;
}

static void gfx_display_vk_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   vk_t *vk                          = (vk_t*)data;

   /* Clamp scissor offsets to non-negative values.
    * Negative offsets violate VUID-vkCmdSetScissor-x-00595 /
    * VUID-vkCmdSetScissor-y-00596. */
   vk->tracker.scissor.offset.x      = (x < 0) ? 0 : x;
   vk->tracker.scissor.offset.y      = (y < 0) ? 0 : y;
   vk->tracker.scissor.extent.width  = width;
   vk->tracker.scissor.extent.height = height;
   vk->flags                        |= VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty                |= VULKAN_DIRTY_DYNAMIC_BIT;
}

static void gfx_display_vk_scissor_end(void *data, unsigned video_dims)
{
   vk_t *vk                 = (vk_t*)data;

   vk->flags               &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty       |=  VULKAN_DIRTY_DYNAMIC_BIT;
}

/**
 * FONT DRIVER
 */

/* Copies each of the atlas's dirty rectangles into the staging texture
 * and adds it to what the next upload sends, as much of it as the
 * texture holds - an atlas the textures could not follow is larger than
 * them. Whole cells go across, so no texel of a cell's earlier glyph is
 * left beside a smaller one for filtering to pick up. */
static INLINE void vulkan_font_update_dirty(vulkan_raster_t *font)
{
   unsigned i, row;
   unsigned n  = font_atlas_dirty_rects(font->atlas);
   unsigned tw = VIDEO_SCALE_W(font->texture.dims);
   unsigned th = VIDEO_SCALE_H(font->texture.dims);
   size_t esz  = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
         ? sizeof(uint16_t) : sizeof(uint8_t);

   for (i = 0; i < n; i++)
   {
      unsigned xy0, xy1, x0, y0, x1, y1;
      font_atlas_dirty_rect(font->atlas, i, &xy0, &xy1);
      x0 = VIDEO_SCALE_W(xy0);
      y0 = VIDEO_SCALE_H(xy0);
      x1 = VIDEO_SCALE_W(xy1);
      y1 = VIDEO_SCALE_H(xy1);
      if (x1 > tw)
         x1 = tw;
      if (y1 > th)
         y1 = th;
      if (x1 <= x0 || y1 <= y0)
         continue;
      for (row = y0; row < y1; row++)
         memcpy((uint8_t*)font->texture.mapped
                  + (size_t)row * font->texture.stride + (size_t)x0 * esz,
               font->atlas->buffer
                  + ((size_t)row * font->atlas->width + x0) * esz,
               (size_t)(x1 - x0) * esz);
      font_dirty_rects_add(font->dirty_rect, &font->dirty_rects,
            xy0, VIDEO_SCALE_PACK(x1, y1));
   }
}

/* Makes the staging and the sampled texture anew at the atlas's size,
 * when it has grown, with the whole atlas to upload. The old pair may
 * still be bound by a frame in flight, so it is parked rather than
 * destroyed; if the new one cannot be made, the old one stays. */
static void vulkan_font_follow_atlas(vulkan_raster_t *font)
{
   struct vk_texture staging, optimal;
   VkFormat tex_fmt;

   if (     font->atlas->width  == VIDEO_SCALE_W(font->texture.dims)
         && font->atlas->height == VIDEO_SCALE_H(font->texture.dims))
      return;

   tex_fmt = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
         ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
   staging = vulkan_create_texture(font->vk, NULL,
         font->atlas->width, font->atlas->height, tex_fmt,
         font->atlas->buffer, NULL, VULKAN_TEXTURE_STAGING);
   if (staging.memory == VK_NULL_HANDLE)
      return;
   if (vkMapMemory(font->vk->context->device, staging.memory,
            staging.offset, VK_WHOLE_SIZE, 0, &staging.mapped)
         != VK_SUCCESS)
   {
      staging.mapped = NULL;
      vulkan_destroy_texture(font->vk->context->device, &staging);
      return;
   }
   optimal = vulkan_create_texture(font->vk, NULL,
         font->atlas->width, font->atlas->height, tex_fmt, NULL,
         NULL, VULKAN_TEXTURE_DYNAMIC);
   if (optimal.memory == VK_NULL_HANDLE)
   {
      vulkan_destroy_texture(font->vk->context->device, &staging);
      return;
   }

   vulkan_texture_defer_copy(font->vk, &font->texture);
   vulkan_texture_defer_copy(font->vk, &font->texture_optimal);
   font->texture         = staging;
   font->texture_optimal = optimal;
   font->atlas->dirty    = false;
   font->dirty_rects     = 1;
   font->dirty_rect[0][0] = 0;
   font->dirty_rect[0][1] = VIDEO_SCALE_PACK(font->atlas->width,
         font->atlas->height);
   font->needs_update    = true;
}

static void vulkan_font_free(void *data, bool is_threaded)
{
   vulkan_raster_t *font = (vulkan_raster_t*)data;
   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   if (font->vk && font->vk->context && font->vk->context->device)
   {
      /* This runs on the video thread (font frees are dispatched
       * through video_thread_texture_handle), which serialises it
       * against command-buffer recording. The atlas may still be
       * bound by a frame in flight, so it is parked rather than
       * destroyed, and no queue is drained for a font. */
      vulkan_texture_defer_copy(font->vk, &font->texture);
      vulkan_texture_defer_copy(font->vk, &font->texture_optimal);
   }

   free(font->acc);
   free(font);
}

static void *vulkan_font_init(void *data,
      const char *font_path, float font_size,
      bool is_threaded)
{
   vulkan_raster_t *font;
   vk_t *vk                       = (vk_t*)data;

   /* This initialiser runs from the menu layer on a layout change
    * (a DPI or dimension change), which on Android can land in the
    * middle of a surface loss / driver bring-up: the video driver
    * data or its Vulkan context can be absent, or the device gone.
    * Creating GPU objects through a dead device faults inside the
    * ICD (seen in the field as a SIGSEGV in the Adreno driver's
    * vkCreateBuffer, reached from materialui_layout()), so refuse
    * here instead. Callers treat a NULL font as "keep the previous
    * one / draw no text", and the next layout pass rebuilds it.
    * vulkan_font_free() already guards on exactly this triple. */
   if (!vk || !vk->context || vk->context->device == VK_NULL_HANDLE)
      return NULL;

   if (!(font = (vulkan_raster_t*)calloc(1, sizeof(*font))))
      return NULL;

   font->vk = vk;

   {
      enum font_atlas_format fmt = FONT_ATLAS_FORMAT_A8;
#ifdef VULKAN_HDR_SWAPCHAIN
      /* When the swapchain is HDR, ask for a higher-precision
       * coverage atlas (same policy as the d3d12 driver). */
      if (     font->vk->context->swapchain_format
                  == VK_FORMAT_R16G16B16A16_SFLOAT
            || font->vk->context->swapchain_format
                  == VK_FORMAT_A2B10G10R10_UNORM_PACK32)
         fmt = FONT_ATLAS_FORMAT_A16;
#endif
      if (!font_renderer_create_default(
               &font->font_driver,
               &font->font_data, font_path, font_size, fmt))
      {
         free(font);
         return NULL;
      }
   }

   font->atlas   = font->font_driver->get_atlas(font->font_data);
   {
      /* font.frag samples channel .x, so R16_UNORM is a drop-in for
       * R8_UNORM; the HDR font pipeline itself already exists. */
      VkFormat tex_fmt = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
            ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM;
      font->texture = vulkan_create_texture(font->vk, NULL,
            font->atlas->width, font->atlas->height, tex_fmt, font->atlas->buffer,
            NULL, VULKAN_TEXTURE_STAGING);

      /* vulkan_create_texture() fails soft (it returns a zeroed
       * texture) on creation or allocation failure, which is a real
       * outcome right after an Android wake: the first allocations
       * against a recovering device can return errors before
       * anything else notices. The glyph upload path writes through
       * texture.mapped unconditionally, so a failure has to be
       * turned into a failed font init here, not discovered as a
       * NULL/garbage dereference later. */
      if (font->texture.memory == VK_NULL_HANDLE)
         goto error;

      {
         struct vk_texture *texture = &font->texture;
         if (vkMapMemory(font->vk->context->device, texture->memory,
                  texture->offset, VK_WHOLE_SIZE, 0, &texture->mapped)
               != VK_SUCCESS)
         {
            /* pData is only written on success. */
            texture->mapped = NULL;
            goto error;
         }
      }

      font->texture_optimal = vulkan_create_texture(font->vk, NULL,
            font->atlas->width, font->atlas->height, tex_fmt, NULL,
            NULL, VULKAN_TEXTURE_DYNAMIC);

      if (font->texture_optimal.memory == VK_NULL_HANDLE)
         goto error;
   }

   /* The atlas may grow, up to the largest image the device makes */
   font->atlas->max_dims = VIDEO_SCALE_PACK(
         font->vk->context->gpu_properties.limits.maxImageDimension2D,
         font->vk->context->gpu_properties.limits.maxImageDimension2D);

   /* Initial upload is full atlas. */
   font->dirty_rects      = 1;
   font->dirty_rect[0][0] = 0;
   font->dirty_rect[0][1] = VIDEO_SCALE_PACK(font->atlas->width,
         font->atlas->height);
   font->needs_update = true;

   return font;

error:
   /* Nothing has been submitted to a queue on behalf of this font
    * yet, so the partially built objects can be destroyed
    * immediately; vulkan_destroy_texture() unmaps before freeing and
    * is a no-op on handles that were never created. */
   vulkan_destroy_texture(vk->context->device, &font->texture);
   vulkan_destroy_texture(vk->context->device, &font->texture_optimal);
   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);
   free(font);
   return NULL;
}

static int vulkan_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   const struct font_glyph* (*get_glyph)(void*, uint32_t);
   void *font_data;
   vulkan_raster_t *font = (vulkan_raster_t*)data;
   int width             = 0;

   if (     !font
         || !font->font_driver
         || !font->font_data )
      return 0;

   get_glyph = font->font_driver->get_glyph;
   font_data = font->font_data;
   /* Every lookup, the fallback glyph's included (it is evicted like
    * any other slot under atlas pressure), is paired with an upload of
    * its cell, so no cell is stranded once an unrelated glyph's update
    * clears the dirty flag. */
#define FONT_MEASURE_DIRTY(glyph) \
   do \
   { \
      (void)(glyph); \
      if (font->atlas->dirty) \
      { \
         vulkan_font_update_dirty(font); \
         font->atlas->dirty = false; \
         font->needs_update = true; \
      } \
   } while (0)
#define FONT_MEASURE_SUM width
#include "../font_measure.h"
   return (int)(width * scale);
}

/* Uploads the atlas rectangle dirtied since the last upload, on a
 * one-shot staging command buffer submitted ahead of the frame in
 * queue order, so the draw that samples it - now or at block flush -
 * sees it. No-op when nothing is dirty. */
static void vulkan_font_upload_atlas(vk_t *vk, vulkan_raster_t *font)
{
   if (font->needs_update)
   {
      struct vk_texture *dynamic_tex = &font->texture_optimal;
      struct vk_texture *staging_tex = &font->texture;
      /* Bytes per texel of the atlas: R8_UNORM normally, R16_UNORM
       * for the A16 atlas an HDR swapchain asks for. The mapped-range
       * flush and the buffer-image copy must agree on this, or the
       * flushed span does not cover the bytes the copy reads. */
      unsigned bpp                   = vulkan_format_to_bpp(
            staging_tex->format);

      if (!bpp)
         bpp                         = 1;

      {
         /* Each region clamped to the staging texture bounds both its
          * flush and its copy; one clamped to nothing - the atlas grew
          * and the textures could not follow - is dropped */
         VkBufferImageCopy   region[FONT_ATLAS_DIRTY_MAX];
         VkMappedMemoryRange mem_range[FONT_ATLAS_DIRTY_MAX];
         unsigned sw   = VIDEO_SCALE_W(staging_tex->dims);
         unsigned sh   = VIDEO_SCALE_H(staging_tex->dims);
         unsigned i, kept = 0;
         bool manual   = (staging_tex->flags
                  & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
               && staging_tex->memory != VK_NULL_HANDLE;
         bool full_copy;

         for (i = 0; i < font->dirty_rects && i < FONT_ATLAS_DIRTY_MAX; i++)
         {
            unsigned dx = VIDEO_SCALE_W(font->dirty_rect[i][0]);
            unsigned dy = VIDEO_SCALE_H(font->dirty_rect[i][0]);
            unsigned x1 = VIDEO_SCALE_W(font->dirty_rect[i][1]);
            unsigned y1 = VIDEO_SCALE_H(font->dirty_rect[i][1]);
            unsigned dw, dh;
            if (x1 > sw)
               x1 = sw;
            if (y1 > sh)
               y1 = sh;
            if (x1 <= dx || y1 <= dy)
               continue;
            dw = x1 - dx;
            dh = y1 - dy;

            if (manual)
            {
               /* 256 is the largest nonCoherentAtomSize the spec
                * allows, so a range aligned to it is aligned on every
                * device. */
               VkDeviceSize atom_size    = 256;
               VkDeviceSize flush_offset = (VkDeviceSize)dy * staging_tex->stride
                                         + (VkDeviceSize)dx * bpp;
               VkDeviceSize flush_end    = (VkDeviceSize)(dy + dh - 1)
                                         * staging_tex->stride
                                         + (VkDeviceSize)(dx + dw) * bpp;
               VkDeviceSize flush_size;
               flush_offset = flush_offset & ~(atom_size - 1);
               flush_size   = (flush_end - flush_offset + atom_size - 1)
                            & ~(atom_size - 1);
               /* Past the texture's bytes: to the allocation's end,
                * which the whole-allocation mapping reaches. */
               if (flush_offset + flush_size > staging_tex->size)
                  flush_size = VK_WHOLE_SIZE;
               mem_range[kept].sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
               mem_range[kept].pNext  = NULL;
               mem_range[kept].memory = staging_tex->memory;
               mem_range[kept].offset = flush_offset;
               mem_range[kept].size   = flush_size;
            }

            /* bufferOffset is in bytes; bufferRowLength is in
             * TEXELS. For R8 the two coincide with the byte stride,
             * for R16 they do not. */
            region[kept].bufferOffset                    =
               (VkDeviceSize)dy * staging_tex->stride
                  + (VkDeviceSize)dx * bpp;
            region[kept].bufferRowLength                 =
               (uint32_t)(staging_tex->stride / bpp);
            region[kept].bufferImageHeight               = 0;
            region[kept].imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
            region[kept].imageSubresource.mipLevel       = 0;
            region[kept].imageSubresource.baseArrayLayer = 0;
            region[kept].imageSubresource.layerCount     = 1;
            region[kept].imageOffset.x                   = (int32_t)dx;
            region[kept].imageOffset.y                   = (int32_t)dy;
            region[kept].imageOffset.z                   = 0;
            region[kept].imageExtent.width               = dw;
            region[kept].imageExtent.height              = dh;
            region[kept].imageExtent.depth               = 1;
            kept++;
         }

         if (!kept)
         {
            font->dirty_rects  = 0;
            font->needs_update = false;
            return;
         }

         if (manual)
            vkFlushMappedMemoryRanges(vk->context->device, kept, mem_range);

         /* UNDEFINED as oldLayout lets the implementation discard the
          * whole image. That is only sound when the copy rewrites every
          * texel - the initial full-atlas upload. Later uploads are
          * incremental rects covering a few glyphs, and must preserve
          * what lies outside them. */
         full_copy =    kept == 1
                     && region[0].imageOffset.x == 0
                     && region[0].imageOffset.y == 0
                     && region[0].imageExtent.width
                        == VIDEO_SCALE_W(dynamic_tex->dims)
                     && region[0].imageExtent.height
                        == VIDEO_SCALE_H(dynamic_tex->dims);
         {
            VkCommandBuffer staging_cmd = vulkan_upload_batch_cmd(vk);
            VkImageLayout old_layout    = full_copy
               ? VK_IMAGE_LAYOUT_UNDEFINED
               : dynamic_tex->layout;

            if (staging_cmd == VK_NULL_HANDLE)
               return;

            /* Naming the real source scope also gives this barrier a
             * non-empty first synchronisation scope, which covers
             * commands submitted earlier to the same queue and so
             * orders the transfer against frames still in flight that
             * are sampling the atlas. TOP_OF_PIPE ordered nothing. */
            VULKAN_IMAGE_LAYOUT_TRANSITION(
                  staging_cmd,
                  dynamic_tex->image,
                  old_layout,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  (old_layout == VK_IMAGE_LAYOUT_UNDEFINED)
                     ? 0
                     : VK_ACCESS_SHADER_READ_BIT,
                  VK_ACCESS_TRANSFER_WRITE_BIT,
                  (old_layout == VK_IMAGE_LAYOUT_UNDEFINED)
                     ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                     : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT);

            vkCmdCopyBufferToImage(
                  staging_cmd,
                  staging_tex->buffer,
                  dynamic_tex->image,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  kept,
                  region);

            VULKAN_IMAGE_LAYOUT_TRANSITION(
                  staging_cmd,
                  dynamic_tex->image,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_ACCESS_TRANSFER_WRITE_BIT,
                  VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

            /* The batch lands ahead of this frame's command buffer in
             * queue submission order and the trailing barrier makes it
             * visible to the fragment stage, so the glyphs drawn below
             * sample the updated atlas without a CPU wait. */
            dynamic_tex->layout =
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

            font->dirty_rects  = 0;
            font->needs_update = false;
         }
      }
   }
}

static void vulkan_font_draw_range(vk_t *vk, vulkan_raster_t *font);

static void vulkan_font_render_msg(
      void *userdata,
      void *data,
      const char *msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   float color[4];
   int drop_x, drop_y;
   bool full_screen;
   enum text_alignment text_align;
   const struct font_glyph *glyph_q;
   float x, y, scale, drop_mod, drop_alpha;
   float inv_tex_size_x, inv_tex_size_y, inv_win_width, inv_win_height;
   float win_width;
   float scale_iww, scale_iwh;           /* pre-multiplied scale * inv_win */
   const struct font_glyph *(*get_glyph)(void*, uint32_t);
   void *font_data;
   int has_drop, needs_align;
   vulkan_raster_t *font            = (vulkan_raster_t*)data;
   vk_t *vk                         = (vk_t*)userdata;

   if (!font || !msg || !*msg || !vk)
      return;

   /* Asked for before anything is laid out: it may have grown, and the
    * texture coordinates are taken from the texture's size */
   if (font->font_driver && font->font_data)
   {
      font->atlas = font->font_driver->get_atlas(font->font_data);
      vulkan_font_follow_atlas(font);
   }


   font_driver_resolve_params(params, &rp);
   x           = rp.x;
   y           = rp.y;
   scale       = rp.scale;
   full_screen = rp.full_screen;
   text_align  = rp.text_align;
   drop_x      = rp.drop_x;
   drop_y      = rp.drop_y;
   drop_mod    = rp.drop_mod;
   drop_alpha  = rp.drop_alpha;
   if (rp.color_hp)
   {
      color[0] = rp.color_hp[0];
      color[1] = rp.color_hp[1];
      color[2] = rp.color_hp[2];
      color[3] = rp.color_hp[3];
   }
   else
   {
      color[0] = rp.color[0];
      color[1] = rp.color[1];
      color[2] = rp.color[2];
      color[3] = rp.color[3];
   }
   /* If alpha is 0.0f, turn it into default 1.0f */
   if (color[3] <= 0.0f)
      color[3] = 1.0f;


   vulkan_set_viewport(vk, vk->video_dims, full_screen, false);

   /* Compute max glyphs for VBO allocation.
    * Line scan below discovers actual length; this uses strlen
    * only for the allocation upper bound. */
   {
      size_t max_glyphs = msg_len;
      if (drop_x || drop_y)
         max_glyphs *= 2;

      if (font->block)
      {
         /* Gather into the block; the draw happens at flush */
         unsigned need = font->acc_count + (unsigned)(4 * max_glyphs);
         if (need > font->acc_cap)
         {
            unsigned cap = font->acc_cap ? font->acc_cap : 1024;
            struct vk_vertex *acc;
            while (cap < need)
               cap *= 2;
            if (!(acc = (struct vk_vertex*)realloc(font->acc,
                        cap * sizeof(*acc))))
               return;
            font->acc     = acc;
            font->acc_cap = cap;
         }
         font->pv = font->acc + font->acc_count;
      }
      else if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
            4 * sizeof(struct vk_vertex) * max_glyphs, &font->range))
         return;
      else
         font->pv = (struct vk_vertex*)font->range.data;
   }

   font->vertices   = 0;
   glyph_q          = (font->font_driver)
      ? font->font_driver->get_glyph(font->font_data, '?') : NULL;

   /* Pair the fallback-glyph lookup with an upload like every other
    * lookup, in case '?' was just (re)rasterized after eviction. */
   if (glyph_q && font->atlas->dirty)
   {
      vulkan_font_update_dirty(font);
      font->atlas->dirty = false;
      font->needs_update = true;
   }
   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height      = line_metrics->height * scale / VIDEO_SCALE_H(vk->vp.dims);

   /* Hoist reciprocals, function pointer, and pre-multiplied factors. */
   inv_tex_size_x   = 1.0f / VIDEO_SCALE_W(font->texture.dims);
   inv_tex_size_y   = 1.0f / VIDEO_SCALE_H(font->texture.dims);
   win_width        = VIDEO_SCALE_W(vk->vp.dims) / rp.x_scale;
   inv_win_width    = 1.0f / win_width;
   inv_win_height   = 1.0f / VIDEO_SCALE_H(vk->vp.dims);
   scale_iww        = scale * inv_win_width;
   scale_iwh        = scale * inv_win_height;
   get_glyph        = font->font_driver->get_glyph;
   font_data        = font->font_data;

   has_drop         = (drop_x || drop_y);
   needs_align      = (text_align != TEXT_ALIGN_LEFT);

   /* Pre-compute per-pass constants: base X in NDC (pixel-snapped),
    * shadow color, and shadow Y origin. */
   {
      uint64_t vk_color, vk_color_dark = 0;
      float fg_base_x, sh_base_x, sh_y_origin;
      float fg_x = 0.0f, fg_y = 0.0f, sh_x = 0.0f, sh_y = 0.0f;

      vk_color         = rgba16_pack(color);

      fg_base_x        = roundf(x * win_width) * inv_win_width;

      sh_base_x        = 0.0f;
      sh_y_origin      = 0.0f;
      if (has_drop)
      {
         float dark[4];
         dark[0]         = color[0] * drop_mod;
         dark[1]         = color[1] * drop_mod;
         dark[2]         = color[2] * drop_mod;
         dark[3]         = color[3] * drop_alpha;
         vk_color_dark   = rgba16_pack(dark);
         sh_base_x       = roundf((x + scale * drop_x
                              * inv_win_width) * win_width)
                              * inv_win_width;
         sh_y_origin     = y + scale * drop_y * inv_win_height;
      }

      /* One pass over the string: each glyph is looked up once and
       * emits its shadow quad and its foreground quad, sharing the
       * texture coordinates and the glyph size between them. */
#define FONT_LAYOUT_ALIGNED needs_align
#define FONT_LAYOUT_DIRTY(glyph) \
      do \
      { \
         (void)(glyph); \
         if (font->atlas->dirty) \
         { \
            vulkan_font_update_dirty(font); \
            font->atlas->dirty = false; \
            font->needs_update = true; \
         } \
      } while (0)
#define FONT_LAYOUT_LINE(line, width, count, bytes) \
      do \
      { \
         /* Per-line Y in NDC (pixel-snapped), X adjusted for \
          * alignment */ \
         float align_ndc = 0.0f; \
         (void)(count); \
         if (needs_align) \
         { \
            float total = (width) * scale_iww; \
            align_ndc   = (text_align == TEXT_ALIGN_RIGHT) \
               ? total : total * 0.5f; \
         } \
         fg_y = roundf((1.0f - (y - (float)(line) * line_height)) \
               * VIDEO_SCALE_H(vk->vp.dims)) * inv_win_height; \
         fg_x = fg_base_x - align_ndc; \
         if (has_drop) \
         { \
            sh_y = roundf((1.0f - (sh_y_origin \
                        - (float)(line) * line_height)) \
                  * VIDEO_SCALE_H(vk->vp.dims)) * inv_win_height; \
            sh_x = sh_base_x - align_ndc; \
         } \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         /* Texture coordinates - shared between shadow and fg */ \
         float ftx = VIDEO_SCALE_W((glyph)->atlas_pos) * inv_tex_size_x; \
         float fty = VIDEO_SCALE_H((glyph)->atlas_pos) * inv_tex_size_y; \
         float ftw = VIDEO_SCALE_W((glyph)->dims) * inv_tex_size_x; \
         float fth = VIDEO_SCALE_H((glyph)->dims) * inv_tex_size_y; \
         /* Pre-scaled glyph size and per-glyph offset */ \
         float fw  = VIDEO_SCALE_W((glyph)->dims) * scale_iww; \
         float fh  = VIDEO_SCALE_H((glyph)->dims) * scale_iwh; \
         float gox = ((glyph)->draw_offset_x + (pen_x)) * scale_iww; \
         float goy = ((glyph)->draw_offset_y + (pen_y)) * scale_iwh; \
         if (has_drop) \
         { \
            struct vk_vertex *pv = font->pv + font->vertices; \
            VULKAN_WRITE_QUAD_VBO(pv, sh_x + gox, sh_y + goy, \
                  fw, fh, ftx, fty, ftw, fth, vk_color_dark); \
            font->vertices += 4; \
         } \
         { \
            struct vk_vertex *pv = font->pv + font->vertices; \
            VULKAN_WRITE_QUAD_VBO(pv, fg_x + gox, fg_y + goy, \
                  fw, fh, ftx, fty, ftw, fth, vk_color); \
            font->vertices += 4; \
         } \
      } while (0)
#include "../font_layout.h"
   }

   /* â”€â”€ Flush: atlas upload + draw â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    * Inlined from the former vulkan_font_flush().  By issuing the
    * Vulkan commands directly we eliminate:
    *   - packing/unpacking through struct vk_draw_triangles
    *   - the generic vulkan_draw_triangles() indirection
    *   - the null-check on texture->image (always valid for fonts)
    */

   /* With a block bound the atlas goes up once, at flush, for every
    * glyph the block's strings discovered */
   if (!font->block)
      vulkan_font_upload_atlas(vk, font);

   if (font->block)
   {
      font->acc_count               += font->vertices;
      font->block->carr.coords.vertices = font->acc_count;
      font->block->fullscreen        = full_screen;
      return;
   }

   vulkan_font_draw_range(vk, font);
}

/* Draws font->vertices glyph vertices from font->range with the atlas
 * bound; viewport and dynamic state are taken from vk as set by the
 * caller. */
static void vulkan_font_draw_range(vk_t *vk, vulkan_raster_t *font)
{
   /* Transition the font atlas texture for shader reads.
    * The font texture_optimal is always a valid VkImage. */
   if (font->texture_optimal.image)
      vulkan_transition_texture(vk, vk->cmd, &font->texture_optimal);

   /* Pipeline and dynamic state. */
   {
#ifdef VULKAN_HDR_SWAPCHAIN
      VkPipeline font_pipe = (vk->flags & VK_FLAG_SDR_PIPELINE)
         ? vk->pipelines.font_sdr
         : vk->pipelines.font;
#else
      VkPipeline font_pipe = vk->pipelines.font;
#endif
   if (font->block && font->block->xmb_plastic)
   {
#ifdef VULKAN_HDR_SWAPCHAIN
      VkPipeline plastic = (vk->flags & VK_FLAG_SDR_PIPELINE)
         ? vk->pipelines.xmb_font_sdr : vk->pipelines.xmb_font;
#else
      VkPipeline plastic = vk->pipelines.xmb_font;
#endif
      if (plastic)
         font_pipe = plastic;
   }
   if (font_pipe != vk->tracker.pipeline)
   {
      VkRect2D sci;
      vkCmdBindPipeline(vk->cmd,
            VK_PIPELINE_BIND_POINT_GRAPHICS, font_pipe);
      vk->tracker.pipeline = font_pipe;
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;

      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);
      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }
   else if (vk->tracker.dirty & VULKAN_DIRTY_DYNAMIC_BIT)
   {
      VkRect2D sci;
      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);
      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }
   } /* end of font_pipe scope */

   /* Descriptor set: UBO (mvp) + combined image sampler (font atlas). */
   {
      VkDescriptorSet set;
      struct vk_buffer_range ubo_range;

      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
               sizeof(vk->mvp), &ubo_range))
         return;

      memcpy(ubo_range.data, &vk->mvp, sizeof(vk->mvp));

      set = vulkan_descriptor_manager_alloc(
            vk->context->device,
            &vk->chain->descriptor_manager);
      if (set == VK_NULL_HANDLE)
         return;

      vulkan_write_quad_descriptors(
            vk->context->device,
            set,
            ubo_range.buffer,
            ubo_range.offset,
            sizeof(vk->mvp),
            &font->texture_optimal,
            vk->samplers.mipmap_linear);

      vkCmdBindDescriptorSets(vk->cmd,
            VK_PIPELINE_BIND_POINT_GRAPHICS,
            vk->pipelines.layout, 0,
            1, &set, 0, NULL);

      vk->tracker.view    = VK_NULL_HANDLE;
      vk->tracker.sampler = VK_NULL_HANDLE;
      memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
   }

   /* Bind VBO and issue indexed draw.
    * Font glyphs are always quads (4 verts each) drawn via the
    * shared index buffer â€” no need for the generic branch. */
   vkCmdBindVertexBuffers(vk->cmd, 0, 1,
         &font->range.buffer, &font->range.offset);

   if (vk->quad_ibo.buffer != VK_NULL_HANDLE)
   {
      unsigned num_quads = font->vertices / 4;
      unsigned base      = 0;
      vkCmdBindIndexBuffer(vk->cmd, vk->quad_ibo.buffer,
            0, VK_INDEX_TYPE_UINT16);
      /* The shared IBO indexes vk->quad_ibo.num_quads quads; a batch
       * beyond that is drawn in slices through the vertex offset. */
      while (base < num_quads)
      {
         unsigned n = num_quads - base;
         if (n > vk->quad_ibo.num_quads)
            n = vk->quad_ibo.num_quads;
         vkCmdDrawIndexed(vk->cmd, n * 6, 1, 0, (int32_t)(base * 4), 0);
         base += n;
      }
   }
   else
      vkCmdDraw(vk->cmd, font->vertices, 1, 0, 0);
}

static void vulkan_font_bind_block(void *data, void *userdata)
{
   vulkan_raster_t *font = (vulkan_raster_t*)data;
   if (font)
      font->block = (video_font_raster_block_t*)userdata;
}

static void vulkan_font_flush_block(unsigned dims, void *data)
{
   vulkan_raster_t *font = (vulkan_raster_t*)data;
   vk_t *vk;

   if (!font || !font->block || !font->acc_count || !font->vk)
      return;
   vk = font->vk;

   vulkan_set_viewport(vk, dims, font->block->fullscreen, false);
   vulkan_font_upload_atlas(vk, font);

   if (vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
            font->acc_count * sizeof(struct vk_vertex), &font->range))
   {
      memcpy(font->range.data, font->acc,
            font->acc_count * sizeof(struct vk_vertex));
      font->vertices = font->acc_count;
      vulkan_font_draw_range(vk, font);
   }
   font->acc_count = 0;
}

static const struct font_glyph *vulkan_font_get_glyph(
      void *data, uint32_t code)
{
   const struct font_glyph* glyph;
   vulkan_raster_t *font = (vulkan_raster_t*)data;

   if (!font || !font->font_driver)
      return NULL;

   glyph = font->font_driver->get_glyph((void*)font->font_data, code);

   if (glyph && font->atlas->dirty)
   {
      vulkan_font_update_dirty(font);
      font->atlas->dirty = false;
      font->needs_update = true;
   }
   return glyph;
}

static bool vulkan_font_get_line_metrics(void* data,
      struct font_line_metrics **metrics)
{
   vulkan_raster_t *font = (vulkan_raster_t*)data;
   if (font && font->font_driver && font->font_data)
   {
      font->font_driver->get_line_metrics(font->font_data, metrics);
      return true;
   }
   return false;
}

/*
 * VIDEO DRIVER
 */

static struct vk_descriptor_manager vulkan_create_descriptor_manager(
      VkDevice device,
      const VkDescriptorPoolSize *sizes,
      unsigned num_sizes,
      VkDescriptorSetLayout set_layout)
{
   int i;
   struct vk_descriptor_manager manager;

   manager.current    = NULL;
   manager.count      = 0;

   for (i = 0; i < VULKAN_MAX_DESCRIPTOR_POOL_SIZES; i++)
   {
      manager.sizes[i].type            = VK_DESCRIPTOR_TYPE_SAMPLER;
      manager.sizes[i].descriptorCount = 0;
   }
   memcpy(manager.sizes, sizes, num_sizes * sizeof(*sizes));
   manager.set_layout = set_layout;
   manager.num_sizes  = num_sizes;

   manager.head       = vulkan_alloc_descriptor_pool(device, &manager);
   return manager;
}

static void vulkan_destroy_descriptor_manager(
      VkDevice device,
      struct vk_descriptor_manager *manager)
{
   struct vk_descriptor_pool *node = manager->head;

   while (node)
   {
      struct vk_descriptor_pool *next = node->next;

      /* Destroying the pool releases every set allocated from it. */
      vkDestroyDescriptorPool(device, node->pool, NULL);

      free(node);
      node = next;
   }

   memset(manager, 0, sizeof(*manager));
}

static struct vk_buffer_chain vulkan_buffer_chain_init(
      VkDeviceSize block_size,
      VkDeviceSize alignment,
      VkBufferUsageFlags usage)
{
   struct vk_buffer_chain chain;

   chain.block_size = block_size;
   chain.alignment  = alignment;
   chain.offset     = 0;
   chain.usage      = usage;
   chain.head       = NULL;
   chain.current    = NULL;

   return chain;
}

static const gfx_ctx_driver_t *gfx_ctx_vk_drivers[] = {
/* SDL3 video driver is higher on the list so that when a Vulkan context
 * is desired while using SDL3, it's used. The sdl3_ctx_enabled() function
 * ensures it's only selected when SDL3 is actively in use. */
#if defined(HAVE_SDL3)
   &gfx_ctx_sdl3_vk,
#endif
#if defined(__APPLE__)
   &gfx_ctx_cocoavk,
#endif
#if defined(_WIN32) && !defined(__WINRT__)
   &gfx_ctx_w_vk,
#endif
#if defined(ANDROID)
#if defined(HAVE_OPENXR)
   &gfx_ctx_android_vk_openxr,
#endif
   &gfx_ctx_vk_android,
#endif
#if defined(HAVE_WAYLAND)
   &gfx_ctx_vk_wayland,
#endif
#if defined(HAVE_X11) && defined(HAVE_XCB)
   &gfx_ctx_vk_x,
#endif
#if defined(HAVE_VULKAN_DISPLAY)
   &gfx_ctx_khr_display,
#endif
#if defined(__SWITCH2__)
   &gfx_ctx_switch_vk,
#endif
   &gfx_ctx_null,
   NULL
};

static const gfx_ctx_driver_t *vk_context_driver_init_first(
      uint32_t runloop_flags,
      settings_t *settings,
      void *data,
      const char *ident, enum gfx_ctx_api api, unsigned major,
      unsigned minor, bool hw_render_ctx, void **ctx_data)
{
   unsigned j;
   int i = -1;
   video_driver_state_t *video_st = video_state_get_ptr();

   for (j = 0; gfx_ctx_vk_drivers[j]; j++)
   {
      if (string_is_equal_noncase(ident, gfx_ctx_vk_drivers[j]->ident))
      {
         i = j;
         break;
      }
   }

   if (i >= 0)
   {
      const gfx_ctx_driver_t *ctx = video_context_driver_init(
            (runloop_flags & RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT) ? true : false,
            settings,
            data,
            gfx_ctx_vk_drivers[i], ident,
            api, major, minor, hw_render_ctx, ctx_data);
      if (ctx)
      {
         video_st->context_data = *ctx_data;
         return ctx;
      }
   }

   for (i = 0; gfx_ctx_vk_drivers[i]; i++)
   {
      const gfx_ctx_driver_t *ctx =
         video_context_driver_init(
               (runloop_flags & RUNLOOP_FLAG_CORE_SET_SHARED_CONTEXT) ? true : false,
               settings,
               data,
               gfx_ctx_vk_drivers[i], ident,
               api, major, minor, hw_render_ctx, ctx_data);

      if (ctx)
      {
         video_st->context_data = *ctx_data;
         return ctx;
      }
   }

   return NULL;
}

static const gfx_ctx_driver_t *vulkan_get_context(vk_t *vk, settings_t *settings)
{
   void                 *ctx_data  = NULL;
   unsigned major                  = 1;
   unsigned minor                  = 0;
   enum gfx_ctx_api api            = GFX_CTX_VULKAN_API;
   uint32_t runloop_flags          = runloop_get_flags();
   const gfx_ctx_driver_t *gfx_ctx = vk_context_driver_init_first(
         runloop_flags, settings,
         vk, settings->arrays.video_context_driver, api, major, minor, false, &ctx_data);

   if (ctx_data)
      vk->ctx_data                 = ctx_data;
   return gfx_ctx;
}

static void vulkan_init_render_pass(
      vk_t *vk)
{
   VkRenderPassCreateInfo rp_info;
   VkAttachmentReference color_ref;
   VkAttachmentDescription attachment;
   VkSubpassDescription subpass;
   VkSubpassDependency dependency;

   attachment.flags             = 0;
   /* Backbuffer format. */
   attachment.format            = vk->context->swapchain_format;
   /* Not multisampled. */
   attachment.samples           = VK_SAMPLE_COUNT_1_BIT;
   /* When starting the frame, we want tiles to be cleared. */
   attachment.loadOp            = VK_ATTACHMENT_LOAD_OP_CLEAR;
   /* When end the frame, we want tiles to be written out. */
   attachment.storeOp           = VK_ATTACHMENT_STORE_OP_STORE;
   /* Don't care about stencil since we're not using it. */
   attachment.stencilLoadOp     = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   attachment.stencilStoreOp    = VK_ATTACHMENT_STORE_OP_DONT_CARE;

   /* We don't care about the initial layout as we'll overwrite contents anyway */
   attachment.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
   /* After we're done rendering, automatically transition the image to attachment_optimal */
   attachment.finalLayout       = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   /* Color attachment reference */
   color_ref.attachment         = 0;
   color_ref.layout             = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   /* We have one subpass.
    * This subpass has 1 color attachment. */
   subpass.flags                    = 0;
   subpass.pipelineBindPoint        = VK_PIPELINE_BIND_POINT_GRAPHICS;
   subpass.inputAttachmentCount     = 0;
   subpass.pInputAttachments        = NULL;
   subpass.colorAttachmentCount     = 1;
   subpass.pColorAttachments        = &color_ref;
   subpass.pResolveAttachments      = NULL;
   subpass.pDepthStencilAttachment  = NULL;
   subpass.preserveAttachmentCount  = 0;
   subpass.pPreserveAttachments     = NULL;

   /* The acquire semaphore is waited on at the colour output stage, so
    * the move out of UNDEFINED has to wait there too, or it runs while
    * the swapchain image is still on screen. In every pass here: passes
    * that differ in their dependencies are not compatible. */
   dependency.srcSubpass        = VK_SUBPASS_EXTERNAL;
   dependency.dstSubpass        = 0;
   dependency.srcStageMask      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dependency.dstStageMask      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dependency.srcAccessMask     = 0;
   dependency.dstAccessMask     = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                                | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   dependency.dependencyFlags   = 0;

   /* Finally, create the renderpass. */
   rp_info.sType                =
      VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   rp_info.pNext                = NULL;
   rp_info.flags                = 0;
   rp_info.attachmentCount      = 1;
   rp_info.pAttachments         = &attachment;
   rp_info.subpassCount         = 1;
   rp_info.pSubpasses           = &subpass;
   rp_info.dependencyCount      = 1;
   rp_info.pDependencies        = &dependency;

   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->render_pass);

   attachment.format            = vk->context->swapchain_format;
   attachment.loadOp            = VK_ATTACHMENT_LOAD_OP_LOAD;
   attachment.initialLayout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->keep_render_pass);

   /* The HDR offscreen layer the menu, and a shader's SDR output, are
    * drawn into before the composite: FP16, so the menu's alpha and a
    * 10-bit or linear texture keep their precision, and a linear value
    * above menu white survives to the composite. Only the HDR path
    * renders under it. */
   attachment.format            = VK_FORMAT_R16G16B16A16_SFLOAT;
   attachment.loadOp            = VK_ATTACHMENT_LOAD_OP_CLEAR;
   attachment.storeOp           = VK_ATTACHMENT_STORE_OP_STORE;
   attachment.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
   attachment.finalLayout       = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   vkCreateRenderPass(vk->context->device,
                       &rp_info, NULL, &vk->sdr_render_pass);
   attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
   attachment.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->bloom.keep_sdr_pass);
   attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;

   /* Views: an offscreen target, compatible with render_pass so the
    * chains' pipelines work in it. vulkan_views_begin() and
    * vulkan_views_end() move it in and out of this layout with
    * barriers, which order it against the frames sampling it. */
   attachment.format            = vk->context->swapchain_format;
   attachment.initialLayout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->views.render_pass);

   /* The UI layer takes sdr_render_pass's format, FP16, and the
    * pipelines built for it: they keep its alpha as coverage, and a
    * 10-bit swapchain's 2-bit alpha is too coarse for translucent UI. */
   vk->views.ui_format = VK_FORMAT_R16G16B16A16_SFLOAT;
   attachment.format   = vk->views.ui_format;

   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->views.ui_render_pass);

   attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->views.compose_pass);
}


static void vulkan_init_hdr_readback_render_pass(vk_t *vk)
{
   VkRenderPassCreateInfo rp_info;
   VkAttachmentReference color_ref;
   VkAttachmentDescription attachment;
   VkSubpassDescription subpass;

   attachment.flags             = 0;
   /* Use BGRA as backbuffer format so CPU can just memcpy transfer results */
   attachment.format            = VK_FORMAT_B8G8R8A8_UNORM;
   /* Not multisampled. */
   attachment.samples           = VK_SAMPLE_COUNT_1_BIT;
   /* When starting the frame, we want tiles to be cleared. */
   attachment.loadOp            = VK_ATTACHMENT_LOAD_OP_CLEAR;
   /* When end the frame, we want tiles to be written out. */
   attachment.storeOp           = VK_ATTACHMENT_STORE_OP_STORE;
   /* Don't care about stencil since we're not using it. */
   attachment.stencilLoadOp     = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   attachment.stencilStoreOp    = VK_ATTACHMENT_STORE_OP_DONT_CARE;

   /* We don't care about the initial layout as we'll overwrite contents anyway */
   attachment.initialLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
   /* After we're done rendering, automatically transition the image as a source for transfers */
   attachment.finalLayout       = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

   /* Color attachment reference */
   color_ref.attachment         = 0;
   color_ref.layout             = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

   /* We have one subpass.
    * This subpass has 1 color attachment. */
   subpass.flags                    = 0;
   subpass.pipelineBindPoint        = VK_PIPELINE_BIND_POINT_GRAPHICS;
   subpass.inputAttachmentCount     = 0;
   subpass.pInputAttachments        = NULL;
   subpass.colorAttachmentCount     = 1;
   subpass.pColorAttachments        = &color_ref;
   subpass.pResolveAttachments      = NULL;
   subpass.pDepthStencilAttachment  = NULL;
   subpass.preserveAttachmentCount  = 0;
   subpass.pPreserveAttachments     = NULL;

   /* Finally, create the renderpass. */
   rp_info.sType                =
      VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   rp_info.pNext                = NULL;
   rp_info.flags                = 0;
   rp_info.attachmentCount      = 1;
   rp_info.pAttachments         = &attachment;
   rp_info.subpassCount         = 1;
   rp_info.pSubpasses           = &subpass;
   rp_info.dependencyCount      = 0;
   rp_info.pDependencies        = NULL;

   vkCreateRenderPass(vk->context->device,
         &rp_info, NULL, &vk->readback_render_pass);
}

static void vulkan_init_framebuffers(
      vk_t *vk)
{
   int i;

   for (i = 0; i < (int) vk->num_swapchain_images; i++)
   {
      VkImageViewCreateInfo view =
      { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
      VkFramebufferCreateInfo info =
      { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };

      vk->backbuffers[i].image = vk->context->swapchain_images[i];

      if (vk->context->swapchain_images[i] == VK_NULL_HANDLE)
      {
         vk->backbuffers[i].view        = VK_NULL_HANDLE;
         vk->backbuffers[i].framebuffer = VK_NULL_HANDLE;
         continue;
      }

      /* Create an image view which we can render into. */
      view.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
      view.format                          = vk->context->swapchain_format;
      view.image                           = vk->backbuffers[i].image;
      view.subresourceRange.baseMipLevel   = 0;
      view.subresourceRange.baseArrayLayer = 0;
      view.subresourceRange.levelCount     = 1;
      view.subresourceRange.layerCount     = 1;
      view.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      view.components.r                    = VK_COMPONENT_SWIZZLE_R;
      view.components.g                    = VK_COMPONENT_SWIZZLE_G;
      view.components.b                    = VK_COMPONENT_SWIZZLE_B;
      view.components.a                    = VK_COMPONENT_SWIZZLE_A;

      vkCreateImageView(vk->context->device,
            &view, NULL, &vk->backbuffers[i].view);

      /* Create the framebuffer */
      info.renderPass      = vk->render_pass;
      info.attachmentCount = 1;
      info.pAttachments    = &vk->backbuffers[i].view;
      info.width           = VIDEO_SCALE_W(vk->context->swapchain_dims);
      info.height          = VIDEO_SCALE_H(vk->context->swapchain_dims);
      info.layers          = 1;

      vkCreateFramebuffer(vk->context->device,
            &info, NULL, &vk->backbuffers[i].framebuffer);
   }
}

static void vulkan_init_pipeline_layout(
      vk_t *vk)
{
   VkPipelineLayoutCreateInfo layout_info;
   VkPushConstantRange push;
   VkDescriptorSetLayoutCreateInfo set_layout_info;
   VkDescriptorSetLayoutBinding bindings[5];

   bindings[0].binding            = 0;
   bindings[0].descriptorType     = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   bindings[0].descriptorCount    = 1;
   bindings[0].stageFlags         = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT |
                                    VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[0].pImmutableSamplers = NULL;

   bindings[1].binding            = 1;
   bindings[1].descriptorType     = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   bindings[1].descriptorCount    = 1;
   bindings[1].stageFlags         = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[1].pImmutableSamplers = NULL;

   bindings[2].binding            = 2;
   bindings[2].descriptorType     = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   bindings[2].descriptorCount    = 1;
   bindings[2].stageFlags         = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[2].pImmutableSamplers = NULL;

   bindings[3].binding            = 3;
   bindings[3].descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   bindings[3].descriptorCount    = 1;
   bindings[3].stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[3].pImmutableSamplers = NULL;

   bindings[4].binding            = 4;
   bindings[4].descriptorType     = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   bindings[4].descriptorCount    = 1;
   bindings[4].stageFlags         = VK_SHADER_STAGE_COMPUTE_BIT;
   bindings[4].pImmutableSamplers = NULL;

   set_layout_info.sType          =
      VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   set_layout_info.pNext          = NULL;
   set_layout_info.flags          = 0;
   set_layout_info.bindingCount   = 5;
   set_layout_info.pBindings      = bindings;

   vkCreateDescriptorSetLayout(vk->context->device,
         &set_layout_info, NULL, &vk->pipelines.set_layout);

   layout_info.sType                  =
      VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   layout_info.pNext                  = NULL;
   layout_info.flags                  = 0;
   layout_info.setLayoutCount         = 1;
   layout_info.pSetLayouts            = &vk->pipelines.set_layout;
   push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   push.offset     = 0;
   push.size       = VULKAN_VIDEO_HEADER_WORDS * sizeof(uint32_t);
   layout_info.pushConstantRangeCount = 1;
   layout_info.pPushConstantRanges    = &push;

   vkCreatePipelineLayout(vk->context->device,
         &layout_info, NULL, &vk->pipelines.layout);
}

/* Copies the pipeline state the menu effects are made with as it stands
 * here, so each can be made the first time it is drawn */
static void vulkan_effect_capture(struct vk_effect_template *t,
      const VkGraphicsPipelineCreateInfo *pipe,
      const VkPipelineInputAssemblyStateCreateInfo *input_assembly,
      const VkPipelineVertexInputStateCreateInfo *vertex_input,
      const VkVertexInputAttributeDescription *attributes,
      const VkVertexInputBindingDescription *binding,
      const VkPipelineRasterizationStateCreateInfo *raster,
      const VkPipelineColorBlendAttachmentState *blend_attachment,
      const VkPipelineColorBlendStateCreateInfo *blend,
      const VkPipelineMultisampleStateCreateInfo *multisample,
      const VkPipelineViewportStateCreateInfo *vp,
      const VkPipelineDepthStencilStateCreateInfo *depth_stencil,
      const VkPipelineDynamicStateCreateInfo *dynamic)
{
   t->pipe             = *pipe;
   t->input_assembly   = *input_assembly;
   t->vertex_input     = *vertex_input;
   memcpy(t->attributes, attributes, sizeof(t->attributes));
   t->binding          = *binding;
   t->raster           = *raster;
   t->blend_attachment = *blend_attachment;
   t->blend            = *blend;
   t->multisample      = *multisample;
   t->vp               = *vp;
   t->depth_stencil    = *depth_stencil;
   t->dynamic          = *dynamic;
   t->valid            = true;
}

#ifdef VULKAN_HDR_SWAPCHAIN
static const uint32_t stock_rect_hdr_frag[] =
#include "vulkan_shaders/stock_rect_hdr.frag.inc"
   ;

/* The HDR pass's pipelines against @pass, in the menu effects' state:
 * hdr.frag opaque for the game pass and blended for the composite, and
 * stock_rect_hdr, opaque. False, with none made, when hdr.frag's can't
 * be; *@stock_rect_hdr is VK_NULL_HANDLE when only it can't be. */
static bool vulkan_hdr_pipelines_make(vk_t *vk, VkRenderPass pass,
      VkPipeline *hdr_opaque, VkPipeline *hdr, VkPipeline *stock_rect_hdr)
{
   VkShaderModuleCreateInfo module_info;
   VkPipelineShaderStageCreateInfo stages[2];
   struct vk_effect_template tpl;
   VkDevice device = vk->context->device;
   VkResult res    = VK_ERROR_INITIALIZATION_FAILED;

   *hdr_opaque     = VK_NULL_HANDLE;
   *hdr            = VK_NULL_HANDLE;
   *stock_rect_hdr = VK_NULL_HANDLE;
   if (!vk->display.effect_tpl[0].valid)
      return false;
   tpl = vk->display.effect_tpl[0];
   tpl.vertex_input.pVertexBindingDescriptions   = &tpl.binding;
   tpl.vertex_input.pVertexAttributeDescriptions = tpl.attributes;
   tpl.blend.pAttachments                        = &tpl.blend_attachment;
   tpl.pipe.pVertexInputState                    = &tpl.vertex_input;
   tpl.pipe.pInputAssemblyState                  = &tpl.input_assembly;
   tpl.pipe.pRasterizationState                  = &tpl.raster;
   tpl.pipe.pColorBlendState                     = &tpl.blend;
   tpl.pipe.pMultisampleState                    = &tpl.multisample;
   tpl.pipe.pViewportState                       = &tpl.vp;
   tpl.pipe.pDepthStencilState                   = &tpl.depth_stencil;
   tpl.pipe.pDynamicState                        = &tpl.dynamic;
   tpl.pipe.stageCount                           = 2;
   tpl.pipe.pStages                              = stages;
   tpl.pipe.renderPass                           = pass;

   memset(&module_info, 0, sizeof(module_info));
   module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   memset(stages, 0, sizeof(stages));
   stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].pName = "main";
   stages[1]       = stages[0];
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   module_info.codeSize = spirv_alpha_blend_vert_size;
   module_info.pCode    = spirv_alpha_blend_vert;
   if (vkCreateShaderModule(device, &module_info, NULL,
            &stages[0].module) != VK_SUCCESS)
      return false;
   module_info.codeSize = spirv_hdr_frag_size;
   module_info.pCode    = spirv_hdr_frag;
   if (vkCreateShaderModule(device, &module_info, NULL,
            &stages[1].module) == VK_SUCCESS)
   {
      /* A shader may preserve the unused XRGB alpha byte. The game's
       * transfer pass replaces RGB; only the later UI pass blends. */
      tpl.blend_attachment.blendEnable = VK_FALSE;
      res = vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
            &tpl.pipe, NULL, hdr_opaque);
      if (res == VK_SUCCESS)
      {
         tpl.blend_attachment.blendEnable = VK_TRUE;
         res = vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
               &tpl.pipe, NULL, hdr);
      }
      vkDestroyShaderModule(device, stages[1].module, NULL);
   }
   module_info.codeSize = sizeof(stock_rect_hdr_frag);
   module_info.pCode    = stock_rect_hdr_frag;
   if (     res == VK_SUCCESS
         && vkCreateShaderModule(device, &module_info, NULL,
            &stages[1].module) == VK_SUCCESS)
   {
      tpl.blend_attachment.blendEnable = VK_FALSE;
      if (vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
               &tpl.pipe, NULL, stock_rect_hdr) != VK_SUCCESS)
         *stock_rect_hdr = VK_NULL_HANDLE;
      vkDestroyShaderModule(device, stages[1].module, NULL);
   }
   vkDestroyShaderModule(device, stages[0].module, NULL);
   if (res != VK_SUCCESS)
   {
      vkDestroyPipeline(device, *hdr_opaque, NULL);
      *hdr_opaque = VK_NULL_HANDLE;
      *hdr        = VK_NULL_HANDLE;
      return false;
   }
   return true;
}
#endif

#ifdef HAVE_SHADERPIPELINE
/* Menu effect @i (0..5: ribbon, simple ribbon, simple snow, snow,
 * bokeh, snowflake), made from the captured state the first time it is
 * asked for; VK_NULL_HANDLE when it cannot be had, and is not tried
 * again until the pipelines are next made */
static VkPipeline vulkan_effect_pipeline(vk_t *vk, struct vk_effect *fx,
      bool sdr)
{
   VkShaderModuleCreateInfo module_info = {
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
   VkPipelineShaderStageCreateInfo stages[2];
   struct vk_effect_template t;
   const gfx_display_effect_desc_t *desc = fx->desc;
   VkPipeline *slot                      = &fx->pipe[sdr ? 1 : 0];
   uint8_t bit                           = sdr ? 2 : 1;

   if (*slot != VK_NULL_HANDLE || (fx->tried & bit))
      return *slot;
   fx->tried |= bit;
   if (!vk->display.effect_tpl[sdr ? 1 : 0].valid
         || (sdr && vk->sdr_render_pass == VK_NULL_HANDLE))
      return VK_NULL_HANDLE;

   t = vk->display.effect_tpl[sdr ? 1 : 0];
   t.vertex_input.pVertexBindingDescriptions   = &t.binding;
   t.vertex_input.pVertexAttributeDescriptions = t.attributes;
   t.blend.pAttachments                        = &t.blend_attachment;
   t.pipe.pVertexInputState                    = &t.vertex_input;
   t.pipe.pInputAssemblyState                  = &t.input_assembly;
   t.pipe.pRasterizationState                  = &t.raster;
   t.pipe.pColorBlendState                     = &t.blend;
   t.pipe.pMultisampleState                    = &t.multisample;
   t.pipe.pViewportState                       = &t.vp;
   t.pipe.pDepthStencilState                   = &t.depth_stencil;
   t.pipe.pDynamicState                        = &t.dynamic;
   t.pipe.stageCount                           = 2;
   t.pipe.pStages                              = stages;

   /* A mesh effect draws the mesh as gfx_display stores it and reads
    * its position only; the others draw the quad */
   if (desc->flags & GFX_EFFECT_MESH)
   {
      t.binding.stride = sizeof(gfx_display_mesh_vertex_t);
      t.vertex_input.vertexAttributeDescriptionCount = 1;
   }
   else
   {
      t.binding.stride = sizeof(struct vk_vertex);
      t.vertex_input.vertexAttributeDescriptionCount = 3;
   }
   if (desc->flags & GFX_EFFECT_BLEND_SCREEN)
   {
      t.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
      t.blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
   }
   else if (desc->flags & GFX_EFFECT_BLEND_ADD)
   {
      t.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      t.blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
   }
   else
   {
      t.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      t.blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   }

   stages[0].sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[0].pNext               = NULL;
   stages[0].flags               = 0;
   stages[0].stage               = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].module              = VK_NULL_HANDLE;
   stages[0].pName               = "main";
   stages[0].pSpecializationInfo = NULL;
   stages[1]                     = stages[0];
   stages[1].stage               = VK_SHADER_STAGE_FRAGMENT_BIT;
   module_info.codeSize          = desc->spirv_vertex_size;
   module_info.pCode             = desc->spirv_vertex;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &stages[0].module) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   module_info.codeSize          = desc->spirv_fragment_size;
   module_info.pCode             = desc->spirv_fragment;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &stages[1].module) != VK_SUCCESS)
   {
      vkDestroyShaderModule(vk->context->device, stages[0].module, NULL);
      return VK_NULL_HANDLE;
   }
   if (vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &t.pipe, NULL, slot) != VK_SUCCESS)
      *slot = VK_NULL_HANDLE;
   vkDestroyShaderModule(vk->context->device, stages[0].module, NULL);
   vkDestroyShaderModule(vk->context->device, stages[1].module, NULL);
   return *slot;
}

/* Both of an effect's pipelines, made now rather than when first drawn */
static void vulkan_effect_make(vk_t *vk, struct vk_effect *fx)
{
   vulkan_effect_pipeline(vk, fx, false);
#ifdef VULKAN_HDR_SWAPCHAIN
   vulkan_effect_pipeline(vk, fx, true);
#endif
}

static void *gfx_display_vk_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   vk_t *vk = (vk_t*)data;
   struct vk_effect *fx;
   if (     !vk || !desc || !desc->spirv_vertex || !desc->spirv_fragment
         || vk->display.effect_count >= VK_EFFECTS_MAX)
      return NULL;
   fx        = &vk->display.effects[vk->display.effect_count++];
   fx->desc  = desc;
   fx->pipe[0] = fx->pipe[1] = VK_NULL_HANDLE;
   fx->tried = 0;
   vulkan_effect_make(vk, fx);
   return fx;
}
#endif

enum vk_bloom_blend
{
   VK_BLOOM_REPLACE = 0,
   VK_BLOOM_ADD,
   /* src * constant alpha + dst * (1 - constant colour); the shader's
    * own alpha is 0 */
   VK_BLOOM_MIX
};

static VkPipeline vulkan_bloom_make(vk_t *vk, bool sdr,
      enum vk_bloom_blend blend, VkPipeline *slot)
{
   static const VkDynamicState mix_dynamics[] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_BLEND_CONSTANTS
   };
   static const uint32_t vert[] =
#include "vulkan_shaders/effects/menu_bloom.vert.inc"
      ;
   static const uint32_t frag[] =
#include "vulkan_shaders/effects/menu_bloom.frag.inc"
      ;
   VkShaderModuleCreateInfo module;
   VkPipelineShaderStageCreateInfo stages[2];
   struct vk_effect_template t;
   if (*slot || !vk->display.effect_tpl[sdr ? 1 : 0].valid)
      return *slot;
   t = vk->display.effect_tpl[sdr ? 1 : 0];
   t.vertex_input.vertexBindingDescriptionCount   = 0;
   t.vertex_input.vertexAttributeDescriptionCount = 0;
   t.vertex_input.pVertexBindingDescriptions     = NULL;
   t.vertex_input.pVertexAttributeDescriptions   = NULL;
   t.blend.pAttachments            = &t.blend_attachment;
   t.pipe.pVertexInputState        = &t.vertex_input;
   t.pipe.pInputAssemblyState      = &t.input_assembly;
   t.pipe.pRasterizationState      = &t.raster;
   t.pipe.pColorBlendState         = &t.blend;
   t.pipe.pMultisampleState        = &t.multisample;
   t.pipe.pViewportState           = &t.vp;
   t.pipe.pDepthStencilState       = &t.depth_stencil;
   t.pipe.pDynamicState            = &t.dynamic;
   t.pipe.stageCount               = 2;
   t.pipe.pStages                  = stages;
   t.blend_attachment.blendEnable         = blend != VK_BLOOM_REPLACE;
   t.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
   t.blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
   t.blend_attachment.colorBlendOp        = VK_BLEND_OP_ADD;
   t.blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
   t.blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
   t.blend_attachment.alphaBlendOp        = VK_BLEND_OP_ADD;
   if (blend == VK_BLOOM_MIX)
   {
      t.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_ALPHA;
      t.blend_attachment.dstColorBlendFactor =
         VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
      t.dynamic.pDynamicStates    = mix_dynamics;
      t.dynamic.dynamicStateCount = ARRAY_SIZE(mix_dynamics);
   }
   module.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   module.pNext    = NULL;
   module.flags    = 0;
   module.codeSize = sizeof(vert);
   module.pCode    = vert;
   stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[0].pNext = NULL;
   stages[0].flags = 0;
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].module = VK_NULL_HANDLE;
   stages[0].pName = "main";
   stages[0].pSpecializationInfo = NULL;
   stages[1] = stages[0];
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   if (vkCreateShaderModule(vk->context->device, &module, NULL,
            &stages[0].module) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   module.codeSize = sizeof(frag);
   module.pCode = frag;
   if (vkCreateShaderModule(vk->context->device, &module, NULL,
            &stages[1].module) == VK_SUCCESS)
   {
      if (vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &t.pipe, NULL, slot) != VK_SUCCESS)
         *slot = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, stages[1].module, NULL);
   }
   vkDestroyShaderModule(vk->context->device, stages[0].module, NULL);
   return *slot;
}

static VkPipeline vulkan_bloom_pipeline(vk_t *vk, bool sdr, bool add)
{
   return vulkan_bloom_make(vk, sdr, add ? VK_BLOOM_ADD : VK_BLOOM_REPLACE,
         &vk->bloom.pipelines[sdr ? 1 : 0][add ? 1 : 0]);
}

/* The alpha blend of a pipeline for sdr_render_pass. With HDR off only
 * the views' UI layer draws there, over transparent black: its alpha
 * accumulates as coverage, so the layer composites as the UI drawn
 * directly would. */
static void vulkan_sdr_alpha_blend(const vk_t *vk,
      VkPipelineColorBlendAttachmentState *blend, bool sdr)
{
   bool coverage              = sdr
      && !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE);
   blend->srcAlphaBlendFactor = coverage
      ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
   blend->alphaBlendOp        = coverage
      ? VK_BLEND_OP_ADD : VK_BLEND_OP_MAX;
}

static bool vulkan_views_unorm_target(const vk_t *vk)
{
   VkFormatProperties props;
   VkFormat format = vk->context->swapchain_format;
   if (     (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         || !(format == VK_FORMAT_B8G8R8A8_UNORM
         || format == VK_FORMAT_R8G8B8A8_UNORM
         || format == VK_FORMAT_A8B8G8R8_UNORM_PACK32
         || format == VK_FORMAT_A2B10G10R10_UNORM_PACK32
         || format == VK_FORMAT_A2R10G10B10_UNORM_PACK32))
      return false;
   vkGetPhysicalDeviceFormatProperties(vk->context->gpu, format, &props);
   return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT) != 0;
}

static bool vulkan_views_compose_pipelines(vk_t *vk,
      VkGraphicsPipelineCreateInfo *pipe, VkShaderModuleCreateInfo *module,
      VkPipelineShaderStageCreateInfo *frag,
      VkPipelineColorBlendAttachmentState *blend,
      VkRenderPass render_pass, VkPipeline *variants)
{
   unsigned i;
   VkDevice device               = vk->context->device;
   VkRenderPass pass             = pipe->renderPass;
   VkPipelineColorBlendAttachmentState saved = *blend;
   bool ok                       = false;

   if (!render_pass)
      return false;
   pipe->renderPass = render_pass;
   module->codeSize = spirv_views_compose_frag_size;
   module->pCode    = spirv_views_compose_frag;
   if (vkCreateShaderModule(device, module, NULL, &frag->module) == VK_SUCCESS)
   {
      blend->colorWriteMask = VK_COLOR_COMPONENT_R_BIT
         | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
      blend->colorBlendOp   = VK_BLEND_OP_ADD;
      for (i = 0; i < 4; i++)
      {
         blend->blendEnable         = i != RETRO_VIDEO_SCREEN_BLEND_NONE;
         blend->srcColorBlendFactor = i == RETRO_VIDEO_SCREEN_BLEND_MULTIPLY
            ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_ONE;
         blend->dstColorBlendFactor = i == RETRO_VIDEO_SCREEN_BLEND_ALPHA
            ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
            : i == RETRO_VIDEO_SCREEN_BLEND_ADD
            ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
         if (vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
                  pipe, NULL, &variants[i]) != VK_SUCCESS)
            break;
      }
      ok = i == 4;
      vkDestroyShaderModule(device, frag->module, NULL);
   }
   *blend           = saved;
   pipe->renderPass = pass;
   return ok;
}

static void vulkan_init_pipelines(vk_t *vk)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   static const uint32_t hdr_tonemap_frag[] =
#include "vulkan_shaders/hdr_tonemap.frag.inc"
      ;
#endif /* VULKAN_HDR_SWAPCHAIN */

#ifdef VULKAN_HDR_SWAPCHAIN
#endif

   static const uint32_t rgb565_to_rgba8888_comp[] =
#include "vulkan_shaders/rgb565_to_rgba8888.comp.inc"
   ;
   static const uint32_t yuv_image_to_rgba8888_comp[] =
#include "vulkan_shaders/yuv_image_to_rgba8888.comp.inc"
   ;
   static const uint32_t yuv_atlas_to_rgba8888_comp[] =
#include "vulkan_shaders/yuv_atlas_to_rgba8888.comp.inc"
   ;
   static const uint32_t yuv420_to_rgba16f_comp[] =
#include "vulkan_shaders/yuv420_to_rgba16f.comp.inc"
   ;
   static const uint32_t yuv_image_to_rgba16f_comp[] =
#include "vulkan_shaders/yuv_image_to_rgba16f.comp.inc"
   ;
#if defined(_WIN32) && !defined(__WINRT__)
   static const uint32_t yuv_packed_to_rgba8888_comp[] =
#include "vulkan_shaders/yuv_packed_to_rgba8888.comp.inc"
      ;
   static const uint32_t yuv_packed_to_rgba16f_comp[] =
#include "vulkan_shaders/yuv_packed_to_rgba16f.comp.inc"
      ;
#endif
   static const uint32_t yuv420_to_rgba8888_comp[] =
#include "vulkan_shaders/yuv420_to_rgba8888.comp.inc"
   ;

   int i;
   VkPipelineMultisampleStateCreateInfo multisample;
   VkPipelineInputAssemblyStateCreateInfo input_assembly = {
      VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
   VkPipelineVertexInputStateCreateInfo vertex_input     = {
      VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineRasterizationStateCreateInfo raster         = {
      VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
   VkPipelineColorBlendAttachmentState blend_attachment  = {0};
   VkPipelineColorBlendStateCreateInfo blend             = {
      VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
   VkPipelineViewportStateCreateInfo vp                  = {
      VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
   VkPipelineDepthStencilStateCreateInfo depth_stencil   = {
      VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
   VkPipelineDynamicStateCreateInfo dynamic              = {
      VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };

   VkPipelineShaderStageCreateInfo shader_stages[2]      = {
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
      { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
   };

   VkGraphicsPipelineCreateInfo pipe                     = {
      VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
   VkComputePipelineCreateInfo cpipe                     = {
      VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
   VkShaderModuleCreateInfo module_info                  = {
      VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
   VkVertexInputAttributeDescription attributes[3]       = {{0}};
   VkVertexInputBindingDescription binding               = {0};

   static const VkDynamicState dynamics[]                = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
   };
   static const VkDynamicState dynamics_blend[]          = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_BLEND_CONSTANTS,
   };

   vulkan_init_pipeline_layout(vk);

   /* Input assembly */
   /* Strip pipelines below are created with primitive restart on.
    * Restart only acts on indexed draws that contain the 0xFFFF index,
    * which the shared quad IBO never holds (vulkan_init_quad_ibo caps
    * it), so it changes nothing about what is drawn; and Metal has no
    * way to turn restart off for strips, so MoltenVK warns on every
    * pipeline that asks - once per pass, on every shader load. */
   input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   input_assembly.primitiveRestartEnable = VK_FALSE;

   /* VAO state */
   attributes[0].location  = 0;
   attributes[0].binding   = 0;
   attributes[0].format    = VK_FORMAT_R32G32_SFLOAT;
   attributes[0].offset    = 0;
   attributes[1].location  = 1;
   attributes[1].binding   = 0;
   attributes[1].format    = VK_FORMAT_R32G32_SFLOAT;
   attributes[1].offset    = 2 * sizeof(float);
   attributes[2].location  = 2;
   attributes[2].binding   = 0;
   attributes[2].format    = VK_FORMAT_R16G16B16A16_UNORM;
   attributes[2].offset    = 4 * sizeof(float);

   binding.binding         = 0;
   binding.stride          = sizeof(struct vk_vertex);
   binding.inputRate       = VK_VERTEX_INPUT_RATE_VERTEX;

   vertex_input.vertexBindingDescriptionCount   = 1;
   vertex_input.pVertexBindingDescriptions      = &binding;
   vertex_input.vertexAttributeDescriptionCount = 3;
   vertex_input.pVertexAttributeDescriptions    = attributes;

   /* Raster state */
   raster.polygonMode                   = VK_POLYGON_MODE_FILL;
   raster.cullMode                      = VK_CULL_MODE_NONE;
   raster.frontFace                     = VK_FRONT_FACE_COUNTER_CLOCKWISE;
   raster.depthClampEnable              = VK_FALSE;
   raster.rasterizerDiscardEnable       = VK_FALSE;
   raster.depthBiasEnable               = VK_FALSE;
   raster.lineWidth                     = 1.0f;

   /* Blend state */
   blend_attachment.blendEnable         = VK_FALSE;
   blend_attachment.colorWriteMask      = 0xf;
   blend.attachmentCount                = 1;
   blend.pAttachments                   = &blend_attachment;

   /* Viewport state */
   vp.viewportCount                     = 1;
   vp.scissorCount                      = 1;

   /* Depth-stencil state */
   depth_stencil.depthTestEnable        = VK_FALSE;
   depth_stencil.depthWriteEnable       = VK_FALSE;
   depth_stencil.depthBoundsTestEnable  = VK_FALSE;
   depth_stencil.stencilTestEnable      = VK_FALSE;
   depth_stencil.minDepthBounds         = 0.0f;
   depth_stencil.maxDepthBounds         = 1.0f;

   /* Multisample state */
   multisample.sType                    = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
   multisample.pNext                    = NULL;
   multisample.flags                    = 0;
   multisample.rasterizationSamples     = VK_SAMPLE_COUNT_1_BIT;
   multisample.sampleShadingEnable      = VK_FALSE;
   multisample.minSampleShading         = 0.0f;
   multisample.pSampleMask              = NULL;
   multisample.alphaToCoverageEnable    = VK_FALSE;
   multisample.alphaToOneEnable         = VK_FALSE;

   /* Dynamic state */
   dynamic.pDynamicStates               = dynamics;
   dynamic.dynamicStateCount            = ARRAY_SIZE(dynamics);

   pipe.stageCount                      = 2;
   pipe.pStages                         = shader_stages;
   pipe.pVertexInputState               = &vertex_input;
   pipe.pInputAssemblyState             = &input_assembly;
   pipe.pRasterizationState             = &raster;
   pipe.pColorBlendState                = &blend;
   pipe.pMultisampleState               = &multisample;
   pipe.pViewportState                  = &vp;
   pipe.pDepthStencilState              = &depth_stencil;
   pipe.pDynamicState                   = &dynamic;
   /* Build all display-related pipelines (font, alpha_blend,
    * menu shaders, ribbon, snow, etc.) against the actual
    * swapchain render pass.  Using sdr_render_pass here would
    * be correct only when the swapchain format happens to be
    * VK_FORMAT_B8G8R8A8_UNORM.  On KMS and some other
    * platforms, the swapchain may use VK_FORMAT_R8G8B8A8_UNORM
    * instead, making the pipeline incompatible with the active
    * render pass at draw time â€” a Vulkan validation error that
    * many drivers (especially RADV on AMD) turn into a
    * segfault.
    *
    * For the HDR offscreen compositing path, which renders into
    * a B8G8R8A8 offscreen buffer under sdr_render_pass, these
    * pipelines may not be format-compatible if the swapchain
    * format differs from B8G8R8A8.  However, the HDR path
    * is only active when HDR is supported AND the display uses
    * a wide-gamut format â€” in which case a separate set of
    * HDR display pipelines (indices 4-5) is built against the
    * correct render pass at lines 3444-3453.  The menu shader
    * pipelines (ribbon, snow, bokeh) used through
    * draw_pipeline + draw are called in the same render pass
    * as the main compositing draw, which uses render_pass on
    * non-HDR and sdr_render_pass on HDR-offscreen.
    *
    * Fixes: https://github.com/libretro/RetroArch/issues/18761
    * (XMB ribbon crash on Vulkan KMS with R8G8B8A8 swapchain) */
   pipe.renderPass                      = vk->render_pass;
   pipe.layout                          = vk->pipelines.layout;

   module_info.codeSize                 = spirv_alpha_blend_vert_size;
   module_info.pCode                    = spirv_alpha_blend_vert;
   shader_stages[0].stage               = VK_SHADER_STAGE_VERTEX_BIT;
   shader_stages[0].pName               = "main";
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &shader_stages[0].module);

   blend_attachment.blendEnable         = VK_TRUE;
   blend_attachment.colorWriteMask      = 0xf;
   blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   blend_attachment.colorBlendOp        = VK_BLEND_OP_ADD;
   blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   blend_attachment.alphaBlendOp        = VK_BLEND_OP_MAX;

   /* Glyph pipeline */
   module_info.codeSize                 = spirv_font_frag_size;
   module_info.pCode                    = spirv_font_frag;
   shader_stages[1].stage               = VK_SHADER_STAGE_FRAGMENT_BIT;
   shader_stages[1].pName               = "main";
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &shader_stages[1].module);

   vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
         1, &pipe, NULL, &vk->pipelines.font);
   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

   module_info.codeSize = spirv_xmb_font_frag_size;
   module_info.pCode    = spirv_xmb_font_frag;
   shader_stages[1].module = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module) == VK_SUCCESS)
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.xmb_font);
   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

   /* Alpha-blended pipeline. */
   module_info.codeSize   = spirv_alpha_blend_frag_size;
   module_info.pCode      = spirv_alpha_blend_frag;
   shader_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   shader_stages[1].pName = "main";
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &shader_stages[1].module);

   vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
         1, &pipe, NULL, &vk->pipelines.alpha_blend);

   /* Views: the stereo blends are opaque full-window passes. */
   {
      VkPipelineShaderStageCreateInfo alpha_frag = shader_stages[1];
      vk->views.compose_direct = vulkan_views_unorm_target(vk);
      blend_attachment.blendEnable = VK_FALSE;

      module_info.codeSize         = spirv_stereo_anaglyph_frag_size;
      module_info.pCode            = spirv_stereo_anaglyph_frag;
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.stereo_anaglyph);
      vkDestroyShaderModule(vk->context->device,
            shader_stages[1].module, NULL);

      module_info.codeSize         = spirv_stereo_interlaced_frag_size;
      module_info.pCode            = spirv_stereo_interlaced_frag;
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.stereo_interlaced);
      vkDestroyShaderModule(vk->context->device,
            shader_stages[1].module, NULL);

      /* Stock views straight from the frame. */
      module_info.codeSize         = spirv_stock_rect_frag_size;
      module_info.pCode            = spirv_stock_rect_frag;
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.stock_rect);
      if (vk->views.compose_pass)
      {
         pipe.renderPass = vk->views.compose_pass;
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->views.compose_stock);
         pipe.renderPass = vk->render_pass;
      }
      /* Stock views at a placement's alpha, the blend constants' */
      {
         VkPipelineColorBlendAttachmentState opaque = blend_attachment;
         blend_attachment.blendEnable         = VK_TRUE;
         blend_attachment.srcColorBlendFactor =
            VK_BLEND_FACTOR_CONSTANT_ALPHA;
         blend_attachment.dstColorBlendFactor =
            VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
         blend_attachment.srcAlphaBlendFactor =
            VK_BLEND_FACTOR_CONSTANT_ALPHA;
         blend_attachment.dstAlphaBlendFactor =
            VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
         blend_attachment.alphaBlendOp        = VK_BLEND_OP_ADD;
         dynamic.pDynamicStates               = dynamics_blend;
         dynamic.dynamicStateCount            = ARRAY_SIZE(dynamics_blend);
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.stock_rect_blend);
         if (vk->views.compose_stock)
         {
            pipe.renderPass = vk->views.compose_pass;
            vkCreateGraphicsPipelines(vk->context->device,
                  vk->pipelines.cache, 1, &pipe, NULL, &vk->views.compose_inset);
            pipe.renderPass = vk->render_pass;
         }
         dynamic.pDynamicStates               = dynamics;
         dynamic.dynamicStateCount            = ARRAY_SIZE(dynamics);
         blend_attachment                     = opaque;
      }
      vkDestroyShaderModule(vk->context->device,
            shader_stages[1].module, NULL);
      vk->views.compose_unorm_ready = vulkan_views_compose_pipelines(vk,
            &pipe, &module_info, &shader_stages[1], &blend_attachment,
            vk->views.compose_pass, vk->views.compose_unorm);
      if (vk->views.compose_stock)
      {
         VkPipelineColorBlendAttachmentState opaque = blend_attachment;
         shader_stages[1]     = alpha_frag;
         blend_attachment.blendEnable = VK_TRUE;
         blend_attachment.colorWriteMask = 0xf;
         blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
         blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
         blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
         blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
         blend_attachment.alphaBlendOp = VK_BLEND_OP_MAX;
         pipe.renderPass      = vk->views.compose_pass;
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->views.compose_fill);
         pipe.renderPass      = vk->render_pass;
         blend_attachment     = opaque;
      }
      vk->views.compose_unorm_ready = vk->views.compose_unorm_ready
         && vk->views.compose_stock && vk->views.compose_inset
         && vk->views.compose_fill;
      vk->views.compose_ready = vk->views.compose_direct
         ? vulkan_views_compose_pipelines(vk, &pipe, &module_info,
               &shader_stages[1], &blend_attachment, vk->render_pass,
               vk->views.compose)
         : vk->views.compose_unorm_ready;

      /* The UI layer is drawn over transparent black, so its colour is
       * already multiplied by its alpha. */
      shader_stages[1]                     = alpha_frag;
      blend_attachment.blendEnable         = VK_TRUE;
      blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.alpha_premult);
      blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   }

   /* Build display pipelines (STRIP topology only).
    *   [0]: blend off, [1]: blend on. */
   input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
   input_assembly.primitiveRestartEnable = VK_TRUE;
   for (i = 0; i < 2; i++)
   {
      blend_attachment.blendEnable = i;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->display.pipelines[i]);
   }

   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);
   module_info.codeSize = spirv_xmb_plastic_frag_size;
   module_info.pCode    = spirv_xmb_plastic_frag;
   shader_stages[1].module = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module) == VK_SUCCESS)
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->display.pipelines[2]);

   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
   {
      /* HDR->SDR tonemapping readback pipeline. */
      blend_attachment.blendEnable = VK_FALSE;

      blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

      module_info.codeSize         = sizeof(hdr_tonemap_frag);
      module_info.pCode            = hdr_tonemap_frag;
      shader_stages[1].stage       = VK_SHADER_STAGE_FRAGMENT_BIT;
      shader_stages[1].pName       = "main";
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);

      pipe.renderPass = vk->readback_render_pass;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.hdr_to_sdr);

      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

      pipe.renderPass = vk->sdr_render_pass;
      blend_attachment.blendEnable = VK_TRUE;
   }
#endif /* VULKAN_HDR_SWAPCHAIN */

   vkDestroyShaderModule(vk->context->device, shader_stages[0].module, NULL);

   /* Restore the swapchain render pass for the menu shader
    * pipelines.  The HDR block above may have left
    * pipe.renderPass pointing at sdr_render_pass or
    * readback_render_pass. */
   pipe.renderPass = vk->render_pass;

   /* Menu effects: STRIP-only. Their state is captured here and
    * each effect's pipeline made from its own SPIR-V; see
    * vulkan_effect_pipeline. */
   input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
   input_assembly.primitiveRestartEnable = VK_TRUE;
   /* Made when first drawn; see vulkan_effect_pipeline */
   vulkan_effect_capture(&vk->display.effect_tpl[0], &pipe,
         &input_assembly, &vertex_input, attributes, &binding, &raster,
         &blend_attachment, &blend, &multisample, &vp, &depth_stencil,
         &dynamic);

   vk->display.effect_tpl[1] = vk->display.effect_tpl[0];
   vk->display.effect_tpl[1].pipe.renderPass = vk->sdr_render_pass;

#ifdef VULKAN_HDR_SWAPCHAIN
   /* From the template, as each other format's are, so every output's
    * HDR pipelines share one captured state */
   if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
      vulkan_hdr_pipelines_make(vk, vk->render_pass,
            &vk->pipelines.hdr_opaque, &vk->pipelines.hdr,
            &vk->pipelines.stock_rect_hdr);
#endif

#ifdef VULKAN_HDR_SWAPCHAIN
   /* When HDR is supported, the menu is rendered into an SDR
    * offscreen buffer (B8G8R8A8_UNORM) under sdr_render_pass,
    * then composited onto the HDR swapchain.  If the swapchain
    * format differs from B8G8R8A8, the main pipeline set (built
    * against render_pass) is incompatible with sdr_render_pass.
    * Build a parallel SDR set against sdr_render_pass. The views UI
    * layer uses it too. */
   {
      pipe.renderPass = vk->sdr_render_pass;
      vulkan_sdr_alpha_blend(vk, &blend_attachment, true);

      /* Reset topology to TRIANGLE_LIST for the font and
       * alpha_blend pipelines.  The preceding menu shader loop
       * leaves it at TRIANGLE_STRIP. */
      input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      input_assembly.primitiveRestartEnable = VK_FALSE;

      /* SDR font pipeline */
      module_info.codeSize   = spirv_alpha_blend_vert_size;
      module_info.pCode      = spirv_alpha_blend_vert;
      shader_stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
      shader_stages[0].pName = "main";
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[0].module);

      module_info.codeSize   = spirv_font_frag_size;
      module_info.pCode      = spirv_font_frag;
      shader_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      shader_stages[1].pName = "main";
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);

      blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
      blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      blend_attachment.blendEnable         = VK_TRUE;

      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.font_sdr);
      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

      module_info.codeSize = spirv_xmb_font_frag_size;
      module_info.pCode    = spirv_xmb_font_frag;
      shader_stages[1].module = VK_NULL_HANDLE;
      if (vkCreateShaderModule(vk->context->device,
               &module_info, NULL, &shader_stages[1].module) == VK_SUCCESS)
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.xmb_font_sdr);
      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

      /* SDR alpha_blend pipeline */
      module_info.codeSize   = spirv_alpha_blend_frag_size;
      module_info.pCode      = spirv_alpha_blend_frag;
      shader_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      shader_stages[1].pName = "main";
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);

      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->pipelines.alpha_blend_sdr);

      /* The views' pipelines again, with the same states, for views
       * drawn into FP16 */
      {
         VkPipelineColorBlendAttachmentState saved = blend_attachment;
         VkShaderModule alpha_frag                  = shader_stages[1].module;
         blend_attachment.blendEnable               = VK_FALSE;

         module_info.codeSize = spirv_stereo_anaglyph_frag_size;
         module_info.pCode    = spirv_stereo_anaglyph_frag;
         vkCreateShaderModule(vk->context->device,
               &module_info, NULL, &shader_stages[1].module);
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.stereo_anaglyph_sdr);
         vkDestroyShaderModule(vk->context->device,
               shader_stages[1].module, NULL);

         module_info.codeSize = spirv_stereo_interlaced_frag_size;
         module_info.pCode    = spirv_stereo_interlaced_frag;
         vkCreateShaderModule(vk->context->device,
               &module_info, NULL, &shader_stages[1].module);
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.stereo_interlaced_sdr);
         vkDestroyShaderModule(vk->context->device,
               shader_stages[1].module, NULL);

         module_info.codeSize = spirv_stock_rect_frag_size;
         module_info.pCode    = spirv_stock_rect_frag;
         vkCreateShaderModule(vk->context->device,
               &module_info, NULL, &shader_stages[1].module);
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.stock_rect_sdr);
         {
            VkPipelineColorBlendAttachmentState opaque = blend_attachment;
            blend_attachment.blendEnable         = VK_TRUE;
            blend_attachment.srcColorBlendFactor =
               VK_BLEND_FACTOR_CONSTANT_ALPHA;
            blend_attachment.dstColorBlendFactor =
               VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
            blend_attachment.srcAlphaBlendFactor =
               VK_BLEND_FACTOR_CONSTANT_ALPHA;
            blend_attachment.dstAlphaBlendFactor =
               VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
            blend_attachment.alphaBlendOp        = VK_BLEND_OP_ADD;
            dynamic.pDynamicStates               = dynamics_blend;
            dynamic.dynamicStateCount            = ARRAY_SIZE(dynamics_blend);
            vkCreateGraphicsPipelines(vk->context->device,
                  vk->pipelines.cache, 1, &pipe, NULL,
                  &vk->pipelines.stock_rect_sdr_blend);
            dynamic.pDynamicStates               = dynamics;
            dynamic.dynamicStateCount            = ARRAY_SIZE(dynamics);
            blend_attachment                     = opaque;
         }
         vkDestroyShaderModule(vk->context->device,
               shader_stages[1].module, NULL);

         module_info.codeSize    = sizeof(stock_rect_hdr_frag);
         module_info.pCode       = stock_rect_hdr_frag;
         shader_stages[1].module = VK_NULL_HANDLE;
         if (vkCreateShaderModule(vk->context->device,
                  &module_info, NULL, &shader_stages[1].module) == VK_SUCCESS)
            vkCreateGraphicsPipelines(vk->context->device,
                  vk->pipelines.cache, 1, &pipe, NULL,
                  &vk->pipelines.stock_rect_hdr_sdr);
         vkDestroyShaderModule(vk->context->device,
               shader_stages[1].module, NULL);

         shader_stages[1].module              = alpha_frag;
         blend_attachment.blendEnable         = VK_TRUE;
         blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
         blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
         blend_attachment.alphaBlendOp        = VK_BLEND_OP_MAX;
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->pipelines.alpha_premult_sdr);
         blend_attachment = saved;
      }

      /* SDR display pipelines, slots [0..1].  STRIP-only, see the
       * matching comment on the main display.pipelines build above.
       * Reuse the alpha_blend vertex shader (stages[0]) and
       * alpha_blend fragment shader (stages[1]) still alive
       * from just above. */
      input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      input_assembly.primitiveRestartEnable = VK_TRUE;
      for (i = 0; i < 2; i++)
      {
         blend_attachment.blendEnable = i;
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->display.pipelines_sdr[i]);
      }

      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);
      module_info.codeSize = spirv_xmb_plastic_frag_size;
      module_info.pCode    = spirv_xmb_plastic_frag;
      shader_stages[1].module = VK_NULL_HANDLE;
      if (vkCreateShaderModule(vk->context->device,
               &module_info, NULL, &shader_stages[1].module) == VK_SUCCESS)
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->display.pipelines_sdr[2]);

      /* The blended strip again for a linear scRGB texture: the same
       * vertex shader, alpha_blend_linear.frag */
      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);
      module_info.codeSize   = spirv_alpha_blend_linear_frag_size;
      module_info.pCode      = spirv_alpha_blend_linear_frag;
      vkCreateShaderModule(vk->context->device,
            &module_info, NULL, &shader_stages[1].module);
      blend_attachment.blendEnable = VK_TRUE;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->display.pipeline_linear_sdr);

      /* Done with the alpha_blend shader modules. */
      vkDestroyShaderModule(vk->context->device, shader_stages[0].module, NULL);
      vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);

      /* Menu effects for the SDR pass: STRIP-only, mirror of the
       * main capture above. */
      input_assembly.topology               = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      input_assembly.primitiveRestartEnable = VK_TRUE;
      /* Made when first drawn; see vulkan_effect_pipeline */
      vulkan_effect_capture(&vk->display.effect_tpl[1], &pipe,
            &input_assembly, &vertex_input, attributes, &binding, &raster,
            &blend_attachment, &blend, &multisample, &vp, &depth_stencil,
            &dynamic);
      vulkan_sdr_alpha_blend(vk, &blend_attachment, false);
   }
#endif /* VULKAN_HDR_SWAPCHAIN */

   /* gfx_display meshes: the alpha-blend fragment stage over a vertex
    * stage that reads the mesh's 20-byte vertex as it is stored - three
    * floats, two 16-bit and four 8-bit normalised integers - and
    * applies an MVP and a tint. Every other pipeline is made by now, so
    * the vertex input can be changed under them. */
   attributes[0].format    = VK_FORMAT_R32G32B32_SFLOAT;
   attributes[0].offset    = 0;
   attributes[1].format    = VK_FORMAT_R16G16_UNORM;
   attributes[1].offset    = 12;
   attributes[2].format    = VK_FORMAT_R8G8B8A8_UNORM;
   attributes[2].offset    = 16;
   binding.stride          = sizeof(gfx_display_mesh_vertex_t);
   blend_attachment.blendEnable         = VK_TRUE;
   blend_attachment.colorWriteMask      = 0xf;
   blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   blend_attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   blend_attachment.colorBlendOp        = VK_BLEND_OP_ADD;
   blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   blend_attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   blend_attachment.alphaBlendOp        = VK_BLEND_OP_MAX;
   module_info.codeSize   = spirv_mesh_vert_size;
   module_info.pCode      = spirv_mesh_vert;
   shader_stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   shader_stages[0].pName = "main";
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &shader_stages[0].module);
   module_info.codeSize   = spirv_alpha_blend_frag_size;
   module_info.pCode      = spirv_alpha_blend_frag;
   shader_stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   shader_stages[1].pName = "main";
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &shader_stages[1].module);
   for (i = 0; i < 2; i++)
   {
      input_assembly.topology               = i
         ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
         : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      input_assembly.primitiveRestartEnable = VK_FALSE;
      pipe.renderPass                       = vk->render_pass;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
            1, &pipe, NULL, &vk->display.mesh_pipelines[i]);
#ifdef VULKAN_HDR_SWAPCHAIN
      {
         pipe.renderPass = vk->sdr_render_pass;
         vulkan_sdr_alpha_blend(vk, &blend_attachment, true);
         vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache,
               1, &pipe, NULL, &vk->display.mesh_pipelines_sdr[i]);
         vulkan_sdr_alpha_blend(vk, &blend_attachment, false);
      }
#endif
   }
   vkDestroyShaderModule(vk->context->device, shader_stages[0].module, NULL);
   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);
   input_assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   module_info.codeSize = spirv_music_mesh_vert_size; module_info.pCode = spirv_music_mesh_vert;
   shader_stages[0].module = VK_NULL_HANDLE; shader_stages[1].module = VK_NULL_HANDLE;
   vkCreateShaderModule(vk->context->device, &module_info, NULL, &shader_stages[0].module);
   module_info.codeSize = spirv_music_mesh_frag_size; module_info.pCode = spirv_music_mesh_frag;
   vkCreateShaderModule(vk->context->device, &module_info, NULL, &shader_stages[1].module);
   if (shader_stages[0].module && shader_stages[1].module)
   {
      pipe.renderPass = vk->render_pass;
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache, 1, &pipe, NULL, &vk->display.music_pipeline);
#ifdef VULKAN_HDR_SWAPCHAIN
      pipe.renderPass = vk->sdr_render_pass;
      vulkan_sdr_alpha_blend(vk, &blend_attachment, true);
      vkCreateGraphicsPipelines(vk->context->device, vk->pipelines.cache, 1, &pipe, NULL, &vk->display.music_pipeline_sdr);
      vulkan_sdr_alpha_blend(vk, &blend_attachment, false);
#endif
   }
   vkDestroyShaderModule(vk->context->device, shader_stages[0].module, NULL);
   vkDestroyShaderModule(vk->context->device, shader_stages[1].module, NULL);


   cpipe.layout           = vk->pipelines.layout;
   cpipe.stage.sType      = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   cpipe.stage.pName      = "main";
   cpipe.stage.stage      = VK_SHADER_STAGE_COMPUTE_BIT;

   module_info.codeSize   = sizeof(rgb565_to_rgba8888_comp);
   module_info.pCode      = rgb565_to_rgba8888_comp;
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &cpipe.stage.module);
   vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
         1, &cpipe, NULL, &vk->pipelines.rgb565_to_rgba8888);
   vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);

   module_info.codeSize   = sizeof(yuv420_to_rgba8888_comp);
   module_info.pCode      = yuv420_to_rgba8888_comp;
   cpipe.stage.module     = VK_NULL_HANDLE;
   vkCreateShaderModule(vk->context->device,
         &module_info, NULL, &cpipe.stage.module);
   /* None: planar textures are refused, and converted on the CPU */
   if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
         1, &cpipe, NULL, &vk->pipelines.yuv420_to_rgba8888) != VK_SUCCESS)
      vk->pipelines.yuv420_to_rgba8888 = VK_NULL_HANDLE;
   vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   module_info.codeSize = sizeof(yuv_image_to_rgba8888_comp);
   module_info.pCode = yuv_image_to_rgba8888_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv_image_to_rgba8888 = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv_image_to_rgba8888) != VK_SUCCESS)
         vk->pipelines.yuv_image_to_rgba8888 = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }
   module_info.codeSize = sizeof(yuv_atlas_to_rgba8888_comp);
   module_info.pCode = yuv_atlas_to_rgba8888_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv_atlas_to_rgba8888 = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv_atlas_to_rgba8888) != VK_SUCCESS)
         vk->pipelines.yuv_atlas_to_rgba8888 = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }
   module_info.codeSize = sizeof(yuv420_to_rgba16f_comp);
   module_info.pCode = yuv420_to_rgba16f_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv420_to_rgba16f = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv420_to_rgba16f) != VK_SUCCESS)
         vk->pipelines.yuv420_to_rgba16f = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }

   module_info.codeSize = sizeof(yuv_image_to_rgba16f_comp);
   module_info.pCode = yuv_image_to_rgba16f_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv_image_to_rgba16f = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv_image_to_rgba16f) != VK_SUCCESS)
         vk->pipelines.yuv_image_to_rgba16f = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }
#if defined(_WIN32) && !defined(__WINRT__)
   module_info.codeSize = sizeof(yuv_packed_to_rgba8888_comp);
   module_info.pCode = yuv_packed_to_rgba8888_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv_packed_to_rgba8888 = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv_packed_to_rgba8888) != VK_SUCCESS)
         vk->pipelines.yuv_packed_to_rgba8888 = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }
   module_info.codeSize = sizeof(yuv_packed_to_rgba16f_comp);
   module_info.pCode = yuv_packed_to_rgba16f_comp;
   cpipe.stage.module = VK_NULL_HANDLE;
   vk->pipelines.yuv_packed_to_rgba16f = VK_NULL_HANDLE;
   if (vkCreateShaderModule(vk->context->device, &module_info, NULL,
            &cpipe.stage.module) == VK_SUCCESS)
   {
      if (vkCreateComputePipelines(vk->context->device, vk->pipelines.cache,
               1, &cpipe, NULL, &vk->pipelines.yuv_packed_to_rgba16f) != VK_SUCCESS)
         vk->pipelines.yuv_packed_to_rgba16f = VK_NULL_HANDLE;
      vkDestroyShaderModule(vk->context->device, cpipe.stage.module, NULL);
   }
#endif

#ifdef HAVE_SHADERPIPELINE
   /* The installed effects, again under the new passes */
   {
      unsigned e;
      for (e = 0; e < vk->display.effect_count; e++)
         vulkan_effect_make(vk, &vk->display.effects[e]);
   }
#endif
}

static void vulkan_init_samplers(vk_t *vk)
{
   VkSamplerCreateInfo info;

   info.sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   info.pNext                   = NULL;
   info.flags                   = 0;
   info.magFilter               = VK_FILTER_NEAREST;
   info.minFilter               = VK_FILTER_NEAREST;
   info.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   info.addressModeU            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   info.addressModeV            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   info.addressModeW            = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   info.mipLodBias              = 0.0f;
   info.anisotropyEnable        = VK_FALSE;
   info.maxAnisotropy           = 1.0f;
   info.compareEnable           = VK_FALSE;
   info.minLod                  = 0.0f;
   info.maxLod                  = 0.0f;
   info.borderColor             = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
   info.unnormalizedCoordinates = VK_FALSE;
   vkCreateSampler(vk->context->device,
         &info, NULL, &vk->samplers.nearest);

   info.magFilter               = VK_FILTER_LINEAR;
   info.minFilter               = VK_FILTER_LINEAR;
   vkCreateSampler(vk->context->device,
         &info, NULL, &vk->samplers.linear);

   info.maxLod                  = VK_LOD_CLAMP_NONE;
   info.magFilter               = VK_FILTER_NEAREST;
   info.minFilter               = VK_FILTER_NEAREST;
   info.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_NEAREST;
   vkCreateSampler(vk->context->device,
         &info, NULL, &vk->samplers.mipmap_nearest);

   info.magFilter               = VK_FILTER_LINEAR;
   info.minFilter               = VK_FILTER_LINEAR;
   info.mipmapMode              = VK_SAMPLER_MIPMAP_MODE_LINEAR;
   vkCreateSampler(vk->context->device,
         &info, NULL, &vk->samplers.mipmap_linear);
}

static void vulkan_destroy_buffer(VkDevice device, struct vk_buffer *buffer)
{
   /* Order: unmap (only if mapped) -> destroy buffer -> free memory.
    * vkFreeMemory must not be called while a VkBuffer is still bound
    * to the memory (VUID-vkFreeMemory-memory-00677), and vkUnmapMemory
    * must not be called on memory that is not currently mapped.
    * vulkan_create_buffer leaves buffer->mapped == NULL when the
    * initial vkMapMemory fails, so the mapped check is required. */
   if (buffer->mapped)
      vkUnmapMemory(device, buffer->memory);

   if (buffer->buffer != VK_NULL_HANDLE)
      vkDestroyBuffer(device, buffer->buffer, NULL);

   if (buffer->memory != VK_NULL_HANDLE)
      vkFreeMemory(device, buffer->memory, NULL);

   memset(buffer, 0, sizeof(*buffer));
}

static void vulkan_buffer_chain_free(
      VkDevice device,
      struct vk_buffer_chain *chain)
{
   struct vk_buffer_node *node = chain->head;
   while (node)
   {
      struct vk_buffer_node *next = node->next;
      vulkan_destroy_buffer(device, &node->buffer);

      free(node);
      node = next;
   }
   memset(chain, 0, sizeof(*chain));
}

static void vulkan_deinit_buffers(vk_t *vk)
{
   int i;
   for (i = 0; i < (int) vk->num_frame_resources; i++)
   {
      vulkan_buffer_chain_free(
            vk->context->device, &vk->swapchain[i].vbo);
      vulkan_buffer_chain_free(
            vk->context->device, &vk->swapchain[i].ubo);
   }
}

static void vulkan_deinit_descriptor_pool(vk_t *vk)
{
   int i;
   for (i = 0; i < (int) vk->num_frame_resources; i++)
      vulkan_destroy_descriptor_manager(
            vk->context->device,
            &vk->swapchain[i].descriptor_manager);
}

static void vulkan_init_textures(vk_t *vk)
{
   const uint32_t zero = 0;

   if (!(vk->flags & VK_FLAG_HW_ENABLE))
   {
      int i;
      for (i = 0; i < (int) vk->num_swapchain_images; i++)
      {
         if (vk->swapchain[i].texture.memory != VK_NULL_HANDLE)
            continue;

         vk->swapchain[i].texture = vulkan_create_texture(
               vk, NULL,
               VIDEO_SCALE_W(vk->tex_dims),
               VIDEO_SCALE_H(vk->tex_dims), vk->tex_fmt,
               NULL, &vk->tex_swizzle, VULKAN_TEXTURE_STREAMED);

         {
            struct vk_texture *texture = &vk->swapchain[i].texture;
            VULKAN_MAP_TEXTURE(vk->context->device, texture, texture->mapped);
         }

         if (vk->swapchain[i].texture.type == VULKAN_TEXTURE_STAGING)
            vk->swapchain[i].texture_optimal = vulkan_create_texture(
                  vk, NULL,
                  VIDEO_SCALE_W(vk->tex_dims),
                  VIDEO_SCALE_H(vk->tex_dims), vk->tex_fmt,
                  NULL, &vk->tex_swizzle, VULKAN_TEXTURE_DYNAMIC);
      }
   }

   if (vk->default_texture.memory == VK_NULL_HANDLE)
      vk->default_texture = vulkan_create_texture(vk, NULL,
            1, 1, VK_FORMAT_B8G8R8A8_UNORM,
            &zero, NULL, VULKAN_TEXTURE_STATIC);
}

static void vulkan_destroy_hdr_buffer(VkDevice device, struct vk_image *img);

/* A frame slot's retired view chains, freed once the frames that drew
 * with them are done: nothing to wait for. */
static void vulkan_views_free_retired(vulkan_filter_chain_t **retired)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      vulkan_filter_chain_free_retired(retired[i]);
      retired[i] = NULL;
   }
}

static void vulkan_deinit_textures(vk_t *vk)
{
   int i;
   unsigned j;
   /* The cache may point into a swapchain texture we are about to
    * unmap. Retire it and wait out any reader before doing so. */
   video_driver_cached_frame_retire();
   vk->upload.held.held_src = NULL;

   vkDestroySampler(vk->context->device, vk->samplers.nearest,        NULL);
   vkDestroySampler(vk->context->device, vk->samplers.linear,         NULL);
   vkDestroySampler(vk->context->device, vk->samplers.mipmap_nearest, NULL);
   vkDestroySampler(vk->context->device, vk->samplers.mipmap_linear,  NULL);

   for (i = 0; i < (int) vk->num_frame_resources; i++)
   {
      if (vk->swapchain[i].texture.memory != VK_NULL_HANDLE)
         vulkan_destroy_texture(
               vk->context->device, &vk->swapchain[i].texture);

      if (vk->swapchain[i].texture_optimal.memory != VK_NULL_HANDLE)
         vulkan_destroy_texture(
               vk->context->device, &vk->swapchain[i].texture_optimal);

      for (j = 0; j < RETRO_VIDEO_VIEWS_MAX; j++)
         if (vk->swapchain[i].view_images[j].memory != VK_NULL_HANDLE)
            vulkan_destroy_texture(vk->context->device,
                  &vk->swapchain[i].view_images[j]);

      for (j = 0; j < 2; j++)
         if (vk->swapchain[i].bloom_retired[j].image)
            vulkan_destroy_hdr_buffer(vk->context->device,
                  &vk->swapchain[i].bloom_retired[j]);
      for (j = 0; j < 3; j++)
         if (vk->swapchain[i].blur_retired[j].image)
            vulkan_destroy_hdr_buffer(vk->context->device,
                  &vk->swapchain[i].blur_retired[j]);
      for (j = 0; j < ARRAY_SIZE(vk->swapchain[i].view_retired); j++)
         if (vk->swapchain[i].view_retired[j].image)
            vulkan_destroy_hdr_buffer(vk->context->device,
                  &vk->swapchain[i].view_retired[j]);
      vulkan_views_free_retired(vk->swapchain[i].chain_retired);
      memset(vk->swapchain[i].own_retired_gen, 0,
            sizeof(vk->swapchain[i].own_retired_gen));
      if (vk->swapchain[i].hw_level_view != VK_NULL_HANDLE)
         vkDestroyImageView(vk->context->device,
               vk->swapchain[i].hw_level_view, NULL);
      vk->swapchain[i].hw_level_view = VK_NULL_HANDLE;
   }

   if (vk->default_texture.memory != VK_NULL_HANDLE)
      vulkan_destroy_texture(vk->context->device, &vk->default_texture);
}

static void vulkan_deinit_command_buffers(vk_t *vk)
{
   int i;
   for (i = 0; i < (int) vk->num_frame_resources; i++)
   {
      if (vk->swapchain[i].cmd)
         vkFreeCommandBuffers(vk->context->device,
               vk->swapchain[i].cmd_pool, 1, &vk->swapchain[i].cmd);

      vkDestroyCommandPool(vk->context->device,
            vk->swapchain[i].cmd_pool, NULL);

      /* Cleared, like the descriptor managers and the buffer chains,
       * so a pass over a shorter swapchain finds nothing to destroy
       * a second time. */
      vk->swapchain[i].cmd      = VK_NULL_HANDLE;
      vk->swapchain[i].cmd_pool = VK_NULL_HANDLE;
   }
}

static void vulkan_deinit_pipelines(vk_t *vk)
{
   int i;
   unsigned style;
   for (style = 0; style < ARRAY_SIZE(vk->views.compose); style++)
   {
      vkDestroyPipeline(vk->context->device, vk->views.compose[style], NULL);
      vk->views.compose[style] = VK_NULL_HANDLE;
      vkDestroyPipeline(vk->context->device,
            vk->views.compose_unorm[style], NULL);
      vk->views.compose_unorm[style] = VK_NULL_HANDLE;
   }
   vkDestroyPipeline(vk->context->device, vk->views.compose_stock, NULL);
   vkDestroyPipeline(vk->context->device, vk->views.compose_inset, NULL);
   vkDestroyPipeline(vk->context->device, vk->views.compose_fill, NULL);
   vk->views.compose_stock       = VK_NULL_HANDLE;
   vk->views.compose_inset       = VK_NULL_HANDLE;
   vk->views.compose_fill        = VK_NULL_HANDLE;
   vk->views.compose_ready       = false;
   vk->views.compose_unorm_ready = false;

   vkDestroyPipelineLayout(vk->context->device,
         vk->pipelines.layout, NULL);
   vkDestroyDescriptorSetLayout(vk->context->device,
         vk->pipelines.set_layout, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.alpha_blend, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stereo_anaglyph, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stereo_interlaced, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect_blend, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.alpha_premult, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.font, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.xmb_font, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.rgb565_to_rgba8888, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.yuv420_to_rgba8888, NULL);
   vk->pipelines.yuv420_to_rgba8888 = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv_image_to_rgba8888, NULL);
   vk->pipelines.yuv_image_to_rgba8888 = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv_atlas_to_rgba8888, NULL);
   vk->pipelines.yuv_atlas_to_rgba8888 = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv420_to_rgba16f, NULL);
   vk->pipelines.yuv420_to_rgba16f = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv_image_to_rgba16f, NULL);
   vk->pipelines.yuv_image_to_rgba16f = VK_NULL_HANDLE;
#if defined(_WIN32) && !defined(__WINRT__)
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv_packed_to_rgba8888, NULL);
   vk->pipelines.yuv_packed_to_rgba8888 = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device, vk->pipelines.yuv_packed_to_rgba16f, NULL);
   vk->pipelines.yuv_packed_to_rgba16f = VK_NULL_HANDLE;
#endif

#ifdef VULKAN_HDR_SWAPCHAIN
if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
{
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.hdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.hdr_opaque, NULL);
   vk->pipelines.hdr_opaque = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect_hdr, NULL);
   vk->pipelines.stock_rect_hdr = VK_NULL_HANDLE;
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.hdr_to_sdr, NULL);
}
{
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.font_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.xmb_font_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.alpha_blend_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stereo_anaglyph_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stereo_interlaced_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect_sdr_blend, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.stock_rect_hdr_sdr, NULL);
   vkDestroyPipeline(vk->context->device,
         vk->pipelines.alpha_premult_sdr, NULL);
   vk->pipelines.stereo_anaglyph_sdr   = VK_NULL_HANDLE;
   vk->pipelines.stereo_interlaced_sdr = VK_NULL_HANDLE;
   vk->pipelines.stock_rect_sdr        = VK_NULL_HANDLE;
   vk->pipelines.stock_rect_sdr_blend  = VK_NULL_HANDLE;
   vk->pipelines.stock_rect_hdr_sdr    = VK_NULL_HANDLE;
   vk->pipelines.alpha_premult_sdr     = VK_NULL_HANDLE;

   for (i = 0; i < (int)ARRAY_SIZE(vk->display.pipelines_sdr); i++)
   {
      vkDestroyPipeline(vk->context->device,
            vk->display.pipelines_sdr[i], NULL);
      vk->display.pipelines_sdr[i] = VK_NULL_HANDLE;
   }
   vkDestroyPipeline(vk->context->device,
         vk->display.pipeline_linear_sdr, NULL);
   vk->display.pipeline_linear_sdr = VK_NULL_HANDLE;
}
#endif /* VULKAN_HDR_SWAPCHAIN */

   for (i = 0; i < (int)ARRAY_SIZE(vk->display.pipelines); i++)
   {
      vkDestroyPipeline(vk->context->device,
            vk->display.pipelines[i], NULL);
      vk->display.pipelines[i] = VK_NULL_HANDLE;
   }
   vk->display.effect_tpl[0].valid = false;
   vk->display.effect_tpl[1].valid = false;
#ifdef HAVE_SHADERPIPELINE
   for (i = 0; i < (int)vk->display.effect_count; i++)
   {
      struct vk_effect *fx = &vk->display.effects[i];
      vkDestroyPipeline(vk->context->device, fx->pipe[0], NULL);
      vkDestroyPipeline(vk->context->device, fx->pipe[1], NULL);
      fx->pipe[0] = fx->pipe[1] = VK_NULL_HANDLE;
      fx->tried   = 0;
   }
#endif
   for (i = 0; i < 4; i++)
   {
      vkDestroyPipeline(vk->context->device,
            vk->bloom.pipelines[i / 2][i % 2], NULL);
      vk->bloom.pipelines[i / 2][i % 2] = VK_NULL_HANDLE;
   }
   for (i = 0; i < 2; i++)
   {
      vkDestroyPipeline(vk->context->device, vk->blur.mix[i], NULL);
      vk->blur.mix[i] = VK_NULL_HANDLE;
   }
   vk->blur.failed = false;
   vk->bloom.failed = false;
   vkDestroyPipeline(vk->context->device, vk->display.music_pipeline, NULL);
   vk->display.music_pipeline = VK_NULL_HANDLE;
#ifdef VULKAN_HDR_SWAPCHAIN
   vkDestroyPipeline(vk->context->device, vk->display.music_pipeline_sdr, NULL);
   vk->display.music_pipeline_sdr = VK_NULL_HANDLE;
#endif
   for (i = 0; i < (int)ARRAY_SIZE(vk->display.mesh_pipelines); i++)
   {
      vkDestroyPipeline(vk->context->device,
            vk->display.mesh_pipelines[i], NULL);
      vk->display.mesh_pipelines[i] = VK_NULL_HANDLE;
#ifdef VULKAN_HDR_SWAPCHAIN
      vkDestroyPipeline(vk->context->device,
            vk->display.mesh_pipelines_sdr[i], NULL);
      vk->display.mesh_pipelines_sdr[i] = VK_NULL_HANDLE;
#endif
   }
}

/* What is made of the swapchain's images themselves: a view of each
 * and the framebuffer on it. */
static void vulkan_deinit_backbuffers(vk_t *vk)
{
   int i;
   for (i = 0; i < (int) vk->num_swapchain_images; i++)
   {
      if (vk->backbuffers[i].framebuffer)
         vkDestroyFramebuffer(vk->context->device,
               vk->backbuffers[i].framebuffer, NULL);

      if (vk->backbuffers[i].view)
         vkDestroyImageView(vk->context->device,
               vk->backbuffers[i].view, NULL);

      vk->backbuffers[i].framebuffer = VK_NULL_HANDLE;
      vk->backbuffers[i].view        = VK_NULL_HANDLE;
   }
}

#ifdef HAVE_OPENXR
/* A headset slot's views and framebuffers; its swapchain stays. The
 * caller has waited for this driver's submissions. */
static void vulkan_xr_slot_free_views(vk_t *vk, unsigned s)
{
   unsigned i, l;
   for (i = 0; i < vk->xr.slots[s].num_images; i++)
      for (l = 0; l < 2; l++)
      {
         if (vk->xr.slots[s].framebuffers[i][l])
            vkDestroyFramebuffer(vk->context->device,
                  vk->xr.slots[s].framebuffers[i][l], NULL);
         if (vk->xr.slots[s].views[i][l])
            vkDestroyImageView(vk->context->device,
                  vk->xr.slots[s].views[i][l], NULL);
         vk->xr.slots[s].framebuffers[i][l] = VK_NULL_HANDLE;
         vk->xr.slots[s].views[i][l]        = VK_NULL_HANDLE;
      }
}

/* A headset slot's views, framebuffers and swapchain. The caller has
 * waited for this driver's submissions. */
static void vulkan_xr_slot_free(vk_t *vk, unsigned s)
{
   vulkan_xr_slot_free_views(vk, s);
   memset(&vk->xr.slots[s], 0, sizeof(vk->xr.slots[s]));
   if (vk->context->xr)
      vulkan_openxr_slot_destroy(vk->context->xr, s);
}

static void vulkan_xr_free(vk_t *vk)
{
   unsigned s;
   for (s = 0; s < OPENXR_MAX_SLOTS; s++)
      vulkan_xr_slot_free(vk, s);
   memset(&vk->xr.set, 0, sizeof(vk->xr.set));
   vk->xr.proj_shown = false;
   if (vk->context->xr)
   {
      vulkan_openxr_publish(vk->context->xr, &vk->xr.set);
      vulkan_openxr_clear_projection(vk->context->xr);
   }
}
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* @win's image, destroyed at once: only where no frame in flight can
 * still read it */
static void vulkan_window_hdr_free(vk_t *vk, struct vk_window *win)
{
   if (win->hdr.image)
      vulkan_destroy_hdr_buffer(vk->context->device, &win->hdr);
   memset(&win->hdr_target, 0, sizeof(win->hdr_target));
}
#endif

#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
/* The second outputs' and the headset's render passes and their
 * pipelines */
static void vulkan_views_targets_free(vk_t *vk)
{
   unsigned i;
   /* The view chains' final passes made for those passes */
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (vk->views.chains.preset[i])
         vulkan_filter_chain_forget_final_targets(
               (vulkan_filter_chain_t*)vk->views.chains.preset[i]);
      if (vk->views.chains.stock[i])
         vulkan_filter_chain_forget_final_targets(
               (vulkan_filter_chain_t*)vk->views.chains.stock[i]);
      if (vk->views.chains.own[i])
         vulkan_filter_chain_forget_final_targets(
               (vulkan_filter_chain_t*)vk->views.chains.own[i]);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (vk->views.chains.image[i])
         vulkan_filter_chain_forget_final_targets(
               (vulkan_filter_chain_t*)vk->views.chains.image[i]);
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
   {
      vkDestroyPipeline(vk->context->device, vk->views.targets[i].premult,
            NULL);
      vkDestroyPipeline(vk->context->device,
            vk->views.targets[i].stock_rect, NULL);
      vkDestroyPipeline(vk->context->device,
            vk->views.targets[i].hdr_opaque, NULL);
      vkDestroyPipeline(vk->context->device, vk->views.targets[i].hdr,
            NULL);
      vkDestroyPipeline(vk->context->device,
            vk->views.targets[i].stock_rect_hdr, NULL);
      vkDestroyPipeline(vk->context->device,
            vk->views.targets[i].stock_rect_blend, NULL);
      vkDestroyRenderPass(vk->context->device, vk->views.targets[i].pass,
            NULL);
      vkDestroyRenderPass(vk->context->device, vk->views.targets[i].keep,
            NULL);
   }
   memset(vk->views.targets, 0, sizeof(vk->views.targets));
   vk->views.passes_freed++;
}
#endif

static void vulkan_deinit_framebuffers(vk_t *vk)
{
   unsigned member;
#ifdef HAVE_VIDEO_WINDOWS
   unsigned w;
#endif
#ifdef HAVE_OPENXR
   unsigned s;
   /* Made with xr.render_pass, which goes below: the next frame picks
    * again. The swapchains stay, so the headset keeps its images through
    * a new window swapchain. */
   for (s = 0; s < OPENXR_MAX_SLOTS; s++)
      vulkan_xr_slot_free_views(vk, s);
   vk->xr.window_format = VK_FORMAT_UNDEFINED;
   vk->xr.render_pass   = VK_NULL_HANDLE;
#endif
   vulkan_deinit_backbuffers(vk);

   vkDestroyRenderPass(vk->context->device, vk->render_pass, NULL);
   vkDestroyRenderPass(vk->context->device, vk->keep_render_pass, NULL);
   vkDestroyRenderPass(vk->context->device, vk->sdr_render_pass, NULL);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->bloom.images[0]);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->bloom.images[1]);
   vk->bloom.dims = 0;
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->blur.images[0]);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->blur.images[1]);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->blur.images[2]);
   vk->blur.dims   = 0;
   vk->blur.failed = false;
   vk->bloom.target = NULL;
   vkDestroyRenderPass(vk->context->device, vk->bloom.keep_sdr_pass, NULL);

   if (vk->views.canvas.image)
      vulkan_destroy_hdr_buffer(vk->context->device, &vk->views.canvas);
   memset(&vk->views.canvas_target, 0, sizeof(vk->views.canvas_target));
   if (vk->views.stack_canvas.image)
      vulkan_destroy_hdr_buffer(vk->context->device, &vk->views.stack_canvas);
   memset(&vk->views.stack_target, 0, sizeof(vk->views.stack_target));
   for (member = 0; member < VIDEO_VIEWS_MAX_PLACEMENTS; member++)
      if (vk->views.members[member].image)
         vulkan_destroy_hdr_buffer(vk->context->device,
               &vk->views.members[member]);
   memset(vk->views.member_targets, 0, sizeof(vk->views.member_targets));
   vk->views.member_images = 0;
   if (vk->views.ui.image)
      vulkan_destroy_hdr_buffer(vk->context->device, &vk->views.ui);
   memset(&vk->views.ui_target, 0, sizeof(vk->views.ui_target));
#ifdef HAVE_VIDEO_WINDOWS
   /* Its framebuffer is ui_render_pass's, which goes below */
   if (vk->windows.ui.image)
      vulkan_destroy_hdr_buffer(vk->context->device, &vk->windows.ui);
   memset(&vk->windows.ui_target, 0, sizeof(vk->windows.ui_target));
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      vulkan_window_hdr_free(vk, &vk->windows.win[w]);
#endif
#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
   /* With views.render_pass: outputs made against them are made again */
   vulkan_views_targets_free(vk);
#endif
   vkDestroyRenderPass(vk->context->device, vk->views.render_pass, NULL);
   vkDestroyRenderPass(vk->context->device, vk->views.ui_render_pass, NULL);
   vkDestroyRenderPass(vk->context->device, vk->views.compose_pass, NULL);
   vk->views.compose_pass = VK_NULL_HANDLE;
}

/* With HDR output, the main chain's HDR values for a view chain's
 * preset, but no scanlines: views do not draw them. */
static void vulkan_views_hdr_semantics(vk_t *vk, vulkan_filter_chain_t *fc)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   if (!(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE))
      return;
   vulkan_filter_chain_set_paper_white_nits(fc,
         vk->hdr.ubo_values.paper_white_nits);
   vulkan_filter_chain_set_expand_gamut(fc, vk->hdr.ubo_values.expand_gamut);
   vulkan_filter_chain_set_scanlines(fc, 0.0f);
   vulkan_filter_chain_set_subpixel_layout(fc, vk->hdr_subpixel_latched);
   vulkan_filter_chain_set_inverse_tonemap(fc,
         vk->hdr.ubo_values.inverse_tonemap);
   vulkan_filter_chain_set_hdr10(fc, vk->hdr.ubo_values.hdr10);
   if (vk->hdr_scanlines_latched > 0.0f && !vk->views.scanlines_logged)
   {
      RARCH_LOG("[Vulkan] HDR scanlines are not drawn while views are.\n");
      vk->views.scanlines_logged = true;
   }
#endif
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* The live view chains, after an HDR setting changed. */
static void vulkan_views_hdr_semantics_all(vk_t *vk)
{
   unsigned v;
   for (v = 0; v < RETRO_VIDEO_VIEWS_MAX; v++)
   {
      if (vk->views.chains.preset[v])
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.preset[v]);
      if (vk->views.chains.stock[v])
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.stock[v]);
      if (vk->views.chains.own[v])
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.own[v]);
   }
   for (v = 0; v < RETRO_VIDEO_SCREENS_MAX; v++)
      if (vk->views.chains.image[v])
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.image[v]);
}

static void vulkan_deinit_hdr_readback_render_pass(vk_t *vk)
{
   vkDestroyRenderPass(vk->context->device, vk->readback_render_pass, NULL);
}

static void vulkan_set_hdr_menu_nits(void* data, float menu_nits)
{
   vk_t *vk                            = (vk_t*)data;
   vk->hdr.menu_nits                   = menu_nits;
}

static void vulkan_set_hdr_paper_white_nits(void* data, float paper_white_nits)
{
   vk_t *vk                            = (vk_t*)data;

   vk->hdr.ubo_values.paper_white_nits = paper_white_nits;

   if(vk->filter_chain)
   {
      vulkan_filter_chain_set_paper_white_nits(
         vk->filter_chain, paper_white_nits);
   }
   if(vk->filter_chain_default)
   {
      vulkan_filter_chain_set_paper_white_nits(
         vk->filter_chain_default, paper_white_nits);
   }
   vulkan_views_hdr_semantics_all(vk);
}

static void vulkan_set_hdr_expand_gamut(void* data, unsigned expand_gamut)
{
   vk_t *vk                            = (vk_t*)data;

   vk->hdr.ubo_values.expand_gamut     = expand_gamut;

   if(vk->filter_chain)
   {
      vulkan_filter_chain_set_expand_gamut(
         vk->filter_chain, expand_gamut);
   }
   if(vk->filter_chain_default)
   {
      vulkan_filter_chain_set_expand_gamut(
         vk->filter_chain_default, expand_gamut);
   }
   vulkan_views_hdr_semantics_all(vk);
}

static void vulkan_set_hdr_scanlines(void* data, bool scanlines)
{
   vk_t *vk                            = (vk_t*)data;

   vk->hdr_scanlines_latched           = scanlines ? 1.0f : 0.0f;
   if(vk->filter_chain)
   {
      vulkan_filter_chain_set_scanlines(
            vk->filter_chain, scanlines ? 1.0f : 0.0f);
   }
   if(vk->filter_chain_default)
   {
      vulkan_filter_chain_set_scanlines(
            vk->filter_chain_default, scanlines ? 1.0f : 0.0f);
   }
   vulkan_views_hdr_semantics_all(vk);
}

static void vulkan_set_hdr_subpixel_layout(void* data, unsigned subpixel_layout)
{
   vk_t *vk                            = (vk_t*)data;

   vk->hdr_subpixel_latched            = subpixel_layout;
   if(vk->filter_chain)
   {
      vulkan_filter_chain_set_subpixel_layout(
            vk->filter_chain, subpixel_layout);
   }
   if(vk->filter_chain_default)
   {
      vulkan_filter_chain_set_subpixel_layout(
            vk->filter_chain_default, subpixel_layout);
   }
   vulkan_views_hdr_semantics_all(vk);
}

static void vulkan_set_hdr_inverse_tonemap(vk_t* vk, vulkan_filter_chain_t* filter_chain, bool inverse_tonemap)
{
   vk->hdr.ubo_values.inverse_tonemap      = inverse_tonemap ? 1.0f : 0.0f;

   vulkan_filter_chain_set_inverse_tonemap(
         filter_chain, inverse_tonemap ? 1.0f : 0.0f);
}

static void vulkan_set_hdr10(vk_t* vk, vulkan_filter_chain_t* filter_chain, bool hdr10)
{
   vk->hdr.ubo_values.hdr10                = hdr10 ? 1.0f : 0.0f;

   vulkan_filter_chain_set_hdr10(
         filter_chain, hdr10 ? 1.0f : 0.0f);
}
#endif /* VULKAN_HDR_SWAPCHAIN */

/* The create info every filter chain this driver builds shares. Callers
 * set hdr_enabled, which differs between them. */
static void vulkan_filter_chain_info_init(vk_t *vk,
      struct vulkan_filter_chain_create_info *info)
{
   info->device                = vk->context->device;
   info->gpu                   = vk->context->gpu;
   info->memory_properties     = &vk->context->memory_properties;
   info->pipeline_cache        = vk->pipelines.cache;
   info->queue                 = vk->context->queue;
   info->queue_lock_handle     = vk;
   info->lock_queue            = vulkan_lock_queue;
   info->unlock_queue          = vulkan_unlock_queue;
   info->wait_submissions      = vulkan_chain_wait_submissions;
   info->command_pool          = vk->swapchain[vk->context->current_frame_index].cmd_pool;
   info->num_passes            = 0;
   info->original_format       = VK_REMAP_TO_TEXFMT(vk->tex_fmt);
   /* A hardware core's frames are its own images, of the size it draws:
    * passes and history resize to each, so none is made for its maximum. */
   info->max_input_dims        = (vk->flags & VK_FLAG_HW_ENABLE)
      ? VIDEO_SCALE_PACK(RARCH_SCALE_BASE, RARCH_SCALE_BASE)
      : vk->tex_dims;
   info->swapchain.vp          = vk->video_vp;
   info->swapchain.format      = vk->context->swapchain_format;
   info->swapchain.render_pass = vk->render_pass;
   info->swapchain.num_indices = vk->context->num_swapchain_images;
   info->frame_rect            = false;
   info->frame_planar          = false;
   info->viewer_colour         = false;
   info->replay                = false;
}

static bool vulkan_chain_emits_hdr10(vk_t *vk, vulkan_filter_chain_t *chain)
{
   int mode = video_shader_get_hdr_mode(
         chain ? vulkan_filter_chain_get_preset(chain) : NULL);
   return mode >= 0 ? mode == 1 :
      ((vk->flags & VK_FLAG_SOURCE_HDR10)
         || (chain && vulkan_filter_chain_emits_hdr10(chain)));
}

static bool vulkan_chain_emits_hdr16(vk_t *vk, vulkan_filter_chain_t *chain)
{
   int mode = video_shader_get_hdr_mode(
         chain ? vulkan_filter_chain_get_preset(chain) : NULL);
   return mode >= 0 ? mode == 2 :
      (vk->video.source_fp16
         || (chain && vulkan_filter_chain_emits_hdr16(chain)));
}

static bool vulkan_shader_hdr_compatible(vk_t *vk, vulkan_filter_chain_t *chain)
{
   unsigned mode = 0;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      mode = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;
#endif
   return video_shader_check_hdr_output(
         vulkan_filter_chain_get_preset(chain), mode);
}

static bool vulkan_init_default_filter_chain(vk_t *vk)
{
   struct vulkan_filter_chain_create_info info;

   if (!vk->context)
      return false;

   if (vk->filter_chain_default)
      return true;

   /* Reached from the frame path on swapchain recreate (video
    * thread, main running free), so every value here comes from the
    * driver's latches - each written only at init or through a
    * blocking poke - never from live settings. */

   vulkan_filter_chain_info_init(vk, &info);
#ifdef VULKAN_HDR_SWAPCHAIN
   info.hdr_enabled           = vk->hdr_mode_latched > 0;
#endif /* VULKAN_HDR_SWAPCHAIN */

   vk->filter_chain_default   = vulkan_filter_chain_create_default(
         &info,
         vk->video.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST);

   if (!vk->filter_chain_default)
   {
      RARCH_ERR("[Vulkan] Failed to create default filter chain.\n");
      return false;
   }

#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
   {
      bool emits_hdr10 = vulkan_chain_emits_hdr10(vk, vk->filter_chain_default);
      bool emits_hdr16 = vulkan_chain_emits_hdr16(vk, vk->filter_chain_default);
      unsigned hdr_mode = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;

      vulkan_filter_chain_set_paper_white_nits(vk->filter_chain_default, vk->hdr.ubo_values.paper_white_nits);
      vulkan_filter_chain_set_expand_gamut(vk->filter_chain_default, vk->hdr.ubo_values.expand_gamut);
      vulkan_filter_chain_set_scanlines(vk->filter_chain_default, vk->hdr_scanlines_latched);
      vulkan_filter_chain_set_subpixel_layout(vk->filter_chain_default, vk->hdr_subpixel_latched);

      if (hdr_mode == 2)
      {
         /* scRGB mode: swapchain is always RGBA16F + extended linear sRGB */
         if (emits_hdr16)
         {
            /* Shader outputs RGBA16F (scRGB): passthrough to swapchain */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, false);
            vulkan_set_hdr10(vk, vk->filter_chain_default, false);
         }
         else if (emits_hdr10)
         {
            /* Shader outputs HDR10 PQ: HDR pipeline converts PQ->scRGB (mode 3) */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, false);
            vulkan_set_hdr10(vk, vk->filter_chain_default, false);
         }
         else
         {
            /* Shader outputs SDR: HDR pipeline converts sRGB->scRGB (mode 2) */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, false);
            vulkan_set_hdr10(vk, vk->filter_chain_default, false);
         }
         vk->flags |= VK_FLAG_SHOULD_RESIZE;
      }
      else /* hdr_mode == 1, HDR10 */
      {
         if (emits_hdr10 || emits_hdr16)
         {
            /* Shader outputs HDR10 PQ (10-bit or RGBA16F): passthrough.
             * RGBA16F PQ data gets quantised to 10-bit by the swapchain. */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, false);
            vulkan_set_hdr10(vk, vk->filter_chain_default, false);
         }
         else
         {
            /* Shader outputs SDR: HDR pipeline converts sRGB->HDR10 PQ */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, true);
            vulkan_set_hdr10(vk, vk->filter_chain_default, true);
         }
         vk->flags |= VK_FLAG_SHOULD_RESIZE;
      }
   }
#endif /* VULKAN_HDR_SWAPCHAIN */

   return true;
}

/* Frees the view chains from index first on, the headset's too, and
 * with frame the headset's whole-frame chains. */
static void vulkan_views_free_chains(vk_t *vk, unsigned first, bool frame)
{
   unsigned i;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (vk->views.chains.preset[i])
         vulkan_filter_chain_free(
               (vulkan_filter_chain_t*)vk->views.chains.preset[i]);
      if (vk->views.chains.stock[i])
         vulkan_filter_chain_free(
               (vulkan_filter_chain_t*)vk->views.chains.stock[i]);
      vk->views.chains.preset[i] = NULL;
      vk->views.chains.stock[i]  = NULL;
#ifdef HAVE_OPENXR
      if (vk->xr.chains[i])
         vulkan_filter_chain_free(vk->xr.chains[i]);
      if (vk->xr.stock[i])
         vulkan_filter_chain_free(vk->xr.stock[i]);
      if (vk->xr.shrink[i])
         vulkan_filter_chain_free(vk->xr.shrink[i]);
      vk->xr.chains[i] = NULL;
      vk->xr.stock[i]  = NULL;
      vk->xr.shrink[i] = NULL;
#endif
   }
#ifdef HAVE_OPENXR
   if (frame)
   {
      if (vk->xr.frame_chain)
         vulkan_filter_chain_free(vk->xr.frame_chain);
      if (vk->xr.frame_stock)
         vulkan_filter_chain_free(vk->xr.frame_stock);
      if (vk->xr.frame_shrink)
         vulkan_filter_chain_free(vk->xr.frame_shrink);
      vk->xr.frame_chain  = NULL;
      vk->xr.frame_stock  = NULL;
      vk->xr.frame_shrink = NULL;
   }
   vk->xr.shrink_failed = false;
#endif
}

/* Whether the views' preset chains draw straight into the swapchain
 * under HDR output: their preset writes the output's encoding, by the
 * main window's rule. */
static bool vulkan_views_hdr_direct(vk_t *vk)
{
   if (     !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         || !*vk->views.preset)
      return false;
   if (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
      return vulkan_chain_emits_hdr16(vk, vk->filter_chain);
   return vulkan_chain_emits_hdr10(vk, vk->filter_chain)
      || vulkan_chain_emits_hdr16(vk, vk->filter_chain);
}

#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
/* Whether the views' preset writes HDR, in either encoding, under HDR
 * output; screen windows and the headset then draw its screens with
 * the stock chains. */
static bool vulkan_views_preset_hdr(vk_t *vk)
{
   if (     !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         || !*vk->views.preset)
      return false;
   return vulkan_chain_emits_hdr10(vk, vk->filter_chain)
      || vulkan_chain_emits_hdr16(vk, vk->filter_chain);
}
#endif

/* A view chain's target: with HDR output an FP16 image under
 * sdr_render_pass, which the HDR game pass encodes, but the swapchain
 * for a preset's chain that writes the output's encoding itself. */
static void vulkan_views_chain_target(vk_t *vk,
      struct vulkan_filter_chain_swapchain_info *info, bool preset)
{
   if (     !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         || (preset && vulkan_views_hdr_direct(vk)))
   {
      info->render_pass = vk->render_pass;
      info->format      = vk->context->swapchain_format;
   }
   else
   {
      info->render_pass = vk->sdr_render_pass;
      info->format      = VK_FORMAT_R16G16B16A16_SFLOAT;
   }
}

/* views.fp16, for the targets vulkan_views_chain_target() gives */
static void vulkan_views_fp16_update(vk_t *vk)
{
   bool direct    = vulkan_views_hdr_direct(vk);
   vk->views.fp16 = (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) && !direct;
   /* By the preset alone: under SDR output, windows that encode log it */
   if (     !*vk->views.preset
         || !(   vulkan_chain_emits_hdr10(vk, vk->filter_chain)
              || vulkan_chain_emits_hdr16(vk, vk->filter_chain)))
      vk->views.preset_hdr_logged = false;
}

static void vulkan_views_chain_info(vk_t *vk,
      struct vulkan_filter_chain_create_info *info)
{
   vulkan_filter_chain_info_init(vk, info);
   /* Passes and history resize to the view each frame; sized first for
    * the frame's maximum, every chain would hold buffers for the whole
    * frame. Not 1x1: a downscaling pass would round to nothing. */
   info->max_input_dims = VIDEO_SCALE_PACK(RARCH_SCALE_BASE,
         RARCH_SCALE_BASE);
#ifdef VULKAN_HDR_SWAPCHAIN
   /* Stock views stay SDR: with HDR output the HDR game pass encodes
    * them. */
   info->hdr_enabled = false;
#endif
}

static void vulkan_views_publish(vk_t *vk);

static void vulkan_views_compose_fail(vk_t *vk)
{
   if (!vk->views.compose_failed)
   {
      vk->views.compose_failed = true;
      vulkan_views_publish(vk);
   }
}

static void vulkan_views_compose_reset(vk_t *vk)
{
   unsigned i;
   vk->views.compose_failed      = false;
   vk->views.compose_output_dims = vk->context->swapchain_dims;
   if (!vk->views.stack_target.made)
      vk->views.stack_target.dims = 0;
   for (i = 0; i < ARRAY_SIZE(vk->views.member_targets); i++)
      if (!vk->views.member_targets[i].made)
         vk->views.member_targets[i].dims = 0;
}

static void vulkan_views_warm_compose(vk_t *vk, vulkan_filter_chain_t *fc)
{
   if (!vk->views.compose_ready && !vk->views.compose_unorm_ready)
      return;
   if (!vulkan_filter_chain_set_final_target(fc, vk->views.compose_pass))
      vulkan_views_compose_fail(vk);
   else
      vulkan_filter_chain_use_final_target(fc, VK_NULL_HANDLE);
}

/* The stock chain needs no preset, so frame() may make it, sampling
 * nearest with @nearest. */
static vulkan_filter_chain_t *vulkan_views_create_stock(vk_t *vk,
      bool nearest)
{
   vulkan_filter_chain_t *fc;
   struct vulkan_filter_chain_create_info info;
   vulkan_views_chain_info(vk, &info);
#ifdef HAVE_TEMPORAL_UPSCALER
   /* A secondary window may need the stock chain instead of a direct
    * draw. Let it read a rectangle of the same upscaled image. */
   info.frame_rect = vk->ngx != NULL;
#endif
   vulkan_views_chain_target(vk, &info.swapchain, false);
   fc = vulkan_filter_chain_create_default(&info, nearest
         ? GLSLANG_FILTER_CHAIN_NEAREST
         : GLSLANG_FILTER_CHAIN_LINEAR);
   if (fc)
   {
      vulkan_views_hdr_semantics(vk, fc);
      vulkan_views_warm_compose(vk, fc);
   }
   return fc;
}

/* Hands @fc to this frame slot, which frees it when it next comes
 * round, after every frame that could have drawn with it; false while
 * the slot holds as many as it can. */
static bool vulkan_views_retire_chain(vk_t *vk, vulkan_filter_chain_t *fc)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (!vk->chain->chain_retired[i])
      {
         vk->chain->chain_retired[i] = fc;
         return true;
      }
   return false;
}

/* Own or image chain @fc, from slot @slot's generation @gen (0: the
 * main preset), retired as vulkan_views_retire_chain() does, the frame
 * slot holding @gen till it frees it; false while refused */
static bool vulkan_views_own_retire(vk_t *vk, vulkan_filter_chain_t *fc,
      unsigned slot, int gen)
{
   int *low = &vk->chain->own_retired_gen[slot];
   if (!vulkan_views_retire_chain(vk, fc))
      return false;
   if (gen && (!*low || gen < *low))
      *low = gen;
   return true;
}

/* Parameter edits land in the main chain's preset. */
static void vulkan_views_sync_params(vk_t *vk, vulkan_filter_chain_t *fc)
{
   unsigned j;
   struct video_shader *live   = vulkan_filter_chain_get_preset(
         vk->filter_chain);
   struct video_shader *preset = vulkan_filter_chain_get_preset(fc);
   if (live && preset && preset->num_parameters == live->num_parameters)
      for (j = 0; j < live->num_parameters; j++)
         video_shader_param_set(&preset->parameters[j],
               video_shader_param_get(&live->parameters[j]));
}

/* What a frame's placement draws read */
struct vulkan_views_draw_ctx
{
   const video_frame_info_t *video_info;
   const video_views_layout_t *layout;
   struct vk_texture *direct;
   unsigned shaded_members;
   bool compose_ready;
};

static void vulkan_views_draw_direct(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void vulkan_views_draw_image(vk_t *vk, unsigned screen,
      uintptr_t image_tex, const video_views_rect_t *dst,
      const video_views_rect_t *cut, bool nearest, vulkan_filter_chain_t *fc);
static void vulkan_views_draw_pass(vk_t *vk, vulkan_filter_chain_t *fc,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool again);
static void vulkan_views_fill(vk_t *vk, const video_views_rect_t *cut,
      const math_matrix_4x4 *mvp, unsigned alpha);
static void vulkan_views_compose(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      vulkan_filter_chain_t *fc, bool nearest, bool again);
static bool vulkan_views_make(vk_t *vk, struct vk_image *img, unsigned dims);
static bool vulkan_views_retire(vk_t *vk, struct vk_image *img);
static vulkan_filter_chain_t *vulkan_views_image_create(vk_t *vk, unsigned s,
      bool xr);
#ifdef HAVE_VIDEO_WINDOWS
static void vulkan_windows_free(vk_t *vk);
static void vulkan_windows_take(vk_t *vk);
#if defined(HAVE_MENU)
static void vulkan_draw_menu(vk_t *vk, video_frame_info_t *video_info,
      bool menu_is_alive, unsigned dims);
#endif
#endif

/* The views compositor, with these calls bound in */
#define VV_FN(name)                     vulkan_vv_##name
#define VV_DRV                          vk_t
#define VV_CHAIN                        vulkan_filter_chain_t
#define VV_PER_SCREEN
#define VV_CREATE_STOCK(drv, n)         vulkan_views_create_stock(drv, n)
#define VV_RETIRE_CHAIN(drv, c)         vulkan_views_retire_chain(drv, c)
#define VV_SYNC_PARAMS(drv, c)          vulkan_views_sync_params(drv, c)
#define VV_DRAW                         struct vulkan_views_draw_ctx
#define VV_DIRECT(p, d, v, r, c, n)     vulkan_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       vulkan_views_draw_pass(p, f, r, c, a)
#define VV_ALPHA(p, d, a)               ((p)->views.alpha = ((a) < 255) ? (a) : 0)
#define VV_FILL(p, d, c, a)             vulkan_views_fill(p, c, &(p)->mvp, a)
#define VV_COMPOSE(p, d, pl, r, c, f, n, a) \
   vulkan_views_compose(p, d, pl, r, c, f, n, a)
#define VV_IMAGE_MAP(p, d)              (&(d)->video_info->views)
#define VV_IMAGE(p, d, s, r, c, n, ch)  vulkan_views_draw_image(p, s, \
      VV_IMAGE_MAP(p, d)->image_tex[s], r, c, n, ch)
#define VV_TARGET                       struct vk_image
#define VV_TARGET_MAKE(drv, t, dims)    vulkan_views_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        vulkan_views_retire(drv, t)
#define VV_OWN_RETIRE(p, c, s, g)       vulkan_views_own_retire(p, c, s, g)
#define VV_OWN_FREE(drv, c)             vulkan_filter_chain_free_retired(c)
#define VV_IMAGE_CREATE(p, s, xr)       vulkan_views_image_create(p, s, xr)
#ifdef HAVE_VIDEO_WINDOWS
#define VV_WINDOWS
#endif
#ifdef HAVE_OPENXR
#define VV_XR
#endif
#include "../video_views_draw.h"

static bool vulkan_views_stack_canvas(vk_t *vk, unsigned dims)
{
   if (vk->views.compose_failed)
      return false;
   if (vulkan_vv_target_ensure(vk, &vk->views.stack_target,
            &vk->views.stack_canvas, dims))
      return true;
   vulkan_views_compose_fail(vk);
   return false;
}

/* The image screens with a place this frame: in the main window's
 * layout, blank too, or in a screen window */
static unsigned vulkan_views_images_placed(
      const video_frame_info_t *video_info)
{
#ifdef HAVE_VIDEO_WINDOWS
   return vulkan_vv_images_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return vulkan_vv_own_placed(&video_info->views_layout, true);
#endif
}

/* The views of @video_info's map whose screens have a place this frame,
 * as views_placed (video_views_draw.h) has it */
static unsigned vulkan_views_placed(const video_frame_info_t *video_info)
{
#ifdef HAVE_VIDEO_WINDOWS
   return vulkan_vv_views_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return vulkan_vv_own_placed(&video_info->views_layout, false);
#endif
}

/* The views the screen windows' last picks wanted own chains for, as
 * windows_wanted (video_views_draw.h) has it */
static unsigned vulkan_views_windows_wanted(const vk_t *vk,
      const video_frame_info_t *video_info)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = vk->windows.win[w].picks.wanted;
   return vulkan_vv_windows_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}

/* The image screens the screen windows' last picks wanted chains for,
 * of the screens each still holds that still want one */
static unsigned vulkan_views_windows_images_wanted(const vk_t *vk,
      const video_frame_info_t *video_info)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = vk->windows.win[w].picks.images_wanted;
   return vulkan_vv_windows_images_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}

#ifdef HAVE_OPENXR
/* Before the headset's picks, as video_views_draw.h's xr_own_take */
static void vulkan_xr_own_take(vk_t *vk, const video_views_map_t *map)
{
   vulkan_vv_xr_own_take(vk, &vk->views.own, &vk->xr.own, map,
         vk->views.chains.count, vk->xr.placed, vk->xr.images_placed);
}

/* The settle's part for the headset, as video_views_draw.h's
 * xr_own_settle */
static void vulkan_xr_own_settle(vk_t *vk, const video_views_map_t *map,
      video_views_own_tally_t *tally)
{
   vulkan_vv_xr_own_settle(vk, &vk->views.own, &vk->xr.own, map,
         vk->xr.placed, vk->xr.images_placed, vk->xr.own_want_since,
         vk->xr.image_want_since, tally);
}
#endif

/* After the frame's picks, as video_views_draw.h's own_settle (@wanted
 * with the screen windows' last picks), the headset's chains too, and
 * what the frame slots still hold */
static void vulkan_views_own_settle(vk_t *vk, const video_views_map_t *map,
      unsigned wanted, unsigned placed, unsigned images_wanted,
      unsigned images_placed)
{
   unsigned i, s;
   video_views_own_tally_t tally;
   if (!vulkan_vv_own_settle(vk, &vk->views.own, &vk->views.chains, map,
            wanted, placed, images_wanted, images_placed, &tally))
      return;
#ifdef HAVE_OPENXR
   vulkan_xr_own_settle(vk, map, &tally);
#endif
   for (i = 0; i < vk->num_frame_resources; i++)
      for (s = 0; s < VIDEO_SCREEN_SHADERS_SLOTS; s++)
         if (vk->swapchain[i].own_retired_gen[s])
            vulkan_vv_own_hold(&tally, s,
                  vk->swapchain[i].own_retired_gen[s]);
   vulkan_vv_own_release(vk, &vk->views.own, map, &tally);
}

/* Own, image and pending chains, with the device idle */
static void vulkan_views_own_free(vk_t *vk)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      vulkan_filter_chain_free(
            (vulkan_filter_chain_t*)vk->views.chains.own[i]);
      vk->views.chains.own[i] = NULL;
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      vulkan_filter_chain_free(
            (vulkan_filter_chain_t*)vk->views.chains.image[i]);
      vk->views.chains.image[i] = NULL;
   }
   for (i = 0; i < vk->views.own.pending_count; i++)
      vulkan_filter_chain_free_retired(vk->views.own.pending[i].chain);
   vk->views.own.pending_count = 0;
#ifdef HAVE_OPENXR
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      vulkan_filter_chain_free((vulkan_filter_chain_t*)vk->xr.own.own[i]);
      vk->xr.own.own[i] = NULL;
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      vulkan_filter_chain_free((vulkan_filter_chain_t*)vk->xr.own.image[i]);
      vk->xr.own.image[i] = NULL;
   }
#endif
}

/* Whether own chain @fc writes HDR, which, drawn as stock chains are,
 * it can't under HDR output */
static bool vulkan_views_own_writes_hdr(vk_t *vk, vulkan_filter_chain_t *fc)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      return vulkan_filter_chain_emits_hdr10(fc)
         || vulkan_filter_chain_emits_hdr16(fc);
#endif
   return false;
}

/* Slot @slot's generation @gen failed, unless a later one has */
static void vulkan_views_own_fail(vk_t *vk, unsigned slot, int gen)
{
   struct video_screen_shaders_report *report = vk->views.own.report;
   if (report && retro_atomic_load_acquire_int(&report->failed[slot]) < gen)
      retro_atomic_store_release_int(&report->failed[slot], gen);
}

/* Own, files' image and pending chains target @info as stock ones do.
 * One that writes HDR under HDR output fails its generation, as at its
 * finalize, and is drawn no more: pending, it is freed; own or image, it
 * is retired as a failed chain is. The generation stays failed when HDR
 * goes off, until its file is picked again or the driver restarts. */
static void vulkan_views_own_retarget(vk_t *vk,
      const struct vulkan_filter_chain_swapchain_info *info)
{
   unsigned i;
   video_views_chains_t *set = &vk->views.chains;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      vulkan_filter_chain_t *fc = (vulkan_filter_chain_t*)set->own[i];
      if (!fc)
         continue;
      if (vulkan_views_own_writes_hdr(vk, fc))
      {
         vulkan_views_own_fail(vk, set->own_slot[i], set->own_gen[i]);
         set->drew_own &= ~(1u << i);
      }
      vulkan_filter_chain_update_swapchain_info(fc, info);
      vulkan_views_hdr_semantics(vk, fc);
      vulkan_views_warm_compose(vk, fc);
   }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      vulkan_filter_chain_t *fc = (vulkan_filter_chain_t*)set->image[i];
      if (!fc || !set->image_gen[i])
         continue;
      if (vulkan_views_own_writes_hdr(vk, fc))
         vulkan_views_own_fail(vk, set->image_slot[i], set->image_gen[i]);
      vulkan_filter_chain_update_swapchain_info(fc, info);
      vulkan_views_hdr_semantics(vk, fc);
      vulkan_views_warm_compose(vk, fc);
   }
   for (i = vk->views.own.pending_count; i-- > 0; )
   {
      video_views_own_pending_t *p = &vk->views.own.pending[i];
      if (vulkan_views_own_writes_hdr(vk, p->chain))
      {
         vulkan_views_own_fail(vk, p->slot, p->gen);
         /* never drawn: nothing to wait for */
         vulkan_filter_chain_free_retired(p->chain);
         *p = vk->views.own.pending[--vk->views.own.pending_count];
         continue;
      }
      /* the headset's follow its pick */
      if (p->xr)
         continue;
      vulkan_filter_chain_update_swapchain_info(p->chain, info);
      vulkan_views_hdr_semantics(vk, p->chain);
      vulkan_views_warm_compose(vk, p->chain);
   }
}

#ifdef HAVE_OPENXR
/* The headset's chains draw SDR into its images, in the format of its
 * pick; before one in the window's, under views.render_pass, which the
 * pick keeps without HDR output. */
static void vulkan_xr_chain_info(vk_t *vk,
      struct vulkan_filter_chain_create_info *info)
{
   vulkan_views_chain_info(vk, info);
   info->swapchain.render_pass = vk->views.render_pass;
   if (vk->xr.render_pass)
   {
      info->swapchain.render_pass = vk->xr.render_pass;
      info->swapchain.format      = vk->xr.view_format;
   }
}

static vulkan_filter_chain_t *vulkan_xr_create_stock(vk_t *vk, bool nearest,
      bool view)
{
   vulkan_filter_chain_t *fc;
   struct vulkan_filter_chain_create_info info;
   vulkan_xr_chain_info(vk, &info);
#ifdef HAVE_TEMPORAL_UPSCALER
   info.frame_rect = view && vk->ngx;
#else
   (void)view;
#endif
   fc = vulkan_filter_chain_create_default(&info, nearest
         ? GLSLANG_FILTER_CHAIN_NEAREST
         : GLSLANG_FILTER_CHAIN_LINEAR);
   if (fc)
      vulkan_views_warm_compose(vk, fc);
   return fc;
}

/* The headset's chains, after its pick or the swapchain changed. */
static void vulkan_xr_retarget(vk_t *vk)
{
   unsigned v;
   struct vulkan_filter_chain_create_info info;
   vulkan_xr_chain_info(vk, &info);
   for (v = 0; v < RETRO_VIDEO_VIEWS_MAX; v++)
   {
      if (vk->xr.chains[v])
      {
         vulkan_filter_chain_update_swapchain_info(vk->xr.chains[v],
               &info.swapchain);
         vulkan_views_warm_compose(vk, vk->xr.chains[v]);
      }
      if (vk->xr.stock[v])
      {
         vulkan_filter_chain_update_swapchain_info(vk->xr.stock[v],
               &info.swapchain);
         vulkan_views_warm_compose(vk, vk->xr.stock[v]);
      }
      if (vk->xr.shrink[v])
      {
         vulkan_filter_chain_update_swapchain_info(vk->xr.shrink[v],
               &info.swapchain);
         vulkan_views_warm_compose(vk, vk->xr.shrink[v]);
      }
   }
   if (vk->xr.frame_chain)
   {
      vulkan_filter_chain_update_swapchain_info(vk->xr.frame_chain,
            &info.swapchain);
      vulkan_views_warm_compose(vk, vk->xr.frame_chain);
   }
   if (vk->xr.frame_stock)
   {
      vulkan_filter_chain_update_swapchain_info(vk->xr.frame_stock,
            &info.swapchain);
      vulkan_views_warm_compose(vk, vk->xr.frame_stock);
   }
   if (vk->xr.frame_shrink)
   {
      vulkan_filter_chain_update_swapchain_info(vk->xr.frame_shrink,
            &info.swapchain);
      vulkan_views_warm_compose(vk, vk->xr.frame_shrink);
   }
   /* A file writing HDR fails under HDR output, as the window's do */
   for (v = 0; v < RETRO_VIDEO_VIEWS_MAX; v++)
      if (vk->xr.own.own[v])
      {
         vulkan_filter_chain_t *fc = (vulkan_filter_chain_t*)vk->xr.own.own[v];
         if (vulkan_views_own_writes_hdr(vk, fc))
            vulkan_views_own_fail(vk, vk->xr.own.own_slot[v],
                  vk->xr.own.own_gen[v]);
         vulkan_filter_chain_update_swapchain_info(fc, &info.swapchain);
         vulkan_views_warm_compose(vk, fc);
      }
   for (v = 0; v < RETRO_VIDEO_SCREENS_MAX; v++)
      if (vk->xr.own.image[v])
      {
         vulkan_filter_chain_t *fc = (vulkan_filter_chain_t*)vk->xr.own.image[v];
         if (     vk->xr.own.image_gen[v]
               && vulkan_views_own_writes_hdr(vk, fc))
            vulkan_views_own_fail(vk, vk->xr.own.image_slot[v],
                  vk->xr.own.image_gen[v]);
         vulkan_filter_chain_update_swapchain_info(fc, &info.swapchain);
         vulkan_views_warm_compose(vk, fc);
      }
   for (v = 0; v < vk->views.own.pending_count; v++)
      if (vk->views.own.pending[v].xr)
      {
         vulkan_filter_chain_t *fc =
            (vulkan_filter_chain_t*)vk->views.own.pending[v].chain;
         vulkan_filter_chain_update_swapchain_info(fc, &info.swapchain);
         vulkan_views_warm_compose(vk, fc);
      }
}
#endif

/* Preset chains for views [0, count). Never called from frame():
 * parsing a preset reads settings and replaces the file-watch list, so
 * it runs only where the main thread waits. */
static void vulkan_views_build_chains(vk_t *vk)
{
   unsigned i;
   struct vulkan_filter_chain_create_info info, view_info;

   vk->views.chains.preset_failed = false;
   if (!*vk->views.preset)
      return;
   vulkan_views_chain_info(vk, &info);
   /* A view is a rectangle of the frame: read where it lies. */
   info.frame_rect = true;
   view_info       = info;
   vulkan_views_chain_target(vk, &view_info.swapchain, true);
   for (i = 0; i < vk->views.chains.count; i++)
   {
      if (vk->views.chains.preset[i])
         continue;
      vk->views.chains.preset[i] = vulkan_filter_chain_create_from_preset(
            &view_info, vk->views.preset, vk->video.smooth
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST);
      if (!vk->views.chains.preset[i])
      {
         vk->views.chains.preset_failed = true;
         RARCH_ERR("[Vulkan] Failed to create view %u's preset: \"%s\".\n",
               i, vk->views.preset);
      }
      else
      {
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.preset[i]);
         vulkan_views_warm_compose(vk, vk->views.chains.preset[i]);
      }
   }
#ifdef HAVE_OPENXR
   /* The headset has a separate chain per view and one for the frame. */
   if (!vk->context->xr)
      return;
   vulkan_xr_chain_info(vk, &info);
   for (i = 0; i <= vk->views.chains.count; i++)
   {
      vulkan_filter_chain_t **chain = (i < vk->views.chains.count)
         ? &vk->xr.chains[i] : &vk->xr.frame_chain;
      if (*chain)
         continue;
#ifdef HAVE_TEMPORAL_UPSCALER
      info.frame_rect = i < vk->views.chains.count && vk->ngx;
#endif
      *chain = vulkan_filter_chain_create_from_preset(&info,
            vk->views.preset, vk->video.smooth
            ? GLSLANG_FILTER_CHAIN_LINEAR
            : GLSLANG_FILTER_CHAIN_NEAREST);
      if (!*chain)
         RARCH_ERR("[OpenXR] Failed to create the headset's preset: \"%s\".\n",
               vk->views.preset);
      else
         vulkan_views_warm_compose(vk, *chain);
   }
#endif
}

/* The view chains follow the main chain's preset; NULL or empty for
 * none.  The media viewers' chains are built when a viewer first draws
 * with it: most presets are never shown in one. */
static void vulkan_views_set_preset(vk_t *vk, const char *path)
{
   unsigned i;
   vulkan_views_compose_reset(vk);
   strlcpy(vk->views.preset, path ? path : "", sizeof(vk->views.preset));
   vulkan_views_fp16_update(vk);
   vulkan_views_free_chains(vk, 0, true);
   vk->views.chains.stock_failed = false;
   /* Image chains from the main preset borrow it: they go with it */
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
   {
      if (vk->views.chains.image[i] && !vk->views.chains.image_gen[i])
      {
         vulkan_filter_chain_free(
               (vulkan_filter_chain_t*)vk->views.chains.image[i]);
         vk->views.chains.image[i] = NULL;
      }
#ifdef HAVE_OPENXR
      if (vk->xr.own.image[i] && !vk->xr.own.image_gen[i])
      {
         vulkan_filter_chain_free(
               (vulkan_filter_chain_t*)vk->xr.own.image[i]);
         vk->xr.own.image[i] = NULL;
      }
#endif
   }
   vk->views.own.image_failed = 0;
   vulkan_views_build_chains(vk);
   for (i = 0; i < 2; i++)
   {
      vulkan_filter_chain_free(vk->media_shader_chain[i]);
      vk->media_shader_chain[i] = NULL;
      vk->media_shader_tried[i] = false;
      vulkan_filter_chain_free(vk->media_planar_chain[i]);
      vk->media_planar_chain[i] = NULL;
      vk->media_planar_tried[i] = false;
   }
   vulkan_views_publish(vk);
}

/* The media viewer's chain for the preset: [1] draws into the SDR
 * offscreen buffer, [0] onto the swapchain. */
static vulkan_filter_chain_t *vulkan_media_chain(vk_t *vk, unsigned i)
{
   struct vulkan_filter_chain_create_info info;
   if (vk->media_shader_tried[i])
      return vk->media_shader_chain[i];
   if (i && !vk->sdr_render_pass)
      return NULL;
   vk->media_shader_tried[i] = true;
   if (!*vk->views.preset)
      return NULL;
   vulkan_views_chain_info(vk, &info);
#ifdef HAVE_RSLC
   info.viewer_colour = i != 0;
#endif
   if (i)
   {
      info.swapchain.render_pass = vk->sdr_render_pass;
      info.swapchain.format = VK_FORMAT_R16G16B16A16_SFLOAT;
   }
#ifdef VULKAN_HDR_SWAPCHAIN
   info.hdr_enabled = vk->hdr_mode_latched > 0;
#endif
   vk->media_shader_chain[i] = vulkan_filter_chain_create_from_preset(
         &info, vk->views.preset, vk->video.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR : GLSLANG_FILTER_CHAIN_NEAREST);
   return vk->media_shader_chain[i];
}

static vulkan_filter_chain_t *vulkan_media_planar_chain(vk_t *vk, unsigned i)
{
   struct vulkan_filter_chain_create_info info;
   if (vk->media_planar_tried[i]) return vk->media_planar_chain[i];
   if (i && !vk->sdr_render_pass) return NULL;
   vk->media_planar_tried[i] = true;
   if (!*vk->views.preset) return NULL;
   vulkan_views_chain_info(vk, &info);
   info.frame_rect = false;
   info.frame_planar = true;
   info.original_format = VK_FORMAT_R8_UNORM;
   if (i)
   {
      info.swapchain.render_pass = vk->sdr_render_pass;
      info.swapchain.format = VK_FORMAT_R16G16B16A16_SFLOAT;
   }
#ifdef VULKAN_HDR_SWAPCHAIN
   info.hdr_enabled = vk->hdr_mode_latched > 0;
#endif
   vk->media_planar_chain[i] = vulkan_filter_chain_create_from_preset(&info,
         vk->views.preset, vk->video.smooth ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST);
   return vk->media_planar_chain[i];
}

/* Image screen @s's chain from the main chain's parsed preset, which
 * it borrows until vulkan_views_set_preset() drops it: built in one
 * frame, its passes from the main load's caches, as the preset's view
 * chains are made, reading the picture whole */
static vulkan_filter_chain_t *vulkan_views_image_create(vk_t *vk, unsigned s,
      bool xr)
{
   unsigned i;
   unsigned passes = 0;
   vulkan_filter_chain_t *fc;
   struct vulkan_filter_chain_create_info info;
   const struct video_shader *preset;
   enum glslang_filter_chain_filter filter = vk->video.smooth
      ? GLSLANG_FILTER_CHAIN_LINEAR : GLSLANG_FILTER_CHAIN_NEAREST;
   if (!*vk->views.preset || !vk->filter_chain)
      goto error;
   if (!(preset = vulkan_filter_chain_get_preset(vk->filter_chain)))
      goto error;
   vulkan_views_chain_info(vk, &info);
   vulkan_views_chain_target(vk, &info.swapchain, true);
#ifdef HAVE_OPENXR
   if (xr)
      vulkan_xr_chain_info(vk, &info);
#endif
   if (!(fc = vulkan_filter_chain_create_deferred_lent(&info, preset, filter,
               &passes)))
      goto error;
   for (i = 0; i < passes; i++)
      if (     !vulkan_filter_chain_prepare_pass(fc, i, filter)
            || !vulkan_filter_chain_build_pipeline(fc, i))
         break;
   if (     i < passes
         || !vulkan_filter_chain_read_luts(fc)
         || !vulkan_filter_chain_finalize(fc))
   {
      /* never drawn: nothing to wait for */
      vulkan_filter_chain_free_retired(fc);
      goto error;
   }
   if (!xr)
      vulkan_views_hdr_semantics(vk, fc);
   vulkan_views_warm_compose(vk, fc);
   return fc;

error:
   RARCH_ERR("[Vulkan] Failed to create screen %u's preset: \"%s\".\n",
         s + 1, vk->views.preset);
   return NULL;
}

/* Views are not drawn from an HDR10 source. */
static bool vulkan_views_allowed(const vk_t *vk)
{
   return !(vk->flags & VK_FLAG_SOURCE_HDR10);
}

/* The context's flags are rewritten every frame, so get_flags reads
 * this copy instead. */
static void vulkan_views_publish(vk_t *vk)
{
   unsigned caps = 0;
   retro_atomic_store_release_int(&vk->views.allowed,
         vulkan_views_allowed(vk) ? 1 : 0);
#ifdef HAVE_OPENXR
   if (vk->context->xr)
      vulkan_openxr_set_hidden(vk->context->xr, !vulkan_views_allowed(vk));
#endif
   vulkan_views_fp16_update(vk);
   if (vulkan_views_allowed(vk) && vk->pipelines.stock_rect)
   {
      caps = VIDEO_VIEWS_CAP_UPRIGHT;
      if (     vk->views.compose_ready
            && !vk->views.compose_failed
            && !vk->video.source_fp16
#ifdef VULKAN_HDR_SWAPCHAIN
            && (!vk->views.fp16 || vk->offscreen_buffer.image)
#endif
            && (!*vk->views.preset
               || !(   vulkan_chain_emits_hdr10(vk, vk->filter_chain)
                    || vulkan_chain_emits_hdr16(vk, vk->filter_chain))))
         caps |= VIDEO_VIEWS_CAP_BLENDS;
   }
   video_driver_views_publish_caps(caps);
}

static bool vulkan_init_filter_chain_preset(vk_t *vk, const char *shader_path)
{
   struct vulkan_filter_chain_create_info info;

   if (!vk->context)
      return false;

   /* Reached from the frame path on swapchain recreate like the
    * default-chain builder: latches only, never live settings. */

   vulkan_filter_chain_info_init(vk, &info);
#ifdef VULKAN_HDR_SWAPCHAIN
   info.hdr_enabled           = vk->hdr_mode_latched > 0;
#endif /* VULKAN_HDR_SWAPCHAIN */

   vk->filter_chain           = vulkan_filter_chain_create_from_preset(
         &info, shader_path,
         vk->video.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST);

   if (!vk->filter_chain)
   {
      RARCH_ERR("[Vulkan] Failed to create preset: \"%s\".\n", shader_path);
      return false;
   }

   if (!vulkan_shader_hdr_compatible(vk, vk->filter_chain))
   {
      RARCH_ERR("[Vulkan] Shader HDR encoding requires a matching output.\n");
      vulkan_filter_chain_free(vk->filter_chain);
      vk->filter_chain = NULL;
      return false;
   }

#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
   {
      bool emits_hdr10 = vulkan_chain_emits_hdr10(vk, vk->filter_chain);
      bool emits_hdr16 = vulkan_chain_emits_hdr16(vk, vk->filter_chain);
      unsigned hdr_mode = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;

      vulkan_filter_chain_set_paper_white_nits(vk->filter_chain, vk->hdr.ubo_values.paper_white_nits);
      vulkan_filter_chain_set_expand_gamut(vk->filter_chain, vk->hdr.ubo_values.expand_gamut);
      vulkan_filter_chain_set_scanlines(vk->filter_chain, vk->hdr_scanlines_latched);
      vulkan_filter_chain_set_subpixel_layout(vk->filter_chain, vk->hdr_subpixel_latched);

      if (hdr_mode == 2)
      {
         /* scRGB mode: swapchain is always RGBA16F + extended linear sRGB */
         if (emits_hdr16)
         {
            /* Shader outputs RGBA16F (scRGB): passthrough to swapchain */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
            vulkan_set_hdr10(vk, vk->filter_chain, false);
         }
         else if (emits_hdr10)
         {
            /* Shader outputs HDR10 PQ: filter chain renders to its own
             * A2B10G10R10 FBO, HDR pipeline converts PQ->scRGB (mode 3).
             * Rebuild last pass to use SDR render pass for the FBO. */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
            vulkan_set_hdr10(vk, vk->filter_chain, false);
            {
               struct vulkan_filter_chain_swapchain_info sdr_swapchain;
               sdr_swapchain.vp          = vk->video_vp;
               sdr_swapchain.format      = vk->context->swapchain_format;
               sdr_swapchain.render_pass = vk->sdr_render_pass;
               sdr_swapchain.num_indices = vk->context->num_swapchain_images;
               vulkan_filter_chain_update_swapchain_info(
                     vk->filter_chain, &sdr_swapchain);
            }
         }
         else
         {
            /* Shader outputs SDR: HDR pipeline converts sRGB->scRGB (mode 2).
             * Rebuild last pass to use SDR render pass for the offscreen buffer. */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
            vulkan_set_hdr10(vk, vk->filter_chain, false);
            {
               struct vulkan_filter_chain_swapchain_info sdr_swapchain;
               sdr_swapchain.vp          = vk->video_vp;
               sdr_swapchain.format      = vk->context->swapchain_format;
               sdr_swapchain.render_pass = vk->sdr_render_pass;
               sdr_swapchain.num_indices = vk->context->num_swapchain_images;
               vulkan_filter_chain_update_swapchain_info(
                     vk->filter_chain, &sdr_swapchain);
            }
         }
         vk->flags |= VK_FLAG_SHOULD_RESIZE;
      }
      else /* hdr_mode == 1, HDR10 */
      {
         if (emits_hdr10 || emits_hdr16)
         {
            /* Shader outputs HDR10 PQ (10-bit or RGBA16F): passthrough.
             * RGBA16F PQ data gets quantised to 10-bit by the swapchain. */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
            vulkan_set_hdr10(vk, vk->filter_chain, false);
         }
         else
         {
            /* Shader outputs SDR: HDR pipeline converts sRGB->HDR10 PQ.
             * Rebuild last pass to use SDR render pass for the offscreen buffer. */
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, true);
            vulkan_set_hdr10(vk, vk->filter_chain, true);
            {
               struct vulkan_filter_chain_swapchain_info sdr_swapchain;
               sdr_swapchain.vp          = vk->video_vp;
               sdr_swapchain.format      = vk->context->swapchain_format;
               sdr_swapchain.render_pass = vk->sdr_render_pass;
               sdr_swapchain.num_indices = vk->context->num_swapchain_images;
               vulkan_filter_chain_update_swapchain_info(
                     vk->filter_chain, &sdr_swapchain);
            }
         }
         vk->flags |= VK_FLAG_SHOULD_RESIZE;
      }
   }
#endif /* VULKAN_HDR_SWAPCHAIN */

   /* After the HDR set-up: the views' chains take its output mode and
    * values */
   vulkan_views_set_preset(vk, shader_path);
   return true;
}

static bool vulkan_init_filter_chain(vk_t *vk)
{
   const char     *shader_path = video_shader_get_current_shader_preset();
   enum rarch_shader_type type = video_shader_parse_type(shader_path);

   if (!shader_path || !*shader_path)
   {
      RARCH_LOG("[Vulkan] Loading stock shader.\n");

#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      {
         if(vk->filter_chain)
         {
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, true);
            vulkan_set_hdr10(vk, vk->filter_chain, true);
         }
         if(vk->filter_chain_default)
         {
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain_default, true);
            vulkan_set_hdr10(vk, vk->filter_chain_default, true);
         }
      }
#endif /* VULKAN_HDR_SWAPCHAIN */

      return vulkan_init_default_filter_chain(vk);
   }

   if (type != RARCH_SHADER_SLANG)
   {
      RARCH_WARN("[Vulkan] Only Slang shaders are supported, falling back to stock.\n");
      return vulkan_init_default_filter_chain(vk);
   }

   if (!shader_path || !vulkan_init_filter_chain_preset(vk, shader_path))
      vulkan_init_default_filter_chain(vk);

   return true;
}

/* Shared quad index buffer.
 * Pre-generates a repeating [0,1,2,2,1,3] index pattern offset per quad
 * so that quads can be drawn with 4 unique vertices + indexed draw
 * instead of 6 duplicated vertices. This saves 33% VBO bandwidth
 * for text-heavy frames (hundreds of glyphs). */
#define VULKAN_QUAD_IBO_DEFAULT_QUADS 2048

static void vulkan_init_quad_ibo(vk_t *vk, unsigned max_quads)
{
   unsigned i;
   uint16_t *indices;
   VkResult res;
   void *mapped                            = NULL;
   VkDevice device                         = vk->context->device;
   VkDeviceSize ibo_size;
   VkBufferCreateInfo buffer_info;
   VkMemoryRequirements mem_reqs;
   VkMemoryAllocateInfo alloc;

   /* 16-bit indices, and 0xFFFF is the primitive-restart index the
    * strip pipelines are created with: the largest index written is
    * max_quads * 4 - 1, which must stay below it. */
   if (max_quads > 0xFFFF / 4)
      max_quads = 0xFFFF / 4;
   ibo_size                                = max_quads * 6 * sizeof(uint16_t);

   buffer_info.sType                       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.pNext                       = NULL;
   buffer_info.flags                       = 0;
   buffer_info.size                        = ibo_size;
   buffer_info.usage                       = VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
   buffer_info.sharingMode                 = VK_SHARING_MODE_EXCLUSIVE;
   buffer_info.queueFamilyIndexCount       = 0;
   buffer_info.pQueueFamilyIndices         = NULL;

   res = vkCreateBuffer(device, &buffer_info, NULL, &vk->quad_ibo.buffer);
   if (res != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to create quad IBO (VkResult: %d).\n", res);
      vk->quad_ibo.buffer    = VK_NULL_HANDLE;
      vk->quad_ibo.num_quads = 0;
      return;
   }
   vkGetBufferMemoryRequirements(device, vk->quad_ibo.buffer, &mem_reqs);

   alloc.sType                             = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext                             = NULL;
   alloc.allocationSize                    = mem_reqs.size;
   alloc.memoryTypeIndex                   = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties,
         mem_reqs.memoryTypeBits,
           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
         | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);

   res = vulkan_allocate_cpu_write_memory(device,
         &vk->context->memory_properties, mem_reqs.memoryTypeBits,
         &alloc, &vk->quad_ibo.memory);
   if (res != VK_SUCCESS)
   {
      RARCH_ERR("[Vulkan] Failed to allocate quad IBO memory (VkResult: %d).\n", res);
      vkDestroyBuffer(device, vk->quad_ibo.buffer, NULL);
      vk->quad_ibo.buffer    = VK_NULL_HANDLE;
      vk->quad_ibo.memory    = VK_NULL_HANDLE;
      vk->quad_ibo.num_quads = 0;
      return;
   }
   vkBindBufferMemory(device, vk->quad_ibo.buffer, vk->quad_ibo.memory, 0);

   res = vkMapMemory(device, vk->quad_ibo.memory, 0, ibo_size, 0, &mapped);
   if (res != VK_SUCCESS || !mapped)
   {
      RARCH_ERR("[Vulkan] Failed to map quad IBO memory (VkResult: %d).\n", res);
      /* Destroy the buffer before freeing the memory it is bound to
       * (VUID-vkFreeMemory-memory-00677). */
      vkDestroyBuffer(device, vk->quad_ibo.buffer, NULL);
      vkFreeMemory(device, vk->quad_ibo.memory, NULL);
      vk->quad_ibo.buffer    = VK_NULL_HANDLE;
      vk->quad_ibo.memory    = VK_NULL_HANDLE;
      vk->quad_ibo.num_quads = 0;
      return;
   }
   indices = (uint16_t*)mapped;

   /* Pattern per quad: 0,1,2, 2,1,3  (two triangles from 4 unique verts)
    *   0---2          TL---TR
    *   | / |    =>    |  /  |
    *   1---3          BL---BR
    */
   for (i = 0; i < max_quads; i++)
   {
      unsigned base          = i * 4;
      unsigned idx           = i * 6;
      indices[idx + 0]       = (uint16_t)(base + 0);
      indices[idx + 1]       = (uint16_t)(base + 1);
      indices[idx + 2]       = (uint16_t)(base + 2);
      indices[idx + 3]       = (uint16_t)(base + 2);
      indices[idx + 4]       = (uint16_t)(base + 1);
      indices[idx + 5]       = (uint16_t)(base + 3);
   }

   vkUnmapMemory(device, vk->quad_ibo.memory);
   vk->quad_ibo.num_quads = max_quads;
}

static void vulkan_deinit_quad_ibo(vk_t *vk)
{
   VkDevice device = vk->context->device;
   if (vk->quad_ibo.buffer != VK_NULL_HANDLE)
      vkDestroyBuffer(device, vk->quad_ibo.buffer, NULL);
   if (vk->quad_ibo.memory != VK_NULL_HANDLE)
      vkFreeMemory(device, vk->quad_ibo.memory, NULL);
   vk->quad_ibo.buffer     = VK_NULL_HANDLE;
   vk->quad_ibo.memory     = VK_NULL_HANDLE;
   vk->quad_ibo.num_quads  = 0;
}

/* The pipeline cache is kept on disk between runs, one file per GPU, so
 * the stock and slang shader pipelines are not compiled from scratch by
 * the driver on every launch, preset load and driver reinit. The file
 * is keyed by vendor and device ID; a driver update changes the cache
 * UUID, which the header check below rejects, and the next deinit
 * writes a fresh one over it. */
static void vulkan_pipeline_cache_key(const VkPhysicalDeviceProperties *p,
      char *s, size_t len)
{
   snprintf(s, len, "vk%08x%08x",
         (unsigned)p->vendorID, (unsigned)p->deviceID);
}

static uint32_t vulkan_pipeline_cache_read_le32(const uint8_t *d)
{
   return  (uint32_t)d[0]
        | ((uint32_t)d[1] <<  8)
        | ((uint32_t)d[2] << 16)
        | ((uint32_t)d[3] << 24);
}

/* VkPipelineCacheHeaderVersionOne, which the spec stores little-endian
 * whatever the host byte order. The driver should reject data it cannot
 * use by itself, but some have crashed on foreign data instead, so a
 * blob from another GPU or driver never reaches it. */
static bool vulkan_pipeline_cache_header_ok(const uint8_t *d, int64_t len,
      const VkPhysicalDeviceProperties *p)
{
   uint32_t header_size;
   if (len < 16 + VK_UUID_SIZE)
      return false;
   header_size = vulkan_pipeline_cache_read_le32(d);
   if (     header_size < 16 + VK_UUID_SIZE
         || (int64_t)header_size > len)
      return false;
   if (     vulkan_pipeline_cache_read_le32(d + 4)
         != VK_PIPELINE_CACHE_HEADER_VERSION_ONE)
      return false;
   if (     vulkan_pipeline_cache_read_le32(d + 8)  != p->vendorID
         || vulkan_pipeline_cache_read_le32(d + 12) != p->deviceID)
      return false;
   return memcmp(d + 16, p->pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

static void vulkan_pipeline_cache_create(vk_t *vk)
{
   VkPipelineCacheCreateInfo cache;
   video_shader_cache_view_t view;
   char key[24];
   bool mapped                = false;
   const VkPhysicalDeviceProperties *props =
      &vk->context->gpu_properties;

   cache.sType                = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
   cache.pNext                = NULL;
   cache.flags                = 0;
   cache.initialDataSize      = 0;
   cache.pInitialData         = NULL;
   vk->pipelines.cache        = VK_NULL_HANDLE;
   vk->pipelines.cache_disk_size = 0;

   vulkan_pipeline_cache_key(props, key, sizeof(key));
   /* Mapped where the platform maps files: the driver parses the blob
    * where it lies, and copies what it keeps itself. */
   if (video_shader_cache_map(VIDEO_SHADER_CACHE_VULKAN_PIPELINE,
            key, &view))
   {
      mapped = true;
      if (vulkan_pipeline_cache_header_ok(view.data, view.len, props))
      {
         cache.initialDataSize = (size_t)view.len;
         cache.pInitialData    = view.data;
      }
   }

   if (vkCreatePipelineCache(vk->context->device,
            &cache, NULL, &vk->pipelines.cache) == VK_SUCCESS)
      vk->pipelines.cache_disk_size = cache.initialDataSize;
   else if (cache.initialDataSize)
   {
      /* Rejected anyway: start empty, the next deinit replaces it */
      vk->pipelines.cache   = VK_NULL_HANDLE;
      cache.initialDataSize = 0;
      cache.pInitialData    = NULL;
      if (vkCreatePipelineCache(vk->context->device,
               &cache, NULL, &vk->pipelines.cache) != VK_SUCCESS)
         vk->pipelines.cache = VK_NULL_HANDLE;
   }
   else
      vk->pipelines.cache = VK_NULL_HANDLE;

   if (mapped)
      video_shader_cache_unmap(&view);
}

/* Cold path, on deinit only: nothing is written while content runs.
 * Pipelines are only ever added to the cache, so data of the size last
 * read or written is taken to be unchanged and left alone; that keeps a
 * fullscreen toggle or driver reinit from rewriting the file. */
static void vulkan_pipeline_cache_save(vk_t *vk)
{
   char key[24];
   void  *data = NULL;
   size_t size = 0;

   if (vk->pipelines.cache == VK_NULL_HANDLE)
      return;
   if (     vkGetPipelineCacheData(vk->context->device,
               vk->pipelines.cache, &size, NULL) != VK_SUCCESS
         || !size
         || size == vk->pipelines.cache_disk_size)
      return;
   if (!(data = malloc(size)))
      return;
   if (     vkGetPipelineCacheData(vk->context->device,
               vk->pipelines.cache, &size, data) == VK_SUCCESS
         && size)
   {
      vulkan_pipeline_cache_key(&vk->context->gpu_properties,
            key, sizeof(key));
      if (video_shader_cache_write(VIDEO_SHADER_CACHE_VULKAN_PIPELINE,
               key, data, size))
         vk->pipelines.cache_disk_size = size;
   }
   free(data);
}

static void vulkan_init_static_resources(vk_t *vk)
{
   int i;
   uint32_t blank[4 * 4];
   VkCommandPoolCreateInfo pool_info;

   vulkan_pipeline_cache_create(vk);

   pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool_info.pNext            = NULL;
   pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool_info.queueFamilyIndex = vk->context->graphics_queue_index;

   vkCreateCommandPool(vk->context->device,
         &pool_info, NULL, &vk->staging_pool);

   {
      VkFenceCreateInfo fence_info;
      fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fence_info.pNext = NULL;
      fence_info.flags = 0;
      vkCreateFence(vk->context->device, &fence_info, NULL,
            &vk->sync_fence);
   }

   for (i = 0; i < 4 * 4; i++)
      blank[i] = -1u;

   vk->display.blank_texture = vulkan_create_texture(vk, NULL,
         4, 4, VK_FORMAT_B8G8R8A8_UNORM,
         blank, NULL, VULKAN_TEXTURE_STATIC);

   /* Create shared quad index buffer. */
   vulkan_init_quad_ibo(vk, VULKAN_QUAD_IBO_DEFAULT_QUADS);
}

#ifdef VK_RECORD_HOST
/* One reference for the Vulkan binding and one while a wrapper slot
 * owns the pixels. The encoder can outlive the device. */
struct vk_record_host
{
   retro_atomic_int_t refs;
   uint8_t *pixels;
};

static void vulkan_record_host_drop(void *owner, unsigned slot)
{
   struct vk_record_host *host = (struct vk_record_host*)owner;
   (void)slot;
   if (retro_atomic_fetch_sub_int(&host->refs, 1) == 1)
   {
      memalign_free(host->pixels);
      free(host);
   }
}

static void vulkan_record_host_probe(vk_t *vk)
{
   VkPhysicalDeviceExternalMemoryHostPropertiesEXT host;
   VkPhysicalDeviceProperties2 props;
   VkPhysicalDeviceExternalBufferInfo info;
   VkExternalBufferProperties bp;
   PFN_vkGetPhysicalDeviceProperties2 properties;
   PFN_vkGetPhysicalDeviceExternalBufferProperties external;
   PFN_vkGetInstanceProcAddr proc = vulkan_symbol_wrapper_instance_proc_addr();
   VkInstance instance = vk->context->instance;
   vk->readback.host_checked = true;
   if (!proc || vk->context->instance_api_version < VK_API_VERSION_1_1
         || vk->context->gpu_properties.apiVersion < VK_API_VERSION_1_1)
      return;
   vk->readback.host_query = (PFN_vkGetMemoryHostPointerPropertiesEXT)
      vkGetDeviceProcAddr(vk->context->device, "vkGetMemoryHostPointerPropertiesEXT");
   if (!vk->readback.host_query)
      return;
   properties = (PFN_vkGetPhysicalDeviceProperties2)
      proc(instance, "vkGetPhysicalDeviceProperties2");
   external = (PFN_vkGetPhysicalDeviceExternalBufferProperties)
      proc(instance, "vkGetPhysicalDeviceExternalBufferProperties");
   if (!properties || !external)
      return;
   memset(&info, 0, sizeof(info));
   memset(&bp, 0, sizeof(bp));
   info.sType      = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
   info.usage      = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
   bp.sType        = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
   external(vk->context->gpu, &info, &bp);
   if ((bp.externalMemoryProperties.externalMemoryFeatures
            & (VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT
             | VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT))
         != VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)
      return;
   memset(&host, 0, sizeof(host));
   memset(&props, 0, sizeof(props));
   host.sType  = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT;
   props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
   props.pNext = &host;
   properties(vk->context->gpu, &props);
   if (host.minImportedHostPointerAlignment <= (size_t)-1 / 4)
      vk->readback.host_alignment = (size_t)host.minImportedHostPointerAlignment;
}

static bool vulkan_record_host_create(vk_t *vk, unsigned slot)
{
   struct vk_texture *tex = &vk->readback.record[slot].staging;
   struct vk_record_host *host;
   VkExternalMemoryBufferCreateInfo ext;
   VkBufferCreateInfo info;
   VkMemoryRequirements req;
   VkMemoryHostPointerPropertiesEXT types;
   VkImportMemoryHostPointerInfoEXT import_info;
   VkMemoryAllocateInfo alloc;
   VkDevice device = vk->context->device;
   const VkPhysicalDeviceMemoryProperties *mem = &vk->context->memory_properties;
   const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
   size_t alignment = vk->readback.host_alignment;
   size_t size;
   unsigned i;

   if (!(host = (struct vk_record_host*)calloc(1, sizeof(*host))))
      return false;
   memset(&ext, 0, sizeof(ext));
   memset(&info, 0, sizeof(info));
   ext.sType       = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
   ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
   info.sType      = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.pNext      = &ext;
   info.usage      = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   info.size       = (VkDeviceSize)VIDEO_SCALE_AREA(vk->vp.dims) * 4 + 64;
   if (vkCreateBuffer(device, &info, NULL, &tex->buffer) != VK_SUCCESS)
   {
      tex->buffer = VK_NULL_HANDLE;
      goto fail;
   }
   vkGetBufferMemoryRequirements(device, tex->buffer, &req);
   if (req.size > (size_t)-1 - 2 * alignment - sizeof(uintptr_t))
      goto fail;
   size = ((size_t)req.size + alignment - 1) & ~(alignment - 1);
   if (!(host->pixels = (uint8_t*)memalign_alloc(alignment, size)))
      goto fail;
   memset(host->pixels + info.size - 64, 0, 64);
   memset(&types, 0, sizeof(types));
   types.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT;
   if (vk->readback.host_query(device,
            VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
            host->pixels, &types) != VK_SUCCESS)
      goto fail;
   for (i = 0; i < mem->memoryTypeCount; i++)
      if (     (types.memoryTypeBits & req.memoryTypeBits & (1u << i))
            && (mem->memoryTypes[i].propertyFlags & flags) == flags)
         break;
   if (i == mem->memoryTypeCount)
      goto fail;
   memset(&import_info, 0, sizeof(import_info));
   memset(&alloc, 0, sizeof(alloc));
   import_info.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT;
   import_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
   import_info.pHostPointer = host->pixels;
   alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext           = &import_info;
   alloc.allocationSize  = size;
   alloc.memoryTypeIndex = i;
   if (vkAllocateMemory(device, &alloc, NULL, &tex->memory) != VK_SUCCESS)
   {
      tex->memory = VK_NULL_HANDLE;
      goto fail;
   }
   if (vkBindBufferMemory(device, tex->buffer, tex->memory, 0) != VK_SUCCESS)
      goto fail;
   tex->dims   = vk->vp.dims;
   tex->stride = VIDEO_SCALE_W(tex->dims) * 4;
   tex->format = VK_FORMAT_B8G8R8A8_UNORM;
   tex->type   = VULKAN_TEXTURE_READBACK;
   retro_atomic_int_init(&host->refs, 1);
   vk->readback.record[slot].host = host;
   return true;

fail:
   vulkan_destroy_texture(device, tex);
   if (host->pixels)
      memalign_free(host->pixels);
   free(host);
   return false;
}
#endif

static void vulkan_record_destroy_slot(vk_t *vk, unsigned slot)
{
   vulkan_destroy_texture(vk->context->device,
         &vk->readback.record[slot].staging);
#ifdef VK_RECORD_HOST
   if (vk->readback.record[slot].host)
   {
      vulkan_record_host_drop(vk->readback.record[slot].host, 0);
      vk->readback.record[slot].host = NULL;
   }
#endif
}

/* Whether a recording's copy is there, waiting for it with @block */
static bool vulkan_record_there(vk_t *vk, unsigned slot, bool block)
{
   unsigned frame = vk->readback.record[slot].frame;
   VkFence fence;
   if (!vk->readback.record[slot].busy)
      return true;
   fence = vk->context->swapchain_fences[frame];
   if (vk->context->swapchain_fences_signalled[frame] && fence)
   {
      /* This copy's submission, or a later one in its turn */
      if ((block
               ? vkWaitForFences(vk->context->device, 1, &fence, VK_TRUE,
                     UINT64_MAX)
               : vkGetFenceStatus(vk->context->device, fence)) != VK_SUCCESS)
         return false;
   }
   else if (frame != vk->context->current_frame_index)
   {
      if (!block)
         return false;
      vulkan_wait_own_submissions(vk);
   }
   /* else acquire has waited for the fence, to draw in this turn again */
   vk->readback.record[slot].busy = false;
   return true;
}

/* Lets go of a recording's copies; without @all, of those the GPU is not
 * writing yet */
static void vulkan_record_release(vk_t *vk, bool all)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (!vk->readback.record[i].staging.memory)
         continue;
      if (!all && !vulkan_record_there(vk, i, false))
         continue;
      vulkan_record_destroy_slot(vk, i);
      vk->readback.record[i].busy = false;
   }
   record_ring_reset(&vk->readback.ring);
}

static void vulkan_deinit_static_resources(vk_t *vk)
{
   int i;
   vulkan_pipeline_cache_save(vk);
   vkDestroyPipelineCache(vk->context->device,
         vk->pipelines.cache, NULL);
   vk->pipelines.cache = VK_NULL_HANDLE;
   vulkan_destroy_texture(
         vk->context->device,
         &vk->display.blank_texture);

   /* Destroy shared quad index buffer. */
   vulkan_deinit_quad_ibo(vk);
   vulkan_deinit_effect_vbo(vk);
   vulkan_deinit_meshes(vk);

   vulkan_deferred_fences_free(vk);
   if (vk->sync_fence != VK_NULL_HANDLE)
      vkDestroyFence(vk->context->device, vk->sync_fence, NULL);
   vk->sync_fence = VK_NULL_HANDLE;
   vkDestroyCommandPool(vk->context->device,
         vk->staging_pool, NULL);
   free(vk->hw.cmd);
   free(vk->hw.wait_dst_stages);
   free(vk->hw.semaphores);

   for (i = 0; i < VULKAN_MAX_SWAPCHAIN_IMAGES; i++)
      if (vk->readback.staging[i].memory != VK_NULL_HANDLE)
         vulkan_destroy_texture(
               vk->context->device,
               &vk->readback.staging[i]);
   vulkan_record_release(vk, true);
}

static void vulkan_deinit_menu(vk_t *vk)
{
   int i;
   for (i = 0; i < VULKAN_MAX_SWAPCHAIN_IMAGES; i++)
   {
      if (vk->menu.textures[i].memory)
         vulkan_destroy_texture(
               vk->context->device, &vk->menu.textures[i]);
      if (vk->menu.textures_optimal[i].memory)
         vulkan_destroy_texture(
               vk->context->device, &vk->menu.textures_optimal[i]);
   }
}

#ifdef VULKAN_HDR_SWAPCHAIN
static void vulkan_retained_free(vk_t *vk);

static void vulkan_destroy_hdr_buffer(VkDevice device, struct vk_image *img)
{
   vkDestroyImageView(device, img->view, NULL);
   vkDestroyImage(device, img->image, NULL);
   vkDestroyFramebuffer(device, img->framebuffer, NULL);
   vkFreeMemory(device, img->memory, NULL);
   memset(img, 0, sizeof(*img));
}
#endif

/* What vulkan_get_hw_render_interface() hands the core, and the
 * handle in it. A core that asked to keep its context (cache_context)
 * is not told when the driver restarts underneath it, and goes on with
 * both - from threads of its own too, as PPSSPP's render thread does -
 * so neither lives in the vk_t that vulkan_free() releases.
 *
 * vk is the driver in front, NULL between vulkan_free() and the next
 * init, when the entries a core calls from retro_run() do nothing.
 * queue_lock is every context's, set once: lock_queue and unlock_queue
 * never go through vk, so they pair up and serialise against the
 * restart too. */
static struct vulkan_hw_handle
{
   vk_t    *vk;
   slock_t *queue_lock;
} vulkan_hw_handle;

static struct retro_hw_render_interface_vulkan vulkan_hw_iface;

#if defined(ANDROID) && (defined(HAVE_RMP4) || defined(HAVE_RVP9) \
      || defined(HAVE_RAV1) || defined(HAVE_RECORD_MEDIACODEC))
static void vulkan_android_renderer_flush(vk_t *vk);
#endif
#ifdef HAVE_VAAPI
static void vulkan_vaapi_renderer_flush(vk_t *vk);
#endif

static void vulkan_free(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return;
#ifdef VULKAN_ANDROID_DECODERS
   vulkan_android_decoder_withdraw(vk);
#endif
#ifdef HAVE_VAAPI
   vaapi_hevc_backend_withdraw(&vulkan_vaapi_backend, vk);
#ifdef HAVE_RVP9
   vaapi_vp9_backend_withdraw(&vulkan_vaapi_vp9_backend, vk);
#endif
#ifdef HAVE_RAV1
   vaapi_av1_backend_withdraw(&vulkan_vaapi_av1_backend, vk);
#endif
#endif

   if (vk->context && vk->context->device)
   {
      vulkan_import_movie_frame(vk, NULL);
      vulkan_wait_own_submissions(vk);
#ifdef HAVE_TEMPORAL_UPSCALER
      if (vk->ngx)
      {
         video_upscaler_detach();
         if (vk->context->session_upscaler == vk->ngx)
            vulkan_upscaler_reset(vk->ngx);
         else
            vulkan_upscaler_free(vk->ngx);
         vk->ngx = NULL;
      }
#endif
#ifdef HAVE_VIDEO_WINDOWS
      /* Before the context's destroy, which takes the instance */
      vulkan_windows_free(vk);
#endif
      vulkan_deferred_textures_flush(vk);
      vulkan_deferred_cmds_flush(vk);
      {
         /* Frame buffers the wrapper did not let go */
         unsigned i;
         for (i = 0; i < VK_FRAME_MEM_MAX; i++)
            if (vk->frame_mem[i].tex.buffer)
               vulkan_destroy_texture(vk->context->device,
                     &vk->frame_mem[i].tex);
      }

      /* Innermost first: a command buffer references the descriptor
       * sets and the pipelines it was recorded with, and a set
       * references the layout it was allocated from, so the command
       * pools go before the descriptor pools, and both before the
       * pipelines that own the set layout. A driver that keeps its
       * own back references along that chain - MoltenVK does - walks
       * them as each pool is destroyed. */
      vulkan_deinit_command_buffers(vk);
      vulkan_deinit_descriptor_pool(vk);
      vulkan_deinit_framebuffers(vk);
#ifdef HAVE_OPENXR
      vulkan_xr_free(vk);
#endif
      vulkan_deinit_textures(vk);
      vulkan_deinit_buffers(vk);

      /* No need to init this since textures are create on-demand. */
      vulkan_deinit_menu(vk);

#ifdef HAVE_OVERLAY
      vulkan_overlay_free(vk);
#endif

      if (vk->filter_chain)
         vulkan_filter_chain_free((vulkan_filter_chain_t*)vk->filter_chain);

      if (vk->filter_chain_default)
         vulkan_filter_chain_free((vulkan_filter_chain_t*)vk->filter_chain_default);

      vulkan_filter_chain_free(vk->media_shader_chain[0]);
      vulkan_filter_chain_free(vk->media_shader_chain[1]);
      vk->media_shader_chain[0] = vk->media_shader_chain[1] = NULL;
      vk->media_shader_tried[0] = vk->media_shader_tried[1] = false;
      vulkan_filter_chain_free(vk->media_planar_chain[0]);
      vulkan_filter_chain_free(vk->media_planar_chain[1]);
      vk->media_planar_chain[0] = vk->media_planar_chain[1] = NULL;
      vk->media_planar_tried[0] = vk->media_planar_tried[1] = false;

      vulkan_views_free_chains(vk, 0, true);
      vulkan_views_own_free(vk);
      /* The chains have released the last history owners. */
      vulkan_deferred_textures_flush(vk);
#if defined(ANDROID) && (defined(HAVE_RMP4) || defined(HAVE_RVP9) \
      || defined(HAVE_RAV1) || defined(HAVE_RECORD_MEDIACODEC))
      vulkan_android_renderer_flush(vk);
#endif
#ifdef HAVE_VAAPI
      vulkan_vaapi_renderer_flush(vk);
#endif
      vulkan_stream_states_flush(vk);
      /* Static teardown destroys staging_pool. Keep it alive until the
       * chains and stream states have freed their command buffers. */
      vulkan_deinit_static_resources(vk);
      vulkan_deinit_pipelines(vk);

      /* Whatever the context, not only with HDR: the retained image is
       * the presenter's, not the HDR path's. */
      vulkan_retained_free(vk);

#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
      {
         vulkan_destroy_hdr_buffer(vk->context->device, &vk->offscreen_buffer);
         vulkan_destroy_hdr_buffer(vk->context->device, &vk->readback_image);
         vulkan_deinit_hdr_readback_render_pass(vk);
         video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_HDR10_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT);
      }
#endif /* VULKAN_HDR_SWAPCHAIN */

      if (vk->ctx_driver && vk->ctx_driver->destroy)
         vk->ctx_driver->destroy(vk->ctx_data);
      video_context_driver_free();
   }


   /* Tested against this vk, not unconditionally: a driver teardown
    * that races an init must not clear what the init has already
    * published. */
   if (vulkan_hw_handle.vk == vk)
      vulkan_hw_handle.vk = NULL;

   free(vk);
}

static vk_t *vulkan_hw_vk(void *handle)
{
   return handle ? ((struct vulkan_hw_handle*)handle)->vk : NULL;
}

static uint32_t vulkan_get_sync_index(void *handle)
{
   vk_t *vk = vulkan_hw_vk(handle);
   if (!vk || !vk->context)
      return 0;
   return vk->context->current_frame_index;
}

static uint32_t vulkan_get_sync_index_mask(void *handle)
{
   vk_t *vk = vulkan_hw_vk(handle);
   if (!vk || !vk->context)
      return 0;
   return (1 << vk->context->num_swapchain_images) - 1;
}

static void vulkan_set_image(void *handle,
      const struct retro_vulkan_image *image,
      uint32_t num_semaphores,
      const VkSemaphore *semaphores,
      uint32_t src_queue_family)
{
   vk_t *vk              = (vk_t*)handle;

   if (!vk)
      return;

   vk->hw.image          = image;
   vk->hw.num_semaphores = num_semaphores;

   if (num_semaphores > 0)
   {
      uint32_t i;
      /* Room for the WSI acquire waits the frame appends as well. */
      unsigned required = num_semaphores + 1 + VULKAN_MAX_SWAPCHAIN_IMAGES;

      if (required > vk->hw.capacity_semaphores)
      {
         VkPipelineStageFlags *stage_flags = (VkPipelineStageFlags*)
            realloc(vk->hw.wait_dst_stages,
                  sizeof(VkPipelineStageFlags) * required);
         VkSemaphore *new_semaphores       = (VkSemaphore*)
            realloc(vk->hw.semaphores, sizeof(VkSemaphore) * required);

         /* Whichever of the two grew is ours either way; if either
          * failed, report no semaphores rather than a short array. */
         if (stage_flags)
            vk->hw.wait_dst_stages = stage_flags;
         if (new_semaphores)
            vk->hw.semaphores      = new_semaphores;

         if (!stage_flags || !new_semaphores)
         {
            RARCH_ERR("[Vulkan] Failed to allocate semaphore state for"
                  " %u semaphore(s).\n", num_semaphores);
            vk->hw.num_semaphores = 0;
            vk->flags            &= ~VK_FLAG_HW_VALID_SEMAPHORE;
            return;
         }
         vk->hw.capacity_semaphores = required;
      }

      /* The stages are refilled: the acquire waits a frame appends
       * write their own past the core's count. */
      for (i = 0; i < num_semaphores; i++)
      {
         vk->hw.wait_dst_stages[i] = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
         vk->hw.semaphores[i]      = semaphores[i];
      }

      vk->flags                   |= VK_FLAG_HW_VALID_SEMAPHORE;
      vk->hw.src_queue_family      = src_queue_family;
   }
}

static void vulkan_wait_sync_index(void *handle)
{
   /* no-op. RetroArch already waits for this
    * in gfx_ctx_swap_buffers(). */
}

static void vulkan_set_command_buffers(void *handle, uint32_t num_cmd,
      const VkCommandBuffer *cmd)
{
   vk_t *vk                   = (vk_t*)handle;
   unsigned required_capacity = num_cmd + 1;
#ifdef HAVE_TEMPORAL_UPSCALER
   required_capacity++;
#endif

   if (!vk)
      return;

   if (required_capacity > vk->hw.capacity_cmd)
   {
      VkCommandBuffer *hw_cmd = (VkCommandBuffer*)
         realloc(vk->hw.cmd,
            sizeof(VkCommandBuffer) * required_capacity);

      /* On failure the old block is still ours.  Storing NULL over it
       * leaked it, left the memcpy below writing through NULL, and --
       * worse, because it outlives this call -- left capacity_cmd
       * claiming room that no longer exists, so the next call with a
       * smaller count skipped the grow and wrote through NULL again. */
      if (!hw_cmd)
      {
         RARCH_ERR("[Vulkan] Failed to allocate room for %u command"
               " buffer(s).\n", num_cmd);
         vk->hw.num_cmd       = 0;
         return;
      }

      vk->hw.cmd              = hw_cmd;
      vk->hw.capacity_cmd     = required_capacity;
   }

   vk->hw.num_cmd             = num_cmd;
   if (num_cmd)
      memcpy(vk->hw.cmd, cmd, sizeof(VkCommandBuffer) * num_cmd);
}

/* The filter chain's wait before a rebuild or teardown: this driver's
 * own submissions, by fence, with the queue lock free. */
static void vulkan_chain_wait_submissions(void *handle)
{
   vk_t *vk = (vk_t*)handle;
   if (vk)
      vulkan_wait_own_submissions(vk);
}

static void vulkan_lock_queue(void *handle)
{
#ifdef HAVE_THREADS
   vk_t *vk = (vk_t*)handle;
   if (vk && vk->context && vk->context->queue_lock)
      slock_lock(vk->context->queue_lock);
#endif
}

static void vulkan_unlock_queue(void *handle)
{
#ifdef HAVE_THREADS
   vk_t *vk = (vk_t*)handle;
   if (vk && vk->context && vk->context->queue_lock)
      slock_unlock(vk->context->queue_lock);
#endif
}

static void vulkan_set_signal_semaphore(void *handle, VkSemaphore semaphore)
{
   vk_t *vk = vulkan_hw_vk(handle);
   if (!vk)
      return;
   vk->hw.signal_semaphore = semaphore;
}

static void vulkan_hw_set_image(void *handle,
      const struct retro_vulkan_image *image,
      uint32_t num_semaphores,
      const VkSemaphore *semaphores,
      uint32_t src_queue_family)
{
   vulkan_set_image(vulkan_hw_vk(handle), image, num_semaphores,
         semaphores, src_queue_family);
}

static void vulkan_hw_set_command_buffers(void *handle, uint32_t num_cmd,
      const VkCommandBuffer *cmd)
{
   vulkan_set_command_buffers(vulkan_hw_vk(handle), num_cmd, cmd);
}

static void vulkan_hw_lock_queue(void *handle)
{
#ifdef HAVE_THREADS
   struct vulkan_hw_handle *h = (struct vulkan_hw_handle*)handle;
   if (h && h->queue_lock)
      slock_lock(h->queue_lock);
#endif
}

static void vulkan_hw_unlock_queue(void *handle)
{
#ifdef HAVE_THREADS
   struct vulkan_hw_handle *h = (struct vulkan_hw_handle*)handle;
   if (h && h->queue_lock)
      slock_unlock(h->queue_lock);
#endif
}

/* Drop every reference the frontend holds to core-owned GPU objects.
 *
 * Called immediately before core_reset(). Vulkan-context cores
 * typically destroy and recreate their renderer inside retro_reset(),
 * which invalidates the VkImage/VkImageView whose handles are cached
 * in vk->hw.image, plus any per-frame semaphores still referenced
 * via vk->hw.semaphores[] and vk->hw.signal_semaphore.
 *
 * Waiting on this driver's own fences ensures the previous frame's
 * submit, which may still hold these handles in waitSemaphores or
 * in descriptor sets bound by the filter chain, has fully retired
 * before we let retro_reset() free them. The core's own work is the
 * core's to wait for, and draining it here from under queue_lock is
 * what stopped a threaded core that was still submitting.
 *
 * After this returns, vulkan_frame()'s "vk->hw.image && ..." gate
 * will fail and the existing fallback path will substitute the
 * driver's default black texture for one frame, until the core's
 * first post-reset retro_run() calls set_image() with fresh
 * resources. */
static void vulkan_invalidate_hw_render_cache(void *data)
{
   vk_t *vk = (vk_t*)data;

   if (!vk || !(vk->flags & VK_FLAG_HW_ENABLE))
      return;

   vulkan_wait_own_submissions(vk);

   vk->hw.image            = NULL;
   vk->hw.num_semaphores   = 0;
   vk->hw.signal_semaphore = VK_NULL_HANDLE;
   vk->hw.num_cmd          = 0;
   vk->flags              &= ~VK_FLAG_HW_VALID_SEMAPHORE;
}

#ifdef HAVE_TEMPORAL_UPSCALER
static bool vulkan_upscaler_optimal_cb(void *data, unsigned mode,
      unsigned out_dims, unsigned *render_dims,
      unsigned *min_dims, unsigned *max_dims)
{
   vk_t *vk = (vk_t*)data;
   return vulkan_upscaler_optimal(vk->ngx, mode, out_dims, render_dims,
         min_dims, max_dims);
}

static video_upscaler_backend_t vulkan_upscaler_backend = {
   NULL, vulkan_upscaler_optimal_cb
};

/* The core's frame through the upscaler, when it brought the inputs
 * and the sizes fit: *@input becomes the output. A repeated frame
 * shows the last output. */
static void vulkan_upscale_input(vk_t *vk, const void *frame,
      struct vulkan_filter_chain_texture *input)
{
   vulkan_upscaler_image_t color;
   const struct retro_hw_upscaler_inputs *inputs = video_upscaler_take_inputs();
   unsigned out_dims = vk->vp.dims;
   video_upscaler_set_output(out_dims);
   vk->views.upscaled = false;
   if (frame)
   {
      color.image  = input->image;
      color.view   = input->view;
      color.layout = input->layout;
      color.format = input->format;
      color.dims   = input->dims;
      if (!inputs || !vulkan_upscaler_upscale(vk->ngx, vk->cmd, &color, inputs,
               video_upscaler_mode(out_dims), out_dims, &vk->ngx_out))
      {
         vk->ngx_out.image = VK_NULL_HANDLE;
         vk->ngx_in_dims   = 0;
         return;
      }
      vk->ngx_in_dims = color.dims;
   }
   else if (!vk->ngx_out.image)
      return;
   input->image       = vk->ngx_out.image;
   input->view        = vk->ngx_out.view;
   input->layout      = vk->ngx_out.layout;
   input->format      = vk->ngx_out.format;
   input->dims        = vk->ngx_out.dims;
   vk->views.upscaled = true;
}
#endif

static void vulkan_init_hw_render(vk_t *vk)
{
   struct retro_hw_render_interface_vulkan iface_new;
   struct retro_hw_render_interface_vulkan *iface   = &iface_new;
   struct retro_hw_render_callback *hwr =
      video_driver_get_hw_context();

   if (hwr->context_type != RETRO_HW_CONTEXT_VULKAN)
      return;

   vk->flags                    |= VK_FLAG_HW_ENABLE;

   memset(iface, 0, sizeof(*iface));
   iface->interface_type         = RETRO_HW_RENDER_INTERFACE_VULKAN;
   iface->interface_version      = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   iface->instance               = vk->context->instance;
   iface->gpu                    = vk->context->gpu;
   iface->device                 = vk->context->device;

   iface->queue                  = vk->context->queue;
   iface->queue_index            = vk->context->graphics_queue_index;

   iface->handle                 = &vulkan_hw_handle;
   iface->set_image              = vulkan_hw_set_image;
   iface->get_sync_index         = vulkan_get_sync_index;
   iface->get_sync_index_mask    = vulkan_get_sync_index_mask;
   iface->wait_sync_index        = vulkan_wait_sync_index;
   iface->set_command_buffers    = vulkan_hw_set_command_buffers;
   iface->lock_queue             = vulkan_hw_lock_queue;
   iface->unlock_queue           = vulkan_hw_unlock_queue;
   iface->set_signal_semaphore   = vulkan_set_signal_semaphore;

   iface->get_device_proc_addr   = vkGetDeviceProcAddr;
   iface->get_instance_proc_addr = vulkan_symbol_wrapper_instance_proc_addr();

   /* A core that kept its context reads these from its own threads
    * meanwhile: what has not changed is not written. */
   if (memcmp(iface, &vulkan_hw_iface, sizeof(*iface)))
      memcpy(&vulkan_hw_iface, iface, sizeof(*iface));
   vulkan_hw_handle.vk = vk;
#ifdef HAVE_THREADS
   if (vulkan_hw_handle.queue_lock != vk->context->queue_lock)
      vulkan_hw_handle.queue_lock = vk->context->queue_lock;
#endif

#ifdef HAVE_TEMPORAL_UPSCALER
   if (config_get_ptr()->uints.video_temporal_upscaler && video_upscaler_wanted())
   {
      enum video_temporal_upscaler kind = (enum video_temporal_upscaler)
         config_get_ptr()->uints.video_temporal_upscaler;
      char dir[DIR_MAX_LENGTH];
      unsigned attempts;
      video_upscaler_dir(kind, dir, sizeof(dir));
      attempts = vulkan_context_session_cache_prune(
            kind == VIDEO_TEMPORAL_UPSCALER_DLSS ? dir : NULL) ? 2 : 1;
      if (vk->context->session_upscaler
            && (kind != VIDEO_TEMPORAL_UPSCALER_DLSS
               || strcmp(vk->context->session_upscaler_dir, dir)))
      {
         vulkan_upscaler_free(vk->context->session_upscaler);
         vk->context->session_upscaler = NULL;
         free(vk->context->session_upscaler_dir);
         vk->context->session_upscaler_dir = NULL;
      }
      vk->ngx = vk->context->session_upscaler;
      for (; !vk->ngx && attempts; attempts--)
      {
#if defined(HAVE_THREADS) && defined(_WIN64) \
      && !defined(__WINRT__) && !defined(_XBOX) \
      && !defined(HAVE_VULKAN_CUSTOM_DRIVER)
         if (kind == VIDEO_TEMPORAL_UPSCALER_DLSS
               && vk->context->session_instance_key
               && vk->context->session_device_key
#ifdef HAVE_OPENXR
               && !vk->context->xr
#endif
            )
         {
            if (!vk->context->upscaler_instance_owner)
               vk->context->upscaler_instance_owner = vulkan_upscaler_instance_new(
                     vk->context->instance, vulkan_symbol_wrapper_instance_proc_addr());
            if (vk->context->upscaler_instance_owner
                  && !vk->context->upscaler_device_owner)
               vk->context->upscaler_device_owner = vulkan_upscaler_device_new(
                     vk->context->upscaler_instance_owner,
                     vk->context->device, vkGetDeviceProcAddr);
            vk->ngx = vulkan_upscaler_init_async(vk->context->instance,
                  vk->context->gpu, vk->context->device,
                  vulkan_symbol_wrapper_instance_proc_addr(), vkGetDeviceProcAddr,
                  &vk->context->memory_properties, dir,
                  vk->context->upscaler_device_owner,
                  vk->context->graphics_queue_index);
            break;
         }
#endif
         vk->ngx = vulkan_upscaler_init(kind, vk->context->instance, vk->context->gpu,
               vk->context->device, vulkan_symbol_wrapper_instance_proc_addr(),
               vkGetDeviceProcAddr, &vk->context->memory_properties, dir);
         vulkan_context_session_cache_prune(NULL);
      }
      if (vk->ngx && kind == VIDEO_TEMPORAL_UPSCALER_DLSS
            && !vk->context->session_upscaler)
      {
         char *path = strdup(dir);
         if (path)
         {
            vk->context->session_upscaler = vk->ngx;
            vk->context->session_upscaler_dir = path;
         }
      }
      if (vk->ngx)
      {
         vulkan_upscaler_backend.data = vk;
         video_upscaler_attach(&vulkan_upscaler_backend);
         video_upscaler_set_output(vk->vp.dims);
      }
   }
   /* The first native frame queues DLSS init before releasing the old
    * warm session. Nothing in content/video initialization waits for NGX. */
   if (!vk->ngx)
      vulkan_context_session_cache_prune(NULL);
#endif
}

/* recording: whether GPU recording is on. VK_FLAG_GPU_RECORDING at
 * every call from the frame path, where it came with the frame; the
 * recording state itself only at init, before the video thread runs. */
static void vulkan_init_readback(vk_t *vk, bool video_gpu_record,
      bool recording)
{
   if (!(video_gpu_record && recording))
   {
      vk->flags             &= ~VK_FLAG_READBACK_STREAMED;
      return;
   }
   record_ring_reset(&vk->readback.ring);
   vk->readback.record_dims  = vk->vp.dims;
   vk->flags                |=  VK_FLAG_READBACK_STREAMED;
}

#ifdef VULKAN_HDR_SWAPCHAIN
static void vulkan_init_render_target(struct vk_image* image,
      unsigned dims, VkFormat format,
      VkRenderPass render_pass, vulkan_context_t* ctx);

/* (Re)creates the HDR off-screen buffer and the readback image, at the
 * swapchain's size.
 *
 * That size and no other: a frame that goes through the off-screen
 * buffer begins its render pass on that buffer's framebuffer with the
 * swapchain's extent as the render area. The two used to be sized from
 * different things - the swapchain from the window's surface when it
 * is built, these from the size the frontend last reported, at the end
 * of a frame that had been told to resize - and nothing rebuilt them
 * when the swapchain was. A swapchain rebuilt at another size after an
 * out-of-date present left a frame, or several, drawing a render area
 * the size of the new swapchain into a framebuffer the size of the old
 * one. Going from a 960x720 window to a 3840x2160 one that way, an
 * NVIDIA driver answered the frame's submit with VK_ERROR_DEVICE_LOST;
 * what did reach the screen was the old-size picture in a corner.
 *
 * @fallback_dims is for a swapchain that has no size yet. The caller
 * has waited for this driver's own submissions. */
static void vulkan_hdr_buffers_init(vk_t *vk, unsigned fallback_dims)
{
   unsigned dims = vk->context->swapchain_dims;

   if (!VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      dims       = fallback_dims;

   /* Already there, at this size: they are left alone. This is called
    * from every place the swapchain may have changed, and more than
    * one of them runs for one change - a resize reaches it from the
    * end of the frame and again from vulkan_check_swapchain() - so
    * without this two full-size render targets were made, thrown away
    * and made again each time. */
   if (     vk->offscreen_buffer.image != VK_NULL_HANDLE
         && vk->readback_image.image   != VK_NULL_HANDLE
         && vk->hdr_buffers_dims       == dims)
      return;

   /* frames in flight may still draw into the old ones */
   vulkan_wait_own_submissions(vk);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->offscreen_buffer);
   vulkan_destroy_hdr_buffer(vk->context->device, &vk->readback_image);
   vulkan_retained_free(vk);

   vulkan_init_render_target(&vk->offscreen_buffer, dims,
         VK_FORMAT_R16G16B16A16_SFLOAT, vk->sdr_render_pass, vk->context);
   vulkan_init_render_target(&vk->readback_image, dims,
         VK_FORMAT_B8G8R8A8_UNORM, vk->readback_render_pass, vk->context);
   vk->hdr_buffers_dims = dims;
}
#endif

/* The context's flags that the driver's resources are built by */
#define VULKAN_BUILT_HDR_FLAGS (VK_CTX_FLAG_HDR_SUPPORT \
      | VK_CTX_FLAG_HDR_ENABLE | VK_CTX_FLAG_HDR_SCRGB)

/* Noted when everything has been built: what it was built for. */
static void vulkan_note_built(vk_t *vk)
{
   unsigned formats = vk->pipelines.yuv420_to_rgba8888 != VK_NULL_HANDLE
      ? VULKAN_TEXTURE_SUPPORT_YUV420 : 0;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (     (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         && vk->display.pipeline_linear_sdr != VK_NULL_HANDLE)
      formats |= VULKAN_TEXTURE_SUPPORT_SCRGB;
#endif
   vk->built_format    = vk->context->swapchain_format;
   vk->built_hdr_flags = vk->context->flags & VULKAN_BUILT_HDR_FLAGS;
   vk->built           = true;
   retro_atomic_store_release_int(&vk->texture_format_support, (int)formats);
   retro_atomic_store_release_int(&vk->built_hdr_output,
         (vk->built_hdr_flags & VK_CTX_FLAG_HDR_ENABLE) ? 1 : 0);
}

static void vulkan_init_frame_resources(vk_t *vk, unsigned first)
{
   unsigned i;
   static const VkDescriptorPoolSize pool_sizes[4] = {
      { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,         VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS },
      { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS * 2 },
      { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS },
      { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         VULKAN_DESCRIPTOR_MANAGER_BLOCK_SETS },
   };

   for (i = first; i < vk->num_swapchain_images; i++)
   {
      VkCommandPoolCreateInfo pool_info;
      VkCommandBufferAllocateInfo info;

      vk->swapchain[i].descriptor_manager =
         vulkan_create_descriptor_manager(
               vk->context->device,
               pool_sizes, 4, vk->pipelines.set_layout);

      vk->swapchain[i].vbo       = vulkan_buffer_chain_init(
            VULKAN_BUFFER_BLOCK_SIZE,
            16,
            VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
      vk->swapchain[i].ubo       = vulkan_buffer_chain_init(
            VULKAN_BUFFER_BLOCK_SIZE,
            vk->context->gpu_properties.limits.minUniformBufferOffsetAlignment,
            VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);

      pool_info.sType            =
         VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
      pool_info.pNext            = NULL;
      /* RESET_COMMAND_BUFFER_BIT allows command buffer to be reset. */
      pool_info.flags            =
         VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
      pool_info.queueFamilyIndex = vk->context->graphics_queue_index;

      vkCreateCommandPool(vk->context->device,
            &pool_info, NULL, &vk->swapchain[i].cmd_pool);

      info.sType                 =
         VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      info.pNext                 = NULL;
      info.commandPool           = vk->swapchain[i].cmd_pool;
      info.level                 = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      info.commandBufferCount    = 1;

      vkAllocateCommandBuffers(vk->context->device,
            &info, &vk->swapchain[i].cmd);
   }
   vk->num_frame_resources = vk->num_swapchain_images;
}

static void *vulkan_init(const video_info_t *video)
{
   unsigned full_x, full_y;
   unsigned win_dims;
   unsigned mode_dims                = 0;
   int interval                       = 0;
   unsigned temp_dims                = 0;
   bool force_fullscreen              = false;
   const gfx_ctx_driver_t *ctx_driver = NULL;
   settings_t *settings               = config_get_ptr();
   vk_t *vk;

   if (!(vk = (vk_t*)calloc(1, sizeof(*vk))))
      return NULL;
   video_mvp_unit(vk->mvp_no_rot.data, 0);
   vk->mvp_menu = vk->mvp_no_rot;
   vk->rotation_cos = 1.0f;
#ifdef HAVE_PYROWAVE
   retro_atomic_int_init(&vk->pyrowave_format, 0);
#endif

   /* Seed the raw rotation latch inside the blocking CMD_INIT;
    * set_rotation keeps it current from here on. */
   vk->rotation_raw    = retroarch_get_rotation();
   vk->hdr_mode_latched = video_driver_hdr_main()->mode;
   vk->hdr_mode_asked   = vk->hdr_mode_latched;
   ctx_driver                         = vulkan_get_context(vk, settings);
   if (!ctx_driver)
   {
      RARCH_ERR("[Vulkan] Failed to get Vulkan context.\n");
      goto error;
   }



#ifdef VULKAN_HDR_SWAPCHAIN
   vk->hdr.max_output_nits            = 1000.0f;
   vk->hdr.min_output_nits            = 0.001f;
   vk->hdr.max_cll                    = 0.0f;
   vk->hdr.max_fall                   = 0.0f;
#endif /* VULKAN_HDR_SWAPCHAIN */

   vk->video                          = *video;
   vk->ctx_driver                     = ctx_driver;

   video_context_driver_set((const gfx_ctx_driver_t*)ctx_driver);

   RARCH_DBG("[Vulkan] Found vulkan context: \"%s\".\n", ctx_driver->ident);

   if (vk->ctx_driver->get_video_size)
      vk->ctx_driver->get_video_size(vk->ctx_data,
            &mode_dims);

   if (!video->fullscreen && !vk->ctx_driver->has_windowed)
   {
      RARCH_DBG("[Vulkan] Config requires windowed mode, but context driver does not support it. "
                "Forcing fullscreen for this session.\n");
      force_fullscreen = true;
   }

   full_x                             = VIDEO_SCALE_W(mode_dims);
   full_y                             = VIDEO_SCALE_H(mode_dims);
   mode_dims                         = 0;

   RARCH_DBG("[Vulkan] Detecting screen resolution: %ux%u.\n", full_x, full_y);
   interval = video->vsync ? video->swap_interval : 0;

   if (ctx_driver->swap_interval)
   {
      bool adaptive_vsync_enabled            = video_driver_test_all_flags(
            GFX_CTX_FLAGS_ADAPTIVE_VSYNC) && video->adaptive_vsync;
      if (adaptive_vsync_enabled && interval == 1)
         interval = -1;
      ctx_driver->swap_interval(vk->ctx_data, interval);
   }
#ifdef HAVE_OPENXR
   vk->xr.window_interval = interval;
#endif

   win_dims  = video->dims;

   /* Neither axis set is the whole word clear */
   if (video->fullscreen && (win_dims == 0))
      win_dims = VIDEO_SCALE_PACK(full_x, full_y);
   /* If fullscreen had to be forced, VIDEO_SCALE_W(video->dims)/height is incorrect */
   else if (force_fullscreen)
      win_dims = VIDEO_SCALE_PACK(settings->uints.video_fullscreen_x,
            settings->uints.video_fullscreen_y);

   if (     !vk->ctx_driver->set_video_mode
         || !vk->ctx_driver->set_video_mode(vk->ctx_data, win_dims,
            (video->fullscreen || force_fullscreen)))
   {
      RARCH_ERR("[Vulkan] Failed to set video mode.\n");
      goto error;
   }

   if (vk->ctx_driver->get_video_size)
      vk->ctx_driver->get_video_size(vk->ctx_data,
            &mode_dims);

   temp_dims  = mode_dims;

   /* One axis alone is not a size, so both have to be set */
   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
      video_driver_set_output_dims(temp_dims);
   else
      temp_dims = video_driver_get_output_dims();
   vk->video_dims        = temp_dims;
   vk->translate_x       = 0.0;
   vk->translate_y       = 0.0;

   RARCH_LOG("[Vulkan] Using resolution %ux%u.\n",
         VIDEO_SCALE_W(temp_dims), VIDEO_SCALE_H(temp_dims));
#ifdef HAVE_TEMPORAL_UPSCALER
   /* (what the upscaler would find, with or without a core to draw for it) */
   if (config_get_ptr()->uints.video_temporal_upscaler)
      video_upscaler_log_probe((enum video_temporal_upscaler)
            config_get_ptr()->uints.video_temporal_upscaler);
#endif

   if (!vk->ctx_driver || !vk->ctx_driver->get_context_data)
   {
      RARCH_ERR("[Vulkan] Failed to get context data.\n");
      goto error;
   }

   *(void**)&vk->context = vk->ctx_driver->get_context_data(vk->ctx_data);

   if (!vk->context)
   {
      RARCH_ERR("[Vulkan] Failed to get context data.\n");
      goto error;
   }

   /* Integrated devices can expose the same RAM through several heaps.
    * Only use a discrete GPU's largest local heap as a separate limit. */
   if (vk->context->gpu_properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
   {
      const VkPhysicalDeviceMemoryProperties *mem = &vk->context->memory_properties;
      VkDeviceSize largest = 0;
      unsigned heap;
      for (heap = 0; heap < mem->memoryHeapCount; heap++)
         if ((mem->memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
               && mem->memoryHeaps[heap].size > largest)
            largest = mem->memoryHeaps[heap].size;
      video_state_get_ptr()->local_memory_mb = (unsigned)(largest >> 20);
   }

#ifdef HAVE_RECORD_VULKAN
   if (vk->context->recording_device)
   {
      record_vulkan_device_t *record = &vk->record_device;
      record->instance = vk->context->instance;
      record->physical = vk->context->gpu;
      record->device = vk->context->device;
      record->family = vk->context->recording_family;
      record->producer_family = vk->context->graphics_queue_index;
      record->storage_images = vk->context->recording_storage_images;
      record->hevc = vk->context->recording_hevc;
      record->api_version = vk->context->instance_api_version;
      if (record->api_version > vk->context->gpu_properties.apiVersion)
         record->api_version = vk->context->gpu_properties.apiVersion;
      record->get_proc = vulkan_symbol_wrapper_instance_proc_addr();
      vkGetDeviceQueue(record->device, record->family,
            vk->context->recording_queue_index, &record->queue);
      if (record->queue == vk->context->queue)
         record->queue = VK_NULL_HANDLE;
   }
#endif

#ifdef HAVE_OPENXR
   /* A headset's own context has no window to present to. */
   if (     vk->ctx_driver && vk->ctx_driver->get_flags
         && BIT32_GET(vk->ctx_driver->get_flags(vk->ctx_data),
            GFX_CTX_FLAGS_HEADSET_INLINE))
      vk->flags |= VK_FLAG_OPEN_XR;
#endif

   if (video->vsync)
      vk->flags         |=  VK_FLAG_VSYNC;
   else
      vk->flags         &= ~VK_FLAG_VSYNC;
   if (video->fullscreen || force_fullscreen)
      vk->flags         |=  VK_FLAG_FULLSCREEN;
   else
      vk->flags         &= ~VK_FLAG_FULLSCREEN;
   vk->tex_dims          = VIDEO_SCALE_PACK(
         RARCH_SCALE_BASE * video->input_scale,
         RARCH_SCALE_BASE * video->input_scale);
   /* Default to identity swizzle; the 10-bit fallback path overrides it. */
   vk->tex_swizzle.r = VK_COMPONENT_SWIZZLE_R;
   vk->tex_swizzle.g = VK_COMPONENT_SWIZZLE_G;
   vk->tex_swizzle.b = VK_COMPONENT_SWIZZLE_B;
   vk->tex_swizzle.a = VK_COMPONENT_SWIZZLE_A;
   /* A core supplying RETRO_PIXEL_FORMAT_HDR10_2101010 has already produced
    * PQ Rec.2020 at absolute luminance, so the HDR composition must leave the
    * samples alone -- exactly the situation a shader preset that emits HDR10
    * puts us in, and handled the same way below. */
   if (video->source_hdr10)
      vk->flags |= VK_FLAG_SOURCE_HDR10;
   else
      vk->flags &= ~VK_FLAG_SOURCE_HDR10;

   /* State it plainly at init.  Whether the source is PQ decides every later
    * HDR composition choice, it arrives only through video_info, and getting
    * it wrong is silent: the image is merely graded oddly, with no error
    * anywhere.  Logging it once turns "the picture looks washed out" into a
    * one-line check. */
   RARCH_LOG("[Vulkan] Source is %s (%s), swapchain %s.\n",
         video->source_fp16 ? "FP16 linear scRGB"
            : (video->source_hdr10 ? "HDR10 PQ Rec.2020"
               : (video->source_10bit ? "10-bit SDR" : "SDR")),
         video->source_fp16 ? "64-bit" : (video->rgb32 ? "32-bit" : "16-bit"),
         (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? "scRGB"
            : ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) ? "HDR10" : "SDR"));

   if (video->source_fp16)
   {
#ifdef VULKAN_HDR_SWAPCHAIN
      if (!(vk->context->flags & VK_CTX_FLAG_HDR_SCRGB))
         goto error;
      vk->tex_fmt = VK_FORMAT_R16G16B16A16_SFLOAT;
#else
      goto error;
#endif
   }
   else if (video->source_10bit)
      /* Native XRGB2101010 passthrough. The frontend only sets source_10bit
       * when this driver advertised GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE, so the
       * frame arrives as packed 2-10-10-10. Prefer A2R10G10B10 (1:1 with the
       * XRGB2101010 bit layout); fall back to A2B10G10R10 + red<->blue view
       * swizzle where the ARGB ordering is not a usable sampled format. */
      vk->tex_fmt        = vulkan_pick_10bit_sampled_format(
            vk->context->gpu, &vk->tex_swizzle);
   else
      vk->tex_fmt        = video->rgb32 ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16;
   if (video->force_aspect)
      vk->flags         |=  VK_FLAG_KEEP_ASPECT;
   else
      vk->flags         &= ~VK_FLAG_KEEP_ASPECT;
   RARCH_LOG("[Vulkan] Using %s format.\n",
         video->source_10bit
         ? (vk->tex_fmt == VK_FORMAT_A2R10G10B10_UNORM_PACK32
               ? "A2R10G10B10 (10-bit)" : "A2B10G10R10 (10-bit, swizzled)")
         : (video->rgb32 ? "BGRA8888" : "RGB565"));

   /* Set the viewport to fix recording, since it needs to know
    * the viewport sizes before we start running. */
   vulkan_set_viewport(vk, temp_dims, false, true);

#ifdef VULKAN_HDR_SWAPCHAIN
   vk->hdr.menu_nits           = video_driver_hdr_main()->menu_nits;
   vk->hdr.ubo_values.paper_white_nits    = video_driver_hdr_main()->paper_white_nits;

   vk->hdr.ubo_values.expand_gamut        = settings->uints.video_hdr_expand_gamut;
   vk->hdr_scanlines_latched              = settings->bools.video_hdr_scanlines ? 1.0f : 0.0f;
   vk->hdr_subpixel_latched               = settings->uints.video_hdr_subpixel_layout;

   vk->hdr.ubo_values.inverse_tonemap     = 1.0f;     /* Use this to turn on/off the inverse tonemap */
   vk->hdr.ubo_values.hdr10               = 1.0f;     /* Use this to turn on/off the hdr10 */
   vk->hdr.ubo_values.hdr_mode            = 0;        /* 0=off, 1=HDR10, 2=scRGB */
#endif /* VULKAN_HDR_SWAPCHAIN */

   vulkan_init_hw_render(vk);
   if (vk->context)
   {
      vulkan_init_static_resources(vk);

      vk->num_swapchain_images = vk->context->num_swapchain_images;

      vulkan_init_render_pass(vk);
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
         vulkan_init_hdr_readback_render_pass(vk);
#endif
      vulkan_init_framebuffers(vk);
      vulkan_init_pipelines(vk);
      vulkan_init_samplers(vk);
      vulkan_init_textures(vk);

      vulkan_init_frame_resources(vk, 0);
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
      vk->android_device_support = vk->context->flags
            & (VK_CTX_FLAG_ANDROID_IMAGES | VK_CTX_FLAG_TIMELINE_SEMAPHORE);
#if !defined(HAVE_THREADS) || !defined(RETRO_ATOMIC_LOCK_FREE) || !defined(RETRO_ATOMIC_HAS_PTR)
      vk->android_device_support &= ~VK_CTX_FLAG_ANDROID_IMAGES;
#endif
#endif

#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
      /* previews decoded on the GPU, where the device can */
#ifdef HAVE_VAAPI
      {
         bool native_video = vulkan_video_decode_init_mode(vk->context, settings->uints.video_hw_decode);
         bool platform = settings->uints.video_hw_decode == VIDEO_HW_DECODE_AUTO
            || settings->uints.video_hw_decode == VIDEO_HW_DECODE_OFF
            || settings->uints.video_hw_decode == VIDEO_HW_DECODE_VAAPI;
         if (platform)
         {
            native_video = native_video && settings->uints.video_hw_decode != VIDEO_HW_DECODE_VAAPI;
            vulkan_vaapi_decoder_publish(vk, native_video);
#ifdef HAVE_RVP9
            vulkan_vaapi_vp9_decoder_publish(vk, native_video);
#endif
#ifdef HAVE_RAV1
            vulkan_vaapi_av1_decoder_publish(vk, native_video);
#endif
         }
      }
#elif defined(VULKAN_ANDROID_DECODERS)
      {
         bool native_video = vulkan_video_decode_init_mode(vk->context, settings->uints.video_hw_decode);
         if (settings->uints.video_hw_decode == VIDEO_HW_DECODE_AUTO
               || settings->uints.video_hw_decode == VIDEO_HW_DECODE_OFF
               || settings->uints.video_hw_decode == VIDEO_HW_DECODE_MEDIACODEC)
            vulkan_android_decoder_publish(vk, native_video
                  && settings->uints.video_hw_decode != VIDEO_HW_DECODE_MEDIACODEC);
      }
#else
      vulkan_video_decode_init_mode(vk->context, settings->uints.video_hw_decode);
#endif
#if defined(_WIN32) && !defined(__WINRT__) \
   && (defined(HAVE_D3D11) || defined(HAVE_D3D12))
      if (vk->pipelines.yuv_packed_to_rgba8888 != VK_NULL_HANDLE
            && vk->pipelines.yuv_packed_to_rgba16f != VK_NULL_HANDLE)
         vulkan_video_decode_win32_fallback_init(vk->context,
               IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16);
#endif
#endif
#if defined(VULKAN_ANDROID_DECODERS) && !defined(HAVE_RMP4) && !defined(HAVE_RWEBM)
      vulkan_android_decoder_publish(vk, false);
#endif
   }

   if (!vulkan_init_filter_chain(vk))
   {
      RARCH_ERR("[Vulkan] Failed to init filter chain.\n");
      goto error;
   }

   RARCH_DBG("[Vulkan] Filter chain ready.\n");

   if (vk->ctx_driver->input_driver)
   {
      const char *joypad_name = settings->arrays.input_joypad_driver;
      vk->ctx_driver->input_driver(
            vk->ctx_data, joypad_name);
      RARCH_DBG("[Vulkan] Context input driver ready.\n");
   }

   /* The MoltenVK driver needs this, particularly after driver reinit
      Also it is required for HDR to not break during reinit, while not ideal it
      is the simplest solution unless reinit tracking is done */
   vk->flags |= VK_FLAG_SHOULD_RESIZE;

#ifdef VULKAN_HDR_SWAPCHAIN
   /* Create HDR offscreen buffers now if HDR is already enabled.
    * Without this, the first frame after init renders the menu inside
    * the HDR render pass (A2B10G10R10) but uses pipelines compiled for
    * the SDR render pass (B8G8R8A8), causing a render pass format
    * mismatch. The end-of-frame resize handler will recreate these. */
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      vulkan_hdr_buffers_init(vk, vk->video_dims);
#endif

#ifdef VK_RECORD_HOST
   /* Only the threaded recording reader can return a host loan. */
   vk->readback.host_checked = !video->is_threaded;
#endif
   /* Not a frame yet, so the recording state is read here, on the
    * thread that writes it: video_thread_init() has not returned. */
#ifdef HAVE_RECORD_VULKAN
   if (!string_is_equal(settings->arrays.record_driver, "vulkan"))
#endif
      vulkan_init_readback(vk, settings->bools.video_gpu_record,
            recording_state_get_ptr()->enable);

   /* Driver resources now match the context's current swapchain. */
   vk->context->flags &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;
   vulkan_note_built(vk);
   vulkan_views_publish(vk);
#ifdef HAVE_VIDEO_WINDOWS
   vulkan_windows_take(vk);
#endif
#ifdef HAVE_PYROWAVE
   retro_atomic_store_release_int(&vk->pyrowave_format, (int)vk->context->swapchain_format);
#endif
   return vk;

error:
   vulkan_free(vk);
   return NULL;
}

/* Format and HDR changes require a full rebuild. Otherwise retain frame
 * resources, growing their capacity only when the image count exceeds it.
 * RETROARCH_VULKAN_REBUILD_ALL=1 forces a full rebuild for comparison. */
static void vulkan_check_swapchain(vk_t *vk)
{
   unsigned v;
   struct vulkan_filter_chain_swapchain_info filter_info;
   struct vulkan_filter_chain_swapchain_info preset_info, stock_info;
   static int rebuild_all = -1;

   if (rebuild_all < 0)
   {
      const char *env = getenv("RETROARCH_VULKAN_REBUILD_ALL");
      rebuild_all     = (env && env[0] == '1') ? 1 : 0;
   }

   vulkan_wait_own_submissions(vk);
   /* With what the last frames copied for a recording there, and to be
    * read yet */
   for (v = 0; v < RECORD_RING_SLOTS; v++)
      vk->readback.record[v].busy = false;
   /* Queue-idle permits retiring deferred storage; history leases survive
    * swapchain recreation and continue to own their images. */
   vulkan_deferred_textures_flush(vk);
   vulkan_deferred_cmds_flush(vk);

   if (     vk->context
         && vk->built
         && !rebuild_all
         && vk->built_format    == vk->context->swapchain_format
         && vk->built_hdr_flags == (vk->context->flags & VULKAN_BUILT_HDR_FLAGS))
   {
      bool count_changed = vk->num_swapchain_images
         != vk->context->num_swapchain_images;
      /* Keep compatible resources, including inactive frame slots. */
      vulkan_deinit_backbuffers(vk);
      vk->num_swapchain_images = vk->context->num_swapchain_images;
      if (vk->num_swapchain_images > vk->num_frame_resources)
      {
         vulkan_init_textures(vk);
         vulkan_init_frame_resources(vk, vk->num_frame_resources);
      }
      vulkan_init_framebuffers(vk);
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         vulkan_hdr_buffers_init(vk, vk->video_dims);
#endif
      if (count_changed)
         RARCH_DBG("[Vulkan] Swapchain image count changed: compatible"
               " resources are kept.\n");
      else
         RARCH_DBG("[Vulkan] Swapchain changed in size only: its framebuffers"
               " are made again, everything else is kept.\n");
      goto built;
   }

   RARCH_DBG("[Vulkan] Swapchain changed: everything built on it is made"
         " again.\n");
   /* Retired in the same order as vulkan_free(). */
   vulkan_deinit_command_buffers(vk);
   vulkan_deinit_descriptor_pool(vk);
   vulkan_deinit_pipelines(vk);
   vulkan_deinit_framebuffers(vk);
   vulkan_deinit_textures(vk);
   vulkan_deinit_buffers(vk);
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
      vulkan_deinit_hdr_readback_render_pass(vk);
#endif
   if (vk->context)
   {
      vulkan_views_compose_reset(vk);
      vk->num_swapchain_images = vk->context->num_swapchain_images;

      vulkan_init_render_pass(vk);
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT)
         vulkan_init_hdr_readback_render_pass(vk);
#endif
      vulkan_init_framebuffers(vk);
#ifdef VULKAN_HDR_SWAPCHAIN
      /* The swapchain's images have changed, and may have changed
       * size: the buffers the HDR frame draws through go with them. */
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         vulkan_hdr_buffers_init(vk, vk->video_dims);
#endif
      vulkan_init_pipelines(vk);
      vulkan_init_samplers(vk);
      vulkan_init_textures(vk);

      vulkan_init_frame_resources(vk, 0);
      vulkan_note_built(vk);
   }
built:
   if (vk->views.compose_output_dims != vk->context->swapchain_dims)
      vulkan_views_compose_reset(vk);
   vk->context->flags              &= ~VK_CTX_FLAG_INVALID_SWAPCHAIN;

   filter_info.vp                   = vk->video_vp;
   filter_info.format               = vk->context->swapchain_format;
   filter_info.render_pass          = vk->render_pass;
   filter_info.num_indices          = vk->context->num_swapchain_images;

#ifdef VULKAN_HDR_SWAPCHAIN
   /* When rendering through the SDR offscreen buffer, the filter chain's
    * final pass must use the SDR render pass to match the framebuffer format.
    * The default filter chain has spirv_hdr_frag built in and renders directly to
    * the swapchain â€” only custom shader chains need the SDR render pass.
    * Passthrough (direct to swapchain) when:
    *   scRGB mode: shader emits RGBA16F (scRGB)
    *   HDR10 mode: shader emits A2B10G10R10 (HDR10 PQ) or RGBA16F */
   if ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) && vk->filter_chain)
   {
      bool emits_hdr10 = vulkan_chain_emits_hdr10(vk, vk->filter_chain);
      bool emits_hdr16 = vulkan_chain_emits_hdr16(vk, vk->filter_chain);

      if (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
      {
         /* scRGB: passthrough only when shader writes scRGB (RGBA16F) */
         if (!emits_hdr16)
            filter_info.render_pass = vk->sdr_render_pass;
      }
      else
      {
         /* HDR10: passthrough when shader writes HDR10 PQ (A2B10G10R10 or RGBA16F) */
         if (!emits_hdr10 && !emits_hdr16)
            filter_info.render_pass = vk->sdr_render_pass;
      }
   }
#endif

   if (
       !vulkan_filter_chain_update_swapchain_info(
          (vk->filter_chain) ? vk->filter_chain : vk->filter_chain_default,
          &filter_info)
      )
      RARCH_ERR("[Vulkan] Failed to update filter chain info.\n");

   {
      struct vulkan_filter_chain_swapchain_info media_info = filter_info;
      unsigned i;
      media_info.render_pass = vk->render_pass;
      for (i = 0; i < 2; i++)
      {
         if (i)
         {
            media_info.render_pass = vk->sdr_render_pass;
            media_info.format = VK_FORMAT_R16G16B16A16_SFLOAT;
         }
         if (vk->media_shader_chain[i])
            vulkan_filter_chain_update_swapchain_info(vk->media_shader_chain[i],
                  &media_info);
         if (vk->media_planar_chain[i])
            vulkan_filter_chain_update_swapchain_info(vk->media_planar_chain[i], &media_info);
      }
   }

   /* View chains index per-image state by swapchain image. */
   filter_info.render_pass = vk->render_pass;
   preset_info             = filter_info;
   stock_info              = filter_info;
   vulkan_views_chain_target(vk, &preset_info, true);
   vulkan_views_chain_target(vk, &stock_info, false);
   for (v = 0; v < RETRO_VIDEO_VIEWS_MAX; v++)
   {
      if (vk->views.chains.preset[v])
      {
         vulkan_filter_chain_update_swapchain_info(
               (vulkan_filter_chain_t*)vk->views.chains.preset[v],
               &preset_info);
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.preset[v]);
         vulkan_views_warm_compose(vk, vk->views.chains.preset[v]);
      }
      if (vk->views.chains.stock[v])
      {
         vulkan_filter_chain_update_swapchain_info(
               (vulkan_filter_chain_t*)vk->views.chains.stock[v],
               &stock_info);
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.stock[v]);
         vulkan_views_warm_compose(vk, vk->views.chains.stock[v]);
      }
   }
   for (v = 0; v < RETRO_VIDEO_SCREENS_MAX; v++)
      if (vk->views.chains.image[v] && !vk->views.chains.image_gen[v])
      {
         vulkan_filter_chain_update_swapchain_info(
               (vulkan_filter_chain_t*)vk->views.chains.image[v],
               &preset_info);
         vulkan_views_hdr_semantics(vk,
               (vulkan_filter_chain_t*)vk->views.chains.image[v]);
         vulkan_views_warm_compose(vk, vk->views.chains.image[v]);
      }
   vulkan_views_own_retarget(vk, &stock_info);
#ifdef HAVE_OPENXR
   vulkan_xr_retarget(vk);
#endif

   /* A new swapchain can turn HDR output on or off. */
   vulkan_views_publish(vk);
}

static bool vulkan_recreate_context_swapchain(vk_t *vk)
{
   if (!vk->ctx_driver->set_resize)
      return false;

   /* set_resize is the context-owned recreation path. It replaces the
    * swapchain before returning, releasing any acquired image that cannot be
    * submitted safely by this frame. */
   vk->context->flags |= VK_CTX_FLAG_INVALID_SWAPCHAIN;
   if (!vk->ctx_driver->set_resize(vk->ctx_data,
            vk->context->swapchain_dims))
      return false;

   vulkan_check_swapchain(vk);
   return true;
}

static void vulkan_set_nonblock_state(void *data, bool state,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   vk_t *vk                    = (vk_t*)data;

   if (!vk)
      return;

   if (vk->ctx_driver->swap_interval)
   {
      int interval             = 0;
      if (!state && swap_interval)
         interval = swap_interval;
      if (adaptive_vsync_enabled && interval == 1)
         interval = -1;
#ifdef HAVE_OPENXR
      /* Kept for when the headset stops pacing. */
      vk->xr.window_interval = interval;
      if (vk->xr.paced)
         interval = 0;
#endif
      vk->ctx_driver->swap_interval(vk->ctx_data, interval);
   }

   /* Changing vsync might require recreating the swapchain,
    * which means new VkImages to render into. */
   if (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
      vulkan_check_swapchain(vk);
}

static bool vulkan_alive(void *data)
{
   bool ret             = false;
   bool quit            = false;
   bool resize          = false;
   vk_t *vk             = (vk_t*)data;
   unsigned temp_dims   = 0;

   if (!vk)
      return false;

   temp_dims  = vk->video_dims;

   vk->ctx_driver->check_window(vk->ctx_data,
            &quit, &resize, &temp_dims);

   if (quit)
      vk->flags |= VK_FLAG_QUITTING;
   else if (resize)
      vk->flags |= VK_FLAG_SHOULD_RESIZE;

   ret = (!(vk->flags & VK_FLAG_QUITTING));

   if (VIDEO_SCALE_W(temp_dims) != 0 && VIDEO_SCALE_H(temp_dims) != 0)
   {
      video_driver_set_output_dims(temp_dims);
      vk->video_dims   = temp_dims;
   }

   return ret;
}

static bool vulkan_suppress_screensaver(void *data, bool enable)
{
   bool enabled = enable;
   vk_t *vk     = (vk_t*)data;

   if (vk->ctx_data && vk->ctx_driver->suppress_screensaver)
      return vk->ctx_driver->suppress_screensaver(vk->ctx_data, enabled);
   return false;
}

/* ---- Deferred (per-frame) shader loading for Vulkan ---- */

/* A pass's pipeline is built by a task of its own, several at once,
 * after the step that prepared the pass; deferred->builds counts them,
 * and the chain is not freed or finalized while any is left. */
typedef struct vulkan_deferred_state
{
   vulkan_filter_chain_t *new_chain;
   vulkan_filter_chain_t *old_chain;
   enum glslang_filter_chain_filter filter;
   retro_atomic_int_t     failed;   /* a pass failed: the load ends */
   /* a screen load's, as begun */
   struct vulkan_filter_chain_swapchain_info target;
   bool image;   /* for an image screen */
   bool xr;      /* for the headset */
} vulkan_deferred_state_t;

struct vulkan_build_task
{
   shader_load_deferred_t  *deferred;
   vulkan_deferred_state_t *ds;
   unsigned                 pass;
   vulkan_filter_chain_t   *chain;
};

static void vulkan_build_task_handler(retro_task_t *task)
{
   struct vulkan_build_task *b = (struct vulkan_build_task*)task->state;
   if (!vulkan_filter_chain_build_pipeline(b->chain, b->pass))
   {
      RARCH_ERR("[Vulkan] Deferred: failed to build pass %u.\n", b->pass);
      retro_atomic_store_release_int(&b->ds->failed, 1);
   }
   /* the last access to the state: the step may free it once this lands */
   retro_atomic_fetch_add_int(&b->deferred->builds, -1);
   free(b);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Pass @pass's pipeline built beside the frame and the other passes
 * when the task queue runs on threads; here and now otherwise. */
static void vulkan_deferred_build(shader_load_deferred_t *deferred,
      vulkan_deferred_state_t *ds, unsigned pass)
{
   struct vulkan_build_task *b;
   retro_task_t *task;
   vulkan_filter_chain_t *chain = ds->new_chain;

   if (     task_queue_is_threaded()
         && (b = (struct vulkan_build_task*)malloc(sizeof(*b))))
   {
      if ((task = task_init()))
      {
         b->deferred   = deferred;
         b->ds         = ds;
         b->pass       = pass;
         b->chain      = chain;
         retro_atomic_fetch_add_int(&deferred->builds, 1);
         task->handler = vulkan_build_task_handler;
         task->state   = b;
         task->flags  |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL;
         if (task_queue_push(task))
            return;
         /* refused: the task is still ours, and the build is too */
         retro_atomic_fetch_add_int(&deferred->builds, -1);
         free(task);
      }
      free(b);
   }
   if (!vulkan_filter_chain_build_pipeline(chain, pass))
   {
      RARCH_ERR("[Vulkan] Deferred: failed to build pass %u.\n", pass);
      retro_atomic_store_release_int(&ds->failed, 1);
   }
}

/* Screen load @deferred's chain from its lent preset, made as the views'
 * preset chains are, or for the oldest want an image screen's, reading
 * the picture whole, or the headset's, reading its copy or picture
 * whole in its format; its passes that set no filter sample as that
 * want does */
static vulkan_filter_chain_t *vulkan_views_own_create(vk_t *vk,
      shader_load_deferred_t *deferred,
      enum glslang_filter_chain_filter *filter,
      struct vulkan_filter_chain_swapchain_info *target, bool *image,
      bool *xr)
{
   struct vulkan_filter_chain_create_info info;
   unsigned bit = 1u << deferred->screen_slot;
   bool nearest = (vk->views.own.want_known & bit)
      ? (vk->views.own.want_nearest & bit) != 0
      : !vk->video.smooth;
   *image  = (vk->views.own.want_known & vk->views.own.want_image & bit)
      != 0;
   *xr     = false;
   *filter = nearest
      ? GLSLANG_FILTER_CHAIN_NEAREST
      : GLSLANG_FILTER_CHAIN_LINEAR;
   vulkan_views_chain_info(vk, &info);
   info.frame_rect = !*image;
   vulkan_views_chain_target(vk, &info.swapchain, false);
#ifdef HAVE_OPENXR
   if (vk->views.own.want_known & vk->views.own.want_xr & bit)
   {
      *xr = true;
      vulkan_xr_chain_info(vk, &info);
#ifdef HAVE_TEMPORAL_UPSCALER
      info.frame_rect = !*image && vk->ngx;
#endif
   }
#endif
   *target         = info.swapchain;
   return vulkan_filter_chain_create_deferred_lent(&info, deferred->lent,
         *filter, &deferred->total_passes);
}

/* Whether @made, the target a screen load's chain was begun for, is not
 * the stock target now, or with @xr the headset's: a new swapchain or
 * pick came during the load */
static bool vulkan_views_own_moved(vk_t *vk,
      const struct vulkan_filter_chain_swapchain_info *made, bool xr)
{
   struct vulkan_filter_chain_swapchain_info now;
   vulkan_views_chain_target(vk, &now, false);
#ifdef HAVE_OPENXR
   if (xr)
   {
      struct vulkan_filter_chain_create_info info;
      vulkan_xr_chain_info(vk, &info);
      now = info.swapchain;
   }
#else
   (void)xr;
#endif
   return now.render_pass != made->render_pass
       || now.format      != made->format
       || vk->context->num_swapchain_images != made->num_indices;
}

/* Screen load @deferred's last step: its chain waits for the views
 * that want it, or the generation failed */
static void vulkan_views_own_finalize(vk_t *vk,
      shader_load_deferred_t *deferred, vulkan_deferred_state_t *ds)
{
   unsigned slot = deferred->screen_slot;
   int gen       = deferred->screen_gen;
   /* Unanswered, the views want it again */
   if (     !retro_atomic_load_acquire_int(&ds->failed)
         && vulkan_views_own_moved(vk, &ds->target, ds->xr))
   {
      vulkan_filter_chain_free_retired(ds->new_chain);
      deferred->state = SHADER_LOAD_DONE;
      return;
   }
   if (     retro_atomic_load_acquire_int(&ds->failed)
         || vk->views.own.pending_count >= VIDEO_VIEWS_OWN_PENDING
         || !vulkan_filter_chain_finalize(ds->new_chain)
         || vulkan_views_own_writes_hdr(vk, ds->new_chain))
   {
      /* never drawn: nothing to wait for */
      vulkan_vv_own_load_failed(vk, &vk->views.own, ds->new_chain, slot,
            gen);
      deferred->state = SHADER_LOAD_FAILED;
      return;
   }
   /* The headset's draw SDR, as its other chains */
   if (!ds->xr)
      vulkan_views_hdr_semantics(vk, ds->new_chain);
   vulkan_views_warm_compose(vk, ds->new_chain);
   vulkan_vv_own_load_built(&vk->views.own, ds->new_chain, slot, gen,
         ds->filter == GLSLANG_FILTER_CHAIN_NEAREST, ds->image, ds->xr);
   deferred->state = SHADER_LOAD_DONE;
}

static bool vulkan_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
   vk_t *vk = (vk_t *)data;
   vulkan_deferred_state_t *ds;
   struct vulkan_filter_chain_create_info info;

   if (!vk || !vk->context)
      return false;

   /* Only Slang supported */
   if (deferred->type != RARCH_SHADER_SLANG)
      return false;

   ds = (vulkan_deferred_state_t*)calloc(1, sizeof(*ds));
   if (!ds)
      return false;
   retro_atomic_int_init(&ds->failed, 0);

   if (deferred->lent)
      ds->new_chain = vulkan_views_own_create(vk, deferred, &ds->filter,
            &ds->target, &ds->image, &ds->xr);
   else
   {
      ds->old_chain = vk->filter_chain;
      ds->filter    = vk->video.smooth
         ? GLSLANG_FILTER_CHAIN_LINEAR
         : GLSLANG_FILTER_CHAIN_NEAREST;

      vulkan_filter_chain_info_init(vk, &info);
#ifdef VULKAN_HDR_SWAPCHAIN
      info.hdr_enabled = vk->hdr_mode_latched > 0;
#endif

      ds->new_chain = vulkan_filter_chain_create_deferred(
            &info, deferred->preset_path, ds->filter,
            &deferred->total_passes);
   }

   if (!ds->new_chain)
   {
      RARCH_ERR("[Vulkan] Deferred: failed to create chain for \"%s\".\n",
            deferred->preset_path);
      free(ds);
      return false;
   }

   if (!vulkan_shader_hdr_compatible(vk, ds->new_chain))
   {
      RARCH_ERR("[Vulkan] Shader HDR encoding requires a matching output.\n");
      if (deferred->lent)
         vulkan_filter_chain_free_retired(ds->new_chain);
      else
         vulkan_filter_chain_free(ds->new_chain);
      free(ds);
      return false;
   }

   RARCH_LOG("[Vulkan] Deferred: prepared %u passes for \"%s\".\n",
         deferred->total_passes, deferred->preset_path);

   /* A pass is modules, a pipeline, a framebuffer and descriptors, all
    * made at device level; the chain goes on screen in the finalizing
    * step.  So the passes may be built on the task thread. */
   deferred->step_any_thread = true;
   deferred->driver_data     = ds;
   return true;
}

static bool vulkan_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
   vk_t *vk                    = (vk_t *)data;
   vulkan_deferred_state_t *ds =
      (vulkan_deferred_state_t*)deferred->driver_data;
   unsigned pass               = deferred->current_pass;

   if (!vk || !ds)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }

   if (pass < deferred->total_passes)
   {
      RARCH_LOG("[Vulkan] Deferred: compiling pass %u/%u...\n",
            pass + 1, deferred->total_passes);

      if (     retro_atomic_load_acquire_int(&ds->failed)
            || !vulkan_filter_chain_prepare_pass(
               ds->new_chain, pass, ds->filter))
      {
         if (!retro_atomic_load_acquire_int(&ds->failed))
            RARCH_ERR("[Vulkan] Deferred: failed to compile pass %u.\n", pass);
         /* the pipelines in flight build into the chain: the step that
          * finalizes frees it once they are in */
         retro_atomic_store_release_int(&ds->failed, 1);
         deferred->current_pass = deferred->total_passes;
         return true;
      }
      vulkan_deferred_build(deferred, ds, pass);
      /* A screen preset's LUT files are read here, not in its finalize
       * on the video thread */
      if (     deferred->lent
            && pass + 1 == deferred->total_passes
            && !vulkan_filter_chain_read_luts(ds->new_chain))
         retro_atomic_store_release_int(&ds->failed, 1);

      deferred->current_pass++;
      return true; /* more work */
   }

   /* Check for cancellation (the cancel waited for the builds) */
   if (deferred->state != SHADER_LOAD_COMPILING)
   {
      RARCH_LOG("[Vulkan] Deferred: cancelled, cleaning up.\n");
      if (deferred->lent)
         vulkan_filter_chain_free_retired(ds->new_chain);
      else
      {
         vulkan_filter_chain_free(ds->new_chain);
         vk->filter_chain = ds->old_chain;
      }
      deferred->state  = SHADER_LOAD_FAILED;
      goto cleanup;
   }

   /* Pipelines still building: the chain goes live once they are in */
   if (retro_atomic_load_acquire_int(&deferred->builds))
      return true;
   if (deferred->lent)
   {
      vulkan_views_own_finalize(vk, deferred, ds);
      goto cleanup;
   }
   if (retro_atomic_load_acquire_int(&ds->failed))
   {
      vulkan_filter_chain_free(ds->new_chain);
      /* the old chain never left vk->filter_chain */
      deferred->state  = SHADER_LOAD_FAILED;
      goto cleanup;
   }

   /* All passes compiled â€” finalize */
   RARCH_LOG("[Vulkan] Deferred: finalizing chain...\n");

   if (vulkan_filter_chain_finalize(ds->new_chain))
   {
      if (ds->old_chain)
         vulkan_filter_chain_free(ds->old_chain);

      vk->filter_chain = ds->new_chain;
      deferred->state  = SHADER_LOAD_DONE;

#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      {
         settings_t *settings = config_get_ptr();
         bool emits_hdr10 = vulkan_chain_emits_hdr10(vk, vk->filter_chain);
         bool emits_hdr16 = vulkan_chain_emits_hdr16(vk, vk->filter_chain);
         unsigned hdr_mode = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;

         vulkan_filter_chain_set_paper_white_nits(
               vk->filter_chain,
               vk->hdr.ubo_values.paper_white_nits);
         vulkan_filter_chain_set_expand_gamut(
               vk->filter_chain,
               settings->uints.video_hdr_expand_gamut);
         vulkan_filter_chain_set_scanlines(
               vk->filter_chain,
               settings->bools.video_hdr_scanlines ? 1.0f : 0.0f);
         vulkan_filter_chain_set_subpixel_layout(
               vk->filter_chain,
               settings->uints.video_hdr_subpixel_layout);

         if (hdr_mode == 2)
         {
            vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
            vulkan_set_hdr10(vk, vk->filter_chain, false);

            if (!emits_hdr16 && !emits_hdr10)
            {
               struct vulkan_filter_chain_swapchain_info sdr_swapchain;
               sdr_swapchain.vp          = vk->video_vp;
               sdr_swapchain.format      = vk->context->swapchain_format;
               sdr_swapchain.render_pass = vk->sdr_render_pass;
               sdr_swapchain.num_indices = vk->context->num_swapchain_images;
               vulkan_filter_chain_update_swapchain_info(
                     vk->filter_chain, &sdr_swapchain);
            }
            else if (emits_hdr10)
            {
               struct vulkan_filter_chain_swapchain_info sdr_swapchain;
               sdr_swapchain.vp          = vk->video_vp;
               sdr_swapchain.format      = vk->context->swapchain_format;
               sdr_swapchain.render_pass = vk->sdr_render_pass;
               sdr_swapchain.num_indices = vk->context->num_swapchain_images;
               vulkan_filter_chain_update_swapchain_info(
                     vk->filter_chain, &sdr_swapchain);
            }
            vk->flags |= VK_FLAG_SHOULD_RESIZE;
         }
         else /* hdr_mode == 1, HDR10 */
         {
            if (emits_hdr10 || emits_hdr16)
            {
               vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, false);
               vulkan_set_hdr10(vk, vk->filter_chain, false);
            }
            else
            {
               vulkan_set_hdr_inverse_tonemap(vk, vk->filter_chain, true);
               vulkan_set_hdr10(vk, vk->filter_chain, true);
               {
                  struct vulkan_filter_chain_swapchain_info sdr_swapchain;
                  sdr_swapchain.vp          = vk->video_vp;
                  sdr_swapchain.format      = vk->context->swapchain_format;
                  sdr_swapchain.render_pass = vk->sdr_render_pass;
                  sdr_swapchain.num_indices = vk->context->num_swapchain_images;
                  vulkan_filter_chain_update_swapchain_info(
                        vk->filter_chain, &sdr_swapchain);
               }
            }
            vk->flags |= VK_FLAG_SHOULD_RESIZE;
         }
      }
#endif /* VULKAN_HDR_SWAPCHAIN */

      vulkan_views_set_preset(vk, deferred->preset_path);

      RARCH_LOG("[Vulkan] Deferred: shader loaded successfully.\n");
   }
   else
   {
      RARCH_ERR("[Vulkan] Deferred: finalize failed.\n");
      vulkan_filter_chain_free(ds->new_chain);
      vk->filter_chain = ds->old_chain;
      deferred->state  = SHADER_LOAD_FAILED;
   }

cleanup:
   free(ds);
   deferred->driver_data = NULL;
   return false; /* no more work */
}

static bool vulkan_set_shader(void *data,
      enum rarch_shader_type type, const char *path)
{
   vk_t *vk = (vk_t*)data;
   vulkan_filter_chain_t *old;
   bool ok  = true;
   if (!vk)
      return false;

   /* The outgoing chain lives until the new one is built, so the
    * stages both name are taken from it instead of compiled again. */
   old              = (vulkan_filter_chain_t*)vk->filter_chain;
   vk->filter_chain = NULL;
   vulkan_views_set_preset(vk, NULL);

   if (path && *path && type != RARCH_SHADER_SLANG)
   {
      RARCH_WARN("[Vulkan] Only Slang shaders are supported. Falling back to stock.\n");
      path = NULL;
   }

   if (!path || !*path)
      vulkan_init_default_filter_chain(vk);
   else if (!vulkan_init_filter_chain_preset(vk, path))
   {
      RARCH_ERR("[Vulkan] Failed to create filter chain: \"%s\". Falling back to stock.\n", path);
      vulkan_init_default_filter_chain(vk);
      ok = false;
   }

   if (old)
      vulkan_filter_chain_free(old);
   return ok;
}

static void vulkan_set_projection(vk_t *vk, bool allow_rotate)
{
   float tx = vk->translate_x;
   float ty = vk->translate_y;

   /* Most viewports do not extend beyond the drawable. */
   if (tx != 0.0f)
      tx /= (float)VIDEO_SCALE_W(vk->vp.dims);
   if (ty != 0.0f)
      ty /= (float)VIDEO_SCALE_H(vk->vp.dims);

   /* Negative offsets also apply to the unrotated menu. */
   vk->mvp_menu.data[12] = tx - 1.0f;
   vk->mvp_menu.data[13] = ty - 1.0f;
   if (!allow_rotate)
      vk->mvp = vk->mvp_menu;
   else
      video_mvp_affine(vk->mvp.data, vk->mvp_no_rot.data,
            vk->rotation_cos, -vk->rotation_sin,
            vk->rotation_sin, vk->rotation_cos, tx, ty, 0);
}

static void vulkan_set_rotation(void *data, unsigned rotation)
{
   vk_t *vk = (vk_t*)data;
   float radians;

   if (!vk)
      return;

   /* Viewport changes reuse the same rotation, including after a
    * temporary unrotated menu projection. */
   vk->rotation_raw = rotation;
   radians = M_PI * (270 * rotation) / 180.0f;
   vk->rotation_cos = cosf(radians);
   vk->rotation_sin = sinf(radians);
   vulkan_set_projection(vk, true);
}

static void vulkan_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   vk_t *vk               = (vk_t*)data;
   if (     vk->ctx_driver->set_video_mode
         && vk->ctx_driver->set_video_mode(vk->ctx_data,
               dims, fullscreen))
   {
      if (fullscreen)
         vk->flags |=  VK_FLAG_FULLSCREEN;
      else
         vk->flags &= ~VK_FLAG_FULLSCREEN;

      /* The window may have just changed size under the driver - a
       * fullscreen toggle done in place restyles it here and now. The
       * driver hears of a new size from the window check in
       * vulkan_alive(), and with threaded video that runs after a
       * frame, not before one: the frame that follows this call was
       * drawn before the driver knew, at the old size, and its
       * present was refused. So the window is looked at now. A new
       * size is then waiting when that frame starts, and the frame is
       * drawn to it (vulkan_apply_pending_resize()). */
      vulkan_alive(vk);
   }
   else
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}

static void vulkan_set_viewport(void *data, unsigned dims,
      bool force_full, bool allow_rotate)
{
   vk_t *vk                  = (vk_t*)data;

   vk->vp.full_dims   = dims;
   video_driver_update_viewport(&vk->vp, force_full,
         (vk->flags & VK_FLAG_KEEP_ASPECT) ? true : false, true);

   if (VIDEO_POS_X(vk->vp.pos) < 0)
   {
      vk->translate_x = (float)VIDEO_POS_X(vk->vp.pos) * 2;
      VIDEO_POS_PUT_X(vk->vp.pos, 0.0);
   }
   else
      vk->translate_x = 0.0;

   if (VIDEO_POS_Y(vk->vp.pos) < 0)
   {
      vk->translate_y = (float)VIDEO_POS_Y(vk->vp.pos) * 2;
      VIDEO_POS_PUT_Y(vk->vp.pos, 0.0);
   }
   else
      vk->translate_y = 0.0;

   vulkan_set_projection(vk, allow_rotate);

   /* Set last backbuffer viewport. */
   if (!force_full)
   {
      vk->out_vp_dims   = vk->vp.dims;
   }

   vk->video_vp.x        = (float)VIDEO_POS_X(vk->vp.pos);
   vk->video_vp.y        = (float)VIDEO_POS_Y(vk->vp.pos);
   vk->video_vp.width    = (float)VIDEO_SCALE_W(vk->vp.dims);
   vk->video_vp.height   = (float)VIDEO_SCALE_H(vk->vp.dims);
   vk->video_vp.minDepth = 0.0f;
   vk->video_vp.maxDepth = 1.0f;
   vk->vk_vp             = vk->video_vp;

   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
}

/* A recording's own, which nothing is writing or reading. A screenshot
 * keeps the staging buffer it was given until its read is done. */
static bool vulkan_readback_reusable(const struct vk_texture *staging,
      unsigned dims, VkFormat format, bool record)
{
   return record
      && staging->memory && staging->buffer && !staging->mapped
      && staging->dims == dims && staging->format == format;
}

/* Into the recording's next slot with @record, else the frame's own */
static void vulkan_readback(vk_t *vk, struct vk_image *readback_image,
      bool record)
{
   VkBufferImageCopy region;
   struct vk_texture *staging;
   struct video_viewport vp;
   VkMemoryBarrier barrier;
   int slot = 0;

   if (record)
   {
      unsigned i;
      unsigned busy = 0;
      unsigned made = 0;
#ifdef VK_RECORD_HOST
      /* Probe before the first transfer so it needs no warm-up copy. */
      if (!vk->readback.host_checked)
         vulkan_record_host_probe(vk);
#endif
      for (i = 0; i < RECORD_RING_SLOTS; i++)
      {
#ifdef VK_RECORD_HOST
         struct vk_record_host *host = vk->readback.record[i].host;
         if (host && retro_atomic_load_acquire_int(&host->refs) != 1)
         {
            busy |= 1u << i;
            continue;
         }
#endif
         if (!vulkan_record_there(vk, i, false))
            busy |= 1u << i;
         if (vk->readback.record[i].staging.memory)
            made |= 1u << i;
      }
      if ((slot = record_ring_slot(&vk->readback.ring, busy, made)) < 0)
         return;
      staging = &vk->readback.record[slot].staging;
   }
   else
      staging = &vk->readback.staging[vk->context->current_frame_index];

   vp.pos                                 = VIDEO_POS_PACK(0, 0);
   vp.dims                                = 0;
   vp.full_dims                           = 0;

   vulkan_viewport_info(vk, &vp);

   region.bufferOffset                    = 0;
   /* The staging buffer is allocated at vk->vp.width x vk->vp.height and
    * is walked on the host side (vulkan_read_viewport /
    * vulkan_read_viewport_hdr / the recording scalers) with a row pitch of
    * staging->stride, i.e. vk->vp.width texels.  imageExtent below may be
    * clamped to *less* than that - by translate_x/y for a negative viewport
    * origin, or against the swapchain dimensions - and a bufferRowLength of
    * 0 means "tightly packed at imageExtent.width", which would make the GPU
    * write rows at a narrower pitch than the host reads them at.  The result
    * is a constant per-row shear of (vp.width - imageExtent.width) pixels
    * across the whole screenshot.  State the destination pitch explicitly so
    * the two sides agree no matter how the extent is clamped. */
   region.bufferRowLength                 = VIDEO_SCALE_W(vk->vp.dims);
   region.bufferImageHeight               = VIDEO_SCALE_H(vk->vp.dims);
   region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.mipLevel       = 0;
   region.imageSubresource.baseArrayLayer = 0;
   region.imageSubresource.layerCount     = 1;
   region.imageOffset.x                   = VIDEO_POS_X(vp.pos);
   region.imageOffset.y                   = VIDEO_POS_Y(vp.pos);
   region.imageOffset.z                   = 0;

   /* Clamp readback extent so imageOffset + imageExtent does not
    * exceed the source image dimensions.  translate_x/y can be
    * negative when the viewport had a negative origin, which would
    * otherwise produce an invalid (or wrapped-to-huge) extent.
    * VUID-VkBufferImageCopy-imageOffset-00197 */
   {
      int rw      = (int)(VIDEO_SCALE_W(vp.dims)  + vk->translate_x);
      int rh      = (int)(VIDEO_SCALE_H(vp.dims) + vk->translate_y);
      unsigned sw = VIDEO_SCALE_W(vk->context->swapchain_dims);
      unsigned sh = VIDEO_SCALE_H(vk->context->swapchain_dims);
      if (rw < 1)
         rw = (int)VIDEO_SCALE_W(vp.dims);
      if (rh < 1)
         rh = (int)VIDEO_SCALE_H(vp.dims);
      if (VIDEO_POS_X(vp.pos) + (unsigned)rw > sw)
         rw = (int)(sw - VIDEO_POS_X(vp.pos));
      if (VIDEO_POS_Y(vp.pos) + (unsigned)rh > sh)
         rh = (int)(sh - VIDEO_POS_Y(vp.pos));
      if (rw < 1)
         rw = 1;
      if (rh < 1)
         rh = 1;
      region.imageExtent.width            = (unsigned)rw;
      region.imageExtent.height           = (unsigned)rh;
   }
   region.imageExtent.depth               = 1;

   if (!record)
      vk->readback.copied_dims            = VIDEO_SCALE_PACK(
            region.imageExtent.width, region.imageExtent.height);

   {
      /* The staging buffer is a raw byte copy of the source image, so its
       * texel size MUST match the source. For an ordinary (SDR / HDR10)
       * read-back the source is 4 bytes/pixel and B8G8R8A8 is fine, but an
       * HDR scRGB read-back copies the R16G16B16A16_SFLOAT backbuffer (8
       * bytes/pixel) - using a 4-byte format there under-allocates the
       * buffer and both the GPU copy and the CPU read overrun it. Use the
       * swapchain format for HDR read-back so the sizes agree. */
      VkFormat staging_format = VK_FORMAT_B8G8R8A8_UNORM;
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->flags & VK_FLAG_READBACK_HDR)
         staging_format = vk->context->swapchain_format;
#endif
#ifdef VK_RECORD_HOST
      if (record)
      {
         bool reusable = vulkan_readback_reusable(staging, vk->vp.dims,
               staging_format, true);
         bool want_host = vk->readback.host_alignment
            && staging_format == VK_FORMAT_B8G8R8A8_UNORM
            && vk->context->swapchain_format == VK_FORMAT_B8G8R8A8_UNORM;
         if (vk->readback.record[slot].host && !reusable)
            vulkan_record_destroy_slot(vk, slot);
         if (want_host && !vk->readback.record[slot].host)
         {
            if (staging->memory)
               vulkan_record_destroy_slot(vk, slot);
            if (!vulkan_record_host_create(vk, slot))
               vk->readback.host_alignment = 0;
         }
      }
#endif
      if (!vulkan_readback_reusable(staging, vk->vp.dims, staging_format, record))
         *staging = vulkan_create_texture(vk,
               staging->memory != VK_NULL_HANDLE ? staging : NULL,
               VIDEO_SCALE_W(vk->vp.dims), VIDEO_SCALE_H(vk->vp.dims),
               staging_format, NULL, NULL, VULKAN_TEXTURE_READBACK);
   }

   if (!staging->memory || !staging->buffer)
      return;
   if (record)
   {
      VkFormat format = vk->context->swapchain_format;
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         format = VK_FORMAT_B8G8R8A8_UNORM;
#endif
      vk->readback.record[slot].dims   = VIDEO_SCALE_PACK(
            region.imageExtent.width, region.imageExtent.height);
      vk->readback.record[slot].format = format;
      vk->readback.record[slot].frame  = vk->context->current_frame_index;
      vk->readback.record[slot].busy   = true;
      record_ring_shown(&vk->readback.ring, slot);
   }

   vkCmdCopyImageToBuffer(vk->cmd, readback_image->image,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         staging->buffer,
         1, &region);

   /* Make the data visible to host. */
   barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   barrier.pNext         = NULL;
   barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   vkCmdPipelineBarrier(vk->cmd,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_HOST_BIT, 0,
         1, &barrier, 0, NULL, 0, NULL);
}

static void vulkan_init_render_target(struct vk_image* image,
      unsigned dims, VkFormat format,
      VkRenderPass render_pass, vulkan_context_t* ctx);
static void vulkan_destroy_hdr_buffer(VkDevice device, struct vk_image *img);

/* Two whole-image layout transitions recorded with one barrier call.
 * The stage masks are the union of what the two transitions would use
 * apart; callers pair only transitions that sit back to back with no
 * work between them, where execution dependencies already cover every
 * earlier command in those stages, so the union waits on nothing the
 * two separate calls did not. */
static void vulkan_image_layout_transition_pair(VkCommandBuffer cmd,
      VkImage img0, VkImageLayout old0, VkImageLayout new0,
      VkAccessFlags src_access0, VkAccessFlags dst_access0,
      VkImage img1, VkImageLayout old1, VkImageLayout new1,
      VkAccessFlags src_access1, VkAccessFlags dst_access1,
      VkPipelineStageFlags src_stages, VkPipelineStageFlags dst_stages)
{
   VkImageMemoryBarrier barriers[2];
   int i;

   for (i = 0; i < 2; i++)
   {
      barriers[i].sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      barriers[i].pNext                           = NULL;
      barriers[i].srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
      barriers[i].dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
      barriers[i].subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      barriers[i].subresourceRange.baseMipLevel   = 0;
      barriers[i].subresourceRange.levelCount     = VK_REMAINING_MIP_LEVELS;
      barriers[i].subresourceRange.baseArrayLayer = 0;
      barriers[i].subresourceRange.layerCount     = VK_REMAINING_ARRAY_LAYERS;
   }
   barriers[0].image         = img0;
   barriers[0].oldLayout     = old0;
   barriers[0].newLayout     = new0;
   barriers[0].srcAccessMask = src_access0;
   barriers[0].dstAccessMask = dst_access0;
   barriers[1].image         = img1;
   barriers[1].oldLayout     = old1;
   barriers[1].newLayout     = new1;
   barriers[1].srcAccessMask = src_access1;
   barriers[1].dstAccessMask = dst_access1;

   vkCmdPipelineBarrier(cmd, src_stages, dst_stages,
         0, 0, NULL, 0, NULL, 2, barriers);
}

static void vulkan_retained_free(vk_t *vk)
{
   if (vk->retained.image != VK_NULL_HANDLE)
      vulkan_destroy_hdr_buffer(vk->context->device, &vk->retained);
   memset(&vk->retained, 0, sizeof(vk->retained));
   vk->retained_dims   = 0;
}

/* Records, into the frame's command buffer, a copy of the backbuffer
 * (already in PRESENT_SRC_KHR) into the retained image, and leaves both
 * where the rest of the frame expects them. The retained image is
 * (re)created to match the swapchain when it does not. */
static void vulkan_retain_backbuffer(vk_t *vk, struct vk_image *backbuffer)
{
   VkImageCopy region;
   unsigned width           = VIDEO_SCALE_W(vk->context->swapchain_dims);
   unsigned height          = VIDEO_SCALE_H(vk->context->swapchain_dims);
   VkImageLayout old_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

   if (     vk->retained.image == VK_NULL_HANDLE
         || vk->retained_dims   != vk->context->swapchain_dims)
   {
      vulkan_retained_free(vk);
      vulkan_init_render_target(&vk->retained, vk->context->swapchain_dims,
            vk->context->swapchain_format, vk->render_pass, vk->context);
      if (vk->retained.image == VK_NULL_HANDLE)
         return;
      vk->retained_dims   = vk->context->swapchain_dims;
      old_layout          = VK_IMAGE_LAYOUT_UNDEFINED;
   }

   vulkan_image_layout_transition_pair(vk->cmd,
         backbuffer->image,
         vulkan_swapchain_layout(vk->context), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_ACCESS_MEMORY_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         vk->retained.image,
         old_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);

   region.srcSubresource.mipLevel       = 0;
   region.srcSubresource.baseArrayLayer = 0;
   region.srcOffset.x                   = 0;
   region.srcOffset.y                   = 0;
   region.srcOffset.z                   = 0;
   region.dstSubresource.mipLevel       = 0;
   region.dstSubresource.baseArrayLayer = 0;
   region.dstOffset.x                   = 0;
   region.dstOffset.y                   = 0;
   region.dstOffset.z                   = 0;
   region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.layerCount     = 1;
   region.dstSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.dstSubresource.layerCount     = 1;
   region.extent.width                  = width;
   region.extent.height                 = height;
   region.extent.depth                  = 1;
   vkCmdCopyImage(vk->cmd,
         backbuffer->image,  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         vk->retained.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         1, &region);

   vulkan_image_layout_transition_pair(vk->cmd,
         vk->retained.image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         backbuffer->image,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vulkan_swapchain_layout(vk->context),
         VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_MEMORY_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
}

/* One swap of the retained image: copy it into the swapchain image
 * acquired by the previous swap_buffers() and present. Same submit shape
 * as vulkan_inject_black_frame(), with the copy where the clear is. */
/* Before slot @slot's frame texture is written from the CPU: waits out
 * the redraw that sampled it from another slot, when that submission
 * is still the other slot's last. The frame's own slot was waited by
 * the acquire that handed it over; a redraw of it sits on a later one. */
static void vulkan_frame_texture_settle(vk_t *vk, unsigned slot)
{
   struct vk_per_frame *pf = &vk->swapchain[slot];
   unsigned reader         = pf->texture_reader;
   if (!reader)
      return;
   pf->texture_reader      = 0;
   reader--;
   if (     vk->swapchain[reader].texture_read == slot + 1
         && vk->context->swapchain_fences_signalled[reader]
         && vk->context->swapchain_fences[reader] != VK_NULL_HANDLE)
      vkWaitForFences(vk->context->device, 1,
            &vk->context->swapchain_fences[reader], VK_TRUE, UINT64_MAX);
}

/* A frame whose GPU work is still pending is not presented while the
 * queue lock is held.
 *
 * vkQueuePresentKHR runs under queue_lock, and on some drivers it does
 * not return until the image it presents has finished rendering - the
 * NVIDIA exclusive-fullscreen path spins inside the call until then.
 * That is fine while this thread is the only one submitting: the work
 * is on the queue and completes. Under the video thread wrapper a
 * hardware core submits from the main thread through lock_queue, and
 * its work is not all on the queue when this frame's is: Granite-style
 * renderers flush per queue, so the graphics batch ahead of this frame
 * can wait on a compute or transfer batch the core has not submitted
 * yet. The present then waits, holding the lock, for a submission that
 * is blocked on the lock, and the whole frontend stops with the core
 * parked in lock_queue.
 *
 * So for a hardware core under the wrapper the frame's fence is waited
 * out first, with the lock free: the core submits, the queue drains,
 * the fence signals, and the present under the lock has nothing left
 * to wait for. A software core, or a hardware core presenting on its
 * own thread, has no other submitter to wait on and keeps the
 * asynchronous present; those paths are exactly as they were. */
static void vulkan_await_frame_before_present(vk_t *vk, unsigned frame_index)
{
   if (     (
               (   (vk->flags & VK_FLAG_HW_ENABLE)
                && video_driver_thread_wrapper_active()))
         && vk->context->swapchain_fences_signalled[frame_index]
         && vk->context->swapchain_fences[frame_index] != VK_NULL_HANDLE)

      vkWaitForFences(vk->context->device, 1,
            &vk->context->swapchain_fences[frame_index], true, UINT64_MAX);
}

static bool vulkan_present_retained_once(vk_t *vk)
{
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkSubmitInfo submit_info;
   VkCommandBufferBeginInfo begin_info;
   VkImageCopy region;
   unsigned frame_index;
   unsigned swapchain_index;
   struct vk_per_frame *chain;
   struct vk_image *backbuffer;

   if (     !(vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         || (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
         || vk->retained.image  == VK_NULL_HANDLE
         || vk->retained_dims   != vk->context->swapchain_dims)
      return false;

   frame_index                         = vk->context->current_frame_index;
   swapchain_index                     = vk->context->current_swapchain_index;
   chain                               = &vk->swapchain[frame_index];
   backbuffer                          = &vk->backbuffers[swapchain_index];
   if (backbuffer->image == VK_NULL_HANDLE)
      return false;

   vk->chain                           = chain;
   chain->texture_read                 = 0;
   vk->cmd                             = chain->cmd;

   begin_info.sType                    = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext                    = NULL;
   begin_info.flags                    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo         = NULL;
   vkResetCommandBuffer(vk->cmd, 0);
   vkBeginCommandBuffer(vk->cmd, &begin_info);

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);

   region.srcSubresource.mipLevel       = 0;
   region.srcSubresource.baseArrayLayer = 0;
   region.srcOffset.x                   = 0;
   region.srcOffset.y                   = 0;
   region.srcOffset.z                   = 0;
   region.dstSubresource.mipLevel       = 0;
   region.dstSubresource.baseArrayLayer = 0;
   region.dstOffset.x                   = 0;
   region.dstOffset.y                   = 0;
   region.dstOffset.z                   = 0;
   region.srcSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.srcSubresource.layerCount     = 1;
   region.dstSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.dstSubresource.layerCount     = 1;
   region.extent.width                  = VIDEO_SCALE_W(vk->retained_dims);
   region.extent.height                 = VIDEO_SCALE_H(vk->retained_dims);
   region.extent.depth                  = 1;
   vkCmdCopyImage(vk->cmd,
         vk->retained.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         backbuffer->image,  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         1, &region);

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, vulkan_swapchain_layout(vk->context),
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

   vkEndCommandBuffer(vk->cmd);

   submit_info.sType                   = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                   = NULL;
   submit_info.waitSemaphoreCount      = 0;
   submit_info.pWaitSemaphores         = NULL;
   submit_info.pWaitDstStageMask       = NULL;
   submit_info.commandBufferCount      = 1;
   submit_info.pCommandBuffers         = &vk->cmd;
   submit_info.signalSemaphoreCount    = 0;
   submit_info.pSignalSemaphores       = NULL;

   if (vk->context->swapchain_semaphores[swapchain_index] != VK_NULL_HANDLE)
   {
      submit_info.signalSemaphoreCount = 1;
      submit_info.pSignalSemaphores    = &vk->context->swapchain_semaphores[swapchain_index];
   }

   submit_info.waitSemaphoreCount = vulkan_context_take_acquire_waits(
         vk->context, frame_index, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_TRANSFER_BIT);
   submit_info.pWaitSemaphores    = wait_sems;
   submit_info.pWaitDstStageMask  = wait_stages;

   vulkan_upload_batch_submit(vk);
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
#ifdef HAVE_VAAPI
   if (vulkan_android_queue_flush(&vk->vaapi_submissions, vkQueueSubmit)
         != VK_SUCCESS)
   {
#ifdef HAVE_THREADS
      slock_unlock(vk->context->queue_lock);
#endif
      vk->context->swapchain_fences_signalled[frame_index] = false;
      video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
      return false;
   }
#endif
   vulkan_check_device_lost(vk, vkQueueSubmit(vk->context->queue, 1,
         &submit_info, vk->context->swapchain_fences[frame_index]));
   vk->context->swapchain_fences_signalled[frame_index] = true;
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif

   vulkan_await_frame_before_present(vk, frame_index);

   if (vk->ctx_driver->swap_buffers)
      vk->ctx_driver->swap_buffers(vk->ctx_data);

   return true;
}

static void vulkan_inject_black_frame(vk_t *vk, video_frame_info_t *video_info);

/* Replays the group the retaining frame made: its light presents, then
 * its dark ones, so BFI keeps its strobe pattern through a repeat. */
static unsigned vulkan_present_last(void *data)
{
   unsigned i;
   unsigned done = 0;
   vk_t *vk      = (vk_t*)data;

   if (!vk || vk->retained.image == VK_NULL_HANDLE)
      return 0;

   for (i = 0; i < vk->retained_light; i++)
   {
      if (!vulkan_present_retained_once(vk))
         return done;
      done++;
   }
   for (i = 0; i < vk->retained_dark; i++)
   {
      if (!(vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
         return done;
      vulkan_inject_black_frame(vk, NULL);
      if (vk->ctx_driver->swap_buffers)
         vk->ctx_driver->swap_buffers(vk->ctx_data);
      done++;
   }
   return done;
}

/* The threaded wrapper's hardware ring, see video_poke_interface_t.
 * Install writes the same driver state the core's set_image and
 * set_command_buffers calls write, from the video thread, which owns
 * that state under the wrapper. */
static bool vulkan_hw_ring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return false;
   vulkan_set_image(vk, (const struct retro_vulkan_image*)image,
         num_semaphores, (const VkSemaphore*)semaphores, src_queue_family);
   vulkan_set_command_buffers(vk, num_cmd, (const VkCommandBuffer*)cmd);
   return true;
}

/* The ring's fences. The wrapper hands each one between the video
 * thread and the core's thread so that only one of them holds it at a
 * time, signals it only while it is idle and waits it only once it has
 * been signalled (video_thread_hw_fence.h) - which is what a VkFence
 * needs: it may not be submitted while signalled or pending, nor reset
 * under the other thread. Nothing here needs a lock of its own. */
static bool vulkan_hw_ring_fence_new(void *data, void **fence)
{
   VkFenceCreateInfo info;
   VkFence f = VK_NULL_HANDLE;
   vk_t *vk  = (vk_t*)data;
   if (!vk || !vk->context || !fence)
      return false;
   info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   info.pNext = NULL;
   info.flags = 0;
   if (vkCreateFence(vk->context->device, &info, NULL, &f) != VK_SUCCESS)
      return false;
   *fence = (void*)(uintptr_t)f;
   return true;
}

static void vulkan_hw_ring_fence_free(void *data, void *fence)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context || !fence)
      return;
   vkDestroyFence(vk->context->device, (VkFence)(uintptr_t)fence, NULL);
}

/* An empty submission that signals the fence: it completes after every
 * submission before it on the queue, so after the frame just made. */
static void vulkan_hw_ring_fence_signal(void *data, void *fence)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context || !fence)
      return;
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   vulkan_queue_signal_fence(vk->context->queue, (VkFence)(uintptr_t)fence);
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
}

/* Waits the fence and resets it, ready to be signalled again. Needs no
 * queue; the caller is the only holder of the fence. */
static bool vulkan_hw_ring_fence_wait(void *data, void *fence, unsigned timeout_us)
{
   VkFence f;
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context || !fence)
      return true;
   f = (VkFence)(uintptr_t)fence;
   if (vkWaitForFences(vk->context->device, 1, &f, VK_TRUE,
            timeout_us == HW_RING_WAIT_FOREVER
               ? UINT64_MAX : (uint64_t)timeout_us * 1000) != VK_SUCCESS)
      return false;
   vkResetFences(vk->context->device, 1, &f);
   return true;
}

/* Present and next-image acquisition are waiting, not drawing.
 * DXGI can confirm the current frame's vblank; otherwise its
 * completion remains unknown and the presenter estimates it. */
static retro_time_t vulkan_present_wait;
/* The frame fence and the queue lock waited for ahead of the present:
 * counted in cycles, scaled by the present's own clock reads. */
static retro_time_t vulkan_fence_wait;
static retro_time_t vulkan_lock_wait;

static void vulkan_get_last_present_sync(void *data,
      retro_time_t *fence_wait, retro_time_t *lock_wait)
{
   *fence_wait = data ? vulkan_fence_wait : 0;
   *lock_wait  = data ? vulkan_lock_wait  : 0;
}

static retro_time_t vulkan_get_last_present_wait(void *data, bool *shown)
{
   *shown = false;
#if defined(_WIN32) && !defined(__WINRT__)
   if (data)
   {
      vk_t *vk = (vk_t*)data;
      gfx_ctx_vulkan_data_t *ctx = VULKAN_CTX_DATA_FROM_CONTEXT(vk->context);
      if (ctx->dxgi_presenter)
         vk->presented_at = ra_vulkan_dxgi_present_time(
               (ra_vulkan_dxgi_t*)ctx->dxgi_presenter);
      *shown = vk->presented_at > 0;
   }
#endif
   return data ? vulkan_present_wait : 0;
}

static bool vulkan_present_immediate(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return false;
#if defined(_WIN32) && !defined(__WINRT__)
   /* Presented through DXGI, the swapchain's mode is not what shows:
    * the presenter's own answer, for the interval it is given */
   {
      gfx_ctx_vulkan_data_t *ctx = VULKAN_CTX_DATA_FROM_CONTEXT(vk->context);
#ifdef HAVE_D3DKMT
      unsigned generation        = win32_d3dkmt_generation();
#else
      unsigned generation        = 0;
#endif
      if (ctx->dxgi_presenter)
         return vk->context->swap_interval <= 0
            && ra_vulkan_dxgi_immediate(
                  (ra_vulkan_dxgi_t*)ctx->dxgi_presenter, generation);
      /* A swapchain of its own tears only past the compositor: its
       * window's output is asked, once a swapchain and once an output */
      if (     vk->context->swapchain_present_mode
            != VK_PRESENT_MODE_IMMEDIATE_KHR)
         return false;
      if (     vk->flips_asked      != ctx->swapchain
            || vk->flips_generation != generation)
      {
         vk->flips_asked      = ctx->swapchain;
         vk->flips_generation = generation;
         vk->flips_for        = ra_vulkan_dxgi_window_flips_fullscreen(
               (HWND)ctx->dxgi_window) ? ctx->swapchain : VK_NULL_HANDLE;
      }
      return ctx->swapchain != VK_NULL_HANDLE
         && vk->flips_for == ctx->swapchain;
   }
#else
   /* and where the context can say a compositor shows the window
    * instead, it does not tear */
   return vk->context->swapchain_present_mode
         == VK_PRESENT_MODE_IMMEDIATE_KHR
      && (   !vk->ctx_driver
          || !vk->ctx_driver->present_immediate
          || vk->ctx_driver->present_immediate(vk->ctx_data));
#endif
}

static retro_time_t vulkan_get_last_present_time(void *data)
{
   retro_time_t t;
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return 0;
   vk->present_time_frame = 0;
   if (vk->presented_at > 0)
      return vk->presented_at;
   /* The device's own report first, where it has one; failing that,
    * whatever the window system context can say. On Windows that is
    * the compositor's vertical blank, which covers drivers that do not
    * expose display timing. */
   t = vulkan_last_present_time(VULKAN_CTX_DATA_FROM_CONTEXT(vk->context),
         &vk->present_time_frame);
   if (t > 0)
      return t;
   vk->present_time_frame = 0;
   if (vk->ctx_driver && vk->ctx_driver->last_present_time)
      return vk->ctx_driver->last_present_time(vk->ctx_data);
   return 0;
}

static uint32_t vulkan_get_last_present_frame(void *data)
{
   vk_t *vk = (vk_t*)data;
   return vk ? vk->present_time_frame : 0;
}

static unsigned vulkan_driver_pacing_set(void *data, unsigned mode)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return VIDEO_DRIVER_PACING_REASON_DRIVER;
   return vulkan_low_latency_set(VULKAN_CTX_DATA_FROM_CONTEXT(vk->context), mode);
}

static bool vulkan_driver_pacing_wait(void *data, uint64_t frame_id,
      uint64_t next_id, unsigned max_wait_us)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return false;
   return vulkan_low_latency_wait(VULKAN_CTX_DATA_FROM_CONTEXT(vk->context),
         frame_id, next_id, max_wait_us);
}

static void vulkan_driver_pacing_mark(void *data, uint64_t frame_id, unsigned marker)
{
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return;
   vulkan_low_latency_mark_main(VULKAN_CTX_DATA_FROM_CONTEXT(vk->context),
         frame_id, marker);
}

static void vulkan_inject_black_frame(vk_t *vk, video_frame_info_t *video_info)
{
   VkSemaphore wait_sems[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkPipelineStageFlags wait_stages[VULKAN_MAX_SWAPCHAIN_IMAGES + 1];
   VkSubmitInfo submit_info;
   VkCommandBufferBeginInfo begin_info;
   const VkImageSubresourceRange range = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
   const VkClearColorValue clear_color = {{ 0.0f, 0.0f, 0.0f, 1.0f }};
   unsigned frame_index                = vk->context->current_frame_index;
   unsigned swapchain_index            = vk->context->current_swapchain_index;
   struct vk_per_frame *chain          = &vk->swapchain[frame_index];
   struct vk_image *backbuffer         = &vk->backbuffers[swapchain_index];
   vk->chain                           = chain;
   vk->cmd                             = chain->cmd;

   begin_info.sType                    = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext                    = NULL;
   begin_info.flags                    = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo         = NULL;
   vkResetCommandBuffer(vk->cmd, 0);
   vkBeginCommandBuffer(vk->cmd, &begin_info);

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);

   vkCmdClearColorImage(vk->cmd, backbuffer->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         &clear_color, 1, &range);

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, vulkan_swapchain_layout(vk->context),
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);

   vkEndCommandBuffer(vk->cmd);

   submit_info.sType                   = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                   = NULL;
   submit_info.waitSemaphoreCount      = 0;
   submit_info.pWaitSemaphores         = NULL;
   submit_info.pWaitDstStageMask       = NULL;
   submit_info.commandBufferCount      = 1;
   submit_info.pCommandBuffers         = &vk->cmd;
   submit_info.signalSemaphoreCount    = 0;
   submit_info.pSignalSemaphores       = NULL;

   if (
            (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         && (vk->context->swapchain_semaphores[swapchain_index] !=
            VK_NULL_HANDLE))
   {
      submit_info.signalSemaphoreCount = 1;
      submit_info.pSignalSemaphores    = &vk->context->swapchain_semaphores[swapchain_index];
   }

   submit_info.waitSemaphoreCount = vulkan_context_take_acquire_waits(
         vk->context, frame_index, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   submit_info.pWaitSemaphores    = wait_sems;
   submit_info.pWaitDstStageMask  = wait_stages;

   vulkan_upload_batch_submit(vk);
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   vkQueueSubmit(vk->context->queue, 1,
         &submit_info, vk->context->swapchain_fences[frame_index]);
   vk->context->swapchain_fences_signalled[frame_index] = true;
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
}

/* VBO will be written to here. */
/* @rect: the quad as x, y, w, h, then its texture coordinates the same
 * way */
static void vulkan_draw_quad_rect(vk_t *vk, const struct vk_draw_quad *quad,
      const float *rect)
{
   if (quad->texture && quad->texture->image)
      vulkan_transition_texture(vk, vk->cmd, quad->texture);

   if (quad->pipeline != vk->tracker.pipeline)
   {
      VkRect2D sci;
      vkCmdBindPipeline(vk->cmd,
            VK_PIPELINE_BIND_POINT_GRAPHICS, quad->pipeline);

      vk->tracker.pipeline = quad->pipeline;
      /* Changing pipeline invalidates dynamic state. */
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         /* No scissor -> viewport */
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);

      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }
   else if (vk->tracker.dirty & VULKAN_DIRTY_DYNAMIC_BIT)
   {
      VkRect2D sci;
      if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
         sci               = vk->tracker.scissor;
      else
      {
         /* No scissor -> viewport */
         sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
         sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
         sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
         sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
      }

      vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
      vkCmdSetScissor (vk->cmd, 0, 1, &sci);

      vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
   }

   /* Upload descriptors */
   {
      /* Descriptors are allocated and updated only when the state
       * they describe moved, so an unchanged frame costs the buffer
       * chain nothing. */
      if (
               memcmp(quad->mvp,
                  &vk->tracker.mvp, sizeof(*quad->mvp)) != 0
            || quad->texture->view != vk->tracker.view
            || quad->sampler != vk->tracker.sampler)
      {
         VkDescriptorSet set;
         struct vk_buffer_range range;

         if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
                  sizeof(*quad->mvp), &range))
            return;

         memcpy(range.data, quad->mvp, sizeof(*quad->mvp));

         set = vulkan_descriptor_manager_alloc(
               vk->context->device,
               &vk->chain->descriptor_manager);
         if (set == VK_NULL_HANDLE)
            return;

         vulkan_write_quad_descriptors(
               vk->context->device,
               set,
               range.buffer,
               range.offset,
               sizeof(*quad->mvp),
               quad->texture,
               quad->sampler);

         vkCmdBindDescriptorSets(vk->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
               vk->pipelines.layout, 0,
               1, &set, 0, NULL);

         vk->tracker.view    = quad->texture->view;
         vk->tracker.sampler = quad->sampler;
         vk->tracker.mvp     = *quad->mvp;
      }
   }

   /* Upload VBO â€” 4 unique vertices per quad, indexed draw. */
   {
      struct vk_buffer_range range;
      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
               4 * sizeof(struct vk_vertex), &range))
         return;

      {
         struct vk_vertex *pv = (struct vk_vertex*)range.data;

         VULKAN_WRITE_QUAD_VBO(pv, rect[0], rect[1], rect[2], rect[3],
               rect[4], rect[5], rect[6], rect[7], quad->color);
      }

      vkCmdBindVertexBuffers(vk->cmd, 0, 1,
            &range.buffer, &range.offset);
   }

   /* Draw the quad using shared index buffer. */
   if (   vk->quad_ibo.buffer != VK_NULL_HANDLE
       && vk->quad_ibo.num_quads >= 1)
   {
      vkCmdBindIndexBuffer(vk->cmd, vk->quad_ibo.buffer,
            0, VK_INDEX_TYPE_UINT16);
      vkCmdDrawIndexed(vk->cmd, 6, 1, 0, 0, 0);
   }
   else
      vkCmdDraw(vk->cmd, 4, 1, 0, 0);
}

static void vulkan_draw_quad(vk_t *vk, const struct vk_draw_quad *quad)
{
   static const float whole[8] = { 0, 0, 1, 1, 0, 0, 1, 1 };
   vulkan_draw_quad_rect(vk, quad, whole);
}

/* The backdrop over the window, under the game's last pass. That pass
 * binds its own state, so the tracker is reset after. */
static void vulkan_backdrop_draw(vk_t *vk,
      const video_frame_info_t *video_info)
{
   struct vk_draw_quad quad;
   struct video_backdrop_quad quads[VIDEO_BACKDROP_QUADS_MAX];
   VkViewport vp        = vk->vk_vp;
   VkRect2D scissor     = vk->tracker.scissor;
   uint32_t use_scissor = vk->flags & VK_FLAG_TRACKER_USE_SCISSOR;
   unsigned width       = VIDEO_SCALE_W(vk->context->swapchain_dims);
   unsigned height      = VIDEO_SCALE_H(vk->context->swapchain_dims);
   unsigned i;
   unsigned n           = video_backdrop_quads(vk->context->swapchain_dims,
         video_info->backdrop_dims, video_info->backdrop_scale,
         video_info->backdrop_zoom, quads);

   vk->vk_vp.x                       = 0.0f;
   vk->vk_vp.y                       = 0.0f;
   vk->vk_vp.width                   = (float)width;
   vk->vk_vp.height                  = (float)height;
   vk->vk_vp.minDepth                = 0.0f;
   vk->vk_vp.maxDepth                = 1.0f;
   vk->tracker.scissor.offset.x      = 0;
   vk->tracker.scissor.offset.y      = 0;
   vk->tracker.scissor.extent.width  = width;
   vk->tracker.scissor.extent.height = height;
   vk->flags                        |= VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty                |= VULKAN_DIRTY_DYNAMIC_BIT;

   quad.pipeline = vk->pipelines.alpha_blend;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->flags & VK_FLAG_SDR_PIPELINE)
      quad.pipeline = vk->pipelines.alpha_blend_sdr;
#endif
   quad.texture  = (struct vk_texture*)video_info->backdrop_texture;
   quad.sampler  = (quad.texture->flags & VK_TEX_FLAG_MIPMAP)
      ? vk->samplers.mipmap_linear : vk->samplers.linear;
   quad.mvp      = &vk->mvp_no_rot;
   quad.color    = rgba16_white(1.0f);
   for (i = 0; i < n; i++)
   {
      float rect[8];
      video_backdrop_quad_rect(&quads[i], vk->context->swapchain_dims,
            video_info->backdrop_dims, rect);
      vulkan_draw_quad_rect(vk, &quad, rect);
   }

   vk->vk_vp            = vp;
   vk->tracker.scissor  = scissor;
   if (!use_scissor)
      vk->flags        &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->tracker.view     = VK_NULL_HANDLE;
   vk->tracker.sampler  = VK_NULL_HANDLE;
}

static void vulkan_init_render_target(struct vk_image* image, unsigned dims,
      VkFormat format, VkRenderPass render_pass, vulkan_context_t* ctx)
{
   VkMemoryRequirements mem_reqs;
   VkImageCreateInfo image_info;
   VkMemoryAllocateInfo alloc;
   VkImageViewCreateInfo view;
   VkFramebufferCreateInfo info;

   memset(image, 0, sizeof(struct vk_image));

   /* Create the image */
   image_info.sType                = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   image_info.pNext                = NULL;
   image_info.flags                = 0;
   image_info.imageType            = VK_IMAGE_TYPE_2D;
   image_info.format               = format;
   image_info.extent.width         = VIDEO_SCALE_W(dims);
   image_info.extent.height        = VIDEO_SCALE_H(dims);
   image_info.extent.depth         = 1;
   image_info.mipLevels            = 1;
   image_info.arrayLayers          = 1;
   image_info.samples              = VK_SAMPLE_COUNT_1_BIT;
   image_info.tiling               = VK_IMAGE_TILING_OPTIMAL;
   image_info.usage                = VK_IMAGE_USAGE_SAMPLED_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
      VK_IMAGE_USAGE_TRANSFER_DST_BIT |
      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   image_info.sharingMode          = VK_SHARING_MODE_EXCLUSIVE;
   image_info.queueFamilyIndexCount= 0;
   image_info.pQueueFamilyIndices  = NULL;
   image_info.initialLayout        = VK_IMAGE_LAYOUT_UNDEFINED;

   if (vkCreateImage(ctx->device, &image_info, NULL, &image->image) != VK_SUCCESS)
      return;
   vulkan_debug_mark_image(ctx->device, image->image);
   vkGetImageMemoryRequirements(ctx->device, image->image, &mem_reqs);
   alloc.sType                     = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext                     = NULL;
   alloc.allocationSize            = mem_reqs.size;
   alloc.memoryTypeIndex           = vulkan_find_memory_type(
         &ctx->memory_properties,
         mem_reqs.memoryTypeBits,
         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

   if (vkAllocateMemory(ctx->device, &alloc, NULL, &image->memory) != VK_SUCCESS)
      goto error;
   vulkan_debug_mark_memory(ctx->device, image->memory);

   if (vkBindImageMemory(ctx->device, image->image, image->memory, 0) != VK_SUCCESS)
      goto error;

   /* Create an image view which we can render into. */
   view.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.pNext                           = NULL;
   view.flags                           = 0;
   view.image                           = image->image;
   view.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
   view.format                          = format;
   view.components.r                    = VK_COMPONENT_SWIZZLE_R;
   view.components.g                    = VK_COMPONENT_SWIZZLE_G;
   view.components.b                    = VK_COMPONENT_SWIZZLE_B;
   view.components.a                    = VK_COMPONENT_SWIZZLE_A;
   view.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.baseMipLevel   = 0;
   view.subresourceRange.levelCount     = 1;
   view.subresourceRange.baseArrayLayer = 0;
   view.subresourceRange.layerCount     = 1;

   if (vkCreateImageView(ctx->device, &view, NULL, &image->view) != VK_SUCCESS)
      goto error;

   /* Create the framebuffer */
   info.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   info.pNext           = NULL;
   info.flags           = 0;
   info.renderPass      = render_pass;
   info.attachmentCount = 1;
   info.pAttachments    = &image->view;
   /* Use the image dimensions, not swapchain dimensions.
    * When they differ from ctx->swapchain_dims
    * (e.g. during resize), the validation layer flags
    * VUID-VkFramebufferCreateInfo-pAttachments-00882. */
   info.width           = VIDEO_SCALE_W(dims);
   info.height          = VIDEO_SCALE_H(dims);
   info.layers          = 1;

   if (vkCreateFramebuffer(ctx->device, &info, NULL, &image->framebuffer) == VK_SUCCESS)
      return;

error:
   vulkan_destroy_hdr_buffer(ctx->device, image);
}

/* Pick the HDR composition mode from what the game content holds.
 *
 * The game frame contains PQ Rec.2020 when the core supplies
 * RETRO_PIXEL_FORMAT_HDR10_2101010, or when a shader preset's final pass
 * emits HDR10; linear FP16 when a preset emits HDR16; and ordinary SDR
 * otherwise.  Getting this wrong is not subtle: treating PQ code values as
 * sRGB applies a spurious 2.4 power to them, which lifts shadows and crushes
 * highlights across the whole image.
 *
 * This answers for the *game* pass only.  The menu/overlay composite must
 * not use it: its source is the offscreen buffer after the UI pass, which
 * begins sdr_render_pass (loadOp CLEAR) on it, so by composite time it
 * holds nothing but the SDR UI regardless of what the core or the shader
 * preset produce. */
static unsigned vulkan_hdr_source_mode(vk_t *vk,
      const struct video_shader *filter_chain_preset, void *filter_chain)
{
   bool src_hdr10 = vulkan_chain_emits_hdr10(vk, (vulkan_filter_chain_t*)filter_chain);
   bool src_hdr16 = vulkan_chain_emits_hdr16(vk, (vulkan_filter_chain_t*)filter_chain);

   if (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
   {
      if (src_hdr10)
         return 3;   /* PQ Rec.2020 -> scRGB */
      if (src_hdr16)
         return 0;   /* already linear scRGB: pass through */
      return 2;      /* SDR -> scRGB */
   }

   /* HDR10 swapchain: a source already in PQ needs no encode. */
   if (src_hdr10 || src_hdr16)
      return 0;
   return 1;         /* SDR -> HDR10 PQ */
}

/* Report, once per change, what the HDR composition decided and why.  The
 * inputs are a mix of core pixel format, shader preset output and swapchain
 * colour space, and a wrong combination shows up only as a subtly graded
 * image -- which is very hard to attribute from a screenshot. */
static void vulkan_hdr_log_mode(vk_t *vk, unsigned mode, bool is_menu_composite)
{
   static unsigned last_mode[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
   unsigned pass                = is_menu_composite ? 1 : 0;
   static const char *desc[4] =
   {
      "passthrough (source already in output space)",
      "SDR -> HDR10 PQ",
      "SDR -> scRGB",
      "PQ Rec.2020 -> scRGB"
   };

   if (mode == last_mode[pass])
      return;
   last_mode[pass] = mode;

   RARCH_LOG("[Vulkan] HDR %s pass: mode %u, %s "
         "(core PQ: %s, swapchain: %s).\n",
         is_menu_composite ? "composite" : "game", mode, desc[mode & 3],
         (vk->flags & VK_FLAG_SOURCE_HDR10) ? "yes" : "no",
         (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? "scRGB" : "HDR10");
}

/* @ubo's encode for HDR pass mode @hdr_mode (vulkan_hdr_source_mode()) */
static void vulkan_hdr_ubo_mode(vulkan_hdr_uniform_t *ubo, unsigned hdr_mode)
{
   ubo->hdr_mode           = hdr_mode;
   if (hdr_mode == 0 || hdr_mode == 2 || hdr_mode == 3)
   {
      /* Source is already in the output's space (mode 0), or is converted by
       * the shader's own scRGB branches (2 and 3).  In every one of these the
       * legacy inverse tonemap and PQ encode must stay off, or the samples
       * are encoded a second time. */
      ubo->inverse_tonemap = 0.0f;
      ubo->hdr10           = 0.0f;
   }
   else
   {
      /* SDR source, HDR10 output: inverse tonemap + PQ encode. */
      ubo->inverse_tonemap = 1.0f;
      ubo->hdr10           = 1.0f;
   }
}

static void vulkan_run_hdr_pipeline(VkPipeline pipeline, VkRenderPass render_pass, const struct vk_image* source_image, VkFramebuffer framebuffer, unsigned dims, vk_t* vk, unsigned hdr_mode, float paper_white_nits, float menu_nits, bool is_menu_composite)
{
   VkRenderPassBeginInfo rp_info;
   VkClearValue clear_color;
   struct vk_buffer_range ubo_range;
   VkDescriptorSet set                    = VK_NULL_HANDLE;

   rp_info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp_info.pNext                    = NULL;
   rp_info.renderPass               = render_pass;
   rp_info.framebuffer              = framebuffer;
   rp_info.renderArea.offset.x      = 0;
   rp_info.renderArea.offset.y      = 0;
   rp_info.renderArea.extent.width  = VIDEO_SCALE_W(dims);
   rp_info.renderArea.extent.height = VIDEO_SCALE_H(dims);
   rp_info.clearValueCount          = 1;
   rp_info.pClearValues             = &clear_color;

   clear_color.color.float32[0]     = 0.0f;
   clear_color.color.float32[1]     = 0.0f;
   clear_color.color.float32[2]     = 0.0f;
   clear_color.color.float32[3]     = 0.0f;

   /* A range of its own: other HDR passes in this command buffer, and
    * frames still in flight, keep the values they were recorded with.
    * Taken before the pass begins: without them the pass still runs,
    * empty, so the target is cleared and leaves in the layout the pass
    * gives it. */
   if (     !vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
               sizeof(vulkan_hdr_uniform_t), &ubo_range)
         || (set = vulkan_descriptor_manager_alloc(vk->context->device,
               &vk->chain->descriptor_manager)) == VK_NULL_HANDLE)
   {
      vkCmdBeginRenderPass(vk->cmd, &rp_info, VK_SUBPASS_CONTENTS_INLINE);
      vkCmdEndRenderPass(vk->cmd);
      return;
   }

   /* Begin render pass and set up viewport */
   vkCmdBeginRenderPass(vk->cmd, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

   {
      if (pipeline != vk->tracker.pipeline)
      {
         vkCmdBindPipeline(vk->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

         vk->tracker.pipeline = pipeline;
         /* Changing pipeline invalidates dynamic state. */
         vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
      }
   }

   {
      VkWriteDescriptorSet write;
      VkDescriptorImageInfo image_info;

      const vulkan_hdr_uniform_t *base = &vk->hdr.ubo_values;
      const size_t params = offsetof(vulkan_hdr_uniform_t, paper_white_nits);
      vulkan_hdr_uniform_t pass;
      uint8_t *dst = (uint8_t*)ubo_range.data;

      /* The mapped range need not be struct-aligned. Copy the projection
       * and clamp vectors directly, then only the pass-specific fields. */
      memcpy(dst, &vk->mvp_no_rot, sizeof(base->mvp));
      memcpy(dst + sizeof(base->mvp), (const uint8_t*)base + sizeof(base->mvp),
            params - sizeof(base->mvp));
      pass.paper_white_nits = is_menu_composite ? menu_nits : paper_white_nits;
      pass.subpixel_layout  = base->subpixel_layout;
      pass.scanlines        = base->scanlines;
      pass.expand_gamut     = base->expand_gamut;
      vulkan_hdr_ubo_mode(&pass, hdr_mode);
      memcpy(dst + params, (const uint8_t*)&pass + params,
            offsetof(vulkan_hdr_uniform_t, hdr_mode) + sizeof(pass.hdr_mode) - params);

      VULKAN_SET_UNIFORM_BUFFER(vk->context->device,
            set,
            0,
            ubo_range.buffer,
            ubo_range.offset,
            sizeof(vulkan_hdr_uniform_t));

      image_info.sampler              = vk->samplers.nearest;
      image_info.imageView            = source_image->view;
      image_info.imageLayout          = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

      write.sType                     = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      write.pNext                     = NULL;
      write.dstSet                    = set;
      write.dstBinding                = 2;
      write.dstArrayElement           = 0;
      write.descriptorCount           = 1;
      write.descriptorType            = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      write.pImageInfo                = &image_info;
      write.pBufferInfo               = NULL;
      write.pTexelBufferView          = NULL;

      vkUpdateDescriptorSets(vk->context->device, 1, &write, 0, NULL);

      vkCmdBindDescriptorSets(vk->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
            vk->pipelines.layout, 0,
            1, &set, 0, NULL);

      vk->tracker.view    = source_image->view;
      vk->tracker.sampler = vk->samplers.nearest;
   }

   {
      VkViewport vp;
      VkRect2D sci;

      vp.x                   = 0.0f;
      vp.y                   = 0.0f;
      vp.width               = VIDEO_SCALE_W(dims);
      vp.height              = VIDEO_SCALE_H(dims);
      vp.minDepth            = 0.0f;
      vp.maxDepth            = 1.0f;

      sci.offset.x           = (int32_t)vp.x;
      sci.offset.y           = (int32_t)vp.y;
      sci.extent.width       = (uint32_t)vp.width;
      sci.extent.height      = (uint32_t)vp.height;
      vkCmdSetViewport(vk->cmd, 0, 1, &vp);
      vkCmdSetScissor(vk->cmd,  0, 1, &sci);
   }

   /* Upload VBO â€” 4 unique vertices, indexed draw. */
   {
      struct vk_buffer_range range;

      if (vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo, 4 * sizeof(struct vk_vertex), &range))
      {
         struct vk_vertex *pv = (struct vk_vertex*)range.data;
         int i;

         /* 4 unique vertices:  0(TL), 1(BL), 2(TR), 3(BR)
          * Index buffer provides: 0,1,2, 2,1,3 */
         pv[0].x = 0.0f; pv[0].y = 0.0f; pv[0].tex_x = 0.0f; pv[0].tex_y = 0.0f;
         pv[1].x = 0.0f; pv[1].y = 1.0f; pv[1].tex_x = 0.0f; pv[1].tex_y = 1.0f;
         pv[2].x = 1.0f; pv[2].y = 0.0f; pv[2].tex_x = 1.0f; pv[2].tex_y = 0.0f;
         pv[3].x = 1.0f; pv[3].y = 1.0f; pv[3].tex_x = 1.0f; pv[3].tex_y = 1.0f;

         for (i = 0; i < 4; i++)
            pv[i].color = RGBA16_WHITE;

         vkCmdBindVertexBuffers(vk->cmd, 0, 1,
               &range.buffer, &range.offset);

         vkCmdBindIndexBuffer(vk->cmd, vk->quad_ibo.buffer,
               0, VK_INDEX_TYPE_UINT16);
         vkCmdDrawIndexed(vk->cmd, 6, 1, 0, 0, 0);
      }
   }

   vkCmdEndRenderPass(vk->cmd);
}

/* A change of size, or of HDR, that is waiting: the swapchain is made
 * again for it, and what the driver has built on it follows
 * (vulkan_check_swapchain(), from the caller).
 *
 * Run before the frame is drawn, so the frame after a resize is drawn
 * at the new size, and again after the present, for a change that
 * comes up while a frame is being drawn. */
static void vulkan_apply_pending_resize(vk_t *vk,
      const video_frame_info_t *video_info)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   /* HDR is the format pick's to turn on or off: a change of the mode
    * asked has the swapchain made again, once, unless it would be made
    * as it is; then its fallback is warned of here. */
   if (video_info->hdr_mode != vk->hdr_mode_asked)
   {
      gfx_ctx_vulkan_data_t *ctx_data =
         VULKAN_CTX_DATA_FROM_CONTEXT(vk->context);
      vk->hdr_mode_asked  = video_info->hdr_mode;
      if (!(ctx_data->hdr_serves & (1u << video_info->hdr_mode)))
      {
         vk->context->flags |= VK_CTX_FLAG_INVALID_SWAPCHAIN;
         vk->flags          |= VK_FLAG_SHOULD_RESIZE;
      }
      else
         vulkan_hdr_fallback_warn(ctx_data, video_info->hdr_mode,
               !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) ? 0
               : (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1);
   }
#endif /* VULKAN_HDR_SWAPCHAIN */
   if (vk->flags & VK_FLAG_SHOULD_RESIZE)
   {
      /* On the SDR path, changing the requested bit depth does not
       * change width/height/interval, so vulkan_create_swapchain would
       * early-return and keep the old format.  Force recreation when the
       * depth we want and the depth we have disagree. */
      {
         bool want_10bit        = (video_info->swapchain_bit_depth == 2);
         bool have_10bit        =
               (   vk->context->swapchain_format
                     == VK_FORMAT_A2B10G10R10_UNORM_PACK32
                || vk->context->swapchain_format
                     == VK_FORMAT_A2R10G10B10_UNORM_PACK32);
         bool sdr               =
#ifdef VULKAN_HDR_SWAPCHAIN
               !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE);
#else
               true;
#endif
         if (sdr && (want_10bit != have_10bit))
            vk->context->flags |= VK_CTX_FLAG_INVALID_SWAPCHAIN;
      }

#ifdef HAVE_RECORD_VULKAN
      /* The resize may skip an acquired image before capture sees its new
       * dimensions. Close admission now, before audio gets another frame. */
      if (video_info->dims != vk->vp.full_dims)
         if (!video_info->recording_pyrowave)
            record_vulkan_gpu_reconfigure(video_info->recording_gpu);
#endif
      if (vk->ctx_driver->set_resize)
         vk->ctx_driver->set_resize(vk->ctx_data, video_info->dims);
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      {
         /* Create intermediary buffer to render menu/overlay content to.
          * In HDR10 mode the game also renders through this buffer;
          * in HDR16 (scRGB) mode only the menu/overlay uses it so
          * that the copy pass can linearize sRGB content. */
         /* At the swapchain's size, which set_resize has just
          * settled, and not the frontend's: see
          * vulkan_hdr_buffers_init(). The readback image is made with
          * it, in bgra8. */
         vulkan_hdr_buffers_init(vk, video_info->dims);
      }
#endif /* VULKAN_HDR_SWAPCHAIN */
      vk->flags &= ~VK_FLAG_SHOULD_RESIZE;
      vulkan_views_publish(vk);
   }

}

static bool vulkan_views_stock(const vk_t *vk,
      const video_frame_info_t *video_info)
{
   return !video_info->shader_active
      || !vk->filter_chain
      || vk->filter_chain == vk->filter_chain_default;
}

/* Whether stock views may draw straight from the frame: not for a
 * rolling scanline, drawn by the chain's final pass */
static bool vulkan_views_direct_ok(const vk_t *vk,
      const video_frame_info_t *video_info)
{
   return vk->pipelines.stock_rect != VK_NULL_HANDLE
      && !(video_info->shader_subframes > 1 && video_info->scan_subframes);
}

/* With HDR output, views drawn straight into the swapchain need their
 * preset chains or the frame, not stock chains (@chained), and FP16
 * needs the HDR game pass's buffer. */
static bool vulkan_views_hdr_drawable(const vk_t *vk, bool chained)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      return vk->views.fp16
            ? vk->offscreen_buffer.image != VK_NULL_HANDLE : !chained;
#endif
   return true;
}

/* With HDR output own chains write SDR into FP16, as stock chains do:
 * not where views draw straight into the swapchain, nor where the HDR
 * game pass decodes FP16 as PQ */
static bool vulkan_views_own_drawable(vk_t *vk, bool stock)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      return vk->views.fp16
         && (   stock || !(vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
             || !vulkan_chain_emits_hdr10(vk, vk->filter_chain));
#endif
   return true;
}

/* Without a map, whether one would be drawn whole: views not allowed or
 * not drawable, or the chains its views would take could not be made */
static bool vulkan_views_whole(const vk_t *vk,
      const video_frame_info_t *video_info)
{
   bool stock = vulkan_views_stock(vk, video_info);
   return !vulkan_views_allowed(vk)
      || !vulkan_views_hdr_drawable(vk,
            stock && !vulkan_views_direct_ok(vk, video_info))
      || vk->views.chains.stock_failed
      || (   !stock && vk->views.chains.preset_failed
          && vk->views.chains.drew_preset);
}

/* Each drawn view's chain, as pick_chains (video_views_draw.h), and in
 * *stock whether the game's are the stock chains. @direct: stock views
 * may draw straight from the frame. Preset chains come from
 * vulkan_views_build_chains() only. */
static bool vulkan_views_prepare(vk_t *vk,
      const video_frame_info_t *video_info, bool all_areas, unsigned dims,
      bool direct, vulkan_filter_chain_t **chains,
      video_views_rect_t *rects, video_views_picks_t *picks, bool *stock)
{
   unsigned i;
   bool drawn;
   *stock = vulkan_views_stock(vk, video_info);
   vk->views.chains.own_stock = vulkan_views_own_drawable(vk, *stock)
      ? 0 : ~0u;
   drawn  = vulkan_views_allowed(vk)
         && vulkan_views_hdr_drawable(vk, false)
         && vulkan_vv_pick_chains(vk, &vk->views.chains, vk->views.map ? vk->views.map : &video_info->views,
            &video_info->views_layout, *stock, all_areas, dims, chains,
            rects, picks)
         && vulkan_views_hdr_drawable(vk, !direct && picks->stocked)
         /* Nor stock chains' SDR into FP16 that the HDR game pass decodes
          * as PQ, for a preset writing HDR10 under scRGB */
         && (   direct || !picks->stocked || *stock || !vk->views.fp16
             || !(vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
             || !vulkan_chain_emits_hdr10(vk, vk->filter_chain));
   /* Image screens' files' chains likewise, and failed ones held */
   for (i = 0; drawn && i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (     picks->image[i] && vk->views.chains.image_gen[i]
            && ((vk->views.chains.own_stock | vk->views.image_stock)
               & (1u << i)))
         picks->image[i] = NULL;
   /* screen windows draw own chains on outputs of their own */
   vk->views.chains.own_stock = 0;
   if (drawn)
      return true;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      chains[i] = NULL;
   return false;
}

static unsigned vulkan_views_borrow_mask(vulkan_filter_chain_t **chains,
      unsigned chained, unsigned count, bool mixed)
{
   unsigned i;
   unsigned mask = 0;
   for (i = 0; i < count; i++)
   {
      if (!(chained & (1u << i)))
         continue;
      if (vulkan_filter_chain_reads_in_place(chains[i]))
         mask |= 1u << i;
      else if (!mixed)
         return 0;
   }
   return mask;
}

/* The size of the image this frame's views come out of: a repeat's is
 * the last frame's. */
static unsigned vulkan_views_src_dims(vk_t *vk, const void *frame,
      unsigned dims)
{
   struct vk_per_frame *pf;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (vk->views.upscaled)
      return vk->ngx_out.dims;
#endif
   if (frame)
      return dims;
   if (vk->movie_texture)
      return ((struct vk_texture*)vk->movie_texture)->dims;
   if (vk->flags & VK_FLAG_HW_ENABLE)
      return vk->hw.last_dims;
   pf = &vk->swapchain[vk->last_valid_index];
   if (pf->texture_optimal.memory != VK_NULL_HANDLE)
      return pf->texture_optimal.dims;
   return pf->texture.dims;
}

/* The format of the image this frame's views are copied out of. */
static VkFormat vulkan_views_src_format(vk_t *vk)
{
   struct vk_per_frame *pf = &vk->swapchain[vk->last_valid_index];
#ifdef HAVE_TEMPORAL_UPSCALER
   if (vk->views.upscaled)
      return vk->ngx_out.format;
#endif
   if (vk->movie_texture)
      return ((struct vk_texture*)vk->movie_texture)->format;
   if (vk->flags & VK_FLAG_HW_ENABLE)
      return vk->hw.image->create_info.format;
   if (pf->texture_optimal.memory != VK_NULL_HANDLE)
      return pf->texture_optimal.format;
   return pf->texture.format;
}

static VkFormat vulkan_srgb_to_unorm(VkFormat format);

/* Gives each view in copy_views an image of its rectangle's size in
 * format. False when one can't be made. */
static bool vulkan_views_images(vk_t *vk, struct vk_per_frame *pf,
      const video_frame_info_t *video_info, unsigned copy_views,
      VkFormat format)
{
   unsigned i;
   const video_views_map_t *map = vk->views.map
      ? vk->views.map : &video_info->views;
   unsigned stack_screens = 0;
   VkFormat unorm_fmt     = vulkan_srgb_to_unorm(format);
   if (unorm_fmt != VK_FORMAT_UNDEFINED)
   {
      for (i = 0; i < map->stack.count; i++)
      {
         unsigned m = map->stack.order[i];
         if (map->left_out & (1u << m))
            continue;
         stack_screens |= (1u << m)
            | (1u << map->stack.layers[m].root);
      }
   }
   for (i = 0; i < map->num_views; i++)
   {
      const struct retro_video_view *v = &map->views[i];
      struct vk_texture *img           = &pf->view_images[i];
      VkFormat view_fmt                = (unorm_fmt != VK_FORMAT_UNDEFINED
            && (stack_screens & (1u << v->screen))) ? unorm_fmt : format;
      if (!(copy_views & (1u << i)))
         continue;
      if (     img->dims   != VIDEO_SCALE_PACK(v->width, v->height)
            || img->format != VK_REMAP_TO_TEXFMT(view_fmt))
         *img = vulkan_create_texture(vk, img->image ? img : NULL,
               v->width, v->height, view_fmt, NULL, NULL,
               VULKAN_TEXTURE_DYNAMIC);
      if (!img->image)
         return false;
   }
   return true;
}

/* Copies each view in copy_views out of the frame's image into the
 * one vulkan_views_images() made, and returns a bit per view copied.
 * The libretro Vulkan interface requires TRANSFER_SRC on core images. */
static unsigned vulkan_views_copy(vk_t *vk, struct vk_per_frame *pf,
      const video_frame_info_t *video_info, unsigned copy_views,
      VkImage src, VkImageLayout src_layout)
{
   unsigned i;
   VkImageSubresourceLayers src_sub;
   const video_views_map_t *map = vk->views.map
      ? vk->views.map : &video_info->views;
   unsigned copied = 0;

   src_sub.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   src_sub.mipLevel       = 0;
   src_sub.baseArrayLayer = 0;
   src_sub.layerCount     = 1;
   /* A core's image view need not start at mip 0 or layer 0. */
   if ((vk->flags & VK_FLAG_HW_ENABLE) && !vk->views.upscaled)
   {
      src_sub.mipLevel       =
         vk->hw.image->create_info.subresourceRange.baseMipLevel;
      src_sub.baseArrayLayer =
         vk->hw.image->create_info.subresourceRange.baseArrayLayer;
   }

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, src,
         src_layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

   for (i = 0; i < map->num_views; i++)
   {
      VkImageCopy region;
      const struct retro_video_view *v = &map->views[i];
      struct vk_texture *img           = &pf->view_images[i];

      if (!(copy_views & (1u << i)))
         continue;

      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, img->image,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);

      region.srcSubresource                = src_sub;
      region.srcOffset.x                   = (int32_t)v->x;
      region.srcOffset.y                   = (int32_t)v->y;
      region.srcOffset.z                   = 0;
      region.dstSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      region.dstSubresource.mipLevel       = 0;
      region.dstSubresource.baseArrayLayer = 0;
      region.dstSubresource.layerCount     = 1;
      region.dstOffset.x                   = 0;
      region.dstOffset.y                   = 0;
      region.dstOffset.z                   = 0;
      region.extent.width                  = v->width;
      region.extent.height                 = v->height;
      region.extent.depth                  = 1;
      vkCmdCopyImage(vk->cmd,
            src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            img->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &region);

      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, img->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      img->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      copied     |= 1u << i;
   }

   /* Back as the frame path left it: the core or the next upload
    * expects that layout. */
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, src,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, src_layout,
         VK_ACCESS_TRANSFER_READ_BIT, 0,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
   return copied;
}

/* Whether a software frame a preset may draw as views has its copy
 * into texture_optimal put off until the views are known */
static bool vulkan_views_write_wanted(const vk_t *vk,
      const video_frame_info_t *video_info)
{
   return video_info->views.num_views && video_info->shader_active
      && vk->filter_chain && vk->filter_chain != vk->filter_chain_default
      && vulkan_views_allowed(vk);
}

/* Each view in copy_views of the software frame in @src's buffer, whose
 * frame starts at (x, y), straight into the image vulkan_views_images()
 * made. The compute upload addresses RGB565 origins in pixels. */
static void vulkan_views_write(vk_t *vk, struct vk_per_frame *pf,
      const video_frame_info_t *video_info, unsigned copy_views,
      struct vk_texture *src, unsigned x, unsigned y)
{
   unsigned i;
   for (i = 0; i < video_info->views.num_views; i++)
   {
      const struct retro_video_view *v = &video_info->views.views[i];
      if (copy_views & (1u << i))
         vulkan_copy_staging_to_dynamic(vk, vk->cmd, &pf->view_images[i],
               src, x + v->x, y + v->y);
   }
   if (!vk->views.written_seen)
   {
      vk->views.written_seen = true;
      RARCH_LOG("[Vulkan] Views' presets have each view of a software "
            "frame written straight in.\n");
   }
}

static void vulkan_views_vp(const video_views_rect_t *r, VkViewport *vp)
{
   vp->x        = (float)VIDEO_POS_X(r->pos);
   vp->y        = (float)VIDEO_POS_Y(r->pos);
   vp->width    = (float)VIDEO_SCALE_W(r->dims);
   vp->height   = (float)VIDEO_SCALE_H(r->dims);
   vp->minDepth = 0.0f;
   vp->maxDepth = 1.0f;
}

static void vulkan_views_offscreen(vk_t *vk,
      const video_frame_info_t *video_info, vulkan_filter_chain_t **chains,
      const video_views_rect_t *rects, unsigned direct)
{
   unsigned i;
   const video_views_map_t *map = vk->views.map
      ? vk->views.map : &video_info->views;
   for (i = 0; i < map->num_views; i++)
   {
      VkViewport vp;
      if (!chains[i] || (direct & (1u << i)))
         continue;
      vulkan_views_vp(&rects[i], &vp);
      vulkan_filter_chain_build_offscreen_passes(chains[i], vk->cmd, &vp);
   }
}

/* @fc reads image screen picture @image_tex whole, its offscreen passes
 * sized for @vp */
static void vulkan_views_image_passes(vk_t *vk, vulkan_filter_chain_t *fc,
      uintptr_t image_tex, const VkViewport *vp)
{
   struct vulkan_filter_chain_texture input;
   const struct vk_texture *tex = (const struct vk_texture*)image_tex;
   input.image       = tex->image;
   input.view        = tex->view;
   input.layout      = tex->layout;
   input.dims        = tex->dims;
   input.padded_dims = 0;
   input.origin      = 0;
   input.format      = tex->format;
   vulkan_filter_chain_set_input_texture(fc, &input);
   vulkan_filter_chain_build_offscreen_passes(fc, vk->cmd, vp);
}

/* The chains of the image screens in @imaged read their pictures whole,
 * their offscreen passes sized for @rects */
static void vulkan_views_image_offscreen(vk_t *vk,
      const video_views_map_t *map, vulkan_filter_chain_t **chains,
      const video_views_rect_t *rects, unsigned imaged)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      VkViewport vp;
      if (!(imaged & (1u << s)))
         continue;
      vulkan_views_vp(&rects[s], &vp);
      vulkan_views_image_passes(vk, chains[s], map->image_tex[s], &vp);
   }
   vk->views.image_drawn = 0;
}

/* Whether any placement of @layout is drawn below full opacity */
static bool vulkan_views_translucent(const video_views_layout_t *layout)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
      if (VIDEO_VIEWS_PLACEMENT_ALPHA(layout->placements[i].flags) < 255)
         return true;
   return false;
}

static bool vulkan_views_has_stack(const video_views_layout_t *layout)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
      if (layout->placements[i].flags & (VIDEO_VIEWS_PLACEMENT_LAYER
               | VIDEO_VIEWS_PLACEMENT_STACK_ROOT))
         return true;
   return false;
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* The main window's stock views encoded straight into its HDR
 * swapchain with HDR pass mode @mode, logged once per mode */
static void vulkan_views_hdr_stock_begin(vk_t *vk, unsigned mode)
{
   vk->views.hdr_stock = mode + 1;
   if (vk->views.hdr_stock_logged == vk->views.hdr_stock)
      return;
   vk->views.hdr_stock_logged = vk->views.hdr_stock;
   RARCH_LOG("[Vulkan] Stock views encoded straight into the HDR "
         "swapchain: mode %u.\n", mode);
}

/* Whether the main window's views, every one drawn (@shown) a stock
 * view straight from the frame (@direct), go into the HDR swapchain
 * encoded as they draw, not through FP16 and the HDR game pass; not
 * into the canvas the anaglyph and interlaced blends read (@blend), nor
 * with a preset whose chains write the encoding, nor with a translucent
 * placement (@translucent), which blends on SDR values in FP16 */
static bool vulkan_views_stock_encodes(const vk_t *vk, unsigned shown,
      unsigned direct, bool blend, bool translucent)
{
   return !(shown & ~direct) && !blend && !translucent && vk->views.fp16
      && vk->pipelines.stock_rect_hdr != VK_NULL_HANDLE;
}

/* views.encoded for the main window: under HDR output, a views preset
 * writing the swapchain's encoding draws straight into it; one writing
 * HDR10 under scRGB leaves PQ in FP16, which the HDR game pass's mode 3
 * decodes */
static unsigned vulkan_views_encoded(vk_t *vk, void *filter_chain)
{
   if (!(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE))
      return 0;
   if (!vk->views.fp16)
      return (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 3 : 2;
   return (vulkan_hdr_source_mode(vk, NULL, filter_chain) == 3) ? 2 : 0;
}
#endif

/* Draws rectangle v of texture src over vp, cut to sci, as the stock
 * chain draws its copy: the same texels, stopping at v's edge as at an
 * image's. */
static void vulkan_views_draw_stock(vk_t *vk, struct vk_texture *src,
      const struct retro_video_view *v, const VkViewport *vp,
      const VkRect2D *sci, const math_matrix_4x4 *mvp, VkSampler sampler,
      const float *compose)
{
   struct stock_uniform
   {
      math_matrix_4x4 mvp;
      float clamp[4];
   };
   struct vk_draw_triangles call;
   struct vk_buffer_range range, uniform;
   VkViewport saved_vp = vk->vk_vp;
   VkRect2D saved_sci  = vk->tracker.scissor;
   uint32_t saved_flag = vk->flags & VK_FLAG_TRACKER_USE_SCISSOR;
   VkPipeline blend    = vk->pipelines.stock_rect_blend;
   float tw            = (float)VIDEO_SCALE_W(src->dims);
   float th            = (float)VIDEO_SCALE_H(src->dims);
   float u0            = (float)v->x / tw;
   float v0            = (float)v->y / th;
   float uw            = (float)v->width  / tw;
   float vh            = (float)v->height / th;

   call.pipeline     = vk->pipelines.stock_rect;
   call.uniform      = NULL;
   call.uniform_size = sizeof(struct stock_uniform);
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->views.hdr_stock)
   {
      call.pipeline     = vk->views.stock_pipeline
         ? vk->views.stock_pipeline
         : (vk->flags & VK_FLAG_SDR_PIPELINE)
         ? vk->pipelines.stock_rect_hdr_sdr : vk->pipelines.stock_rect_hdr;
      call.uniform_size = sizeof(vulkan_hdr_uniform_t);
      blend             = VK_NULL_HANDLE;
   }
   else
#endif
   if (vk->views.target)
   {
      call.pipeline     = vk->views.stock_pipeline;
      blend             = vk->views.blend_pipeline;
   }
   else if (vk->views.on_unorm)
   {
      call.pipeline = vk->views.compose_stock;
      blend         = vk->views.compose_inset;
   }
#ifdef VULKAN_HDR_SWAPCHAIN
   else if (vk->flags & VK_FLAG_SDR_PIPELINE)
   {
      call.pipeline     = vk->pipelines.stock_rect_sdr;
      blend             = vk->pipelines.stock_rect_sdr_blend;
   }
#endif
   /* At VV_ALPHA's alpha through the pass's blend twin, else solid */
   if (!vk->views.alpha)
      blend          = VK_NULL_HANDLE;
   if (blend)
      call.pipeline  = blend;
   if (compose)
   {
      call.pipeline     = vk->views.on_unorm
         ? vk->views.compose_unorm[(unsigned)compose[1]]
         : vk->views.compose[(unsigned)compose[1]];
      call.uniform_size = sizeof(struct stock_uniform) + 4 * sizeof(float);
      blend             = VK_NULL_HANDLE;
   }
   if (!call.pipeline || !vulkan_buffer_chain_alloc(vk->context,
            &vk->chain->ubo, call.uniform_size, &uniform))
      return;

   /* Compose takes precedence over HDR. Write only the selected layout
    * into the mapped range, without reading back from device memory. */
#ifdef VULKAN_HDR_SWAPCHAIN
   if (!compose && vk->views.hdr_stock)
   {
      vulkan_hdr_uniform_t *hdr = (vulkan_hdr_uniform_t*)uniform.data;
      const vulkan_hdr_uniform_t *params = &vk->hdr.ubo_values;
      hdr->mvp              = *mvp;
      hdr->not_used1.width  = u0 + 0.5f / tw;
      hdr->not_used1.height = v0 + 0.5f / th;
      hdr->not_used1.pad0   = u0 + uw - 0.5f / tw;
      hdr->not_used1.pad1   = v0 + vh - 0.5f / th;
      hdr->not_used2        = params->not_used2;
      hdr->paper_white_nits = vk->views.hdr_stock_nits > 0.0f
         ? vk->views.hdr_stock_nits : params->paper_white_nits;
      hdr->subpixel_layout  = params->subpixel_layout;
      hdr->scanlines        = params->scanlines;
      hdr->expand_gamut     = params->expand_gamut;
      vulkan_hdr_ubo_mode(hdr, vk->views.hdr_stock - 1);
   }
   else
#endif
   {
      struct stock_uniform *ubo = (struct stock_uniform*)uniform.data;
      ubo->mvp      = *mvp;
      ubo->clamp[0] = u0 + 0.5f / tw;
      ubo->clamp[1] = v0 + 0.5f / th;
      ubo->clamp[2] = u0 + uw - 0.5f / tw;
      ubo->clamp[3] = v0 + vh - 0.5f / th;
      if (compose)
         memcpy((uint8_t*)uniform.data + sizeof(*ubo), compose,
               4 * sizeof(float));
   }

   vk->vk_vp            = *vp;
   vk->tracker.scissor  = *sci;
   vk->flags           |= VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;

   call.texture      = src;
   call.sampler      = sampler;
   call.vbo          = &range;
   call.vertices     = 4;
   if (     vulkan_draw_bind_lent(vk, &call, &uniform)
         && vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
            4 * sizeof(struct vk_vertex), &range))
   {
      struct vk_vertex *pv = (struct vk_vertex*)range.data;
      /* After the bind: binding a pipeline with them static unsets them */
      if (blend)
      {
         float c[4];
         c[0] = c[1] = c[2] = 0.0f;
         c[3] = (float)vk->views.alpha / 255.0f;
         vkCmdSetBlendConstants(vk->cmd, c);
      }
      VULKAN_WRITE_QUAD_VBO(pv, 0.0f, 0.0f, 1.0f, 1.0f,
            u0, v0, uw, vh, RGBA16_WHITE);
      vkCmdBindVertexBuffers(vk->cmd, 0, 1, &range.buffer, &range.offset);
      if (     vk->quad_ibo.buffer != VK_NULL_HANDLE
            && vk->quad_ibo.num_quads >= 1)
      {
         vkCmdBindIndexBuffer(vk->cmd, vk->quad_ibo.buffer,
               0, VK_INDEX_TYPE_UINT16);
         vkCmdDrawIndexed(vk->cmd, 6, 1, 0, 0, 0);
      }
      else
         vkCmdDraw(vk->cmd, 4, 1, 0, 0);
   }

   vk->vk_vp            = saved_vp;
   vk->tracker.scissor  = saved_sci;
   vk->flags            = (vk->flags & ~VK_FLAG_TRACKER_USE_SCISSOR)
      | saved_flag;
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
}

static void vulkan_views_sci(const video_views_rect_t *r, VkRect2D *sci)
{
   sci->offset.x      = VIDEO_POS_X(r->pos);
   sci->offset.y      = VIDEO_POS_Y(r->pos);
   sci->extent.width  = VIDEO_SCALE_W(r->dims);
   sci->extent.height = VIDEO_SCALE_H(r->dims);
}

static void vulkan_views_draw_final(vk_t *vk, vulkan_filter_chain_t *fc,
      const VkViewport *vp, const VkRect2D *sci, const math_matrix_4x4 *mvp,
      bool again)
{
   if (     vk->views.on_unorm
         && !vulkan_filter_chain_use_final_target(fc, vk->views.compose_pass))
      return;
   vulkan_filter_chain_set_scissor(fc, sci);
   if (again)
      vulkan_filter_chain_build_viewport_pass_again(fc, vk->cmd, vp, mvp->data);
   else
      vulkan_filter_chain_build_viewport_pass(fc, vk->cmd, vp, mvp->data);
   vulkan_filter_chain_set_scissor(fc, NULL);
   if (vk->views.on_unorm)
      vulkan_filter_chain_use_final_target(fc, VK_NULL_HANDLE);
}

/* A placement straight from the frame, as the stock chain draws it,
 * sampled nearest with @nearest, encoded where the target holds encoded
 * values. Chain passes beside it may have bound their own pipeline. */
static void vulkan_views_draw_direct(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   VkViewport vp;
   VkRect2D sci;
   const video_views_map_t *map = vk->views.map
      ? vk->views.map : &d->video_info->views;
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned hdr_stock   = vk->views.hdr_stock;
#endif
   vulkan_views_vp(dst, &vp);
   vulkan_views_sci(cut, &sci);
   vk->tracker.pipeline = VK_NULL_HANDLE;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (!hdr_stock)
      vk->views.hdr_stock = vk->views.encoded;
#endif
   vulkan_views_draw_stock(vk, d->direct, &map->views[view],
         &vp, &sci, &vk->mvp, nearest
         ? vk->samplers.nearest : vk->samplers.linear, NULL);
#ifdef VULKAN_HDR_SWAPCHAIN
   vk->views.hdr_stock = hdr_stock;
#endif
}

/* A map's image_tex whole over @dst, cut to @cut, its first row at the
 * top and never turned, encoded and solid where the target holds
 * encoded values; or screen @screen's chain @fc's final pass, its
 * Filter the chain's. A chain's last pass may have bound its own
 * pipeline. */
static void vulkan_views_draw_image(vk_t *vk, unsigned screen,
      uintptr_t image_tex, const video_views_rect_t *dst,
      const video_views_rect_t *cut, bool nearest, vulkan_filter_chain_t *fc)
{
   VkViewport vp;
   VkRect2D sci;
   struct retro_video_view whole;
   struct vk_texture *tex = (struct vk_texture*)image_tex;
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned hdr_stock     = vk->views.hdr_stock;
#endif

   if (fc)
   {
      vulkan_views_vp(dst, &vp);
      vulkan_views_sci(cut, &sci);
      vulkan_views_draw_final(vk, fc, &vp, &sci, &vk->mvp_no_rot,
            (vk->views.image_drawn & (1u << screen)) != 0);
      vk->views.image_drawn |= 1u << screen;
      return;
   }
   if (!vk->pipelines.stock_rect)
      return;
   whole.x              = 0;
   whole.y              = 0;
   whole.width          = VIDEO_SCALE_W(tex->dims);
   whole.height         = VIDEO_SCALE_H(tex->dims);
   whole.screen         = 0;
   whole.eye            = 0;
   whole.aspect_ratio   = 0.0f;
   vulkan_views_vp(dst, &vp);
   vulkan_views_sci(cut, &sci);
   vk->tracker.pipeline = VK_NULL_HANDLE;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (!hdr_stock)
      vk->views.hdr_stock = vk->views.encoded;
#endif
   vulkan_views_draw_stock(vk, tex, &whole, &vp, &sci, &vk->mvp_no_rot,
         nearest ? vk->samplers.nearest : vk->samplers.linear, NULL);
#ifdef VULKAN_HDR_SWAPCHAIN
   vk->views.hdr_stock = hdr_stock;
#endif
}

/* A placement through its view's chain */
static void vulkan_views_draw_pass(vk_t *vk, vulkan_filter_chain_t *fc,
      const video_views_rect_t *dst, const video_views_rect_t *cut, bool again)
{
   VkViewport vp;
   VkRect2D sci;
   vulkan_views_vp(dst, &vp);
   vulkan_views_sci(cut, &sci);
   vulkan_views_draw_final(vk, fc, &vp, &sci, &vk->mvp, again);
}

/* Borrow the unit projection for upright views. The other three are
 * quarter turns about the centre in clip space. */
static const math_matrix_4x4 *vulkan_views_turn_mvp(const vk_t *vk,
      unsigned turn)
{
   static const math_matrix_4x4 rotated[3] = {
      {{ 0,-2,0,0,  2, 0,0,0,  0,0,-1,0, -1, 1,0,1 }},
      {{-2, 0,0,0,  0,-2,0,0,  0,0,-1,0,  1, 1,0,1 }},
      {{ 0, 2,0,0, -2, 0,0,0,  0,0,-1,0,  1,-1,0,1 }}
   };
   turn &= 3u;
   return turn ? &rotated[turn - 1] : &vk->mvp_no_rot;
}

/* The cut describes a rectangle after the turn, in normalized units. */
static const math_matrix_4x4 *vulkan_views_member_mvp(const vk_t *vk,
      const video_views_placement_t *p, math_matrix_4x4 *mvp)
{
   static const float turn_xy[4][2] = {
      { 1.0f, 0.0f }, { 0.0f, 1.0f }, { -1.0f, 0.0f }, { 0.0f, -1.0f }
   };
   unsigned turn = VIDEO_VIEWS_PLACEMENT_TURN(p->flags);
   if (!(p->flags & VIDEO_VIEWS_PLACEMENT_CUT))
      return vulkan_views_turn_mvp(vk, turn);
   {
      float c = turn_xy[turn][0];
      float s = turn_xy[turn][1];
      float xx = c, xy = s, yx = -s, yy = c;
      float tx, ty;
      xx /= p->src.width;
      xy /= p->src.width;
      yx /= p->src.height;
      yy /= p->src.height;
      tx = (1.0f - 2.0f * p->src.x) / p->src.width - 1.0f;
      ty = (1.0f - 2.0f * p->src.y) / p->src.height - 1.0f;
      video_mvp_affine(mvp->data, vk->mvp_no_rot.data,
            xx, xy, yx, yy, tx, ty, 1);
   }
   return mvp;
}

static void vulkan_views_texture(const struct vk_image *img,
      unsigned dims, VkFormat format, struct vk_texture *tex);

static void vulkan_views_compose(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      vulkan_filter_chain_t *fc, bool nearest, bool again)
{
   const video_views_map_t *map = &d->video_info->views;
   unsigned flags      = p->flags;
   bool image          = (flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0;
   bool blank          = (flags & VIDEO_VIEWS_PLACEMENT_BLANK) != 0;
   bool layer          = (flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
   bool member         = map->stack.count && d->compose_ready
      && (layer || (flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT));
   unsigned screen     = image ? p->view : map->views[p->view].screen;
   unsigned slot       = d->layout
      ? (unsigned)(p - d->layout->placements) : 0;
   bool staged         = member && (d->shaded_members & (1u << slot));
   bool encode         = false;
   unsigned style      = layer ? VIDEO_VIEWS_PLACEMENT_BLEND(flags)
      : RETRO_VIDEO_SCREEN_BLEND_NONE;
   struct vk_texture shaded, *tex;
   struct retro_video_view whole;
   const struct retro_video_view *src;
   math_matrix_4x4 cut_mvp;
   const math_matrix_4x4 *mvp;
   VkViewport vp;
   VkRect2D sci;
   float opts[4];
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned hdr_stock = vk->views.hdr_stock;
#endif
   if (layer && (!member
            || (!vk->views.on_unorm && !vk->views.compose_direct)))
      return;
   if (staged)
      mvp = &vk->mvp_no_rot;
   else
      mvp = vulkan_views_member_mvp(vk, p, &cut_mvp);
   vulkan_views_vp(dst, &vp);
   vulkan_views_sci(cut, &sci);
   if (fc && !staged)
   {
      if (!layer)
         vulkan_views_draw_final(vk, fc, &vp, &sci, mvp, again);
      return;
   }
   if (staged || blank || image)
   {
      if (staged)
      {
         vulkan_views_texture(&vk->views.members[slot],
               vk->views.member_targets[slot].dims,
               VK_FORMAT_R8G8B8A8_UNORM, &shaded);
         tex     = &shaded;
         nearest = true;
      }
      else
         tex = blank ? &vk->default_texture
            : (struct vk_texture*)map->image_tex[p->view];
      whole.x            = 0;
      whole.y            = 0;
      whole.width        = VIDEO_SCALE_W(staged ? dst->dims : tex->dims);
      whole.height       = VIDEO_SCALE_H(staged ? dst->dims : tex->dims);
      whole.screen       = 0;
      whole.eye          = 0;
      whole.aspect_ratio = 0.0f;
      src = &whole;
   }
   else
   {
      VkFormat fmt;
      tex = d->direct;
      fmt = tex->format;
      if (     vk->hw.image && (tex->view == vk->hw.image->image_view
               || tex->view == vk->chain->hw_level_view))
         fmt = vk->hw.image->create_info.format;
      /* A core's image may not allow a UNORM view: blend what the
       * sRGB view decodes, encoded again. */
      encode = member && vulkan_srgb_to_unorm(fmt) != VK_FORMAT_UNDEFINED;
      src = &(vk->views.map ? vk->views.map : map)->views[p->view];
   }
   vk->tracker.pipeline = VK_NULL_HANDLE;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (!hdr_stock && !member)
      vk->views.hdr_stock = vk->views.encoded;
#endif
   opts[0] = layer ? map->stack.layers[screen].opacity : 1.0f;
   opts[1] = (float)style;
   opts[2] = blank ? -1.0f
      : (float)(image && (map->image_argb & (1u << p->view)));
   opts[3] = (float)(!nearest) + (encode ? 2.0f : 0.0f);
   vulkan_views_draw_stock(vk, tex, src, &vp, &sci, mvp,
         nearest ? vk->samplers.nearest : vk->samplers.linear,
         member && (vk->views.on_unorm || vk->views.compose_direct)
            ? opts : NULL);
#ifdef VULKAN_HDR_SWAPCHAIN
   vk->views.hdr_stock = hdr_stock;
#endif
}

/* @cut black at @alpha, for a blank inset: a black quad at that vertex
 * alpha with @mvp through the pass's alpha_blend, or a second output's
 * premult, else cleared (solid, the pass has none, or the target holds
 * encoded values) */
static void vulkan_views_fill(vk_t *vk, const video_views_rect_t *cut,
      const math_matrix_4x4 *mvp, unsigned alpha)
{
   VkPipeline pipeline = vk->pipelines.alpha_blend;
   if (vk->views.target)
      pipeline = vk->views.fill_pipeline;
   else if (vk->views.on_unorm)
      pipeline = vk->views.compose_fill;
#ifdef VULKAN_HDR_SWAPCHAIN
   else if (vk->flags & VK_FLAG_SDR_PIPELINE)
      pipeline = vk->pipelines.alpha_blend_sdr;
   if (vk->views.encoded)
      pipeline = VK_NULL_HANDLE;
#endif
   if (alpha >= 255 || !pipeline)
   {
      VkClearAttachment clear;
      VkClearRect rect;
      clear.aspectMask                  = VK_IMAGE_ASPECT_COLOR_BIT;
      clear.colorAttachment             = 0;
      clear.clearValue.color.float32[0] = 0.0f;
      clear.clearValue.color.float32[1] = 0.0f;
      clear.clearValue.color.float32[2] = 0.0f;
      clear.clearValue.color.float32[3] = 0.0f;
      vulkan_views_sci(cut, &rect.rect);
      rect.baseArrayLayer               = 0;
      rect.layerCount                   = 1;
      vkCmdClearAttachments(vk->cmd, 1, &clear, 1, &rect);
   }
   else
   {
      float black[4];
      struct vk_draw_quad quad;
      VkViewport saved_vp = vk->vk_vp;
      VkRect2D saved_sci  = vk->tracker.scissor;
      uint32_t saved_flag = vk->flags & VK_FLAG_TRACKER_USE_SCISSOR;

      black[0] = black[1] = black[2] = 0.0f;
      black[3] = (float)alpha / 255.0f;
      vulkan_views_vp(cut, &vk->vk_vp);
      vulkan_views_sci(cut, &vk->tracker.scissor);
      vk->flags           |= VK_FLAG_TRACKER_USE_SCISSOR;
      /* A chain's last pass may have bound its own pipeline and set */
      vk->tracker.pipeline = VK_NULL_HANDLE;
      vk->tracker.view     = VK_NULL_HANDLE;

      quad.pipeline = pipeline;
      quad.texture  = &vk->display.blank_texture;
      quad.sampler  = vk->samplers.nearest;
      quad.mvp      = mvp;
      quad.color    = rgba16_pack(black);
      vulkan_draw_quad(vk, &quad);

      vk->vk_vp            = saved_vp;
      vk->tracker.scissor  = saved_sci;
      vk->flags            = (vk->flags & ~VK_FLAG_TRACKER_USE_SCISSOR)
         | saved_flag;
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   }
}

/* Draws the placements into the current render pass, a target of size
 * dims, with the same all_areas and dims that vulkan_views_prepare()
 * was given. With direct, the frame's texture, views draw straight
 * from it. */
static void vulkan_views_draw(vk_t *vk, const video_frame_info_t *video_info,
      vulkan_filter_chain_t **chains, const video_views_picks_t *picks,
      bool all_areas, unsigned dims, struct vk_texture *direct)
{
   struct vulkan_views_draw_ctx d;
   d.video_info     = video_info;
   d.layout         = &video_info->views_layout;
   d.direct         = direct;
   d.shaded_members = vk->views.shaded_members;
   d.compose_ready  = vk->views.compose_ready;
   vulkan_vv_draw_placements(vk, &d, &video_info->views_layout, chains,
         all_areas, dims, picks, direct ? picks->stocked : 0);
}

static void vulkan_views_end_frame(vk_t *vk,
      const video_frame_info_t *video_info, vulkan_filter_chain_t **chains,
      unsigned direct)
{
   unsigned i;
   const video_views_map_t *map = vk->views.map
      ? vk->views.map : &video_info->views;
   for (i = 0; i < map->num_views; i++)
      if (chains[i] && !(direct & (1u << i)))
         vulkan_filter_chain_end_frame(chains[i], vk->cmd);
}

/* Hands img to this frame slot, which destroys it when it next comes
 * round, after every frame that could have used it. */
static bool vulkan_views_retire(vk_t *vk, struct vk_image *img)
{
   unsigned i;
   if (!img->image)
      return true;
   for (i = 0; i < ARRAY_SIZE(vk->chain->view_retired); i++)
      if (!vk->chain->view_retired[i].image)
         break;
   if (i == ARRAY_SIZE(vk->chain->view_retired))
      return false;
   vk->chain->view_retired[i] = *img;
   memset(img, 0, sizeof(*img));
   return true;
}

#ifdef HAVE_VIDEO_WINDOWS
/* A screen window's image in *@format under *@pass, as the windows'
 * chains target: true for FP16 under sdr_render_pass with HDR output,
 * also where the views' preset writes HDR (its windows draw stock
 * chains), else the main window's format under views.render_pass */
static bool vulkan_window_image_target(const vk_t *vk, VkFormat *format,
      VkRenderPass *pass)
{
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
   {
      *format = VK_FORMAT_R16G16B16A16_SFLOAT;
      *pass   = vk->sdr_render_pass;
      return true;
   }
   *format = vk->context->swapchain_format;
   *pass   = vk->views.render_pass;
   return false;
}
#endif

/* Makes img a target sized dims: the UI layers in their format and
 * render pass, the canvas in the window's, a screen window's image as
 * vulkan_window_image_target() gives it. */
static bool vulkan_views_make(vk_t *vk, struct vk_image *img, unsigned dims)
{
   const VkPhysicalDeviceLimits *lim = &vk->context->gpu_properties.limits;
   unsigned w                        = VIDEO_SCALE_W(dims);
   unsigned h                        = VIDEO_SCALE_H(dims);
   VkFormat format                   = vk->views.ui_format;
   VkRenderPass pass                 = vk->views.ui_render_pass;
   unsigned i;
   /* The canvas: FP16 while the views draw into it */
   if (img == &vk->views.canvas)
   {
      vk->views.canvas_fp16 = vk->views.fp16;
      format = vk->views.fp16
         ? VK_FORMAT_R16G16B16A16_SFLOAT : vk->context->swapchain_format;
      pass   = vk->views.fp16 ? vk->sdr_render_pass : vk->views.render_pass;
   }
#ifdef HAVE_VIDEO_WINDOWS
   else if (img != &vk->views.ui && img != &vk->windows.ui)
   {
      unsigned win_idx;
      bool want_unorm = false;
      for (win_idx = 1; win_idx < RETRO_VIDEO_VIEWS_MAX; win_idx++)
         if (img == &vk->windows.win[win_idx].hdr)
         {
            want_unorm = vk->windows.win[win_idx].hdr_want_unorm;
            break;
         }
      if (want_unorm)
      {
         format = VK_FORMAT_R8G8B8A8_UNORM;
         pass   = vk->views.compose_pass;
      }
      else
         vulkan_window_image_target(vk, &format, &pass);
   }
#endif
   for (i = 0; i < VIDEO_VIEWS_MAX_PLACEMENTS; i++)
      if (img == &vk->views.members[i])
         break;
   if (img == &vk->views.stack_canvas || i < VIDEO_VIEWS_MAX_PLACEMENTS)
   {
      format = VK_FORMAT_R8G8B8A8_UNORM;
      pass   = vk->views.compose_pass;
   }
   /* A canvas twice the window's width can pass the device's limits. */
   if (     w <= lim->maxImageDimension2D && h <= lim->maxImageDimension2D
         && w <= lim->maxFramebufferWidth && h <= lim->maxFramebufferHeight)
   {
      vulkan_init_render_target(img, dims, format, pass, vk->context);
      if (img->memory && img->framebuffer)
         return true;
      vulkan_destroy_hdr_buffer(vk->context->device, img);
   }
   RARCH_WARN("[Vulkan] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", w, h);
   return false;
}

/* Begins render_pass on img, sized dims, cleared. The barrier waits for
 * the earlier frames that sample img. */
static void vulkan_views_begin_clear(vk_t *vk, const struct vk_image *img,
      unsigned dims, VkRenderPass render_pass, float alpha)
{
   VkRenderPassBeginInfo rp;
   VkClearValue clear;

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, img->image,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

   clear.color.float32[0] = 0.0f;
   clear.color.float32[1] = 0.0f;
   clear.color.float32[2] = 0.0f;
   clear.color.float32[3] = alpha;
   rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.pNext                    = NULL;
   rp.renderPass               = render_pass;
   rp.framebuffer              = img->framebuffer;
   rp.renderArea.offset.x      = 0;
   rp.renderArea.offset.y      = 0;
   rp.renderArea.extent.width  = VIDEO_SCALE_W(dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(dims);
   rp.clearValueCount          = 1;
   rp.pClearValues             = &clear;
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   vk->tracker.pipeline = VK_NULL_HANDLE;
}

static void vulkan_views_begin(vk_t *vk, const struct vk_image *img,
      unsigned dims, VkRenderPass render_pass)
{
   vulkan_views_begin_clear(vk, img, dims, render_pass, 0.0f);
}

/* Ends it, with img ready for the fragment shaders that sample it. */
static void vulkan_views_end(vk_t *vk, const struct vk_image *img)
{
   vkCmdEndRenderPass(vk->cmd);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, img->image,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

static vulkan_filter_chain_t *vulkan_views_placement_chain(
      const video_frame_info_t *info, const video_views_placement_t *p,
      vulkan_filter_chain_t **chains, const video_views_picks_t *picks,
      unsigned direct)
{
   if (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
      return info->views.image_tex[p->view]
         ? (vulkan_filter_chain_t*)picks->image[p->view] : NULL;
   return (direct & (1u << p->view)) ? NULL : chains[p->view];
}

static VkFormat vulkan_srgb_to_unorm(VkFormat format)
{
   switch (format)
   {
      case VK_FORMAT_R8_SRGB:
         return VK_FORMAT_R8_UNORM;
      case VK_FORMAT_R8G8_SRGB:
         return VK_FORMAT_R8G8_UNORM;
      case VK_FORMAT_R8G8B8_SRGB:
         return VK_FORMAT_R8G8B8_UNORM;
      case VK_FORMAT_B8G8R8_SRGB:
         return VK_FORMAT_B8G8R8_UNORM;
      case VK_FORMAT_R8G8B8A8_SRGB:
         return VK_FORMAT_R8G8B8A8_UNORM;
      case VK_FORMAT_B8G8R8A8_SRGB:
         return VK_FORMAT_B8G8R8A8_UNORM;
      case VK_FORMAT_A8B8G8R8_SRGB_PACK32:
         return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
      default:
         return VK_FORMAT_UNDEFINED;
   }
}

/* Pick every target before recording the frame, so one failed member
 * can withdraw the entire stack without dropping the root or its preset. */
static VIDEO_NOINLINE bool vulkan_views_prepare_members_for(vk_t *vk,
      const video_frame_info_t *info, const video_views_layout_t *layout,
      vulkan_filter_chain_t **chains, const video_views_picks_t *picks,
      unsigned direct, bool all_areas, unsigned dims, bool unorm,
      unsigned *shaded_out)
{
   unsigned i;
   *shaded_out = 0;
   for (i = 0; i < layout->num_placements; i++)
   {
      const video_views_placement_t *p = &layout->placements[i];
      bool member = (p->flags & (VIDEO_VIEWS_PLACEMENT_LAYER
               | VIDEO_VIEWS_PLACEMENT_STACK_ROOT)) != 0;
      vulkan_filter_chain_t *fc;
      video_views_rect_t cut;
      if (     (!unorm && !member)
            || (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
            || (!all_areas && p->area)
            || !video_views_visible(layout, p, dims, &cut))
         continue;
      fc = vulkan_views_placement_chain(info, p, chains, picks, direct);
      if (!fc)
         continue;
      if (!vulkan_filter_chain_use_final_target(fc, vk->views.compose_pass))
      {
         *shaded_out = 0;
         return false;
      }
      vulkan_filter_chain_use_final_target(fc, VK_NULL_HANDLE);
      if (member)
      {
         unsigned w        = (VIDEO_SCALE_W(p->dst.dims) + 63u) & ~63u;
         unsigned h        = (VIDEO_SCALE_H(p->dst.dims) + 63u) & ~63u;
         unsigned capacity = VIDEO_SCALE_MAX(p->dst.dims,
               VIDEO_SCALE_MIN(dims, VIDEO_SCALE_PACK(w, h)));
         unsigned slot_bit = 1u << i;
         video_views_target_t *t = &vk->views.member_targets[i];
         if (!vulkan_vv_target_ensure(vk, t, &vk->views.members[i],
                  VIDEO_SCALE_MAX(t->dims, capacity)))
         {
            if (!t->made)
               vk->views.member_images &= ~slot_bit;
            *shaded_out = 0;
            return false;
         }
         vk->views.member_images |= slot_bit;
         *shaded_out             |= slot_bit;
      }
   }
   return true;
}

static void vulkan_views_drop_members(vk_t *vk)
{
   unsigned i;
   for (i = 0; i < VIDEO_VIEWS_MAX_PLACEMENTS; i++)
   {
      unsigned slot_bit       = 1u << i;
      video_views_target_t *t = &vk->views.member_targets[i];
      if (t->made)
         vulkan_vv_target_drop(vk, t, &vk->views.members[i]);
      if (!t->made)
         vk->views.member_images &= ~slot_bit;
   }
}

/* Slang's last pass has its own state. Render it with the member's turn
 * and crop into a sampled target, leaving the blend until composition. */
static void vulkan_views_shade_members_for(vk_t *vk,
      const video_frame_info_t *info, const video_views_layout_t *layout,
      vulkan_filter_chain_t **chains, const video_views_picks_t *picks,
      unsigned shaded_members)
{
   unsigned i;
   unsigned packed_drawn = 0;
   unsigned image_drawn  = vk->views.image_drawn;
   if (!shaded_members)
      return;
   for (i = 0; i < layout->num_placements; i++)
   {
      unsigned slot_bit       = 1u << i;
      struct vk_image *img    = &vk->views.members[i];
      const video_views_placement_t *p;
      vulkan_filter_chain_t *fc;
      video_views_rect_t rect;
      VkViewport vp;
      VkRect2D sci;
      math_matrix_4x4 cut_mvp;
      const math_matrix_4x4 *mvp;
      unsigned *drawn, bit;
      if (!(shaded_members & slot_bit))
         continue;
      p     = &layout->placements[i];
      fc    = vulkan_views_placement_chain(info, p, chains, picks, 0);
      bit   = 1u << p->view;
      drawn = (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
         ? &image_drawn : &packed_drawn;
      retro_assert(fc);
      vulkan_filter_chain_use_final_target(fc, vk->views.compose_pass);
      rect.pos  = 0;
      rect.dims = p->dst.dims;
      vulkan_views_vp(&rect, &vp);
      vulkan_views_sci(&rect, &sci);
      mvp = vulkan_views_member_mvp(vk, p, &cut_mvp);
      vulkan_views_begin(vk, img, rect.dims, vk->views.compose_pass);
      vulkan_views_draw_final(vk, fc, &vp, &sci, mvp, (*drawn & bit) != 0);
      vulkan_views_end(vk, img);
      vulkan_filter_chain_use_final_target(fc, VK_NULL_HANDLE);
      *drawn |= bit;
   }
   vk->views.image_drawn = image_drawn;
}

/* Both eyes side by side for stereo resolve, or the window in UNORM
 * for the stack to finish before the window's output conversion. */
static void vulkan_views_canvas(vk_t *vk, const video_frame_info_t *video_info,
      vulkan_filter_chain_t **chains, const video_views_picks_t *picks,
      struct vk_texture *direct, bool all_areas, unsigned dims, bool stack,
      bool unorm)
{
   const struct vk_image *img = unorm ? &vk->views.stack_canvas
      : &vk->views.canvas;
   VkRenderPass pass = unorm ? vk->views.compose_pass
      : vk->views.canvas_fp16 ? vk->sdr_render_pass : vk->views.render_pass;
   vulkan_views_begin_clear(vk, img, dims, pass, stack ? 1.0f : 0.0f);
   if (!unorm && vk->views.canvas_fp16)
      vk->flags |= VK_FLAG_SDR_PIPELINE;
   vk->views.on_unorm = unorm;
   vulkan_views_draw(vk, video_info, chains, picks, all_areas, dims, direct);
   vk->views.on_unorm = false;
   vk->flags &= ~VK_FLAG_SDR_PIPELINE;
   vulkan_views_end(vk, img);
}

/* A vk_image as a texture vulkan_draw_quad can sample. */
static void vulkan_views_texture(const struct vk_image *img,
      unsigned dims, VkFormat format, struct vk_texture *tex)
{
   memset(tex, 0, sizeof(*tex));
   tex->image  = img->image;
   tex->view   = img->view;
   tex->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   tex->dims   = dims;
   tex->format = format;
   tex->type   = VULKAN_TEXTURE_DYNAMIC;
}


static unsigned gfx_display_vk_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   vk_t *vk = (vk_t*)data;
   unsigned small_dims = menu_bloom_dims(dims);
   unsigned i;
   bool sdr, floating;
   VkFormat format;
   VkRenderPass pass;
   if (     !vk || !small_dims || vk->bloom.failed
         || (!defer && !vk->bloom.target))
      return 0;
   sdr = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   if (!vk->bloom.float_target)
   {
      VkFormatProperties props;
      vkGetPhysicalDeviceFormatProperties(vk->context->gpu,
            VK_FORMAT_R16G16B16A16_SFLOAT, &props);
      vk->bloom.float_target = ((props.optimalTilingFeatures
               & (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            == (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
         ? 2 : 1;
   }
   floating = vk->bloom.float_target == 2;
   format = floating ? VK_FORMAT_R16G16B16A16_SFLOAT : vk->context->swapchain_format;
   pass = floating ? vk->sdr_render_pass : vk->views.render_pass;
   if (!pass || !(sdr ? vk->bloom.keep_sdr_pass : vk->keep_render_pass)
         || !vulkan_bloom_pipeline(vk, floating, false)
         || !vulkan_bloom_pipeline(vk, sdr, true))
      goto error;
   if (vk->bloom.dims != small_dims || vk->bloom.format != format)
   {
      for (i = 0; i < 2; i++)
         if (vk->chain->bloom_retired[i].image)
            return 0;
      for (i = 0; i < 2; i++)
      {
         vk->chain->bloom_retired[i] = vk->bloom.images[i];
         memset(&vk->bloom.images[i], 0, sizeof(vk->bloom.images[i]));
         vulkan_init_render_target(&vk->bloom.images[i], small_dims,
               format, pass, vk->context);
         if (!vk->bloom.images[i].memory || !vk->bloom.images[i].framebuffer)
            goto error;
      }
      vk->bloom.dims   = small_dims;
      vk->bloom.format = format;
      vk->bloom.passes = menu_bloom_plan(vk->bloom.plan, small_dims, floating);
   }
   /* Two composites cannot be split from the blurs */
   if (defer && !floating)
      return 0;
   vk->bloom.scissor = vk->tracker.scissor;
   vk->bloom.use_scissor = (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR) != 0;
   vk->tracker.scissor.offset.x = 0;
   vk->tracker.scissor.offset.y = 0;
   vk->tracker.scissor.extent.width = VIDEO_SCALE_W(small_dims);
   vk->tracker.scissor.extent.height = VIDEO_SCALE_H(small_dims);
   vk->flags |= VK_FLAG_TRACKER_USE_SCISSOR;
   if (!defer)
      vkCmdEndRenderPass(vk->cmd);
   vulkan_views_begin(vk, &vk->bloom.images[0], small_dims, pass);
   vk->bloom.active = true;
   return small_dims;
error:
   vk->bloom.failed = true;
   return 0;
}

/* One glow pass: into the target's pass, already open when it is the
 * composite, or into a small image, cleared or with add loaded. */
static void vulkan_bloom_pass(vk_t *vk, const menu_bloom_pass_t *pass,
      unsigned dims, bool open)
{
   bool sdr      = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   bool floating = vk->bloom.format == VK_FORMAT_R16G16B16A16_SFLOAT;
   bool output   = pass->dst == MENU_BLOOM_OUTPUT;
   unsigned target_dims = output ? dims : vk->bloom.dims;
   struct vk_texture tex;
   struct vk_draw_triangles call;
   if (output && !open)
   {
      VkRenderPassBeginInfo rp;
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->bloom.target->image,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
      rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rp.pNext = NULL;
      rp.renderPass = sdr ? vk->bloom.keep_sdr_pass : vk->keep_render_pass;
      rp.framebuffer = vk->bloom.target->framebuffer;
      rp.renderArea.offset.x = 0;
      rp.renderArea.offset.y = 0;
      rp.renderArea.extent.width = VIDEO_SCALE_W(dims);
      rp.renderArea.extent.height = VIDEO_SCALE_H(dims);
      rp.clearValueCount = 0;
      rp.pClearValues = NULL;
      vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   }
   else if (!output && pass->add)
   {
      VkRenderPassBeginInfo rp;
      const struct vk_image *img = &vk->bloom.images[pass->dst];
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, img->image,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_SHADER_READ_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
      rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rp.pNext = NULL;
      rp.renderPass = floating ? vk->bloom.keep_sdr_pass : vk->keep_render_pass;
      rp.framebuffer = img->framebuffer;
      rp.renderArea.offset.x = 0;
      rp.renderArea.offset.y = 0;
      rp.renderArea.extent.width = VIDEO_SCALE_W(target_dims);
      rp.renderArea.extent.height = VIDEO_SCALE_H(target_dims);
      rp.clearValueCount = 0;
      rp.pClearValues = NULL;
      vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   }
   else if (!output)
      vulkan_views_begin(vk, &vk->bloom.images[pass->dst], target_dims,
            floating ? vk->sdr_render_pass : vk->views.render_pass);
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->vk_vp.x = vk->vk_vp.y = 0.0f;
   vk->vk_vp.width = VIDEO_SCALE_W(target_dims);
   vk->vk_vp.height = VIDEO_SCALE_H(target_dims);
   vk->vk_vp.minDepth = 0.0f;
   vk->vk_vp.maxDepth = 1.0f;
   vk->tracker.scissor.offset.x = 0;
   vk->tracker.scissor.offset.y = 0;
   vk->tracker.scissor.extent.width = VIDEO_SCALE_W(target_dims);
   vk->tracker.scissor.extent.height = VIDEO_SCALE_H(target_dims);
   vulkan_views_texture(&vk->bloom.images[pass->src],
         vk->bloom.dims, vk->bloom.format, &tex);
   call.pipeline = vulkan_bloom_pipeline(vk, output ? sdr : floating,
         pass->add);
   call.texture = &tex;
   call.sampler = vk->samplers.linear;
   call.uniform = pass->params;
   call.uniform_size = sizeof(pass->params);
   call.vbo = NULL;
   call.vertices = 4;
   if (vulkan_draw_bind(vk, &call))
      vkCmdDraw(vk->cmd, 4, 1, 0, 0);
   if (!output)
      vulkan_views_end(vk, &vk->bloom.images[pass->dst]);
}

static void gfx_display_vk_bloom_end(void *data, unsigned dims, bool defer)
{
   vk_t *vk = (vk_t*)data;
   unsigned i;
   vulkan_views_end(vk, &vk->bloom.images[0]);
   for (i = 0; i < vk->bloom.passes; i++)
   {
      const menu_bloom_pass_t *pass = &vk->bloom.plan[i];
      if (pass->dst == MENU_BLOOM_OUTPUT)
      {
         if (defer)
            continue;
         vulkan_bloom_pass(vk, pass, dims, false);
         /* The last one leaves the target's pass open, as begin found it */
         if (i + 1 < vk->bloom.passes)
            vkCmdEndRenderPass(vk->cmd);
      }
      else
         vulkan_bloom_pass(vk, pass, dims, false);
   }
   vk->bloom.active = false;
   vk->tracker.scissor = vk->bloom.scissor;
   if (!vk->bloom.use_scissor)
      vk->flags &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
}

/* One separable pass of the glow's shader, as a plain blur. */
static void vulkan_blur_pass(vk_t *vk, const menu_bloom_pass_t *step,
      VkRenderPass pass, bool floating)
{
   struct vk_texture tex;
   struct vk_draw_triangles call;
   unsigned dims     = vk->blur.dims;
   unsigned src_dims = step->src == MENU_BLUR_COPY
      ? MENU_BLUR_COPY_DIMS(dims) : dims;
   vulkan_views_begin(vk, &vk->blur.images[step->dst], dims, pass);
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->vk_vp.x = vk->vk_vp.y = 0.0f;
   vk->vk_vp.width  = VIDEO_SCALE_W(dims);
   vk->vk_vp.height = VIDEO_SCALE_H(dims);
   vk->vk_vp.minDepth = 0.0f;
   vk->vk_vp.maxDepth = 1.0f;
   vk->tracker.scissor.offset.x = 0;
   vk->tracker.scissor.offset.y = 0;
   vk->tracker.scissor.extent.width  = VIDEO_SCALE_W(dims);
   vk->tracker.scissor.extent.height = VIDEO_SCALE_H(dims);
   vulkan_views_texture(&vk->blur.images[step->src], src_dims,
         vk->blur.format, &tex);
   call.pipeline     = vulkan_bloom_pipeline(vk, floating, false);
   call.texture      = &tex;
   call.sampler      = vk->samplers.linear;
   call.uniform      = step->params;
   call.uniform_size = sizeof(step->params);
   call.vbo          = NULL;
   call.vertices     = 4;
   if (vulkan_draw_bind(vk, &call))
      vkCmdDraw(vk->cmd, 4, 1, 0, 0);
   vulkan_views_end(vk, &vk->blur.images[step->dst]);
}

static bool gfx_display_vk_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   vk_t *vk = (vk_t*)data;
   const struct vk_image *target;
   unsigned blur_size, i;
   int x0, y0, x1, y1;
   bool sdr, floating;
   VkFormat format;
   VkRenderPass pass;
   VkImageBlit blit;
   VkRect2D scissor;
   VkViewport vp;
   bool use_scissor;
   struct vk_texture tex;
   struct vk_draw_triangles call;
   VkRenderPassBeginInfo rp;
   VkPipeline mix;
   float params[4];
   float blend[4];
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];

   if (!vk || vk->blur.failed || vk->bloom.active
         || !(target = vk->bloom.target) || !target->image
         || !target->framebuffer)
      return false;
   sdr = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   /* Clipped to the output; nothing left, nothing to blur */
   x0 = x < 0 ? 0 : x;
   y0 = y < 0 ? 0 : y;
   x1 = x + (int)VIDEO_SCALE_W(dims);
   y1 = y + (int)VIDEO_SCALE_H(dims);
   if (x1 > (int)VIDEO_SCALE_W(video_dims)) x1 = (int)VIDEO_SCALE_W(video_dims);
   if (y1 > (int)VIDEO_SCALE_H(video_dims)) y1 = (int)VIDEO_SCALE_H(video_dims);
   if (x1 - x0 < 8 || y1 - y0 < 8)
      return false;
   blur_size = menu_blur_dims(VIDEO_SCALE_PACK(x1 - x0, y1 - y0));

   /* The glow's choice of format and pass, and its blur shader */
   if (!vk->bloom.float_target)
   {
      VkFormatProperties props;
      vkGetPhysicalDeviceFormatProperties(vk->context->gpu,
            VK_FORMAT_R16G16B16A16_SFLOAT, &props);
      vk->bloom.float_target = ((props.optimalTilingFeatures
               & (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
            == (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))
         ? 2 : 1;
   }
   floating = vk->bloom.float_target == 2;
   format   = floating ? VK_FORMAT_R16G16B16A16_SFLOAT
      : vk->context->swapchain_format;
   pass     = floating ? vk->sdr_render_pass : vk->views.render_pass;
   if (     !pass || !(sdr ? vk->bloom.keep_sdr_pass : vk->keep_render_pass)
         || !vulkan_bloom_pipeline(vk, floating, false)
         || !(mix = vulkan_bloom_make(vk, sdr, VK_BLOOM_MIX,
                  &vk->blur.mix[sdr ? 1 : 0])))
   {
      vk->blur.failed = true;
      return false;
   }
   if (vk->blur.dims != blur_size || vk->blur.format != format)
   {
      for (i = 0; i < 3; i++)
         if (vk->chain->blur_retired[i].image)
            return false;
      for (i = 0; i < 3; i++)
      {
         vk->chain->blur_retired[i] = vk->blur.images[i];
         memset(&vk->blur.images[i], 0, sizeof(vk->blur.images[i]));
         vulkan_init_render_target(&vk->blur.images[i],
               i == MENU_BLUR_COPY ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size,
               format, pass, vk->context);
         if (!vk->blur.images[i].memory || !vk->blur.images[i].framebuffer)
         {
            vk->blur.failed = true;
            return false;
         }
      }
      vk->blur.dims   = blur_size;
      vk->blur.format = format;
   }

   scissor     = vk->tracker.scissor;
   use_scissor = (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR) != 0;
   vp          = vk->vk_vp;
   vk->flags  |= VK_FLAG_TRACKER_USE_SCISSOR;

   /* What is drawn so far, halved into the copy */
   vkCmdEndRenderPass(vk->cmd);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, target->image,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->blur.images[MENU_BLUR_COPY].image,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT);
   memset(&blit, 0, sizeof(blit));
   blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   blit.srcSubresource.layerCount = 1;
   blit.srcOffsets[0].x = x0;
   blit.srcOffsets[0].y = y0;
   blit.srcOffsets[1].x = x1;
   blit.srcOffsets[1].y = y1;
   blit.srcOffsets[1].z = 1;
   blit.dstSubresource  = blit.srcSubresource;
   blit.dstOffsets[1].x = (int32_t)VIDEO_SCALE_W(MENU_BLUR_COPY_DIMS(blur_size));
   blit.dstOffsets[1].y = (int32_t)VIDEO_SCALE_H(MENU_BLUR_COPY_DIMS(blur_size));
   blit.dstOffsets[1].z = 1;
   vkCmdBlitImage(vk->cmd, target->image,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         vk->blur.images[MENU_BLUR_COPY].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         1, &blit, VK_FILTER_LINEAR);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->blur.images[MENU_BLUR_COPY].image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, target->image,
         VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_ACCESS_TRANSFER_READ_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
         | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      vulkan_blur_pass(vk, &plan[i], pass, floating);

   /* Back into the target's pass, which loads what it holds, and the
    * blurred image over the rect */
   rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.pNext                    = NULL;
   rp.renderPass               = sdr ? vk->bloom.keep_sdr_pass
                                     : vk->keep_render_pass;
   rp.framebuffer              = target->framebuffer;
   rp.renderArea.offset.x      = 0;
   rp.renderArea.offset.y      = 0;
   rp.renderArea.extent.width  = VIDEO_SCALE_W(video_dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(video_dims);
   rp.clearValueCount          = 0;
   rp.pClearValues             = NULL;
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->tracker.pipeline = VK_NULL_HANDLE;

   vk->vk_vp.x        = (float)x0;
   vk->vk_vp.y        = (float)y0;
   vk->vk_vp.width    = (float)(x1 - x0);
   vk->vk_vp.height   = (float)(y1 - y0);
   vk->vk_vp.minDepth = 0.0f;
   vk->vk_vp.maxDepth = 1.0f;
   vk->tracker.scissor.offset.x      = x0;
   vk->tracker.scissor.offset.y      = y0;
   vk->tracker.scissor.extent.width  = (uint32_t)(x1 - x0);
   vk->tracker.scissor.extent.height = (uint32_t)(y1 - y0);
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   /* The glow's shader unblurred: its gain darkens the blurred image,
    * and the blend constants fade it in and darken what it is faded
    * over, so the dim costs no draw of its own -
    * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
   vulkan_views_texture(&vk->blur.images[0], blur_size, format, &tex);
   params[0] = params[1] = params[2] = 0.0f;
   params[3] = 1.0f - dim;
   call.pipeline     = mix;
   call.texture      = &tex;
   call.sampler      = vk->samplers.linear;
   call.uniform      = params;
   call.uniform_size = sizeof(params);
   call.vbo          = NULL;
   call.vertices     = 4;
   if (vulkan_draw_bind(vk, &call))
   {
      blend[0] = blend[1] = blend[2] = 1.0f - (1.0f - alpha) * (1.0f - dim);
      blend[3] = alpha;
      vkCmdSetBlendConstants(vk->cmd, blend);
      vkCmdDraw(vk->cmd, 4, 1, 0, 0);
   }

   /* The frame's state as the menu left it */
   vk->vk_vp           = vp;
   vk->tracker.scissor = scissor;
   if (!use_scissor)
      vk->flags &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty  |= VULKAN_DIRTY_DYNAMIC_BIT;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   return true;
}

/* Deferred plans are float: one output pass, the last, into the pass
 * the menu is being drawn in */
static void gfx_display_vk_bloom_composite(void *data, unsigned dims)
{
   vk_t *vk = (vk_t*)data;
   VkRect2D scissor;
   bool use_scissor;
   if (!vk || !vk->bloom.passes)
      return;
   scissor     = vk->tracker.scissor;
   use_scissor = (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR) != 0;
   vk->flags  |= VK_FLAG_TRACKER_USE_SCISSOR;
   vulkan_bloom_pass(vk, &vk->bloom.plan[vk->bloom.passes - 1], dims, true);
   vk->tracker.scissor = scissor;
   if (!use_scissor)
      vk->flags &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
}

/* The canvas's two halves blended into the whole window. */
static void vulkan_views_blend(vk_t *vk, const video_views_layout_t *layout,
      unsigned dims, bool unorm)
{
   struct vk_texture tex;
   struct vk_draw_quad quad;
   bool interlaced = (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED);

   vulkan_views_texture(unorm ? &vk->views.stack_canvas : &vk->views.canvas,
         layout->canvas_dims, unorm ? VK_FORMAT_R8G8B8A8_UNORM : vk->views.canvas_fp16
         ? VK_FORMAT_R16G16B16A16_SFLOAT : vk->context->swapchain_format,
         &tex);
   /* As the frame set it, so what draws after keeps its mvp. */
   vulkan_set_viewport(vk, dims, true, true);
   quad.texture  = &tex;
   quad.mvp      = &vk->mvp_no_rot;
   quad.pipeline = interlaced
      ? vk->pipelines.stereo_interlaced
      : vk->pipelines.stereo_anaglyph;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->flags & VK_FLAG_SDR_PIPELINE)
      quad.pipeline = interlaced
         ? vk->pipelines.stereo_interlaced_sdr
         : vk->pipelines.stereo_anaglyph_sdr;
#endif
   quad.sampler  = vk->samplers.nearest;
   quad.color    = RGBA16_WHITE;
   vulkan_draw_quad(vk, &quad);
}

static void vulkan_views_resolve_stack(vk_t *vk, unsigned dims)
{
   struct vk_texture tex;
   struct retro_video_view whole;
   video_views_rect_t rect;
   VkViewport vp;
   VkRect2D sci;
   rect.pos           = 0;
   rect.dims          = dims;
   whole.x            = 0;
   whole.y            = 0;
   whole.width        = VIDEO_SCALE_W(dims);
   whole.height       = VIDEO_SCALE_H(dims);
   whole.screen       = 0;
   whole.eye          = 0;
   whole.aspect_ratio = 0.0f;
   vulkan_views_texture(&vk->views.stack_canvas, dims,
         VK_FORMAT_R8G8B8A8_UNORM, &tex);
   vulkan_views_vp(&rect, &vp);
   vulkan_views_sci(&rect, &sci);
   vulkan_views_draw_stock(vk, &tex, &whole, &vp, &sci, &vk->mvp_no_rot,
         vk->samplers.nearest, NULL);
}

/* Moves UI drawing into the UI layer, laid out at ui_dims: one eye's
 * size, or the window's when the layer is for a headset. */
static void vulkan_views_ui_begin(vk_t *vk, video_frame_info_t *video_info,
      unsigned ui_dims)
{
   vk->bloom.target = &vk->views.ui;
   vkCmdEndRenderPass(vk->cmd);
   vulkan_views_begin(vk, &vk->views.ui, ui_dims, vk->views.ui_render_pass);
   vk->views.ui_outer_sdr = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   vk->flags             |= VK_FLAG_SDR_PIPELINE;

   /* Menus and widgets size from video_info->dims, fonts from
    * video_dims. The UI height equals the window's, so the display
    * backend's y flip against the swapchain height still holds. */
   video_views_ui_enter(&vk->views.saved, &video_info->dims,
         &vk->video_dims, ui_dims);
}

/* Back into the frame's pass on @backbuffer, the FP16 one for the
 * HDR offscreen buffer, with the SDR pipeline flag as that pass had
 * it and the frame's viewport; returns the pipeline that composites
 * a UI image there. */
static VkPipeline vulkan_views_ui_resume(vk_t *vk,
      video_frame_info_t *video_info, const struct vk_image *backbuffer)
{
   VkRenderPassBeginInfo rp;
   bool offscreen = false;
#ifdef VULKAN_HDR_SWAPCHAIN
   offscreen = backbuffer == &vk->offscreen_buffer;
#endif

   /* The pass drawing the views stored it; this one loads it. */
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
         | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

   rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.pNext                    = NULL;
   rp.renderPass               = offscreen ? vk->bloom.keep_sdr_pass
                                           : vk->keep_render_pass;
   rp.framebuffer              = backbuffer->framebuffer;
   rp.renderArea.offset.x      = 0;
   rp.renderArea.offset.y      = 0;
   rp.renderArea.extent.width  = VIDEO_SCALE_W(vk->context->swapchain_dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(vk->context->swapchain_dims);
   rp.clearValueCount          = 0;
   rp.pClearValues             = NULL;
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->tracker.pipeline = VK_NULL_HANDLE;

   if (vk->views.ui_outer_sdr)
      vk->flags |= VK_FLAG_SDR_PIPELINE;
   else
      vk->flags &= ~VK_FLAG_SDR_PIPELINE;
   /* The UI's own viewport would scissor the right eye away */
   vulkan_set_viewport(vk, video_info->dims, true, true);
#ifdef VULKAN_HDR_SWAPCHAIN
   if (offscreen)
      return vk->pipelines.alpha_premult_sdr;
#endif
   return vk->pipelines.alpha_premult;
}

/* Back onto the backbuffer, and the UI layer into each area. */
static void vulkan_views_ui_end(vk_t *vk, video_frame_info_t *video_info,
      const struct vk_image *backbuffer, unsigned ui_dims,
      const video_views_rect_t *areas, unsigned num_areas)
{
   unsigned a;
   struct vk_texture tex;
   struct vk_draw_quad quad;

   vulkan_views_end(vk, &vk->views.ui);
   vk->bloom.target = backbuffer;
   video_views_ui_leave(&vk->views.saved, &video_info->dims,
         &vk->video_dims);

   quad.pipeline = vulkan_views_ui_resume(vk, video_info, backbuffer);
   vulkan_views_texture(&vk->views.ui, ui_dims, vk->views.ui_format, &tex);
   quad.texture  = &tex;
   quad.mvp      = &vk->mvp_no_rot;
   quad.sampler  = vk->samplers.linear;
   quad.color    = RGBA16_WHITE;
   for (a = 0; a < num_areas; a++)
   {
      vulkan_views_vp(&areas[a], &vk->vk_vp);
      vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
      vulkan_draw_quad(vk, &quad);
   }
   /* A frame drawn whole keeps its viewport, for touch and readback. */
   if (!vk->views.active)
      vulkan_set_viewport(vk, video_info->dims, false, true);
}

#ifdef HAVE_VIDEO_WINDOWS
/* Events a frame takes from the context's windows */
#define VK_WINDOW_EVENTS 8

/* Window @w let go of: its output retired, then the context's window,
 * which @keep leaves up for the next driver where the context can, and
 * input stops mapping into it. Never waits: while its output or image
 * is not done the id stays live, and a later frame finishes it. */
static void vulkan_window_retire(vk_t *vk, unsigned w, bool keep)
{
   struct vk_window *win              = &vk->windows.win[w];
   const gfx_ctx_window_driver_t *ctx = vk->ctx_driver->windows;
   if (!(vk->windows.held.live & (1u << w)))
      return;
   if (!(win->flags & VK_WINDOW_FLAG_CLOSE))
   {
      win->flags |= VK_WINDOW_FLAG_CLOSE;
      video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   }
   win->flags &= ~(VK_WINDOW_FLAG_PREPARED | VK_WINDOW_FLAG_DRAWN
         | VK_WINDOW_FLAG_SCREENS | VK_WINDOW_FLAG_UP);
   vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
   if (win->hdr_target.made)
      return;
   if (     (win->flags & VK_WINDOW_FLAG_OUTPUT)
         && !vulkan_output_retire(&win->output))
      return;
   if (keep && ctx->keep)
      ctx->keep(vk->ctx_data, &win->native);
   else
      ctx->destroy(vk->ctx_data, &win->native);
   memset(win, 0, sizeof(*win));
   vk->windows.held.live &= ~(1u << w);
#ifdef VULKAN_HDR_SWAPCHAIN
   video_driver_set_hdr_window_outcome(w, 0);
#endif
}

/* Window @w's screens back in the main window: closed by the @user
 * until the next restore or an edit of their rows, failed until the
 * next retry */
static void vulkan_window_attach(vk_t *vk,
      const video_windows_frame_t *f, unsigned w, bool user)
{
   if (user)
   {
      if (f)
      {
         video_driver_close_windows(f, f->window_places[w]);
         vk->windows.held.closed_edit[w] = f->settings[w].edit;
      }
      vk->windows.held.closed |= 1u << w;
   }
   else
   {
      if (f)
         video_driver_attach_windows(f->window_places[w], f->retry);
      vk->windows.held.failed |= 1u << w;
   }
   vulkan_window_retire(vk, w, false);
}

/* What @f asks of window @w, at the generation it has */
static void vulkan_window_request(vk_t *vk, const video_windows_frame_t *f,
      unsigned w, video_window_request_t *out)
{
   memset(out, 0, sizeof(*out));
   out->screen     = w;
   out->screens    = f->window_places[w] & ~(f->core.over | f->core.layer);
   out->generation = vk->windows.win[w].native.generation;
   out->settings   = f->settings[w];
   out->display    = f->display;
}

/* Window @w for @f's screens there, on @f's display */
static bool vulkan_window_make(vk_t *vk, const video_windows_frame_t *f,
      unsigned w)
{
   video_views_names_t names;
   video_window_request_t request;
   struct vk_window *win = &vk->windows.win[w];

   memset(win, 0, sizeof(*win));
   vulkan_window_request(vk, f, w, &request);
   /* Read once: a rename shows when the window is made again */
   video_driver_get_screen_names(&names);
   strlcpy(request.name, names.name[video_window_title_screen(&request)],
         sizeof(request.name));
   request.generation = video_driver_window_generation();
   if (     !request.generation
         || !vk->ctx_driver->windows->create(vk->ctx_data, &request,
            &win->native))
      return false;
   vk->windows.held.live       |= 1u << w;
   vk->windows.held.display[w]  = f->display;
   return true;
}

/* @img, of @img_dims in @format, as one quad over the whole of @dims,
 * in the pass begun on the current target. It was drawn over
 * transparent black, so its colour is premultiplied. */
static void vulkan_window_quad(vk_t *vk, const struct vk_image *img,
      unsigned img_dims, VkFormat format, unsigned dims, VkPipeline pipeline)
{
   struct vk_texture tex;
   struct vk_draw_quad quad;
   struct video_viewport vp;
   VkViewport vk_vp;

   /* The scissor follows vk->vp. */
   vp                 = vk->vp;
   vk_vp              = vk->vk_vp;
   vk->vp.pos         = VIDEO_POS_PACK(0, 0);
   vk->vp.dims        = dims;
   vk->vk_vp.x        = 0.0f;
   vk->vk_vp.y        = 0.0f;
   vk->vk_vp.width    = (float)VIDEO_SCALE_W(dims);
   vk->vk_vp.height   = (float)VIDEO_SCALE_H(dims);
   vk->vk_vp.minDepth = 0.0f;
   vk->vk_vp.maxDepth = 1.0f;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   vulkan_views_texture(img, img_dims, format, &tex);
   quad.texture  = &tex;
   quad.mvp      = &vk->mvp_no_rot;
   quad.pipeline = pipeline;
   quad.sampler  = vk->samplers.linear;
   quad.color    = RGBA16_WHITE;
   vulkan_draw_quad(vk, &quad);
   /* What draws next keeps its own viewport */
   vk->vp             = vp;
   vk->vk_vp          = vk_vp;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
}

static bool vulkan_window_ui_direct_ok(const vk_t *vk,
      const vulkan_output_t *out, unsigned dims);

/* This frame's UI layers drawn in another window, as
 * VIDEO_WINDOW_UI_BIT()s; 0 when every layer stays in the main window,
 * also when the image cannot be made. In *@draw those the image is
 * drawn with, none when they have nothing to draw or go straight into
 * the window's pass (ui_direct), and *@in_main true when it goes over
 * the main window at once because that window is not drawn this
 * frame. */
static unsigned vulkan_window_ui_prepare(vk_t *vk,
      video_frame_info_t *video_info, const char *msg,
      unsigned *draw, bool *in_main)
{
   unsigned l;
   unsigned w                     = 0;
   unsigned dims                  = 0;
   unsigned layers                = 0;
   unsigned drawn                 = 0;
   const video_windows_frame_t *f = video_info->windows;
   bool menu                      = (vk->flags & VK_FLAG_MENU_ENABLE)
      ? true : false;
   bool ready;
   bool direct;

   *draw                 = 0;
   *in_main              = false;
   vk->windows.ui_window = 0;
   vk->windows.ui_direct = 0;
   if (f)
      for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
      {
         unsigned lw = f->ui[l].window;
         if (!lw || lw >= RETRO_VIDEO_VIEWS_MAX || (w && lw != w))
            continue;
         if (!w)
         {
            w    = lw;
            dims = f->ui[l].dims;
         }
         layers |= VIDEO_WINDOW_UI_BIT(l);
      }
   if (!layers)
   {
      vulkan_vv_target_drop(vk, &vk->windows.ui_target, &vk->windows.ui);
      return 0;
   }
   if (!vulkan_views_allowed(vk) || !vk->pipelines.alpha_premult)
      return 0;
   drawn = VIDEO_WINDOW_UI_DRAWN(layers, menu,
         (vk->flags & VK_FLAG_OVERLAY_ENABLE) ? true : false, msg,
         video_info->statistics_show, video_info->widgets_visible);
   if (!drawn)
      return layers;
   /* vulkan_windows_draw() draws a prepared window with views or UI */
   ready  = (vk->windows.win[w].flags & VK_WINDOW_FLAG_PREPARED)
      && (vk->views.active || f->window_ui[w]);
   /* Up with no free image: its last image stays, the layers skip
    * this frame */
   if (!ready && (vk->windows.win[w].flags & VK_WINDOW_FLAG_UP))
      return layers;
   /* Laid out at the window's size: drawn in its own pass, no image.
    * Not where its screens go through an image, whose UI pipelines are
    * for FP16 targets and whose pass may encode. */
   direct = ready && vulkan_window_ui_direct_ok(vk,
         &vk->windows.win[w].output, dims);
   if (direct)
      vulkan_vv_target_drop(vk, &vk->windows.ui_target, &vk->windows.ui);
   else if (!vulkan_vv_target_ensure(vk, &vk->windows.ui_target,
            &vk->windows.ui, dims))
      return 0;
   for (l = 0; l < VIDEO_WINDOW_UI_LAYERS; l++)
      if (     (drawn & VIDEO_WINDOW_UI_BIT(l))
            && (ready || !f->ui[l].wait))
         *draw |= VIDEO_WINDOW_UI_BIT(l);
   if (*draw && ready)
      vk->windows.ui_window = w;
   *in_main = *draw && !ready;
   if (direct)
   {
      vk->windows.ui_direct = *draw;
      vk->windows.ui_msg    = msg;
      *draw                 = 0;
   }
   return layers;
}

#ifdef HAVE_OVERLAY
/* The overlay across the whole target of @dims, as the touch screen's
 * touches are read */
static void vulkan_window_ui_overlay(vk_t *vk, unsigned dims)
{
   uint32_t full = vk->flags & VK_FLAG_OVERLAY_FULLSCREEN;
   vk->flags    |= VK_FLAG_OVERLAY_FULLSCREEN;
   vulkan_render_overlay(vk, dims);
   if (!full)
      vk->flags &= ~VK_FLAG_OVERLAY_FULLSCREEN;
}
#endif

/* Layers @layers, VIDEO_WINDOW_UI_BIT()s, in the pass begun on a
 * target laid out at @dims */
static void vulkan_window_ui_layers(vk_t *vk, video_frame_info_t *video_info,
      const char *msg, unsigned layers, unsigned dims)
{
#ifdef HAVE_OVERLAY
   bool overlay = (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY))
      && (vk->flags & VK_FLAG_OVERLAY_ENABLE);
   if (overlay && video_info->overlay_behind_menu)
      vulkan_window_ui_overlay(vk, dims);
#endif
#if defined(HAVE_MENU)
   if (     (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU))
         && (vk->flags & VK_FLAG_MENU_ENABLE))
      vulkan_draw_menu(vk, video_info,
            (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false,
            dims);
   else if ((layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS))
         && !(vk->flags & VK_FLAG_MENU_ENABLE)
         && video_info->statistics_show)
      font_driver_render_msg(vk, video_info->stat_text,
            video_info->stat_text_len,
            (const struct font_params*)&video_info->osd_stat_params, NULL);
#endif
   if (layers & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS))
   {
      if (msg && *msg)
         font_driver_render_msg(vk, msg, strlen(msg), NULL, NULL);
#ifdef HAVE_GFX_WIDGETS
      if (video_info->widgets_active)
         gfx_widgets_frame(video_info);
#endif
   }
#ifdef HAVE_OVERLAY
   if (overlay && !video_info->overlay_behind_menu)
      vulkan_window_ui_overlay(vk, dims);
#endif
}

/* The direct layers in window ui_window's pass, begun on its image of
 * @dims, the size they were laid out at */
static void vulkan_window_ui_direct(vk_t *vk,
      video_frame_info_t *video_info, unsigned dims)
{
   video_views_ui_dims_t saved;
   vk->windows.ui_pass_dims = dims;
   video_views_ui_enter(&saved, &video_info->dims, &vk->video_dims, dims);
   vulkan_set_viewport(vk, dims, vk->views.active, true);
   vulkan_window_ui_layers(vk, video_info, vk->windows.ui_msg,
         vk->windows.ui_direct, dims);
   video_views_ui_leave(&saved, &video_info->dims, &vk->video_dims);
   vk->windows.ui_pass_dims = 0;
   /* As vulkan_window_ui_end() leaves it */
   vulkan_set_viewport(vk, video_info->dims, true, true);
   if (!vk->views.active)
      vulkan_set_viewport(vk, video_info->dims, false, true);
}

/* Out of the frame's pass and into the window UI image, laid out at
 * @dims */
static void vulkan_window_ui_begin(vk_t *vk, video_frame_info_t *video_info,
      video_views_ui_dims_t *saved, unsigned dims)
{
   vkCmdEndRenderPass(vk->cmd);
   vk->bloom.target = &vk->windows.ui;
   vulkan_views_begin(vk, &vk->windows.ui, dims, vk->views.ui_render_pass);
   vk->views.ui_outer_sdr = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   vk->flags             |= VK_FLAG_SDR_PIPELINE;
   vk->windows.ui_pass_dims = dims;
   /* Menus and widgets size from video_info->dims, fonts from
    * video_dims. The viewport as the main window's: fitted without
    * views. */
   video_views_ui_enter(saved, &video_info->dims, &vk->video_dims, dims);
   vulkan_set_viewport(vk, dims, vk->views.active, true);
}

/* Back into the frame's pass on @backbuffer; with @in_main, the image
 * over the whole of it at once */
static void vulkan_window_ui_end(vk_t *vk, video_frame_info_t *video_info,
      const struct vk_image *backbuffer, const video_views_ui_dims_t *saved,
      bool in_main)
{
   VkPipeline pipeline;

   vulkan_views_end(vk, &vk->windows.ui);
   vk->bloom.target = backbuffer;
   vk->windows.ui_pass_dims = 0;
   video_views_ui_leave(saved, &video_info->dims, &vk->video_dims);

   pipeline = vulkan_views_ui_resume(vk, video_info, backbuffer);
   if (in_main)
      vulkan_window_quad(vk, &vk->windows.ui, vk->windows.ui_target.dims,
            vk->views.ui_format, vk->context->swapchain_dims, pipeline);
   /* A frame drawn whole keeps its viewport, for touch and readback. */
   if (!vk->views.active)
      vulkan_set_viewport(vk, video_info->dims, false, true);
}

#endif

#if defined(HAVE_VIDEO_WINDOWS) || defined(HAVE_OPENXR)
/* *@pass: a render pass as views.render_pass in @format, its colour
 * loaded by @load_op; false, with none made, when it can't be */
static bool vulkan_target_render_pass(vk_t *vk, VkFormat format,
      VkAttachmentLoadOp load_op, VkRenderPass *pass)
{
   VkRenderPassCreateInfo rp_info;
   VkAttachmentDescription attachment;
   VkAttachmentReference color_ref;
   VkSubpassDescription subpass;
   VkSubpassDependency dependency;

   memset(&attachment, 0, sizeof(attachment));
   attachment.format          = format;
   attachment.samples         = VK_SAMPLE_COUNT_1_BIT;
   attachment.loadOp          = load_op;
   attachment.storeOp         = VK_ATTACHMENT_STORE_OP_STORE;
   attachment.stencilLoadOp   = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   attachment.stencilStoreOp  = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   attachment.initialLayout   = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   attachment.finalLayout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   color_ref.attachment       = 0;
   color_ref.layout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   memset(&subpass, 0, sizeof(subpass));
   subpass.pipelineBindPoint    = VK_PIPELINE_BIND_POINT_GRAPHICS;
   subpass.colorAttachmentCount = 1;
   subpass.pColorAttachments    = &color_ref;
   /* vulkan_init_render_pass()'s, to stay compatible with it */
   dependency.srcSubpass        = VK_SUBPASS_EXTERNAL;
   dependency.dstSubpass        = 0;
   dependency.srcStageMask      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dependency.dstStageMask      = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dependency.srcAccessMask     = 0;
   dependency.dstAccessMask     = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                                | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   dependency.dependencyFlags   = 0;
   memset(&rp_info, 0, sizeof(rp_info));
   rp_info.sType                = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   rp_info.attachmentCount      = 1;
   rp_info.pAttachments         = &attachment;
   rp_info.subpassCount         = 1;
   rp_info.pSubpasses           = &subpass;
   rp_info.dependencyCount      = 1;
   rp_info.pDependencies        = &dependency;
   if (vkCreateRenderPass(vk->context->device, &rp_info, NULL, pass)
         != VK_SUCCESS)
   {
      *pass = VK_NULL_HANDLE;
      return false;
   }
   return true;
}

/* @t: a render pass as views.render_pass in @format, and alpha_premult
 * made against it; false, with neither made, when either can't be */
static bool vulkan_views_target_make(vk_t *vk, struct vk_target_pass *t,
      VkFormat format)
{
   VkPipelineShaderStageCreateInfo stages[2];
   struct vk_effect_template tpl;
   VkShaderModuleCreateInfo module_info;
   VkDevice device = vk->context->device;
   VkResult res    = VK_ERROR_INITIALIZATION_FAILED;
   static const VkDynamicState dynamics_blend[] = {
      VK_DYNAMIC_STATE_VIEWPORT,
      VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_BLEND_CONSTANTS,
   };

   if (     !vk->display.effect_tpl[0].valid
         || !vulkan_target_render_pass(vk, format,
            VK_ATTACHMENT_LOAD_OP_CLEAR, &t->pass))
      return false;

   /* alpha_premult's state, as the menu effects captured it */
   tpl = vk->display.effect_tpl[0];
   tpl.input_assembly.topology               =
      VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   tpl.input_assembly.primitiveRestartEnable = VK_FALSE;
   tpl.binding.stride                        = sizeof(struct vk_vertex);
   tpl.vertex_input.vertexAttributeDescriptionCount = 3;
   tpl.vertex_input.pVertexBindingDescriptions      = &tpl.binding;
   tpl.vertex_input.pVertexAttributeDescriptions    = tpl.attributes;
   tpl.blend_attachment.blendEnable         = VK_TRUE;
   tpl.blend_attachment.colorWriteMask      = 0xf;
   tpl.blend_attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
   tpl.blend_attachment.dstColorBlendFactor =
      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   tpl.blend_attachment.colorBlendOp        = VK_BLEND_OP_ADD;
   tpl.blend_attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
   tpl.blend_attachment.dstAlphaBlendFactor =
      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
   tpl.blend_attachment.alphaBlendOp        = VK_BLEND_OP_MAX;
   tpl.blend.pAttachments                   = &tpl.blend_attachment;
   tpl.pipe.pVertexInputState               = &tpl.vertex_input;
   tpl.pipe.pInputAssemblyState             = &tpl.input_assembly;
   tpl.pipe.pRasterizationState             = &tpl.raster;
   tpl.pipe.pColorBlendState                = &tpl.blend;
   tpl.pipe.pMultisampleState               = &tpl.multisample;
   tpl.pipe.pViewportState                  = &tpl.vp;
   tpl.pipe.pDepthStencilState              = &tpl.depth_stencil;
   tpl.pipe.pDynamicState                   = &tpl.dynamic;
   tpl.pipe.stageCount                      = 2;
   tpl.pipe.pStages                         = stages;
   tpl.pipe.renderPass                      = t->pass;

   memset(&module_info, 0, sizeof(module_info));
   module_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   memset(stages, 0, sizeof(stages));
   stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].pName = "main";
   stages[1]       = stages[0];
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   module_info.codeSize = spirv_alpha_blend_vert_size;
   module_info.pCode    = spirv_alpha_blend_vert;
   if (vkCreateShaderModule(device, &module_info, NULL,
            &stages[0].module) == VK_SUCCESS)
   {
      module_info.codeSize = spirv_alpha_blend_frag_size;
      module_info.pCode    = spirv_alpha_blend_frag;
      if (vkCreateShaderModule(device, &module_info, NULL,
               &stages[1].module) == VK_SUCCESS)
      {
         res = vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
               &tpl.pipe, NULL, &t->premult);
         vkDestroyShaderModule(device, stages[1].module, NULL);
      }
      /* Stock views straight from the frame, opaque, then at the blend
       * constants' alpha */
      t->stock_rect        = VK_NULL_HANDLE;
      t->stock_rect_blend  = VK_NULL_HANDLE;
      module_info.codeSize = spirv_stock_rect_frag_size;
      module_info.pCode    = spirv_stock_rect_frag;
      if (     res == VK_SUCCESS
            && vkCreateShaderModule(device, &module_info, NULL,
               &stages[1].module) == VK_SUCCESS)
      {
         tpl.blend_attachment.blendEnable = VK_FALSE;
         if (vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
                  &tpl.pipe, NULL, &t->stock_rect) != VK_SUCCESS)
            t->stock_rect = VK_NULL_HANDLE;
         else
         {
            tpl.blend_attachment.blendEnable         = VK_TRUE;
            tpl.blend_attachment.srcColorBlendFactor =
               VK_BLEND_FACTOR_CONSTANT_ALPHA;
            tpl.blend_attachment.dstColorBlendFactor =
               VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
            tpl.blend_attachment.srcAlphaBlendFactor =
               VK_BLEND_FACTOR_CONSTANT_ALPHA;
            tpl.blend_attachment.dstAlphaBlendFactor =
               VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
            tpl.blend_attachment.alphaBlendOp        = VK_BLEND_OP_ADD;
            tpl.dynamic.pDynamicStates               = dynamics_blend;
            tpl.dynamic.dynamicStateCount            =
               ARRAY_SIZE(dynamics_blend);
            if (vkCreateGraphicsPipelines(device, vk->pipelines.cache, 1,
                     &tpl.pipe, NULL, &t->stock_rect_blend) != VK_SUCCESS)
               t->stock_rect_blend = VK_NULL_HANDLE;
         }
         vkDestroyShaderModule(device, stages[1].module, NULL);
      }
      vkDestroyShaderModule(device, stages[0].module, NULL);
   }
   if (res != VK_SUCCESS)
   {
      vkDestroyRenderPass(device, t->pass, NULL);
      t->pass    = VK_NULL_HANDLE;
      t->premult = VK_NULL_HANDLE;
      return false;
   }
   t->format = format;
   return true;
}

/* The pass a second output or the headset in @format draws in:
 * views.render_pass in the window's format, else one from views.targets,
 * made when @make. VK_NULL_HANDLE when there is none. */
static VkRenderPass vulkan_views_target_pass(vk_t *vk, VkFormat format,
      bool make)
{
   unsigned i;
   struct vk_target_pass *free_slot = NULL;

   if (format == vk->context->swapchain_format)
      return vk->views.render_pass;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
   {
      struct vk_target_pass *t = &vk->views.targets[i];
      if (t->pass == VK_NULL_HANDLE)
      {
         if (!free_slot)
            free_slot = t;
      }
      else if (t->format == format)
         return t->pass;
   }
   if (     !make || !free_slot
         || !vulkan_views_target_make(vk, free_slot, format))
      return VK_NULL_HANDLE;
   return free_slot->pass;
}

/* alpha_premult for that pass */
static VkPipeline vulkan_views_target_premult(vk_t *vk, VkFormat format)
{
   unsigned i;
   if (format == vk->context->swapchain_format)
      return vk->pipelines.alpha_premult;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
      if (     vk->views.targets[i].pass != VK_NULL_HANDLE
            && vk->views.targets[i].format == format)
         return vk->views.targets[i].premult;
   return VK_NULL_HANDLE;
}

/* stock_rect for that pass; VK_NULL_HANDLE when there is none */
static VkPipeline vulkan_views_target_stock(vk_t *vk, VkFormat format)
{
   unsigned i;
   if (format == vk->context->swapchain_format)
      return vk->pipelines.stock_rect;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
      if (     vk->views.targets[i].pass != VK_NULL_HANDLE
            && vk->views.targets[i].format == format)
         return vk->views.targets[i].stock_rect;
   return VK_NULL_HANDLE;
}

#if defined(HAVE_VIDEO_WINDOWS) && defined(VULKAN_HDR_SWAPCHAIN)
/* *@h: the HDR pass for an output in @format. The main window's in its
 * format; in another, made beside that format's views.targets pass the
 * first time it is asked for, and kept until the targets are freed.
 * False without HDR support, or when hdr.frag's pipelines can't be made;
 * h->stock_rect_hdr is VK_NULL_HANDLE when only it can't be. */
static bool vulkan_views_target_hdr(vk_t *vk, VkFormat format,
      struct vk_hdr_handles *h)
{
   unsigned i;
   VkRenderPass pass;
   struct vk_target_pass *t = NULL;

   memset(h, 0, sizeof(*h));
   if (!(vk->context->flags & VK_CTX_FLAG_HDR_SUPPORT))
      return false;
   if (format == vk->context->swapchain_format)
   {
      h->clear          = vk->render_pass;
      h->keep           = vk->keep_render_pass;
      h->hdr_opaque     = vk->pipelines.hdr_opaque;
      h->hdr            = vk->pipelines.hdr;
      h->stock_rect_hdr = vk->pipelines.stock_rect_hdr;
      return h->hdr_opaque != VK_NULL_HANDLE && h->hdr != VK_NULL_HANDLE;
   }
   if ((pass = vulkan_views_target_pass(vk, format, true)) == VK_NULL_HANDLE)
      return false;
   for (i = 0; i < VK_VIEWS_TARGETS && !t; i++)
      if (vk->views.targets[i].pass == pass)
         t = &vk->views.targets[i];
   if (!t)
      return false;
   if (t->keep == VK_NULL_HANDLE)
   {
      if (!vulkan_target_render_pass(vk, format,
               VK_ATTACHMENT_LOAD_OP_LOAD, &t->keep))
         return false;
      if (!vulkan_hdr_pipelines_make(vk, t->pass, &t->hdr_opaque,
               &t->hdr, &t->stock_rect_hdr))
      {
         vkDestroyRenderPass(vk->context->device, t->keep, NULL);
         t->keep = VK_NULL_HANDLE;
         return false;
      }
   }
   h->clear          = t->pass;
   h->keep           = t->keep;
   h->hdr_opaque     = t->hdr_opaque;
   h->hdr            = t->hdr;
   h->stock_rect_hdr = t->stock_rect_hdr;
   return true;
}

/* stock_rect_hdr for that output, once its HDR pass is made;
 * VK_NULL_HANDLE when there is none. Makes nothing. */
static VkPipeline vulkan_views_target_stock_hdr(vk_t *vk, VkFormat format)
{
   unsigned i;
   if (format == vk->context->swapchain_format)
      return vk->pipelines.stock_rect_hdr;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
      if (     vk->views.targets[i].pass != VK_NULL_HANDLE
            && vk->views.targets[i].format == format)
         return vk->views.targets[i].stock_rect_hdr;
   return VK_NULL_HANDLE;
}
#endif

/* Views draw with that pass's pipelines from here on; the window's own
 * for its format or VK_FORMAT_UNDEFINED */
static void vulkan_views_target_use(vk_t *vk, VkFormat format)
{
   unsigned i;
   vk->views.target         = false;
   vk->views.stock_pipeline = VK_NULL_HANDLE;
   vk->views.blend_pipeline = VK_NULL_HANDLE;
   vk->views.fill_pipeline  = VK_NULL_HANDLE;
   if (     format == VK_FORMAT_UNDEFINED
         || format == vk->context->swapchain_format)
      return;
   vk->views.target = true;
   for (i = 0; i < VK_VIEWS_TARGETS; i++)
      if (     vk->views.targets[i].pass != VK_NULL_HANDLE
            && vk->views.targets[i].format == format)
      {
         vk->views.stock_pipeline = vk->views.targets[i].stock_rect;
         vk->views.blend_pipeline = vk->views.targets[i].stock_rect_blend;
         vk->views.fill_pipeline  = vk->views.targets[i].premult;
         return;
      }
}
#endif

#ifdef HAVE_VIDEO_WINDOWS
#ifdef VULKAN_HDR_SWAPCHAIN
/* True when @out took an HDR pair, in whatever format, with *@mode the
 * HDR pass's for an SDR source in that encoding; false for an SDR
 * output, which takes a copy of the window's FP16 image */
static bool vulkan_window_encodes(const vulkan_output_t *out,
      unsigned *mode)
{
   if (out->color_space == VK_COLOR_SPACE_HDR10_ST2084_EXT)
      *mode = 1;
   else if (out->color_space == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
      *mode = 2;
   else
      return false;
   return true;
}
#endif

/* Under HDR output, whether @out is in SDR: it takes no encode */
static bool vulkan_window_sdr(const vk_t *vk, const vulkan_output_t *out)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
   return (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      && !vulkan_window_encodes(out, &mode);
#else
   return false;
#endif
}

/* Under HDR output, the stock_rect an SDR output @out draws its views
 * with when each it shows (@shown) is in @direct, straight from the
 * frame, with no FP16 image or copy between; VK_NULL_HANDLE when it has
 * none or is not in SDR */
static VkPipeline vulkan_window_stock_sdr(vk_t *vk,
      const vulkan_output_t *out, unsigned shown, unsigned direct)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
   if (     (shown & ~direct)
         || !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         || vulkan_window_encodes(out, &mode))
      return VK_NULL_HANDLE;
   return vulkan_views_target_stock(vk, out->format);
#else
   return VK_NULL_HANDLE;
#endif
}

/* Whether @out takes the views it shows (@shown) straight from the
 * frame, each in @direct, encoded in its own format, with no image
 * between, whatever the main window's output: once its HDR pass is
 * made, when stock_rect_hdr could be made with it; not with a
 * translucent placement (@translucent), which blends on SDR values in
 * its image */
static bool vulkan_window_stock_encodes(vk_t *vk,
      const vulkan_output_t *out, unsigned shown, unsigned direct,
      bool translucent)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
   return !(shown & ~direct) && !translucent
      && vulkan_window_encodes(out, &mode)
      && vulkan_views_target_stock_hdr(vk, out->format) != VK_NULL_HANDLE;
#else
   return false;
#endif
}

/* Whether a window's screens draw into its image first: with HDR
 * output, which the chains draw in FP16 for, or where @out encodes. An
 * SDR output beside an SDR main window takes them straight in. */
static bool vulkan_window_needs_image(const vk_t *vk,
      const vulkan_output_t *out)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
   if (vulkan_window_encodes(out, &mode))
      return true;
#else
   (void)out;
#endif
   return (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) != 0;
}

/* Whether window UI laid out at @dims goes straight into @out's pass:
 * at its size, where its screens go straight in too */
static bool vulkan_window_ui_direct_ok(const vk_t *vk,
      const vulkan_output_t *out, unsigned dims)
{
   return dims == out->dims && !vulkan_window_needs_image(vk, out);
}

/* Whether a window draws its screens with the stock chains: @stock, as
 * picked for every window, or where @out encodes and the views' preset
 * writes HDR, which an SDR main window keeps and the pass would encode
 * again */
static bool vulkan_window_stock(vk_t *vk, const vulkan_output_t *out,
      bool stock)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
   if (!stock && *vk->views.preset && vulkan_window_encodes(out, &mode))
      return vulkan_chain_emits_hdr10(vk, vk->filter_chain)
         || vulkan_chain_emits_hdr16(vk, vk->filter_chain);
#else
   (void)vk;
   (void)out;
#endif
   return stock;
}

/* Whether @out can compose a screen stack, and whether it needs an
 * RGBA8 UNORM canvas in win->hdr (*@unorm) before resolving to @out */
static bool vulkan_window_can_compose(vk_t *vk, const vulkan_output_t *out,
      bool *unorm)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned mode;
#endif
   *unorm = false;
   if (vk->views.compose_failed)
      return false;
   if (     vk->views.compose_direct && vk->views.compose_ready
         && !vulkan_window_needs_image(vk, out)
         && out->format == vk->context->swapchain_format)
      return true;
   if (     vk->views.compose_unorm_ready
         && (
#ifdef VULKAN_HDR_SWAPCHAIN
               vulkan_window_encodes(out, &mode) ||
#endif
               vulkan_views_target_premult(vk, out->format) != VK_NULL_HANDLE))
   {
      *unorm = true;
      return true;
   }
   return false;
}

static bool vulkan_windows_has_stack(const vk_t *vk)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (vk->windows.win[w].flags & VK_WINDOW_FLAG_STACK)
         return true;
   return false;
}

/* @win's image at @dims, made again for another target; false while
 * the old one can't be let go of yet */
static bool vulkan_window_image_ensure(vk_t *vk, struct vk_window *win,
      unsigned dims, bool unorm)
{
   VkFormat format;
   VkRenderPass pass;
   bool fp16 = !unorm && vulkan_window_image_target(vk, &format, &pass);
   if (     win->hdr_target.made
         && (win->hdr_unorm != unorm || (!unorm && win->hdr_fp16 != fp16)))
   {
      vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
      if (win->hdr_target.made)
         return false;
   }
   win->hdr_want_unorm = unorm;
   if (!vulkan_vv_target_ensure(vk, &win->hdr_target, &win->hdr, dims))
      return false;
   win->hdr_unorm = unorm;
   win->hdr_fp16  = fp16;
   return true;
}

/* @win's image made at its size, kept while the views it shows
 * (@shown) encode straight in from the frame (@direct) so a
 * translucent frame makes nothing; let go while they draw straight
 * into an SDR swapchain under HDR output. Whether its screens can be
 * drawn. */
static bool vulkan_window_fp16_ensure(vk_t *vk, struct vk_window *win,
      unsigned shown, unsigned direct)
{
   vulkan_output_t *out = &win->output;
   if (!win->imaged && vulkan_window_stock_sdr(vk, out, shown, direct))
   {
      vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
      return true;
   }
   return (vulkan_views_target_premult(vk, out->format)
         && vulkan_window_image_ensure(vk, win, out->dims, false))
      || (!win->imaged && vulkan_window_stock_encodes(vk, out, shown,
            direct, vulkan_views_translucent(win->layout)));
}

/* Whether each chain of @win, its views' not in @direct and its image
 * screens', can draw its final pass straight into @out's render pass,
 * the pipelines for it made here the first time; the chains are left
 * drawing into their own targets */
static bool vulkan_window_chains_direct(const struct vk_window *win,
      unsigned direct, const vulkan_output_t *out)
{
   unsigned i;
   bool ok = out->render_pass != VK_NULL_HANDLE;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX && ok; i++)
      if (win->chains[i] && !(direct & (1u << i)))
      {
         ok = vulkan_filter_chain_set_final_target(win->chains[i],
               out->render_pass);
         vulkan_filter_chain_set_final_target(win->chains[i],
               VK_NULL_HANDLE);
      }
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX && ok; i++)
      if (win->imaged & (1u << i))
      {
         vulkan_filter_chain_t *fc =
            (vulkan_filter_chain_t*)win->picks.image[i];
         ok = vulkan_filter_chain_set_final_target(fc, out->render_pass);
         vulkan_filter_chain_set_final_target(fc, VK_NULL_HANDLE);
      }
   return ok;
}

/* The final passes of @win's chains, its views' not in @direct and its
 * image screens', into @render_pass, or their own targets for
 * VK_NULL_HANDLE */
static void vulkan_window_chains_target(const struct vk_window *win,
      unsigned direct, VkRenderPass render_pass)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (win->chains[i] && !(direct & (1u << i)))
         vulkan_filter_chain_set_final_target(win->chains[i], render_pass);
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (win->imaged & (1u << i))
         vulkan_filter_chain_set_final_target(
               (vulkan_filter_chain_t*)win->picks.image[i], render_pass);
}

/* @win's image screens drawn through their chains, given with their
 * first drawn placements in @chains and @rects as vulkan_vv_imaged()
 * gives them; a file's chain failed or held after a refused retire
 * draws the stock quad */
static unsigned vulkan_window_imaged(const vk_t *vk,
      const video_views_map_t *map, struct vk_window *win,
      vulkan_filter_chain_t **chains, video_views_rect_t *rects)
{
   unsigned s;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      if (     win->picks.image[s]
            && vk->views.chains.image_gen[s]
            && (vk->views.image_stock & (1u << s)))
         win->picks.image[s] = NULL;
   return vulkan_vv_imaged(win->layout, map, !win->layout->offscreen,
         win->output.dims, &win->picks, chains, rects);
}

/* The views @win draws this frame */
static unsigned vulkan_window_shown(const struct vk_window *win)
{
   unsigned i;
   unsigned shown = 0;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (win->chains[i])
         shown |= 1u << i;
   return shown;
}

static VkRenderPass vulkan_window_pass_for(void *data, VkFormat format)
{
   return vulkan_views_target_pass((vk_t*)data, format, true);
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* The HDR mode @win's output is kept for, and its buffers go by, when
 * its display asks @asked: the one it is kept for while the list its
 * surface last gave makes the same pair for both, so neither the output
 * nor an Android surface is made again */
static unsigned vulkan_window_kept_wanted(const struct vk_window *win,
      unsigned asked)
{
   int hdr10 = (win->hdr_listed & VULKAN_OUTPUT_LISTS_HDR10) != 0;
   int scrgb = (win->hdr_listed & VULKAN_OUTPUT_LISTS_SCRGB) != 0;
   if (     (win->flags & VK_WINDOW_FLAG_OUTPUT)
         && vulkan_hdr_surface_mode(asked, hdr10, scrgb)
            == vulkan_hdr_surface_mode(win->hdr_wanted, hdr10, scrgb))
      return win->hdr_wanted;
   return asked;
}
#endif

/* @win's output was made for another surface, or its framebuffers
 * for a pass a swapchain rebuild destroyed, which a new pass's equal
 * handle does not show */
static bool vulkan_window_output_stale(const vk_t *vk,
      const struct vk_window *win)
{
   return win->surface != win->native.surface
      || win->passes_freed != vk->views.passes_freed;
}

/* @win's output for the surface it has now, in the HDR mode its display
 * asks, @asked, where the surface lists it: made the first time, remade
 * for a new surface or freed passes, its swapchain made again for new
 * dims or a mode vulkan_window_kept_wanted() does not keep. 1 when it
 * may draw, 0 not this frame, -1 when it can't be made or kept. */
static int vulkan_window_output(vk_t *vk, struct vk_window *win,
      const video_frame_info_t *video_info, unsigned asked)
{
   int state;
   vulkan_output_t *out = &win->output;
#ifdef VULKAN_HDR_SWAPCHAIN
   unsigned wanted      = vulkan_window_kept_wanted(win, asked);
#else
   unsigned wanted      = asked;
#endif

   if (win->flags & VK_WINDOW_FLAG_DROP)
   {
      if (!vulkan_output_retire(out))
         return 0;
      win->flags &= ~(VK_WINDOW_FLAG_DROP | VK_WINDOW_FLAG_OUTPUT);
   }
   if (     (win->flags & VK_WINDOW_FLAG_OUTPUT)
         && vulkan_window_output_stale(vk, win))
   {
      win->flags |= VK_WINDOW_FLAG_DROP;
      vulkan_output_retire(out);
      return 0;
   }
   if (!(win->flags & VK_WINDOW_FLAG_OUTPUT))
      memset(out, 0, sizeof(*out));
#ifdef VULKAN_HDR_SWAPCHAIN
   /* For the swapchains it makes in HDR10 from now on */
   out->set_hdr_metadata = vulkan_hdr_metadata_device_entry(
         VULKAN_CTX_DATA_FROM_CONTEXT(vk->context));
   out->peak_nits        = (video_info->hdr_use_display_peak
            && win->native.peak_nits > 0.0f)
      ? win->native.peak_nits : video_info->hdr_display_peak;
   /* The mode kept only says whether to make it again; each build picks
    * by the one asked */
   out->hdr_mode_wanted  = asked;
#endif
   if (!(win->flags & VK_WINDOW_FLAG_OUTPUT))
   {
      /* The chains' final passes draw in it, as for the headset, or
       * with HDR output their FP16 image, copied or encoded */
      out->pass_for     = vulkan_window_pass_for;
      out->pass_data    = vk;
      out->sdr_10bit    = vk->context->swapchain_settings.bit_depth == 2;
      win->flags       |= VK_WINDOW_FLAG_OUTPUT;
      win->surface      = win->native.surface;
      win->dims         = win->native.dims;
      win->passes_freed = vk->views.passes_freed;
      win->hdr_wanted   = wanted;
      state             = vulkan_output_create(out, vk->context,
            VULKAN_CTX_DATA_FROM_CONTEXT(vk->context)->wsi_type,
            win->native.display, win->native.surface, win->native.dims)
         ? 1 : -1;
   }
   else
   {
      /* Another mode makes the swapchain again on the same surface,
       * handing the old one over, so the display keeps showing it
       * until the new one presents */
      if (     (win->dims != win->native.dims || win->hdr_wanted != wanted)
            && vulkan_output_resize(out, win->native.dims))
      {
         win->dims       = win->native.dims;
         win->hdr_wanted = wanted;
      }
      state = (out->flags & VK_OUTPUT_FLAG_LOST) ? -1 : 1;
   }
#ifdef VULKAN_HDR_SWAPCHAIN
   win->hdr_listed = out->hdr_listed;
#endif
   return state;
}

/* vulkan_output_acquire() and _present() for @win: either can make
 * its swapchain again and read its surface's list anew, which the
 * window's copy then follows */
static bool vulkan_window_acquire(struct vk_window *win)
{
   bool ok = vulkan_output_acquire(&win->output);
#ifdef VULKAN_HDR_SWAPCHAIN
   win->hdr_listed = win->output.hdr_listed;
#endif
   return ok;
}

static bool vulkan_window_present(struct vk_window *win)
{
   bool ok = vulkan_output_present(&win->output);
#ifdef VULKAN_HDR_SWAPCHAIN
   win->hdr_listed = win->output.hdr_listed;
#endif
   return ok;
}

/* A window's buffers (video_window_native_t): what vulkan_output_pick()
 * picks by, with the HDR mode @wanted, so one value is one pick on one
 * surface; odd, so never 0 nor a multiple of 8, which are a GL
 * context's */
static unsigned vulkan_window_buffers(const vk_t *vk, unsigned wanted)
{
   unsigned pick;
   const vulkan_context_t *ctx = vk->context;
   unsigned space              = 0; /* SDR, HDR10, scRGB */
#ifdef VULKAN_HDR_SWAPCHAIN
   if (ctx->flags & VK_CTX_FLAG_HDR_ENABLE)
      space = (ctx->swapchain_colour_space
            == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) ? 2 : 1;
#endif
   pick = ((unsigned)ctx->swapchain_format * 3 + space) * 3 + wanted;
   return 1 + (pick * 2
         + (space && ctx->swapchain_settings.bit_depth == 2)) * 2;
}

/* The HDR mode window @w's display asks for, by @f */
static unsigned vulkan_window_asked(const vk_t *vk,
      const video_windows_frame_t *f, unsigned w)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   return video_windows_held_hdr_values(f, &vk->windows.held, w)->mode;
#else
   (void)vk;
   (void)f;
   (void)w;
   return 0;
#endif
}

/* The HDR mode window @w goes by: by @f, its display's, as
 * vulkan_window_kept_wanted() keeps it; without @f the one its output
 * is kept for */
static unsigned vulkan_window_wanted(const vk_t *vk,
      const video_windows_frame_t *f, unsigned w)
{
#ifdef VULKAN_HDR_SWAPCHAIN
   if (f)
      return vulkan_window_kept_wanted(&vk->windows.win[w],
            vulkan_window_asked(vk, f, w));
   return vk->windows.win[w].hdr_wanted;
#else
   (void)vk;
   (void)f;
   (void)w;
   return 0;
#endif
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* Tells the menu whether any window's surface lists an HDR pair, each
 * time that changes */
static void vulkan_windows_hdr_seen(vk_t *vk)
{
   unsigned w;
   bool seen = false;
   if (!vk->windows.held.live && !vk->windows.hdr_seen)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (vk->windows.held.live & (1u << w))
            && (vk->windows.win[w].flags & VK_WINDOW_FLAG_OUTPUT)
            && !(vk->windows.win[w].flags & VK_WINDOW_FLAG_CLOSE)
            && vk->windows.win[w].output.hdr_listed)
         seen = true;
   if (seen != vk->windows.hdr_seen)
   {
      vk->windows.hdr_seen = seen;
      video_driver_set_window_hdr_seen(seen);
   }
}
#endif

/* A repeat: window @w's screens laid out into its lent slot; true when
 * that is not the layout it last published, or a picture it draws has
 * landed since, so it is drawn again. A change in their NO_INPUT alone
 * is published at once, undrawn. */
static bool vulkan_window_repeat(vk_t *vk,
      const video_frame_info_t *video_info, unsigned w)
{
   unsigned s;
   bool win_unorm;
   struct vk_window *win          = &vk->windows.win[w];
   const video_windows_frame_t *f = video_info->windows;
   const video_window_layout_t *drawn =
      video_driver_published_window_layout(w);
   unsigned members               = video_views_stack_members(&f->core,
         f->window_screens[w]);
   unsigned images                = f->core.image & members;
   bool can_compose               = vulkan_window_can_compose(vk,
         &win->output, &win_unorm);
   if (!(win->layout = video_driver_window_layout_lent_caps(f,
         &video_info->views_settings, w, f->window_screens[w],
         win->output.dims, can_compose
         ? f->core.stack.caps
         : (f->core.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS))))
      return false;
   if (!drawn || !video_views_layout_same(win->layout, &drawn->layout))
      return true;
   if (     ((drawn->core_map.image_argb ^ f->core.image_argb) & images)
         || ((drawn->core_map.nearest ^ f->core.nearest) & members))
      return true;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      if (     (images & (1u << s))
            && (   drawn->core_map.image_tex[s] != f->core.image_tex[s]
                || drawn->core_map.image_gen[s] != f->core.image_gen[s]))
         return true;
      if (     (members & f->core.layer & (1u << s))
            && drawn->core_map.stack.layers[s].opacity
               != f->core.stack.layers[s].opacity)
         return true;
   }
   if ((drawn->core_map.no_input ^ f->core.no_input) & members)
      video_driver_publish_window_layout(w, win->native.generation,
            vk->windows.held.display[w], win->layout, &f->core,
            f->core_dims, win->native.dims);
   return false;
}

/* The windows' part of a frame, before its views are settled: each one
 * made or let go of, polled, and given an output and a free image.
 * Those that will draw their screens put their views' chains, sized for
 * them, in @view_chains and @view_rects beside the main window's, so
 * the frame copies those views and runs their passes too: a view is in
 * one window only. A window that shows UI is prepared on every frame;
 * its screens are drawn again on a repeat. @views and @stock as
 * vulkan_views_prepare() left them, @direct_ok whether stock views may
 * draw straight from the frame; those that do are added to @direct.
 * Never waits. */
static VIDEO_NOINLINE void vulkan_windows_prepare(vk_t *vk,
      const video_frame_info_t *video_info, bool new_frame, bool views,
      bool stock, bool direct_ok, vulkan_filter_chain_t **view_chains,
      video_views_rect_t *view_rects, unsigned *direct,
      vulkan_filter_chain_t **image_chains, video_views_rect_t *image_rects,
      unsigned *imaged)
{
   unsigned w, i, retire, create;
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   vulkan_filter_chain_t *images[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t image_at[RETRO_VIDEO_SCREENS_MAX];
   unsigned closed                    = 0;
   unsigned user_closed               = 0;
   const video_windows_frame_t *f     = video_info->windows;
   const gfx_ctx_window_driver_t *ctx = vk->ctx_driver
      ? vk->ctx_driver->windows : NULL;
   /* A preset's chains that write HDR draw for the main window only */
   bool window_stock                  = stock || vulkan_views_preset_hdr(vk);

   vk->windows.copy = 0;
   if (!ctx)
      return;
   if (vk->windows.held.live)
   {
      unsigned count;
      video_window_event_t events[VK_WINDOW_EVENTS];
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (vk->windows.held.live & (1u << w))
            vk->windows.win[w].native.buffers = vulkan_window_buffers(vk,
                  vulkan_window_wanted(vk, f, w));
      count = ctx->poll(vk->ctx_data, events, VK_WINDOW_EVENTS);
      for (i = 0; i < count; i++)
      {
         unsigned id = events[i].screen;
         if (     !id || id >= RETRO_VIDEO_VIEWS_MAX
               || !(vk->windows.held.live & (1u << id))
               || vk->windows.win[id].native.generation
                  != events[i].generation)
            continue;
         if (events[i].kind == VIDEO_WINDOW_EVENT_CLOSE)
         {
            closed |= 1u << id;
            if (events[i].user)
               user_closed |= 1u << id;
         }
         else if (     events[i].kind == VIDEO_WINDOW_EVENT_GEOMETRY
                    && events[i].save_dims
                    && (vk->windows.held.made_known & (1u << id)))
         {
            video_driver_publish_window_bounds(id,
                  vk->windows.held.made_screens[id],
                  vk->windows.held.made[id].edit, events[i].save_pos,
                  events[i].save_dims, events[i].save_moved);
            video_windows_held_saved(&vk->windows.held, id,
                  events[i].save_pos, events[i].save_dims,
                  events[i].save_moved);
#ifdef VULKAN_HDR_SWAPCHAIN
            /* Saved bounds can take it off the display it was made on */
            vk->windows.win[id].output.flags |= VK_OUTPUT_FLAG_OUTCOME;
#endif
         }
         else if (     events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN
                    || events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_LOSS)
            video_driver_publish_window_focus(id, events[i].generation,
                  events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN);
      }
      /* Those let go of on an earlier frame whose output is done now */
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (vk->windows.win[w].flags & VK_WINDOW_FLAG_CLOSE)
            vulkan_window_retire(vk, w, false);
   }
   video_windows_steps(&vk->windows.held, f, &retire, &create);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (retire & (1u << w))
         vulkan_window_retire(vk, w, false);
   if (!f)
   {
#ifdef VULKAN_HDR_SWAPCHAIN
      vulkan_windows_hdr_seen(vk);
#endif
      return;
   }
   /* Marked after steps(), which clears the marks when this frame's
    * counts moved, so a closed window waits for the next one */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (closed & (1u << w))
            && (f->window_screens[w] || f->window_ui[w]))
         vulkan_window_attach(vk, f, w, (user_closed & (1u << w)) != 0);
   create &= ~closed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      /* An id still going is made again on a later frame */
      if (     !(create & (1u << w))
            || (vk->windows.held.live & (1u << w))
            || vulkan_window_make(vk, f, w))
         continue;
      RARCH_WARN("[Vulkan] A screen window can't be made. "
            "What it shows stays in the main window.\n");
      vulkan_window_attach(vk, f, w, false);
   }
   /* One still going is made again, from the frame's settings */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (vk->windows.held.update & vk->windows.held.live & (1u << w))
            && !(vk->windows.win[w].flags & VK_WINDOW_FLAG_CLOSE))
      {
         video_window_request_t request;
         vulkan_window_request(vk, f, w, &request);
         ctx->update(vk->ctx_data, &vk->windows.win[w].native, &request);
#ifdef VULKAN_HDR_SWAPCHAIN
         /* An edit can move it off its display with no remake */
         vk->windows.win[w].output.flags |= VK_OUTPUT_FLAG_OUTCOME;
#endif
      }

   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      int state;
      bool screens, laid;
      bool can_compose      = false;
      bool win_stack        = false;
      bool win_unorm        = false;
      unsigned shown        = 0;
      unsigned win_direct   = 0;
#ifdef VULKAN_HDR_SWAPCHAIN
      unsigned mode;
#endif
      struct vk_window *win = &vk->windows.win[w];
      vulkan_output_t *out  = &win->output;

      /* A frame that ended before its draw left them set */
      win->flags &= ~(VK_WINDOW_FLAG_PREPARED | VK_WINDOW_FLAG_SCREENS
            | VK_WINDOW_FLAG_UP | VK_WINDOW_FLAG_CHAINS
            | VK_WINDOW_FLAG_STACK | VK_WINDOW_FLAG_STACK_UNORM);
      win->imaged         = 0;
      win->shaded_members = 0;
      /* Its surface was taken back: the output goes, on later frames
       * while the presentation engine still has an image */
      if (     (vk->windows.held.live & (1u << w))
            && (win->flags & VK_WINDOW_FLAG_OUTPUT)
            && !win->native.surface)
      {
         if (vulkan_output_retire(out))
         {
            win->flags &= ~(VK_WINDOW_FLAG_OUTPUT | VK_WINDOW_FLAG_DROP);
#ifdef VULKAN_HDR_SWAPCHAIN
            video_driver_set_hdr_window_outcome(w, 0);
#endif
         }
         continue;
      }
      if (     !(vk->windows.held.live & (1u << w))
            || (win->flags & VK_WINDOW_FLAG_CLOSE)
            || !(f->window_screens[w] || f->window_ui[w])
            || (f->window_keep & (1u << w))
            || !win->native.configured || !win->native.presentable
            || !win->native.surface
            || !VIDEO_SCALE_W(win->native.dims)
            || !VIDEO_SCALE_H(win->native.dims))
         continue;
      /* Views the main window draws whole are not drawn here either */
      screens = views && f->window_screens[w];
      state   = vulkan_window_output(vk, win, video_info,
            vulkan_window_asked(vk, f, w));
      /* A repeat keeps the last image unless the UI is drawn there, the
       * screens are laid out otherwise than it was drawn or a picture
       * landed */
      laid    = state > 0 && screens && !new_frame && !f->window_ui[w];
      if (laid)
         screens = vulkan_window_repeat(vk, video_info, w);
      if (state > 0 && !screens && !f->window_ui[w])
         state = 0;
      /* Once a frame, not again from the BFI, sub-frame and swap
       * interval calls; still up, so its UI is drawn nowhere there */
      if (     state > 0
            && (vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
         state = 0;
#ifdef VULKAN_HDR_SWAPCHAIN
      /* Looked up once a frame: the draw takes these while the format
       * the acquire leaves is the same */
      win->hdr_pass_format = VK_FORMAT_UNDEFINED;
      if (state > 0 && vulkan_window_encodes(out, &mode))
      {
         if (vulkan_views_target_hdr(vk, out->format, &win->hdr_pass))
            win->hdr_pass_format = out->format;
         else
            state = -1;
      }
#endif
      if (state > 0 && !vulkan_window_acquire(win))
         state = (out->flags & VK_OUTPUT_FLAG_LOST) ? -1 : 0;
      if (state < 0)
      {
         RARCH_WARN("[Vulkan] A screen window can't be drawn. "
               "What it shows stays in the main window.\n");
         vulkan_window_attach(vk, f, w, false);
         continue;
      }
      /* No free image is no failure: its last image stays */
      win->flags |= VK_WINDOW_FLAG_UP;
#ifdef VULKAN_HDR_SWAPCHAIN
      /* Told once a swapchain is made; one made by a present is told on
       * the next frame */
      if (out->flags & VK_OUTPUT_FLAG_OUTCOME)
      {
         out->flags &= ~VK_OUTPUT_FLAG_OUTCOME;
         video_driver_set_hdr_window_outcome(w, video_hdr_outcome_on(
               out->hdr_outcome,
               video_windows_held_ordinal(f, &vk->windows.held, w)));
      }
#endif
      if (!state)
      {
         const video_views_map_t *map = vk->views.map
            ? vk->views.map : &video_info->views;
         win->layout = video_driver_lend_window_layout(w);
         if (screens && new_frame)
         {
            unsigned members = video_views_stack_members(&f->core,
                  f->window_screens[w]);
            for (i = 0; i < map->num_views; i++)
            {
               unsigned bit = 1u << map->views[i].screen;
               if (     (members & bit)
                     && !(map->blank & bit))
                  vk->windows.copy |= 1u << i;
            }
         }
         continue;
      }

      /* Laid out in the slot it is published in, and not again while it
       * is laid out from the same */
      can_compose = screens && vulkan_window_can_compose(vk, out, &win_unorm);
      win->layout = screens
         ? video_driver_window_layout_lent_caps(f, &video_info->views_settings,
               w, f->window_screens[w], out->dims, can_compose
               ? f->core.stack.caps
               : (f->core.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS))
         : video_driver_lend_window_layout(w);
      if (screens)
      {
         bool own_stock = vulkan_window_stock(vk, out, window_stock);
         screens = vulkan_vv_pick_chains(vk, &vk->views.chains,
               vk->views.map ? vk->views.map : &video_info->views, win->layout, own_stock,
               !win->layout->offscreen, out->dims, win->chains, rects,
               &win->picks);
         if (screens)
            win->imaged = vulkan_window_imaged(vk, &video_info->views, win,
                  images, image_at);
         shown      = vulkan_window_shown(win);
         win_direct = direct_ok ? win->picks.stocked : 0;
         if (screens && own_stock && !stock
               && !vk->views.preset_hdr_logged)
         {
            RARCH_LOG("[Vulkan] Views' preset writes HDR: screen windows "
                  "(under SDR output, those that encode HDR) and the "
                  "headset (under HDR output) show those screens "
                  "without it.\n");
            vk->views.preset_hdr_logged = true;
         }
         win_stack = screens && can_compose && f->core.stack.count
            && vulkan_views_has_stack(win->layout);
         if (win_stack)
         {
            bool stack_ok = true;
            for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
               if (win->chains[i] && view_chains[i])
                  win->chains[i] = NULL;
            if (win_unorm)
               stack_ok = vulkan_window_image_ensure(vk, win, out->dims, true);
            if (stack_ok)
               stack_ok = vulkan_views_prepare_members_for(vk, video_info,
                     win->layout, win->chains, &win->picks, win_direct,
                     !win->layout->offscreen, out->dims, win_unorm,
                     &win->shaded_members);
            if (!stack_ok)
            {
               win->shaded_members = 0;
               win_stack           = false;
               win_unorm           = false;
               win->layout         = video_driver_window_layout_lent_caps(f,
                     &video_info->views_settings, w, f->window_screens[w],
                     out->dims, f->core.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS);
               screens = vulkan_vv_pick_chains(vk, &vk->views.chains,
                     vk->views.map ? vk->views.map : &video_info->views,
                     win->layout, own_stock,
                     !win->layout->offscreen, out->dims, win->chains, rects,
                     &win->picks);
               if (screens)
                  win->imaged = vulkan_window_imaged(vk, &video_info->views,
                        win, images, image_at);
               else
                  win->imaged = 0;
               shown      = vulkan_window_shown(win);
               win_direct = direct_ok ? win->picks.stocked : 0;
            }
         }
      }
      /* Under HDR output stock views or a preset's final passes into an
       * SDR window, straight into its swapchain; else, where it needs
       * one, into its image in the target the view chains are built for,
       * then onto its own swapchain, copied or encoded. A window whose
       * stock views encode straight in keeps its image, so a translucent
       * frame makes nothing. */
      if (win_stack)
      {
         if (!win_unorm)
            vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
         win->flags |= VK_WINDOW_FLAG_STACK
            | (win_unorm ? VK_WINDOW_FLAG_STACK_UNORM : 0);
      }
      else if (     screens && ((shown & ~win_direct) || win->imaged)
            && vulkan_window_sdr(vk, out)
            && vulkan_window_chains_direct(win, win_direct, out))
      {
         /* Their final passes straight into its swapchain */
         vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
         win->flags |= VK_WINDOW_FLAG_CHAINS;
      }
      else if (!vulkan_window_needs_image(vk, out))
         vulkan_vv_target_drop(vk, &win->hdr_target, &win->hdr);
      else if (screens)
         screens = vulkan_window_fp16_ensure(vk, win, shown, win_direct);
      if (screens)
      {
         for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         {
            if (!win->chains[i])
               continue;
            /* A view drawn in two places would run its passes twice */
            if (view_chains[i])
            {
               win->chains[i] = NULL;
               continue;
            }
            view_chains[i] = win->chains[i];
            view_rects[i]  = rects[i];
            *direct       |= win_direct & (1u << i);
         }
         /* A chain another output runs this frame is drawn here from
          * that run */
         for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
            if (win->imaged & ~*imaged & (1u << i))
            {
               image_chains[i] = images[i];
               image_rects[i]  = image_at[i];
            }
         *imaged    |= win->imaged;
         win->flags |= VK_WINDOW_FLAG_SCREENS;
      }
      else
      {
         /* The image stays acquired for the next frame that draws */
         if (!f->window_ui[w])
            continue;
         memset(win->chains, 0, sizeof(win->chains));
      }
      win->flags |= VK_WINDOW_FLAG_PREPARED;
   }
#ifdef VULKAN_HDR_SWAPCHAIN
   vulkan_windows_hdr_seen(vk);
#endif
}

/* View @i, through @chain, out of the window that would draw it this
 * frame; false when no window does */
static bool vulkan_windows_drop_view(vk_t *vk, unsigned i,
      const vulkan_filter_chain_t *chain)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct vk_window *win = &vk->windows.win[w];
      if (     (win->flags & VK_WINDOW_FLAG_SCREENS)
            && win->chains[i] == chain)
      {
         win->chains[i] = NULL;
         if (win->layout)
         {
            unsigned k;
            for (k = 0; k < win->layout->num_placements; k++)
            {
               const video_views_placement_t *p = &win->layout->placements[k];
               if (     !(p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
                     && p->view == i)
                  win->shaded_members &= ~(1u << k);
            }
         }
         return true;
      }
   }
   return false;
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* The peak of the window that draws view @view this frame; 0 when the
 * main window draws it */
static float vulkan_windows_view_peak(const vk_t *vk, unsigned view)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (vk->windows.win[w].flags & VK_WINDOW_FLAG_SCREENS)
            && vk->windows.win[w].chains[view])
         return vk->windows.win[w].output.peak_nits;
   return 0.0f;
}

/* Likewise for image screen @s's chain, which the main window runs
 * when in @main_imaged */
static float vulkan_windows_image_peak(const vk_t *vk, unsigned s,
      unsigned main_imaged)
{
   unsigned w;
   if (main_imaged & (1u << s))
      return 0.0f;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (vk->windows.win[w].flags & VK_WINDOW_FLAG_SCREENS)
            && (vk->windows.win[w].imaged & (1u << s)))
         return vk->windows.win[w].output.peak_nits;
   return 0.0f;
}
#endif

/* The screens' own windows, each prepared one drawn into its image in
 * the frame's command buffer: after the main pass, before the chains
 * end their frame, so the views' copies and passes are where the main
 * window's draw left them, then the window UI image where it is for
 * that window. The input overlay stays in the main window. True when a
 * window was drawn, whose semaphore the frame's submission then
 * signals. */
#ifdef VULKAN_HDR_SWAPCHAIN
/* @win's stock views straight from the frame into its swapchain image's
 * framebuffer @fb, encoded with HDR pass mode @mode at @paper_white_nits
 * by its format's @h, in a pass of its own over cleared black */
static void vulkan_window_stock_hdr(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, struct vk_window *win,
      VkFramebuffer fb, unsigned mode, const struct vk_hdr_handles *h,
      float paper_white_nits)
{
   VkClearValue clear;
   VkRenderPassBeginInfo rp;
   clear.color.float32[0]      = 0.0f;
   clear.color.float32[1]      = 0.0f;
   clear.color.float32[2]      = 0.0f;
   clear.color.float32[3]      = 0.0f;
   rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.pNext                    = NULL;
   rp.renderPass               = h->clear;
   rp.framebuffer              = fb;
   rp.renderArea.offset.x      = 0;
   rp.renderArea.offset.y      = 0;
   rp.renderArea.extent.width  = VIDEO_SCALE_W(win->output.dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(win->output.dims);
   rp.clearValueCount          = 1;
   rp.pClearValues             = &clear;
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->views.hdr_stock      = mode + 1;
   vk->views.hdr_stock_nits = paper_white_nits;
   vk->views.stock_pipeline = h->stock_rect_hdr;
   vulkan_vv_draw_placements(vk, d, win->layout, win->chains,
         !win->layout->offscreen, win->output.dims, &win->picks,
         win->picks.stocked);
   vk->views.hdr_stock      = 0;
   vk->views.hdr_stock_nits = 0.0f;
   vk->views.stock_pipeline = VK_NULL_HANDLE;
   vkCmdEndRenderPass(vk->cmd);
}
#endif

/* @win's screens in the pass begun on its output, with that pass's
 * pipelines, the views in @direct straight from the frame, the others
 * through its chains with @chains_sdr, else its @image through
 * @premult, or as the main window draws */
static void vulkan_window_draw_screens(vk_t *vk,
      const struct vulkan_views_draw_ctx *d, struct vk_window *win,
      unsigned direct, bool chains_sdr, bool screens, bool image,
      VkPipeline premult)
{
   const vulkan_output_t *out = &win->output;
   if (image)
   {
      vulkan_window_quad(vk, &win->hdr, out->dims, win->hdr_unorm
            ? VK_FORMAT_R8G8B8A8_UNORM
            : win->hdr_fp16
            ? VK_FORMAT_R16G16B16A16_SFLOAT
            : vk->context->swapchain_format, out->dims, premult);
      return;
   }
   if (!screens)
      return;
   vulkan_views_target_use(vk, out->format);
   if (chains_sdr)
      vulkan_window_chains_target(win, direct, out->render_pass);
   vulkan_vv_draw_placements(vk, d, win->layout, win->chains,
         !win->layout->offscreen, out->dims, &win->picks, direct);
   if (chains_sdr)
      vulkan_window_chains_target(win, direct, VK_NULL_HANDLE);
   vulkan_views_target_use(vk, VK_FORMAT_UNDEFINED);
}

static bool vulkan_windows_draw(vk_t *vk, video_frame_info_t *video_info)
{
   unsigned w;
   struct vulkan_views_draw_ctx d;
   math_matrix_4x4 mvp            = vk->mvp;
   const video_windows_frame_t *f = video_info->windows;
   bool drawn                     = false;
   bool hdr                       =
      (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) != 0;

   d.video_info        = video_info;
   d.layout            = NULL;
   d.direct            = vk->windows.direct;
   d.shaded_members    = 0;
   d.compose_ready     = false;
   /* The views' mvp; the UI has set its own since */
   vk->mvp             = vk->windows.mvp;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      VkClearValue clear;
      VkRenderPassBeginInfo rp;
      VkPipeline premult;
      VkPipeline stock_sdr;
      unsigned shown;
      unsigned direct;
      bool screens;
      bool win_stack;
      bool win_unorm;
      bool stock_hdr;
      bool chains_sdr;
      bool image;
#ifdef VULKAN_HDR_SWAPCHAIN
      unsigned mode;
      struct vk_hdr_handles h;
      const struct vk_hdr_handles *hp;
#endif
      struct vk_window *win = &vk->windows.win[w];
      vulkan_output_t *out  = &win->output;

      if (!(win->flags & VK_WINDOW_FLAG_PREPARED))
         continue;
      screens     = (win->flags & VK_WINDOW_FLAG_SCREENS)
         && vk->views.active;
      win_stack   = screens && (win->flags & VK_WINDOW_FLAG_STACK);
      win_unorm   = win_stack && (win->flags & VK_WINDOW_FLAG_STACK_UNORM);
      chains_sdr  = screens && (win->flags & VK_WINDOW_FLAG_CHAINS);
      win->flags &= ~(VK_WINDOW_FLAG_PREPARED | VK_WINDOW_FLAG_SCREENS
            | VK_WINDOW_FLAG_CHAINS | VK_WINDOW_FLAG_STACK
            | VK_WINDOW_FLAG_STACK_UNORM);
      shown       = vulkan_window_shown(win);
      direct      = d.direct ? win->picks.stocked : 0;
      /* Stock views straight into a swapchain in an HDR pair, encoded in
       * its own format; else into its image, in the target the view
       * chains are shared with the main window for, which its swapchain
       * takes as a copy or encoded by its own HDR pass */
      stock_hdr = screens && !win_stack && !win->imaged
         && vulkan_window_stock_encodes(vk, out, shown, direct,
               vulkan_views_translucent(win->layout));
      stock_sdr = (screens && !win_stack && hdr && !stock_hdr && !win->imaged)
         ? vulkan_window_stock_sdr(vk, out, shown, direct)
         : VK_NULL_HANDLE;
      image     = win_stack ? win_unorm
         : (screens && !stock_hdr && !stock_sdr && !chains_sdr
            && vulkan_window_needs_image(vk, out));
      if (image && !win->hdr_target.made)
         screens = image = win_stack = win_unorm = false;
      if (screens && (direct & shown) && !vk->windows.direct_seen)
      {
         vk->windows.direct_seen = true;
         RARCH_LOG("[Vulkan] Screen windows draw views straight from the "
               "frame.\n");
      }
      /* The image stays acquired for the next frame that draws */
      if (     !screens
            && (!(f && f->window_ui[w]) || vk->windows.ui_window != w))
         continue;
      if (!screens)
      {
         /* Its touches map off-screen */
         win->layout = video_driver_window_layout_blank(w, out->dims);
      }
      if (win_stack && win->shaded_members)
         vulkan_views_shade_members_for(vk, video_info, win->layout,
               win->chains, &win->picks, win->shaded_members);
      d.layout         = win->layout;
      d.shaded_members = win_stack ? win->shaded_members : 0;
      d.compose_ready  = win_stack;
      if (image)
      {
         if (win_unorm)
         {
            vulkan_views_begin_clear(vk, &win->hdr, out->dims,
                  vk->views.compose_pass, 1.0f);
            vk->views.on_unorm = true;
            vulkan_vv_draw_placements(vk, &d, win->layout, win->chains,
                  !win->layout->offscreen, out->dims, &win->picks, direct);
            vk->views.on_unorm = false;
            vulkan_views_end(vk, &win->hdr);
         }
         else
         {
            vulkan_views_begin(vk, &win->hdr, out->dims, win->hdr_fp16
                  ? vk->sdr_render_pass : vk->views.render_pass);
            if (win->hdr_fp16)
               vk->flags |= VK_FLAG_SDR_PIPELINE;
            vulkan_vv_draw_placements(vk, &d, win->layout, win->chains,
                  !win->layout->offscreen, out->dims, &win->picks, direct);
            vk->flags &= ~VK_FLAG_SDR_PIPELINE;
            vulkan_views_end(vk, &win->hdr);
         }
      }
      premult = vulkan_views_target_premult(vk, out->format);

      /* Its acquire fence has signalled: nothing reads it any more */
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, out->images[out->index],
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
#ifdef VULKAN_HDR_SWAPCHAIN
      /* The prepare's, unless the acquire made it in another format */
      hp = NULL;
      if (vulkan_window_encodes(out, &mode))
      {
         if (win->hdr_pass_format == out->format)
            hp = &win->hdr_pass;
         else if (vulkan_views_target_hdr(vk, out->format, &h))
            hp = &h;
      }
      if (hp)
      {
         VkFramebuffer fb              = out->framebuffers[out->index];
         const video_hdr_values_t *own = f
            ? video_windows_held_hdr_values(f, &vk->windows.held, w)
            : NULL;
         float paper_white             = own ? own->paper_white_nits
            : vk->hdr.ubo_values.paper_white_nits;
         float menu_nits               = own ? own->menu_nits
            : vk->hdr.menu_nits;
         if (stock_hdr)
            vulkan_window_stock_hdr(vk, &d, win, fb, mode, hp,
                  paper_white);
         else if (screens)
            vulkan_run_hdr_pipeline(hp->hdr_opaque, hp->clear, &win->hdr,
                  fb, out->dims, vk, mode, paper_white, menu_nits, false);
         if (vk->windows.ui_window == w)
         {
            if (screens)
               VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd,
                     out->images[out->index],
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                     VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
                     | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            vulkan_run_hdr_pipeline(hp->hdr, screens ? hp->keep : hp->clear,
                  &vk->windows.ui, fb, out->dims, vk, mode, paper_white,
                  menu_nits, true);
         }
      }
      else
#endif
      {
         clear.color.float32[0]      = 0.0f;
         clear.color.float32[1]      = 0.0f;
         clear.color.float32[2]      = 0.0f;
         clear.color.float32[3]      = win_stack ? 1.0f : 0.0f;
         rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
         rp.pNext                    = NULL;
         rp.renderPass               = out->render_pass;
         rp.framebuffer              = out->framebuffers[out->index];
         rp.renderArea.offset.x      = 0;
         rp.renderArea.offset.y      = 0;
         rp.renderArea.extent.width  = VIDEO_SCALE_W(out->dims);
         rp.renderArea.extent.height = VIDEO_SCALE_H(out->dims);
         rp.clearValueCount          = 1;
         rp.pClearValues             = &clear;
         vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
         vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
         vk->tracker.pipeline = VK_NULL_HANDLE;
         vulkan_window_draw_screens(vk, &d, win, direct, chains_sdr,
               screens, image, premult);
         if (vk->windows.ui_window == w)
         {
            if (vk->windows.ui_direct)
            {
               vulkan_window_ui_direct(vk, video_info, out->dims);
               /* The views' again, for the windows after */
               vk->mvp = vk->windows.mvp;
            }
            else
               vulkan_window_quad(vk, &vk->windows.ui,
                     vk->windows.ui_target.dims, vk->views.ui_format,
                     out->dims, premult);
         }
         vkCmdEndRenderPass(vk->cmd);
      }
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, out->images[out->index],
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
      win->flags |= VK_WINDOW_FLAG_DRAWN;
      drawn       = true;
   }
   vk->windows.ui_window = 0;
   vk->windows.ui_direct = 0;
   vk->mvp               = mvp;
   if (drawn)
   {
      /* The chains bound descriptor sets of their own. */
      vk->tracker.view     = VK_NULL_HANDLE;
      vk->tracker.sampler  = VK_NULL_HANDLE;
      vk->tracker.pipeline = VK_NULL_HANDLE;
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
      memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
   }
   return drawn;
}

/* The semaphores of the windows drawn this frame, for its submission;
 * @sems has room for RETRO_VIDEO_VIEWS_MAX */
static unsigned vulkan_windows_signals(vk_t *vk, VkSemaphore *sems)
{
   unsigned w;
   unsigned n = 0;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      vulkan_output_t *out = &vk->windows.win[w].output;
      if (vk->windows.win[w].flags & VK_WINDOW_FLAG_DRAWN)
         sems[n++] = out->semaphores[out->index];
   }
   return n;
}

/* After the frame's submission and before the main present: each
 * window drawn is presented, without waiting, and input maps through
 * the layout it was drawn with. One that can't present any more puts
 * its screens back in the main window. */
static void vulkan_windows_present(vk_t *vk,
      const video_frame_info_t *video_info)
{
   unsigned w;
   const video_windows_frame_t *f = video_info->windows;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct vk_window *win = &vk->windows.win[w];
      if (!(win->flags & VK_WINDOW_FLAG_DRAWN))
         continue;
      win->flags &= ~VK_WINDOW_FLAG_DRAWN;
      if (!vulkan_window_present(win))
      {
         if (win->output.flags & VK_OUTPUT_FLAG_LOST)
         {
            RARCH_WARN("[Vulkan] A screen window's surface is gone. "
                  "What it shows stays in the main window.\n");
            vulkan_window_attach(vk, f, w, false);
         }
         continue;
      }
      if (f)
         video_driver_publish_window_layout(w, win->native.generation,
               vk->windows.held.display[w], win->layout, &f->core,
               f->core_dims, win->native.dims);
   }
}

/* The driver's teardown, after its own submissions: every window let
 * go of, waiting on each output's own fences, and left up where the
 * context can keep it */
static void vulkan_windows_free(vk_t *vk)
{
   unsigned w;
   if (!vk->windows.held.live)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      bool keep;
      if (!(vk->windows.held.live & (1u << w)))
         continue;
      /* A window placement already dropped goes */
      keep = !(vk->windows.win[w].flags & VK_WINDOW_FLAG_CLOSE);
      if (vk->windows.win[w].flags & VK_WINDOW_FLAG_OUTPUT)
         vulkan_output_finish(&vk->windows.win[w].output);
      vulkan_window_hdr_free(vk, &vk->windows.win[w]);
      vulkan_window_retire(vk, w, keep);
   }
}

/* The windows the last driver left up, adopted as they are: still
 * shown, touches off-screen, until a frame draws them */
static void vulkan_windows_take(vk_t *vk)
{
   static const video_views_layout_t no_layout;
   static const video_views_map_t no_map;
   unsigned w;
   const gfx_ctx_window_driver_t *ctx = vk->ctx_driver
      ? vk->ctx_driver->windows : NULL;
   if (!ctx || !ctx->take)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct vk_window *win = &vk->windows.win[w];
      unsigned display      = 0;
      if (!ctx->take(vk->ctx_data, w, &win->native, &display))
         continue;
      vk->windows.held.live       |= 1u << w;
      vk->windows.held.display[w]  = display;
      video_driver_publish_window_layout(w, win->native.generation,
            display, &no_layout, &no_map, 0, win->native.dims);
   }
}
#endif

#ifdef HAVE_OPENXR
/* The runtime's format the chains' final passes render in. Without HDR
 * output, the window's: its sRGB twin through a UNORM view where there
 * is one, so the runtime reads the encoded values as sRGB. With it, the
 * headset stays SDR: 8-bit, sRGB the same way first. Swapchains made in
 * another format go, and the chains follow a new pass. */
static bool vulkan_xr_pick_format(vk_t *vk)
{
   /* The sRGB pair is viewed as the UNORM pair */
   static const VkFormat sdr[4] = {
      VK_FORMAT_B8G8R8A8_SRGB,  VK_FORMAT_R8G8B8A8_SRGB,
      VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM };
   unsigned i;
   vulkan_openxr_t *xr     = vk->context->xr;
   VkFormat window         = vk->context->swapchain_format;
   bool hdr                = (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) != 0;
   VkFormat old            = vk->xr.format;
   bool old_mutable        = vk->xr.mutable_format;
   /* The pass the chains have now */
   VkRenderPass old_pass   = vk->xr.render_pass
      ? vk->xr.render_pass : vk->views.render_pass;
   VkFormat srgb           = VK_FORMAT_UNDEFINED;

   if (vk->xr.window_format == window && vk->xr.window_hdr == hdr)
      return vk->xr.format != VK_FORMAT_UNDEFINED;
   vk->xr.window_format  = window;
   vk->xr.window_hdr     = hdr;
   vk->xr.format         = VK_FORMAT_UNDEFINED;
   vk->xr.mutable_format = false;
   vk->xr.render_pass    = VK_NULL_HANDLE;
   if (hdr)
   {
      for (i = 0; i < 4; i++)
         if (vulkan_openxr_supports_format(xr, sdr[i]))
         {
            vk->xr.format         = sdr[i];
            vk->xr.mutable_format = i < 2;
            vk->xr.view_format    = sdr[i < 2 ? i + 2 : i];
            break;
         }
      if (vk->xr.format == VK_FORMAT_UNDEFINED)
         RARCH_ERR("[OpenXR] The runtime takes no 8-bit format to draw in under HDR output.\n");
   }
   else
   {
      if (window == VK_FORMAT_B8G8R8A8_UNORM)
         srgb = VK_FORMAT_B8G8R8A8_SRGB;
      else if (window == VK_FORMAT_R8G8B8A8_UNORM)
         srgb = VK_FORMAT_R8G8B8A8_SRGB;
      if (srgb != VK_FORMAT_UNDEFINED && vulkan_openxr_supports_format(xr, srgb))
      {
         vk->xr.format         = srgb;
         vk->xr.mutable_format = true;
      }
      else if (vulkan_openxr_supports_format(xr, window))
         vk->xr.format = window;
      else
         RARCH_ERR("[OpenXR] The runtime takes no format the window's (%d) can be drawn as.\n",
               (int)window);
      vk->xr.view_format = window;
   }
   if (     vk->xr.format != VK_FORMAT_UNDEFINED
         && !(vk->xr.render_pass = vulkan_views_target_pass(vk,
               vk->xr.view_format, true)))
   {
      RARCH_ERR("[OpenXR] No render pass for the headset's format (%d).\n",
            (int)vk->xr.view_format);
      vk->xr.format = VK_FORMAT_UNDEFINED;
   }
   if (     old != VK_FORMAT_UNDEFINED
         && (old != vk->xr.format || old_mutable != vk->xr.mutable_format))
   {
      vulkan_wait_own_submissions(vk);
      vulkan_xr_free(vk);
   }
   if (vk->xr.render_pass && vk->xr.render_pass != old_pass)
      vulkan_xr_retarget(vk);
   return vk->xr.format != VK_FORMAT_UNDEFINED;
}

/* Makes slot s dims and layers, with a view and a
 * framebuffer per image and layer; a new window swapchain takes the
 * views, not the swapchain. The last size the runtime refused is not
 * tried again. */
static bool vulkan_xr_slot_ensure(vk_t *vk, unsigned s, unsigned dims,
      unsigned layers)
{
   unsigned i, l;
   VkDevice device = vk->context->device;

   if (     !vk->xr.slots[s].num_images
         || vk->xr.slots[s].dims   != dims
         || vk->xr.slots[s].layers != layers)
   {
      if (vk->xr.slots[s].failed_dims == dims)
         return false;
      if (vk->xr.slots[s].num_images)
      {
         /* This driver's earlier frames may still draw into it. Its
          * swapchain stays: the headset shows it until the new one has
          * an image. */
         vulkan_wait_own_submissions(vk);
         vulkan_xr_slot_free_views(vk, s);
         memset(&vk->xr.slots[s], 0, sizeof(vk->xr.slots[s]));
      }
      if (!vulkan_openxr_slot_create(vk->context->xr, s, vk->xr.format,
               vk->xr.mutable_format, dims, layers,
               vk->xr.slots[s].images, &vk->xr.slots[s].num_images))
      {
         vk->xr.slots[s].num_images  = 0;
         vk->xr.slots[s].failed_dims = dims;
         return false;
      }
      vk->xr.slots[s].dims   = dims;
      vk->xr.slots[s].layers = layers;
   }
   if (vk->xr.slots[s].framebuffers[0][0])
      return true;

   for (i = 0; i < vk->xr.slots[s].num_images; i++)
   {
      for (l = 0; l < layers; l++)
      {
         VkImageViewCreateInfo vi;
         VkFramebufferCreateInfo fi;
         vi.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
         vi.pNext                           = NULL;
         vi.flags                           = 0;
         vi.components.r                    = VK_COMPONENT_SWIZZLE_IDENTITY;
         vi.components.g                    = VK_COMPONENT_SWIZZLE_IDENTITY;
         vi.components.b                    = VK_COMPONENT_SWIZZLE_IDENTITY;
         vi.components.a                    = VK_COMPONENT_SWIZZLE_IDENTITY;
         vi.subresourceRange.baseMipLevel   = 0;
         vi.subresourceRange.baseArrayLayer = 0;
         vi.image                           = vk->xr.slots[s].images[i][l];
         vi.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
         vi.format                          = vk->xr.view_format;
         vi.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
         vi.subresourceRange.levelCount     = 1;
         vi.subresourceRange.layerCount     = 1;
         if (vkCreateImageView(device, &vi, NULL,
                  &vk->xr.slots[s].views[i][l]) != VK_SUCCESS)
            goto error;
         fi.sType           = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
         fi.pNext           = NULL;
         fi.flags           = 0;
         fi.renderPass      = vk->xr.render_pass;
         fi.attachmentCount = 1;
         fi.pAttachments    = &vk->xr.slots[s].views[i][l];
         fi.width           = VIDEO_SCALE_W(dims);
         fi.height          = VIDEO_SCALE_H(dims);
         fi.layers          = 1;
         if (vkCreateFramebuffer(device, &fi, NULL,
                  &vk->xr.slots[s].framebuffers[i][l]) != VK_SUCCESS)
            goto error;
      }
   }
   return true;

error:
   vulkan_xr_slot_free(vk, s);
   vk->xr.slots[s].failed_dims = dims;
   return false;
}

/* Whether the headset's screens are drawn by its stock chains: also
 * for a preset that writes HDR, which its SDR images can't show. */
static bool vulkan_xr_stock(vk_t *vk, const video_frame_info_t *video_info)
{
   return !video_info->shader_active
      || !vk->filter_chain
      || vk->filter_chain == vk->filter_chain_default
      || vulkan_views_preset_hdr(vk);
}

/* The screens of the map the headset draws with its stock chains: all
 * of them as vulkan_xr_stock() says but those with a file of their own,
 * and those drawn without a shader. */
static unsigned vulkan_xr_stock_screens(vk_t *vk,
      const video_frame_info_t *video_info)
{
   if (!video_info->shader_active)
      return ~0u;
   return (vulkan_xr_stock(vk, video_info) ? ~video_info->views.own : 0)
      | video_info->views.unshaded;
}

/* The stock chain's form for a source larger than its image, for a view
 * or, when view is negative, the whole frame. Made on first use, as the
 * stock chains are; NULL if it can't be. */
static vulkan_filter_chain_t *vulkan_xr_shrink_chain(vk_t *vk, int view)
{
   struct vulkan_filter_chain_create_info info;
   vulkan_filter_chain_t **chain = (view >= 0)
      ? &vk->xr.shrink[view] : &vk->xr.frame_shrink;

   if (*chain || vk->xr.shrink_failed)
      return *chain;
   vulkan_xr_chain_info(vk, &info);
#ifdef HAVE_TEMPORAL_UPSCALER
   info.frame_rect = view >= 0 && vk->ngx;
#endif
   if (!(*chain = vulkan_filter_chain_create_shrink(&info)))
   {
      vk->xr.shrink_failed = true;
      RARCH_ERR("[OpenXR] Failed to create the headset's shrinking chain.\n");
   }
   else
      vulkan_views_warm_compose(vk, *chain);
   return *chain;
}

/* The screens the tracked eyes are on, which the projection shows. */
static unsigned vulkan_xr_eye_screens(const video_frame_info_t *video_info)
{
   const video_views_map_t *map = &video_info->views;
   int l                        = video_info->headset_eye[0];
   int r                        = video_info->headset_eye[1];
   if (     l < 0 || r < 0
         || l >= (int)map->num_views || r >= (int)map->num_views)
      return 0;
   return (1u << map->views[l].screen) | (1u << map->views[r].screen);
}

/* A headset chain can reuse any copy already needed by a window or
 * the projection. Insets may also sample the standalone image directly.
 * The remaining chains can borrow when every pass understands a rect. */
static unsigned vulkan_xr_view_inputs(vulkan_filter_chain_t **chains,
      unsigned count, bool upscaled, unsigned standalone, unsigned *copies)
{
   unsigned i;
   unsigned used = 0;
   unsigned borrowed = 0;
   for (i = 0; i < count; i++)
      if (chains[i])
         used |= 1u << i;
   if (upscaled)
      borrowed = vulkan_views_borrow_mask(chains,
            used & ~(*copies | standalone), count, true);
   *copies |= used & ~borrowed;
   return borrowed;
}

/* The tracked eyes' views the projection reads: none of a blank
 * screen's. */
static unsigned vulkan_xr_eye_views(const video_frame_info_t *video_info)
{
   unsigned e;
   unsigned views               = 0;
   const video_views_map_t *map = &video_info->views;
   for (e = 0; e < 2; e++)
   {
      int v = video_info->headset_eye[e];
      if (!(map->blank & (1u << map->views[v].screen)))
         views |= 1u << v;
   }
   return views;
}

/* Whether the projection can take the tracked eyes: at a size the
 * runtime has not refused, and on a repeat only once it has them, or on
 * a software repeat while none is shown, if the views the frame was
 * drawn from still hold. Otherwise their screen stays a quad. */
static bool vulkan_xr_projection_ok(const vk_t *vk, bool new_frame,
      bool kept_frame)
{
   unsigned dims = vulkan_openxr_eye_dims(vk->context->xr);
   return dims
      && vk->xr.slots[OPENXR_PROJECTION_SLOT].failed_dims != dims
      && (   new_frame || vk->xr.proj_shown
          || (kept_frame && vulkan_openxr_has_given(vk->context->xr)));
}

/* The frame count the headset's chains draw with. */
static void vulkan_xr_chains_frame(vulkan_filter_chain_t **xr_chains,
      vulkan_filter_chain_t *xr_frame, uint64_t frame_count)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (xr_chains[i])
         vulkan_filter_chain_set_frame_count(xr_chains[i], frame_count);
   if (xr_frame)
      vulkan_filter_chain_set_frame_count(xr_frame, frame_count);
}

/* This frame's quads: the views' screens, or the whole frame at
 * frame_dims' shape, and the UI when ui_dims is set; eyes: the tracked
 * eyes' screen is the projection's. */
static void vulkan_xr_plan(vk_t *vk, const video_frame_info_t *video_info,
      bool views, bool eyes, unsigned frame_dims, unsigned src_dims,
      unsigned ui_dims)
{
   unsigned s;
   video_xr_params_t p;
   vulkan_openxr_t *xr = vk->context->xr;

   memset(&p, 0, sizeof(p));
   p.map           = views
      ? (vk->views.map ? vk->views.map : &video_info->views) : NULL;
   if (VIDEO_SCALE_H(frame_dims))
      p.frame_aspect = (float)VIDEO_SCALE_W(frame_dims)
         / (float)VIDEO_SCALE_H(frame_dims);
   p.frame_dims    = src_dims;
   video_xr_pose_identity(&p.anchor);
   /* A frame shown whole despite a map is not screen 1. */
   p.screens       = (views || !video_info->views.num_views)
      ? video_info->headset_screens : NULL;
   p.edit_seq      = video_info->headset_edit_seq;
   p.menu          = video_info->headset_menu_placed
      ? &video_info->headset_menu : NULL;
   p.menu_follow   = video_info->headset_menu_follow;
   p.distance      = video_info->headset_distance;
   p.width         = video_info->headset_width;
   p.px_per_rad    = vulkan_openxr_pixels_per_radian(xr);
   p.max_dim       = vulkan_openxr_max_dim(xr);
   p.screen_layout = video_info->views_settings.screen_layout;
   p.rotation      = vk->rotation_raw;
   p.core_rotation = video_info->views_settings.core_rotation;
   p.ui_dims       = ui_dims;
   p.swap_eyes     = video_info->stereo_swap_eyes;
   if (views)
      p.stock      = vulkan_xr_stock_screens(vk, video_info);
   else if (vulkan_xr_stock(vk, video_info))
      p.stock      = ~0u;
   if (views && eyes)
      p.skip_screens = vulkan_xr_eye_screens(video_info);
   video_xr_place(&p, &vk->xr.set);
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      vk->xr.set.slots[s].dims = video_xr_keep_dims(
            vk->xr.set.slots[s].dims,
            vk->xr.slots[s].num_images ? vk->xr.slots[s].dims : 0,
            video_info->headset_editing);
}

/* The headset's chain for a view, or for the whole frame when view is
 * negative, from the set the window uses this frame; NULL if none.
 * shrink: the source is larger than its image, which the stock chain
 * then draws smoothly. */
static vulkan_filter_chain_t *vulkan_xr_chain(vk_t *vk,
      const video_frame_info_t *video_info, int view, bool shrink)
{
   vulkan_filter_chain_t **chain;
   vulkan_filter_chain_t *shrinking;
   bool stock;
   bool nearest = !vk->video.smooth;
   unsigned bit = 0;

   /* A threaded frame queued before the count shrank. */
   if (view >= (int)vk->views.chains.count)
      return NULL;
   if (view >= 0)
   {
      unsigned s = 1u << video_info->views.views[view].screen;
      bit        = 1u << view;
      stock      = (vulkan_xr_stock_screens(vk, video_info) & s) != 0;
      nearest    = (video_info->views.nearest & s) != 0;
      /* A file's own chain, stock until it is built or when it failed */
      if (!stock && (video_info->views.own & s))
      {
         if (vulkan_vv_xr_own_ready(&video_info->views, &vk->xr.own,
                  (unsigned)view))
            return (vulkan_filter_chain_t*)vk->xr.own.own[view];
         stock = true;
      }
   }
   else
      stock      = vulkan_xr_stock(vk, video_info);
   if (stock && shrink && (shrinking = vulkan_xr_shrink_chain(vk, view)))
      return shrinking;
   if (view >= 0)
      chain = stock ? &vk->xr.stock[view] : &vk->xr.chains[view];
   else
      chain = stock ? &vk->xr.frame_stock : &vk->xr.frame_chain;
   /* In its screen's filter; refused, the old filter's chain draws on
    * until it can go. */
   if (     bit && stock && *chain && !vk->views.chains.stock_failed
         && ((vk->xr.stock_nearest & bit) != 0) != nearest
         && vulkan_views_retire_chain(vk, *chain))
      *chain = NULL;
   if (!*chain && stock && !vk->views.chains.stock_failed)
   {
      *chain = vulkan_xr_create_stock(vk, nearest, view >= 0);
      vk->views.chains.stock_failed = !*chain;
      vk->xr.stock_nearest         &= ~bit;
      if (nearest)
         vk->xr.stock_nearest      |= bit;
   }
   if (     stock && !vk->views.preset_hdr_logged
         && vulkan_views_preset_hdr(vk))
   {
      RARCH_LOG("[Vulkan] Views' preset writes HDR: screen windows "
            "(under SDR output, those that encode HDR) and the headset "
            "(under HDR output) show those screens without it.\n");
      vk->views.preset_hdr_logged = true;
   }
   if (!*chain || stock)
      return *chain;
   vulkan_views_sync_params(vk, *chain);
   return *chain;
}

/* Inset i's chain for layer l of slot s, an image screen's through
 * which its picture is drawn, NULL to draw it black or, for an image
 * screen, its picture with the stock quad; and its pixels there; false
 * when it is not drawn in s. */
static bool vulkan_xr_inset(const vk_t *vk, unsigned s, unsigned l,
      unsigned i, vulkan_filter_chain_t **xr_chains,
      vulkan_filter_chain_t **chain, video_views_rect_t *cut)
{
   const video_xr_inset_t *in = &vk->xr.set.insets[i];
   if (     in->slot != s
         || in->layer
         || !video_xr_inset_px(in, vk->xr.set.slots[s].dims, cut))
      return false;
   if (in->image)
      *chain = (!in->blank && in->image_tex
            && (vk->xr.chained & (1u << in->screen)))
         ? (vulkan_filter_chain_t*)vk->xr.own.image[in->screen] : NULL;
   else
      *chain = (in->blank || in->view[l] < 0)
         ? NULL : xr_chains[in->view[l]];
   return true;
}

static VIDEO_NOINLINE unsigned vulkan_xr_slot_dims(
      const video_xr_slot_t *slot)
{
   video_views_rect_t cut;
   if (slot->stack && video_xr_rect_px(&slot->rect, slot->dims, &cut))
      return cut.dims;
   return slot->dims;
}

static bool vulkan_xr_has_stack(const vk_t *vk)
{
   unsigned s;
   for (s = 0; s < VIDEO_XR_MENU_SLOT; s++)
      if (vk->xr.set.slots[s].dims && vk->xr.set.slots[s].stack)
         return true;
   return false;
}

static vulkan_filter_chain_t *vulkan_xr_stack_chain(const vk_t *vk,
      unsigned screen, bool image, bool blank, uintptr_t image_tex,
      int view, vulkan_filter_chain_t **xr_chains)
{
   if (blank)
      return NULL;
   if (image)
      return (image_tex && (vk->xr.chained & (1u << screen)))
         ? (vulkan_filter_chain_t*)vk->xr.own.image[screen] : NULL;
   if (view >= 0 && !(vk->xr.stock_insets & (1u << screen)))
      return xr_chains[view];
   return NULL;
}

static bool vulkan_xr_stage_member(vk_t *vk, vulkan_filter_chain_t *fc,
      unsigned slot_idx, const video_views_rect_t *dst, unsigned turn,
      bool image, uintptr_t image_tex, bool new_frame)
{
   video_views_target_t *t = &vk->views.member_targets[slot_idx];
   struct vk_image *img    = &vk->views.members[slot_idx];
   unsigned w              = (VIDEO_SCALE_W(dst->dims) + 63u) & ~63u;
   unsigned h              = (VIDEO_SCALE_H(dst->dims) + 63u) & ~63u;
   unsigned cap            = VIDEO_SCALE_MAX(dst->dims,
         VIDEO_SCALE_PACK(w, h));
   video_views_rect_t local;
   VkViewport vp;
   VkRect2D sci;
   const math_matrix_4x4 *mvp;
   bool replay             = !image && !new_frame
      && vulkan_filter_chain_replay_ready(fc);

   if (!vulkan_vv_target_ensure(vk, t, img, VIDEO_SCALE_MAX(t->dims, cap)))
   {
      if (!t->made)
         vk->views.member_images &= ~(1u << slot_idx);
      return false;
   }
   vk->views.member_images |= 1u << slot_idx;
   if (!vulkan_filter_chain_use_final_target(fc, vk->views.compose_pass))
      return false;

   local.pos  = 0;
   local.dims = dst->dims;
   vulkan_views_vp(&local, &vp);
   vulkan_views_sci(&local, &sci);
   mvp = vulkan_views_turn_mvp(vk, turn);
   if (!replay)
   {
      if (image)
         vulkan_views_image_passes(vk, fc, image_tex, &vp);
      else
         vulkan_filter_chain_build_offscreen_passes(fc, vk->cmd, &vp);
   }
   vulkan_views_begin(vk, img, local.dims, vk->views.compose_pass);
   vulkan_filter_chain_set_scissor(fc, &sci);
   if (replay)
      vulkan_filter_chain_build_viewport_pass_replay(fc, vk->cmd, &vp,
            mvp->data);
   else
      vulkan_filter_chain_build_viewport_pass(fc, vk->cmd, &vp, mvp->data);
   vulkan_filter_chain_set_scissor(fc, NULL);
   vulkan_views_end(vk, img);
   vulkan_filter_chain_use_final_target(fc, VK_NULL_HANDLE);
   return true;
}

static void vulkan_xr_draw_member(vk_t *vk, const video_views_rect_t *dst,
      unsigned turn, unsigned blend, float opacity, bool blank, bool image,
      bool image_argb, uintptr_t image_tex, int view, bool nearest,
      bool staged, unsigned slot_idx)
{
   struct vk_texture shaded, *tex;
   struct retro_video_view src;
   const math_matrix_4x4 *mvp = vulkan_views_turn_mvp(vk, staged ? 0 : turn);
   VkViewport vp;
   VkRect2D sci;
   float opts[4];

   if (staged)
   {
      vulkan_views_texture(&vk->views.members[slot_idx],
            vk->views.member_targets[slot_idx].dims,
            VK_FORMAT_R8G8B8A8_UNORM, &shaded);
      tex     = &shaded;
      nearest = true;
   }
   else if (blank)
   {
      tex = &vk->default_texture;
      nearest = true;
   }
   else if (image)
   {
      if (!image_tex)
         return;
      tex = (struct vk_texture*)image_tex;
   }
   else
   {
      if (view < 0)
         return;
      tex = &vk->swapchain[vk->views.last_index].view_images[view];
   }
   src.x            = 0;
   src.y            = 0;
   src.width        = VIDEO_SCALE_W(staged ? dst->dims : tex->dims);
   src.height       = VIDEO_SCALE_H(staged ? dst->dims : tex->dims);
   src.screen       = 0;
   src.eye          = 0;
   src.aspect_ratio = 0.0f;
   vulkan_views_vp(dst, &vp);
   vulkan_views_sci(dst, &sci);
   vk->tracker.pipeline = VK_NULL_HANDLE;
   opts[0] = opacity;
   opts[1] = (float)blend;
   opts[2] = blank ? -1.0f : (float)(image && image_argb);
   opts[3] = staged ? 0.0f : (float)!nearest;
   vulkan_views_draw_stock(vk, tex, &src, &vp, &sci, mvp,
         nearest ? vk->samplers.nearest : vk->samplers.linear,
         (vk->views.on_unorm || vk->views.compose_ready) ? opts : NULL);
}

/* Flatten slot s's stack (root, layers in z order, then any OVER insets)
 * into slot s's swapchain image per eye, using the UNORM canvas when the
 * slot's pass cannot blend directly. */
static VIDEO_NOINLINE bool vulkan_xr_draw_stack(vk_t *vk, unsigned s,
      vulkan_filter_chain_t **xr_chains, bool new_frame)
{
   unsigned l, i;
   video_views_rect_t root_dst, cut;
   vulkan_filter_chain_t *ic;
   const video_xr_quad_set_t *set = &vk->xr.set;
   const video_xr_slot_t *plan    = &set->slots[s];
   const unsigned *index          = vk->xr.slots[s].index;
   bool on_unorm                  = !(vk->views.compose_direct
         && vk->views.compose_ready
         && vk->xr.view_format == vk->context->swapchain_format);
   bool root_ok                   = video_xr_rect_px(&plan->rect, plan->dims,
         &root_dst);
   unsigned staged                = 0;
   uint8_t member_slot[RETRO_VIDEO_VIEWS_MAX];

   if (on_unorm && (!vk->views.compose_unorm_ready
            || !vulkan_views_stack_canvas(vk,
               VIDEO_SCALE_MAX(vk->views.stack_target.dims, plan->dims))))
      return false;

   memset(member_slot, 0, sizeof(member_slot));
   {
      unsigned next = 1;
      for (i = 0; i < set->num_insets; i++)
         if (     set->insets[i].slot == s && set->insets[i].layer
               && next < VIDEO_VIEWS_MAX_PLACEMENTS)
            member_slot[i] = (uint8_t)next++;
   }

   for (l = 0; l < plan->layers; l++)
   {
      VkClearValue clear;
      VkRenderPassBeginInfo rp;
      vulkan_filter_chain_t *root_fc = vulkan_xr_stack_chain(vk, s,
            plan->image, plan->blank, plan->image_tex, plan->view[l],
            xr_chains);

      /* Offscreen passes and shaded-member staging (outside render pass). */
      if (root_ok && root_fc)
      {
         bool again = l && (plan->image || plan->view[0] == plan->view[l]);
         if (!again)
         {
            if (vulkan_xr_stage_member(vk, root_fc, 0, &root_dst, plan->turn,
                     plan->image, plan->image_tex, new_frame))
               staged |= 1u;
            else
               staged &= ~1u;
         }
      }
      else
         staged &= ~1u;

      for (i = 0; i < set->num_insets; i++)
      {
         const video_xr_inset_t *in = &set->insets[i];
         if (in->slot != s || !video_xr_inset_px(in, plan->dims, &cut))
            continue;
         if (in->layer)
         {
            unsigned ms = member_slot[i];
            ic = vulkan_xr_stack_chain(vk, in->screen, in->image, in->blank,
                  in->image_tex, in->view[l], xr_chains);
            if (ic && ms)
            {
               bool again = l && (in->image || in->view[0] == in->view[l]);
               if (!again)
               {
                  if (vulkan_xr_stage_member(vk, ic, ms, &cut, in->turn,
                           in->image, in->image_tex, new_frame))
                     staged |= 1u << ms;
                  else
                     staged &= ~(1u << ms);
               }
            }
            else if (ms)
               staged &= ~(1u << ms);
         }
         else if (vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut) && ic
               && !(l && in->view[0] == in->view[l])
               && !(!in->image && !new_frame
                  && vulkan_filter_chain_replay_ready(ic)))
         {
            VkViewport ivp;
            vulkan_views_vp(&cut, &ivp);
            if (in->image)
               vulkan_views_image_passes(vk, ic, in->image_tex, &ivp);
            else
               vulkan_filter_chain_build_offscreen_passes(ic, vk->cmd, &ivp);
         }
      }

      /* Compose render pass. */
      if (on_unorm)
      {
         vulkan_views_begin_clear(vk, &vk->views.stack_canvas, plan->dims,
               vk->views.compose_pass, 1.0f);
         vk->views.on_unorm = true;
      }
      else
      {
         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd,
               vk->xr.slots[s].images[index[l]][l],
               VK_IMAGE_LAYOUT_UNDEFINED,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
         clear.color.float32[0] = 0.0f;
         clear.color.float32[1] = 0.0f;
         clear.color.float32[2] = 0.0f;
         clear.color.float32[3] = 1.0f;
         rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
         rp.pNext                    = NULL;
         rp.renderPass               = vk->xr.render_pass;
         rp.framebuffer              = vk->xr.slots[s].framebuffers[index[l]][l];
         rp.renderArea.offset.x      = 0;
         rp.renderArea.offset.y      = 0;
         rp.renderArea.extent.width  = VIDEO_SCALE_W(plan->dims);
         rp.renderArea.extent.height = VIDEO_SCALE_H(plan->dims);
         rp.clearValueCount          = 1;
         rp.pClearValues             = &clear;
         vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
         vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
         vk->tracker.pipeline = VK_NULL_HANDLE;
         vk->views.on_unorm   = false;
      }

      if (root_ok && !plan->blank)
         vulkan_xr_draw_member(vk, &root_dst, plan->turn,
               RETRO_VIDEO_SCREEN_BLEND_NONE, 1.0f, false, plan->image,
               false, plan->image_tex, plan->view[l],
               (vk->xr.nearest & (1u << s)) != 0, (staged & 1u) != 0, 0);

      for (i = 0; i < set->num_insets; i++)
      {
         const video_xr_inset_t *in = &set->insets[i];
         if (in->slot != s || !video_xr_inset_px(in, plan->dims, &cut))
            continue;
         if (in->layer)
         {
            unsigned ms = member_slot[i];
            vulkan_xr_draw_member(vk, &cut, in->turn, in->blend, in->opacity,
                  in->blank, in->image, in->image_argb, in->image_tex,
                  in->view[l], (vk->xr.nearest & (1u << in->screen)) != 0,
                  ms && ((staged & (1u << ms)) != 0), ms);
            continue;
         }
         if (!vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut))
            continue;
         vk->views.alpha = (in->alpha < 255) ? in->alpha : 0;
         if (!ic || in->image)
         {
            if (!in->image || in->blank)
               vulkan_views_fill(vk, &cut, &vk->xr.mvp, in->alpha);
            else if (in->image_tex)
               vulkan_views_draw_image(vk, in->screen, in->image_tex, &cut,
                     &cut, (vk->xr.nearest & (1u << in->screen)) != 0, ic);
            vk->views.alpha = 0;
            continue;
         }
         {
            VkViewport ivp;
            VkRect2D sci;
            vulkan_views_vp(&cut, &ivp);
            vulkan_views_sci(&cut, &sci);
            if (     vk->views.alpha
                  && (vk->xr.stock_insets & (1u << in->screen)))
            {
               struct retro_video_view v;
               struct vk_texture *src = &vk->swapchain[vk->views.last_index]
                  .view_images[in->view[l]];
               v.x            = 0;
               v.y            = 0;
               v.width        = VIDEO_SCALE_W(src->dims);
               v.height       = VIDEO_SCALE_H(src->dims);
               v.screen       = 0;
               v.eye          = 0;
               v.aspect_ratio = 0.0f;
               vk->tracker.pipeline = VK_NULL_HANDLE;
               vulkan_views_draw_stock(vk, src, &v, &ivp, &sci, &vk->xr.mvp,
                     (vk->xr.nearest & (1u << in->screen))
                     ? vk->samplers.nearest : vk->samplers.linear, NULL);
            }
            else
            {
               bool again = l && in->view[0] == in->view[l];
               if (on_unorm && !vulkan_filter_chain_use_final_target(ic,
                        vk->views.compose_pass))
               {
                  vk->views.alpha = 0;
                  continue;
               }
               vulkan_filter_chain_set_scissor(ic, &sci);
               if (!new_frame && vulkan_filter_chain_replay_ready(ic))
               {
                  if (again)
                     vulkan_filter_chain_build_viewport_pass_replay_again(ic,
                           vk->cmd, &ivp, vk->xr.mvp.data);
                  else
                     vulkan_filter_chain_build_viewport_pass_replay(ic,
                           vk->cmd, &ivp, vk->xr.mvp.data);
               }
               else if (again)
                  vulkan_filter_chain_build_viewport_pass_again(ic, vk->cmd,
                        &ivp, vk->xr.mvp.data);
               else
                  vulkan_filter_chain_build_viewport_pass(ic, vk->cmd, &ivp,
                        vk->xr.mvp.data);
               vulkan_filter_chain_set_scissor(ic, NULL);
               if (on_unorm)
                  vulkan_filter_chain_use_final_target(ic, VK_NULL_HANDLE);
            }
            vk->views.alpha = 0;
         }
      }

      if (on_unorm)
      {
         struct vk_texture tex;
         struct retro_video_view src;
         video_views_rect_t whole;
         VkViewport vp;
         VkRect2D sci;

         vk->views.on_unorm = false;
         vulkan_views_end(vk, &vk->views.stack_canvas);
         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd,
               vk->xr.slots[s].images[index[l]][l],
               VK_IMAGE_LAYOUT_UNDEFINED,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
         clear.color.float32[0] = 0.0f;
         clear.color.float32[1] = 0.0f;
         clear.color.float32[2] = 0.0f;
         clear.color.float32[3] = 0.0f;
         rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
         rp.pNext                    = NULL;
         rp.renderPass               = vk->xr.render_pass;
         rp.framebuffer              = vk->xr.slots[s].framebuffers[index[l]][l];
         rp.renderArea.offset.x      = 0;
         rp.renderArea.offset.y      = 0;
         rp.renderArea.extent.width  = VIDEO_SCALE_W(plan->dims);
         rp.renderArea.extent.height = VIDEO_SCALE_H(plan->dims);
         rp.clearValueCount          = 1;
         rp.pClearValues             = &clear;
         vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
         vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
         vk->tracker.pipeline = VK_NULL_HANDLE;
         whole.pos            = 0;
         whole.dims           = plan->dims;
         vulkan_views_vp(&whole, &vp);
         vulkan_views_sci(&whole, &sci);
         vulkan_views_texture(&vk->views.stack_canvas,
               vk->views.stack_target.dims, VK_FORMAT_R8G8B8A8_UNORM, &tex);
         src.x            = 0;
         src.y            = 0;
         src.width        = VIDEO_SCALE_W(plan->dims);
         src.height       = VIDEO_SCALE_H(plan->dims);
         src.screen       = 0;
         src.eye          = 0;
         src.aspect_ratio = 0.0f;
         vulkan_views_target_use(vk, vk->xr.view_format);
         vulkan_views_draw_stock(vk, &tex, &src, &vp, &sci, &vk->mvp_no_rot,
               vk->samplers.nearest, NULL);
         vulkan_views_target_use(vk, VK_FORMAT_UNDEFINED);
         vkCmdEndRenderPass(vk->cmd);
      }
      else
         vkCmdEndRenderPass(vk->cmd);

      /* End each chain once after the last eye layer that used it. */
      if (     root_ok && (staged & 1u) && root_fc && (new_frame || plan->image)
            && (   l + 1 >= plan->layers
                || (!plan->image && plan->view[l + 1] != plan->view[l])))
         vulkan_filter_chain_end_frame(root_fc, vk->cmd);
      for (i = 0; i < set->num_insets; i++)
      {
         const video_xr_inset_t *in = &set->insets[i];
         if (in->slot != s || !video_xr_inset_px(in, plan->dims, &cut))
            continue;
         if (in->layer)
         {
            unsigned ms = member_slot[i];
            if (!ms || !(staged & (1u << ms)))
               continue;
            ic = vulkan_xr_stack_chain(vk, in->screen, in->image, in->blank,
                  in->image_tex, in->view[l], xr_chains);
         }
         else
            ic = vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut) ? ic : NULL;
         if (     ic && (new_frame || in->image)
               && (   l + 1 >= plan->layers
                   || (!in->image && in->view[l + 1] != in->view[l])))
            vulkan_filter_chain_end_frame(ic, vk->cmd);
      }
   }

   vk->tracker.view     = VK_NULL_HANDLE;
   vk->tracker.sampler  = VK_NULL_HANDLE;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
   return true;
}

/* Slot s's layers, each through its view's headset chain or the whole
 * frame's, straight into the runtime's acquired images; a blank
 * screen's are only cleared, an image screen's drawn from its picture.
 * Then the slot's insets, each through its view's chain into its rect,
 * from its picture, or cleared there. A repeat - a screen
 * resized, made again, not yet shown or planned otherwise while no new
 * frame came - replays the last frame's final pass at the image's size,
 * so feedback and history stay where that frame left them. */
static void vulkan_xr_draw_screen(vk_t *vk, unsigned s,
      vulkan_filter_chain_t **xr_chains, vulkan_filter_chain_t *xr_frame,
      bool new_frame)
{
   unsigned l, i;
   VkViewport vp;
   video_views_rect_t cut, whole;
   vulkan_filter_chain_t *ic;
   const video_xr_quad_set_t *set = &vk->xr.set;
   VkClearValue clear;
   VkRenderPassBeginInfo rp;
   const video_xr_slot_t *plan = &vk->xr.set.slots[s];
   const unsigned *index       = vk->xr.slots[s].index;
   /* An image screen's slot is its screen's */
   vulkan_filter_chain_t *image_chain = (plan->image && !plan->blank
         && plan->image_tex && (vk->xr.chained & (1u << s)))
      ? (vulkan_filter_chain_t*)vk->xr.own.image[s] : NULL;

   if (plan->stack && vulkan_xr_draw_stack(vk, s, xr_chains, new_frame))
      return;

   /* Every layer is drawn again, so what the images held goes. The
    * runtime's acquire barrier ends at colour output, as a WSI one. */
   for (l = 0; l < plan->layers; l++)
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd,
            vk->xr.slots[s].images[index[l]][l],
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

   vp.x        = 0.0f;
   vp.y        = 0.0f;
   vp.width    = (float)VIDEO_SCALE_W(plan->dims);
   vp.height   = (float)VIDEO_SCALE_H(plan->dims);
   vp.minDepth = 0.0f;
   vp.maxDepth = 1.0f;
   whole.pos   = 0;
   whole.dims  = plan->dims;
   clear.color.float32[0] = 0.0f;
   clear.color.float32[1] = 0.0f;
   clear.color.float32[2] = 0.0f;
   clear.color.float32[3] = 0.0f;

   for (l = 0; l < plan->layers; l++)
   {
      vulkan_filter_chain_t *chain = (plan->blank || plan->image) ? NULL
         : ((plan->view[l] >= 0) ? xr_chains[plan->view[l]] : xr_frame);

      bool replay                  = false;

      if (chain && !new_frame)
         replay = vulkan_filter_chain_replay_ready(chain);
      if (chain && !replay)
         vulkan_filter_chain_build_offscreen_passes(chain, vk->cmd, &vp);
      /* A picture's chain runs each time it is drawn */
      if (image_chain && !l)
         vulkan_views_image_passes(vk, image_chain, plan->image_tex, &vp);
      /* A view in both layers runs its passes once. */
      for (i = 0; i < set->num_insets; i++)
      {
         VkViewport ivp;
         const video_xr_inset_t *in = &set->insets[i];
         if (     !vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut) || !ic
               || (l && in->view[0] == in->view[l])
               || (   !in->image && !new_frame
                   && vulkan_filter_chain_replay_ready(ic)))
            continue;
         vulkan_views_vp(&cut, &ivp);
         if (in->image)
            vulkan_views_image_passes(vk, ic, in->image_tex, &ivp);
         else
            vulkan_filter_chain_build_offscreen_passes(ic, vk->cmd, &ivp);
      }
      rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rp.pNext                    = NULL;
      rp.renderPass               = vk->xr.render_pass;
      rp.framebuffer              = vk->xr.slots[s].framebuffers[index[l]][l];
      rp.renderArea.offset.x      = 0;
      rp.renderArea.offset.y      = 0;
      rp.renderArea.extent.width  = VIDEO_SCALE_W(plan->dims);
      rp.renderArea.extent.height = VIDEO_SCALE_H(plan->dims);
      rp.clearValueCount          = 1;
      rp.pClearValues             = &clear;
      vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
      vk->tracker.pipeline = VK_NULL_HANDLE;
      vulkan_views_target_use(vk, vk->xr.view_format);
      if (replay)
         vulkan_filter_chain_build_viewport_pass_replay(chain, vk->cmd,
               &vp, vk->xr.mvp.data);
      else if (chain)
         vulkan_filter_chain_build_viewport_pass(chain, vk->cmd,
               &vp, vk->xr.mvp.data);
      else if (plan->image && !plan->blank && plan->image_tex)
         vulkan_views_draw_image(vk, s, plan->image_tex, &whole, &whole,
               (vk->xr.nearest & (1u << s)) != 0, image_chain);
      for (i = 0; i < set->num_insets; i++)
      {
         VkViewport ivp;
         const video_xr_inset_t *in = &set->insets[i];
         if (!vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut))
            continue;
         /* At its opacity, as VV_ALPHA sets it */
         vk->views.alpha = (in->alpha < 255) ? in->alpha : 0;
         if (!ic || in->image)
         {
            /* A picture not landed yet leaves the base, as in the
             * window; one through its chain draws solid. */
            if (!in->image || in->blank)
               vulkan_views_fill(vk, &cut, &vk->xr.mvp, in->alpha);
            else if (in->image_tex)
               vulkan_views_draw_image(vk, in->screen, in->image_tex, &cut,
                     &cut, (vk->xr.nearest & (1u << in->screen)) != 0, ic);
            vk->views.alpha = 0;
            continue;
         }
         /* The final pass is cut to its viewport. */
         vulkan_views_vp(&cut, &ivp);
         if (     vk->views.alpha
               && (vk->xr.stock_insets & (1u << in->screen))
               && (!vk->views.target || vk->views.stock_pipeline))
         {
            /* Its view's copy whole; a preset's stays solid through its
             * chain, as the window's do, and so does one where this
             * pass has no stock_rect */
            VkRect2D sci;
            struct retro_video_view v;
            struct vk_texture *src = &vk->swapchain[vk->views.last_index]
               .view_images[in->view[l]];
            v.x            = 0;
            v.y            = 0;
            v.width        = VIDEO_SCALE_W(src->dims);
            v.height       = VIDEO_SCALE_H(src->dims);
            v.screen       = 0;
            v.eye          = 0;
            v.aspect_ratio = 0.0f;
            vulkan_views_sci(&cut, &sci);
            vk->tracker.pipeline = VK_NULL_HANDLE;
            vulkan_views_draw_stock(vk, src, &v, &ivp, &sci, &vk->xr.mvp,
                  (vk->xr.nearest & (1u << in->screen))
                  ? vk->samplers.nearest : vk->samplers.linear, NULL);
         }
         else if (!new_frame && vulkan_filter_chain_replay_ready(ic))
         {
            if (l && set->insets[i].view[0] == set->insets[i].view[l])
               vulkan_filter_chain_build_viewport_pass_replay_again(ic,
                     vk->cmd, &ivp, vk->xr.mvp.data);
            else
               vulkan_filter_chain_build_viewport_pass_replay(ic, vk->cmd,
                     &ivp, vk->xr.mvp.data);
         }
         else if (l && set->insets[i].view[0] == set->insets[i].view[l])
            vulkan_filter_chain_build_viewport_pass_again(ic, vk->cmd,
                  &ivp, vk->xr.mvp.data);
         else
            vulkan_filter_chain_build_viewport_pass(ic, vk->cmd,
                  &ivp, vk->xr.mvp.data);
         vk->views.alpha = 0;
      }
      vulkan_views_target_use(vk, VK_FORMAT_UNDEFINED);
      vkCmdEndRenderPass(vk->cmd);
      if (chain && new_frame)
         vulkan_filter_chain_end_frame(chain, vk->cmd);
      if (image_chain && l + 1 >= plan->layers)
         vulkan_filter_chain_end_frame(image_chain, vk->cmd);
      /* After its last layer. */
      for (i = 0; i < set->num_insets; i++)
         if (     vulkan_xr_inset(vk, s, l, i, xr_chains, &ic, &cut) && ic
               && (new_frame || set->insets[i].image)
               && (   l + 1 >= plan->layers
                   || set->insets[i].view[l + 1] != set->insets[i].view[l]))
            vulkan_filter_chain_end_frame(ic, vk->cmd);
   }

   /* The chains bound descriptor sets and pipelines of their own. */
   vk->tracker.view     = VK_NULL_HANDLE;
   vk->tracker.sampler  = VK_NULL_HANDLE;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
}

/* The UI layer this frame drew, into slot s's image: drawn scaled
 * through the slot's view in the headset's format, the FP16 layer's
 * values converted on the way. */
static void vulkan_xr_copy_ui(vk_t *vk, unsigned s, unsigned ui_dims)
{
   VkClearValue clear;
   VkRenderPassBeginInfo rp;
   struct vk_texture tex;
   struct vk_draw_quad quad;
   struct video_viewport vp;
   unsigned index = vk->xr.slots[s].index[0];
   unsigned dims  = vk->xr.set.slots[s].dims;
   VkImage dst    = vk->xr.slots[s].images[index][0];

   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, dst,
         VK_IMAGE_LAYOUT_UNDEFINED,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   clear.color.float32[0] = 0.0f;
   clear.color.float32[1] = 0.0f;
   clear.color.float32[2] = 0.0f;
   clear.color.float32[3] = 0.0f;
   rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.pNext                    = NULL;
   rp.renderPass               = vk->xr.render_pass;
   rp.framebuffer              = vk->xr.slots[s].framebuffers[index][0];
   rp.renderArea.offset.x      = 0;
   rp.renderArea.offset.y      = 0;
   rp.renderArea.extent.width  = VIDEO_SCALE_W(dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(dims);
   rp.clearValueCount          = 1;
   rp.pClearValues             = &clear;
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->tracker.pipeline = VK_NULL_HANDLE;

   /* The scissor follows vk->vp. */
   vp                   = vk->vp;
   vk->vp.pos           = VIDEO_POS_PACK(0, 0);
   vk->vp.dims          = dims;
   vk->vk_vp.x          = 0.0f;
   vk->vk_vp.y          = 0.0f;
   vk->vk_vp.width      = (float)VIDEO_SCALE_W(dims);
   vk->vk_vp.height     = (float)VIDEO_SCALE_H(dims);
   vk->vk_vp.minDepth   = 0.0f;
   vk->vk_vp.maxDepth   = 1.0f;
   vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;
   vulkan_views_texture(&vk->views.ui, ui_dims, vk->views.ui_format,
         &tex);
   quad.texture  = &tex;
   quad.mvp      = &vk->mvp_no_rot;
   quad.pipeline = vulkan_views_target_premult(vk, vk->xr.view_format);
   quad.sampler  = vk->samplers.linear;
   quad.color    = RGBA16_WHITE;
   vulkan_draw_quad(vk, &quad);
   vkCmdEndRenderPass(vk->cmd);
   vk->vp = vp;
}

/* The tracked eyes into the projection slot, one image each, with no
 * chain: each from its image's top-left at its own size, shrunk if it
 * is larger; a blank screen's are only cleared. The views it reads
 * were copied out of this frame. */
static void vulkan_xr_draw_projection(vk_t *vk,
      const video_frame_info_t *video_info)
{
   unsigned e, w, h;
   bool ok;
   VkClearValue clear;
   struct video_viewport vp;
   const unsigned s                  = OPENXR_PROJECTION_SLOT;
   vulkan_openxr_t *xr               = vk->context->xr;
   unsigned dims                     = vulkan_openxr_eye_dims(xr);
   struct vk_per_frame *vf           = &vk->swapchain[vk->views.last_index];
   const video_views_map_t *map      = vk->views.map
      ? vk->views.map : &video_info->views;
   const struct retro_video_view *rv = &map->views[video_info->headset_eye[0]];
   unsigned reads                    = vulkan_xr_eye_views(video_info);

   vk->xr.slots[s].drawn = false;
   if ((vk->views.copied & reads) != reads)
      return;
   if (!dims || !vulkan_xr_slot_ensure(vk, s, dims, 2))
      return;
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   ok = vulkan_openxr_slot_acquire(xr, s, vk->xr.slots[s].index);
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
   if (!ok)
      return;

   w  = MIN(rv->width,  VIDEO_SCALE_W(dims));
   h  = MIN(rv->height, VIDEO_SCALE_H(dims));
   vp = vk->vp;
   clear.color.float32[0] = 0.0f;
   clear.color.float32[1] = 0.0f;
   clear.color.float32[2] = 0.0f;
   clear.color.float32[3] = 0.0f;
   for (e = 0; e < 2; e++)
   {
      VkRenderPassBeginInfo rp;
      struct vk_draw_quad quad;
      unsigned index = vk->xr.slots[s].index[e];
      unsigned screen =
         video_info->views.views[video_info->headset_eye[e]].screen;

      /* As vulkan_xr_draw_screen: the runtime's acquire barrier ends at
       * colour output, and what the image held goes. */
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd,
            vk->xr.slots[s].images[index][e],
            VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
      rp.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rp.pNext                    = NULL;
      rp.renderPass               = vk->xr.render_pass;
      rp.framebuffer              = vk->xr.slots[s].framebuffers[index][e];
      rp.renderArea.offset.x      = 0;
      rp.renderArea.offset.y      = 0;
      rp.renderArea.extent.width  = VIDEO_SCALE_W(dims);
      rp.renderArea.extent.height = VIDEO_SCALE_H(dims);
      rp.clearValueCount          = 1;
      rp.pClearValues             = &clear;
      vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      vk->tracker.pipeline = VK_NULL_HANDLE;

      /* The scissor follows vk->vp. */
      vk->vp.pos         = VIDEO_POS_PACK(0, 0);
      vk->vp.dims        = VIDEO_SCALE_PACK(w, h);
      vk->vk_vp.x        = 0.0f;
      vk->vk_vp.y        = 0.0f;
      vk->vk_vp.width    = (float)w;
      vk->vk_vp.height   = (float)h;
      vk->vk_vp.minDepth = 0.0f;
      vk->vk_vp.maxDepth = 1.0f;
      vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;

      if (!(video_info->views.blank & (1u << screen)))
      {
         /* Over the cleared image this writes the frame as it is, alpha
          * too, as an opaque draw would: a core's frame may carry any
          * alpha. alpha_premult is the one pipeline made for this pass. */
         quad.texture  = &vf->view_images[video_info->headset_eye[e]];
         quad.mvp      = &vk->mvp_no_rot;
         quad.pipeline = vulkan_views_target_premult(vk, vk->xr.view_format);
         quad.sampler  = (w == rv->width && h == rv->height)
            ? vk->samplers.nearest : vk->samplers.linear;
         quad.color    = RGBA16_WHITE;
         vulkan_draw_quad(vk, &quad);
      }
      vkCmdEndRenderPass(vk->cmd);
   }
   vk->vp                = vp;
   vk->xr.proj_dims      = VIDEO_SCALE_PACK(w, h);
   vk->xr.slots[s].drawn = true;
}

static uint32_t vulkan_xr_preset_gen(const vk_t *vk, unsigned screen,
      bool image, int view)
{
   if (image)
   {
      if (     screen < RETRO_VIDEO_SCREENS_MAX
            && (vk->xr.chained & (1u << screen)))
         return 0x08000000u
            | ((uint32_t)vk->xr.own.image_slot[screen] << 28)
            | ((uint32_t)vk->xr.own.image_gen[screen] & 0x07ffffffu);
      return 0;
   }
   if (view >= 0 && view < RETRO_VIDEO_VIEWS_MAX && vk->xr.own.own[view])
      return 0x08000000u
         | ((uint32_t)vk->xr.own.own_slot[view] << 28)
         | ((uint32_t)vk->xr.own.own_gen[view] & 0x07ffffffu);
   return 0;
}

/* Whether slot s's plan, its fields and its insets, is the one its last
 * image was drawn from */
static bool vulkan_xr_same(const vk_t *vk, unsigned s)
{
   unsigned i;
   unsigned n                     = 0;
   unsigned screens               = 1u << s;
   const video_xr_quad_set_t *set = &vk->xr.set;
   const video_xr_slot_t *slot    = &set->slots[s];
   if (     vk->xr.slots[s].main_chain != vk->filter_chain
         || memcmp(slot, &vk->xr.slots[s].plan, sizeof(*slot)))
      return false;
   if (s < RETRO_VIDEO_SCREENS_MAX)
   {
      uint32_t g0 = vulkan_xr_preset_gen(vk, s, slot->image, slot->view[0]);
      uint32_t g1 = (slot->layers == 2 && !slot->image
            && slot->view[1] != slot->view[0])
         ? vulkan_xr_preset_gen(vk, s, false, slot->view[1]) : 0;
      if (     g0 != vk->xr.slots[s].preset_gen[s][0]
            || g1 != vk->xr.slots[s].preset_gen[s][1])
         return false;
   }
   for (i = 0; i < set->num_insets; i++)
      if (set->insets[i].slot == s)
      {
         const video_xr_inset_t *in = &set->insets[i];
         if (     n >= vk->xr.slots[s].num_insets
               || memcmp(in, &vk->xr.slots[s].insets[n], sizeof(*in)))
            return false;
         if (in->screen < RETRO_VIDEO_SCREENS_MAX)
         {
            uint32_t g0 = vulkan_xr_preset_gen(vk, in->screen, in->image,
                  in->view[0]);
            uint32_t g1 = (slot->layers == 2 && !in->image
                  && in->view[1] != in->view[0])
               ? vulkan_xr_preset_gen(vk, in->screen, false, in->view[1]) : 0;
            if (     g0 != vk->xr.slots[s].preset_gen[in->screen][0]
                  || g1 != vk->xr.slots[s].preset_gen[in->screen][1])
               return false;
         }
         screens |= 1u << in->screen;
         n++;
      }
   /* Nor drawn otherwise: a Filter or Shader changed over a pause */
   return n == vk->xr.slots[s].num_insets
      && !((vk->xr.stock_insets ^ vk->xr.slots[s].stock) & screens)
      && !((vk->xr.nearest ^ vk->xr.slots[s].nearest) & screens);
}

static void vulkan_xr_keep(vk_t *vk, unsigned s)
{
   unsigned i;
   const video_xr_quad_set_t *set = &vk->xr.set;
   const video_xr_slot_t *slot    = &set->slots[s];
   memcpy(&vk->xr.slots[s].plan, slot, sizeof(*slot));
   vk->xr.slots[s].stock      = vk->xr.stock_insets;
   vk->xr.slots[s].nearest    = vk->xr.nearest;
   vk->xr.slots[s].main_chain = vk->filter_chain;
   memset(vk->xr.slots[s].preset_gen, 0, sizeof(vk->xr.slots[s].preset_gen));
   if (s < RETRO_VIDEO_SCREENS_MAX)
   {
      vk->xr.slots[s].preset_gen[s][0] = vulkan_xr_preset_gen(vk, s,
            slot->image, slot->view[0]);
      if (slot->layers == 2 && !slot->image && slot->view[1] != slot->view[0])
         vk->xr.slots[s].preset_gen[s][1] = vulkan_xr_preset_gen(vk, s,
               false, slot->view[1]);
   }
   vk->xr.slots[s].num_insets = 0;
   for (i = 0; i < set->num_insets; i++)
      if (set->insets[i].slot == s)
      {
         const video_xr_inset_t *in = &set->insets[i];
         memcpy(&vk->xr.slots[s].insets[vk->xr.slots[s].num_insets++],
               in, sizeof(*in));
         if (in->screen < RETRO_VIDEO_SCREENS_MAX)
         {
            vk->xr.slots[s].preset_gen[in->screen][0] = vulkan_xr_preset_gen(
                  vk, in->screen, in->image, in->view[0]);
            if (     slot->layers == 2 && !in->image
                  && in->view[1] != in->view[0])
               vk->xr.slots[s].preset_gen[in->screen][1] =
                  vulkan_xr_preset_gen(vk, in->screen, false, in->view[1]);
         }
      }
}

/* Draws this frame into the headset's slots, outside any render pass:
 * screens when a core frame arrived or their plan changed, the UI when
 * this frame drew any.
 * xr_shrink, if set, draws a whole frame larger than its image; eyes:
 * the map's tracked eyes go to the projection. */
static void vulkan_xr_draw(vk_t *vk, const video_frame_info_t *video_info,
      bool new_frame, bool map, bool eyes, vulkan_filter_chain_t **xr_chains,
      vulkan_filter_chain_t *xr_frame, vulkan_filter_chain_t *xr_shrink,
      unsigned frame_dims, unsigned src_dims, unsigned ui_dims,
      bool window_drawn)
{
   unsigned s, q;
   unsigned omit = 0;
   vulkan_openxr_t *xr = vk->context->xr;

   /* Saved and cleared: the window's bits would make the headset's
    * first final pass an "again" */
   unsigned image_drawn = vk->views.image_drawn;

   if (window_drawn)
      vk->xr.ui_dims = ui_dims;
   /* Screens with a chain of their own draw stock until it is ready */
   vk->xr.stock_insets = map ? (vulkan_xr_stock_screens(vk, video_info)
         | ((video_info->views.own | video_info->views.image)
            & ~vk->xr.chained))
      : (vulkan_xr_stock(vk, video_info) ? ~0u : 0);
   vk->views.image_drawn = 0;
   /* The whole frame's filter is no screen's */
   vk->xr.nearest      = map ? video_info->views.nearest : 0;
   vulkan_xr_plan(vk, video_info, map, eyes, frame_dims, src_dims,
         vk->xr.ui_dims);
   if (     xr_shrink
         && video_xr_shrinks(vk->xr.set.slots[0].dims, src_dims,
            vk->rotation_raw))
      xr_frame = xr_shrink;
   for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
   {
      bool ok, same, again;
      vk->xr.slots[s].drawn = false;
      /* Until this frame is in its image. */
      if (new_frame && s != VIDEO_XR_MENU_SLOT)
         vk->xr.slots[s].stale = 1;
      /* A menu that comes back must not show the last one's image. */
      if (     s == VIDEO_XR_MENU_SLOT && !vk->xr.set.slots[s].dims
            && vk->xr.slots[s].num_images)
      {
         vulkan_openxr_slot_forget(xr, s);
         vk->xr.slots[s].released = false;
      }
      if (!vk->xr.set.slots[s].dims)
         continue;
      if (!vulkan_xr_slot_ensure(vk, s, vk->xr.set.slots[s].dims,
               vk->xr.set.slots[s].layers))
      {
         /* A slot the runtime left with no swapchain has nothing to
          * show; one still holding its last size keeps the quad. */
         if (!vk->xr.slots[s].num_images)
            omit |= 1u << s;
         continue;
      }
      same = s != VIDEO_XR_MENU_SLOT && vulkan_xr_same(vk, s);
      /* A swapchain made again for a new size is not released, and a
       * plan that changed is drawn again. */
      if (     !new_frame && vk->xr.slots[s].released && same
            && !vk->xr.slots[s].stale)
         continue;
      if (s == VIDEO_XR_MENU_SLOT && !window_drawn)
         continue;
      /* A screen that comes back on a repeat shows the frame that
       * brought it back, whenever the runtime frees its image. */
      again = !new_frame && vk->xr.slots[s].stale;
      if (again && vk->xr.slots[s].stale == 1)
      {
         vk->xr.slots[s].stale       = 2;
         vk->xr.slots[s].stale_frame = vk->media_shader_frame;
      }
#ifdef HAVE_THREADS
      slock_lock(vk->context->queue_lock);
#endif
      ok = vulkan_openxr_slot_acquire(xr, s, vk->xr.slots[s].index);
#ifdef HAVE_THREADS
      slock_unlock(vk->context->queue_lock);
#endif
      /* The quad stays: the headset shows the slot's last image, or
       * the swapchains a resize keeps until these have one. */
      if (!ok)
         continue;
      /* The menu slot has no view: -1 would draw the whole frame. */
      if (s == VIDEO_XR_MENU_SLOT)
         vulkan_xr_copy_ui(vk, s, ui_dims);
      else
      {
         /* The frames its image missed left its chains where an older
          * one had them: they run again, from the frame kept. */
         if (again)
            vulkan_xr_chains_frame(xr_chains, xr_frame,
                  vk->xr.slots[s].stale_frame);
         vulkan_xr_draw_screen(vk, s, xr_chains, xr_frame,
               new_frame || again);
         if (again)
            vulkan_xr_chains_frame(xr_chains, xr_frame,
                  vk->media_shader_frame);
         vk->xr.slots[s].stale = 0;
         /* Copied only when it changes: a frame costs the compare */
         if (!same)
            vulkan_xr_keep(vk, s);
      }
      vk->xr.slots[s].drawn = true;
   }
   for (s = 0, q = 0; q < vk->xr.set.num_quads; q++)
      if (!(omit & (1u << vk->xr.set.quads[q].slot)))
         vk->xr.set.quads[s++] = vk->xr.set.quads[q];
   vk->xr.set.num_quads = s;
   /* A repeat draws the eyes only for a projection not shown yet. */
   if (eyes && (new_frame || !vk->xr.proj_shown))
      vulkan_xr_draw_projection(vk, video_info);
   vk->views.image_drawn = image_drawn;
}

/* After the frame's submit, holding the queue lock: the runtime reads
 * an image once the work that drew it has run. */
static void vulkan_xr_release(vk_t *vk)
{
   unsigned s;
   for (s = 0; s < OPENXR_MAX_SLOTS; s++)
   {
      if (!vk->xr.slots[s].drawn)
         continue;
      vulkan_openxr_slot_release(vk->context->xr, s);
      vk->xr.slots[s].drawn    = false;
      vk->xr.slots[s].released = true;
   }
}

/* A recenter request since the last frame, and where the screens are
 * kept, go to the headset's frame. */
static void vulkan_xr_recenter(vk_t *vk, const video_frame_info_t *video_info)
{
   if (!vk->context->xr)
      return;
   if (     vk->xr.recenter_seen
         && vk->xr.recenter != video_info->headset_recenter)
      vulkan_openxr_request_recenter(vk->context->xr);
   vk->xr.recenter      = video_info->headset_recenter;
   vk->xr.recenter_seen = true;
   vulkan_openxr_set_placement(vk->context->xr,
         video_info->headset_placement);
}

/* Whether the headset shows this frame: a session it can see, its
 * pixel density measured, no HDR10 source, and a format to draw in. */
static bool vulkan_xr_ready(vk_t *vk)
{
   vulkan_openxr_t *xr = vk->context->xr;
   if (     !xr
         || !vulkan_openxr_should_draw(xr)
         || vulkan_openxr_pixels_per_radian(xr) <= 0.0f)
      return false;
   if (!vulkan_views_allowed(vk))
   {
      if (!vk->xr.hdr_warned)
         RARCH_WARN("[OpenXR] The headset shows nothing of an HDR10 source.\n");
      vk->xr.hdr_warned = true;
      /* Nothing, rather than its last frame. */
      if (vk->xr.set.num_quads || vk->xr.proj_shown)
      {
         memset(&vk->xr.set, 0, sizeof(vk->xr.set));
         vulkan_openxr_publish(xr, &vk->xr.set);
         vulkan_openxr_clear_projection(xr);
         vk->xr.proj_shown = false;
      }
      return false;
   }
   return vulkan_xr_pick_format(vk);
}

/* While the headset paces the core, the window presents without
 * waiting, and each core frame waits for the headset instead. */
static void vulkan_xr_pace_setup(vk_t *vk,
      const video_frame_info_t *video_info)
{
   vulkan_openxr_t *xr = vk->context->xr;
   bool paced          = xr && video_info->headset_interval;
   if (xr)
   {
      vulkan_openxr_set_pacing(xr, video_info->headset_interval);
      vulkan_openxr_request_rate(xr, video_info->headset_request_hz);
   }
   if (paced == vk->xr.paced)
      return;
   vk->xr.paced = paced;
   if (vk->ctx_driver->swap_interval)
      vk->ctx_driver->swap_interval(vk->ctx_data,
            paced ? 0 : vk->xr.window_interval);
   if (xr && vulkan_openxr_inline(xr))
      RARCH_LOG("[Vulkan] Headset pacing %s.\n", paced ? "on" : "off");
   else
      RARCH_LOG("[Vulkan] Headset pacing %s.\n", paced
            ? "on: the window presents without waiting" : "off");
}
#endif

static const void *vulkan_movie_prepare(vk_t *vk, const void *frame)
{
   if (!vk->movie_texture)
      return frame;
   if (frame && frame != RETRO_HW_FRAME_BUFFER_VALID)
   {
      vulkan_import_movie_frame(vk, NULL);
      return frame;
   }
   return NULL;
}

static void vulkan_movie_input(const struct vk_texture *texture,
      struct vulkan_filter_chain_texture *input)
{
   texture = vulkan_media_sample_texture((struct vk_texture*)texture);
   input->image       = texture->image;
   input->view        = texture->view;
   input->layout      = texture->layout;
   input->dims        = texture->dims;
   input->padded_dims = 0;
   input->origin      = 0;
   input->format      = texture->format;
}

#ifdef HAVE_MENU
static void vulkan_menu_upload(vk_t *vk, unsigned frame_index)
{
   if (vk->flags & VK_FLAG_MENU_ENABLE)
   {
       if (   vk->menu.textures[vk->menu.last_index].image  != VK_NULL_HANDLE
           || vk->menu.textures[vk->menu.last_index].buffer != VK_NULL_HANDLE
           || vk->menu.textures_optimal[vk->menu.last_index].image != VK_NULL_HANDLE)
       {
           struct vk_texture *optimal = &vk->menu.textures_optimal[vk->menu.last_index];
           struct vk_texture *texture = &vk->menu.textures[vk->menu.last_index];

           if (optimal->memory != VK_NULL_HANDLE)
           {
               if (vk->menu.dirty[vk->menu.last_index])
               {
                  struct vk_texture *dynamic = optimal;
                  struct vk_texture *staging = texture;
                  if (vk->menu.upload)
                     staging = &vk->menu.upload_tex;
                  vulkan_copy_staging_to_dynamic(vk, vk->cmd,
                        dynamic, staging, 0, 0);
                  if (vk->menu.upload)
                  {
                     vk->frame_mem[vk->menu.upload - 1].index = (int)frame_index;
                     vk->menu.upload = 0;
                  }
                  vk->menu.dirty[vk->menu.last_index] = false;
               }
           }
       }
   }
}
#endif

#ifdef HAVE_RECORD_VULKAN
static bool vulkan_record_native(vk_t *vk, const video_frame_info_t *info,
      const struct vk_image *backbuffer)
{
   vulkan_encode_capture_source_t source;
   unsigned mode = 0;
   if (info->recording_pyrowave || !info->recording_gpu || !info->recording_gpu_capture || info->frame_repeat
         || !backbuffer->image || !backbuffer->view || !vk->cmd
         || !(vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         || (vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK)
         || (vk->flags & VK_FLAG_OPEN_XR))
      return false;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      mode = vk->context->flags & VK_CTX_FLAG_HDR_SCRGB ? 2 : 1;
#endif
   /* The recorder samples the image: with none to offer it fails,
    * rather than record nothing */
   if (vk->context->flags & VK_CTX_FLAG_SWAPCHAIN_UNSAMPLED)
      return record_vulkan_gpu_capture(info->recording_gpu, vk->cmd, NULL,
            info->recording_gpu_timestamp, vk->vp.dims, mode);
   memset(&source, 0, sizeof(source));
   source.image = backbuffer->image;
   source.view = backbuffer->view;
   source.format = vk->context->swapchain_format;
   source.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   source.stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
   source.access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
   source.width = VIDEO_SCALE_W(vk->vp.full_dims);
   source.height = VIDEO_SCALE_H(vk->vp.full_dims);
   source.crop_x = (unsigned)VIDEO_POS_X(vk->vp.pos);
   source.crop_y = (unsigned)VIDEO_POS_Y(vk->vp.pos);
   source.valid_width = VIDEO_SCALE_W(vk->vp.dims);
   source.valid_height = VIDEO_SCALE_H(vk->vp.dims);
   source.limited_range = true;
   source.output_mode = mode;
   return record_vulkan_gpu_capture(info->recording_gpu, vk->cmd, &source,
         info->recording_gpu_timestamp, vk->vp.dims, mode);
}
#endif

#if defined(ANDROID) && defined(HAVE_RECORD_MEDIACODEC)
static record_android_capture_renderer_t *vulkan_record_gpu(vk_t *vk,
      const video_frame_info_t *info, const struct vk_image *backbuffer)
{
   record_android_capture_source_t source;
   record_android_capture_renderer_t *recording
         = (record_android_capture_renderer_t *)info->recording_gpu;
   unsigned mode = 0;
   bool menu = recording && (recording->flags & RECORD_ANDROID_CAPTURE_MENU);
   if (!recording || !recording->context || !recording->record
         || !recording->release || !recording->submitted
         || !info->recording_gpu_capture
         || (info->frame_repeat && !(recording->flags & RECORD_ANDROID_CAPTURE_MENU))
         || !backbuffer->image || !vk->cmd
         || !(vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         || !(vk->android_device_support & VK_CTX_FLAG_ANDROID_IMAGES)
         || (vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK)
         || (vk->flags & VK_FLAG_OPEN_XR) || (!menu && (VIDEO_POS_X(vk->vp.pos) < 0
               || VIDEO_POS_Y(vk->vp.pos) < 0))
         || !VIDEO_SCALE_W(menu ? vk->vp.full_dims : vk->vp.dims)
         || !VIDEO_SCALE_H(menu ? vk->vp.full_dims : vk->vp.dims))
      return NULL;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      mode = vk->context->flags & VK_CTX_FLAG_HDR_SCRGB ? 2 : 1;
#endif
   memset(&source, 0, sizeof(source));
   source.image = backbuffer->image;
   source.owner = recording->context;
   source.release = recording->release;
   source.format = vk->context->swapchain_format;
   source.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   source.width = VIDEO_SCALE_W(vk->vp.full_dims);
   source.height = VIDEO_SCALE_H(vk->vp.full_dims);
   source.x = menu ? 0 : (unsigned)VIDEO_POS_X(vk->vp.pos);
   source.y = menu ? 0 : (unsigned)VIDEO_POS_Y(vk->vp.pos);
   return recording->record(recording->context, &source, vk->cmd,
                info->recording_gpu_timestamp, menu ? vk->vp.full_dims : vk->vp.dims, mode)
               == 1
         ? recording
         : NULL;
}

static void vulkan_record_service(const video_frame_info_t *info)
{
   record_android_capture_renderer_t *recording
         = (record_android_capture_renderer_t *)info->recording_gpu;
   if (recording && recording->context && recording->service)
      recording->service(recording->context);
}

static VkResult vulkan_record_submit(vk_t *vk, const VkSubmitInfo *submit,
      unsigned frame_index, record_android_capture_renderer_t *recording)
{
   VkResult result = vkQueueSubmit(vk->context->queue, 1, submit,
         vk->context->swapchain_fences[frame_index]);
   vk->context->swapchain_fences_signalled[frame_index] = result == VK_SUCCESS;
   if (recording)
      recording->submitted(recording->context, result);
   vulkan_check_device_lost(vk, result);
   return result;
}
#endif

#if defined(HAVE_MENU)
/* The menu, and the texture of a menu driver that draws into one, in a
 * target laid out at @dims */
static void vulkan_draw_menu(vk_t *vk, video_frame_info_t *video_info,
      bool menu_is_alive, unsigned dims)
{
   menu_driver_frame(menu_is_alive, video_info);

   if (vk->menu.textures[vk->menu.last_index].image  != VK_NULL_HANDLE ||
       vk->menu.textures[vk->menu.last_index].buffer != VK_NULL_HANDLE
     || vk->menu.textures_optimal[vk->menu.last_index].image != VK_NULL_HANDLE)
   {
      struct vk_draw_quad quad;
      struct vk_texture *optimal = &vk->menu.textures_optimal[vk->menu.last_index];
      bool menu_linear_filter    = video_info->menu_linear_filter;

      vulkan_set_viewport(vk, dims, ((vk->flags &
               VK_FLAG_MENU_FULLSCREEN) > 0), false);

#ifdef VULKAN_HDR_SWAPCHAIN
      quad.pipeline              = (vk->flags & VK_FLAG_SDR_PIPELINE)
         ? vk->pipelines.alpha_blend_sdr
         : vk->pipelines.alpha_blend;
#else
      quad.pipeline              = vk->pipelines.alpha_blend;
#endif
      quad.texture               = &vk->menu.textures[vk->menu.last_index];

      if (optimal->memory != VK_NULL_HANDLE)
         quad.texture = optimal;

      if (menu_linear_filter)
         quad.sampler = (optimal->flags & VK_TEX_FLAG_MIPMAP)
            ? vk->samplers.mipmap_linear : vk->samplers.linear;
      else
         quad.sampler = (optimal->flags & VK_TEX_FLAG_MIPMAP)
            ? vk->samplers.mipmap_nearest : vk->samplers.nearest;

      quad.mvp        = &vk->mvp_menu;
      quad.color      = rgba16_white(vk->menu.alpha);
      vulkan_draw_quad(vk, &quad);
   }
}
#endif

/* @slot's view of the top level of the core's mipmapped image, for the
 * views to read in place as they would a copy of that level; made each
 * frame, as the core's image may be gone once the frame is done. False
 * when it can't be, and the views are copied. */
static bool vulkan_hw_level_view(vk_t *vk, struct vk_per_frame *slot)
{
   VkImageViewCreateInfo info = vk->hw.image->create_info;
   /* Chained structures the core's call pointed to are not ours */
   if (info.pNext || info.subresourceRange.levelCount == 1)
      return false;
   if (slot->hw_level_view != VK_NULL_HANDLE)
      return true;
   info.viewType                    = VK_IMAGE_VIEW_TYPE_2D;
   info.subresourceRange.levelCount = 1;
   info.subresourceRange.layerCount = 1;
   return vkCreateImageView(vk->context->device, &info, NULL,
         &slot->hw_level_view) == VK_SUCCESS;
}

#ifdef HAVE_RECORD_PYROWAVE_VULKAN
int video_vulkan_pyrowave_quiesce(void *renderer, VkFence marker, bool *submitted)
{
   vk_t *vk = (vk_t*)renderer;
   VkResult result;
   unsigned i;
   if (!vk || !vk->context || !marker || !submitted) return -1;
   vk->pyrowave_quiescing = true;
   if (!*submitted)
   {
      /* Order retirement after the queued decode and display work. */
      vulkan_lock_queue(vk);
      result = vulkan_queue_signal_fence(vk->context->queue, marker);
      vulkan_unlock_queue(vk);
      if (result == VK_ERROR_DEVICE_LOST) vulkan_check_device_lost(vk, result);
      if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY) return 0;
      if (result != VK_SUCCESS && result != VK_ERROR_DEVICE_LOST) return -1;
      *submitted = true;
   }
   result = vkGetFenceStatus(vk->context->device, marker);
   if (result == VK_NOT_READY) return 0;
   if (result == VK_ERROR_DEVICE_LOST) vulkan_check_device_lost(vk, result);
   else if (result != VK_SUCCESS) return -1;
   for (i = 0; i < vk->num_frame_resources; i++)
      if (vk->swapchain[i].cmd)
      {
         result = vkResetCommandBuffer(vk->swapchain[i].cmd, 0);
         if (result == VK_ERROR_DEVICE_LOST) vulkan_check_device_lost(vk, result);
         else if (result != VK_SUCCESS) return -1;
      }
   vk->cmd = VK_NULL_HANDLE;
   return 1;
}

void video_vulkan_pyrowave_resume(void *renderer)
{
   vk_t *vk = (vk_t*)renderer;
   if (vk) vk->pyrowave_quiescing = (vk->flags & VK_FLAG_DEVICE_LOST_REPORTED) != 0;
}

static void vulkan_pyrowave_submitted(vk_t *vk, const video_frame_info_t *info,
      VkFence fence, VkResult result, bool discarded)
{
   if (info->recording_pyrowave_receive)
   {
      if (result != VK_SUCCESS && !discarded) vk->pyrowave_quiescing = true;
      record_pyrowave_receiver_vulkan_submitted(info->recording_gpu, fence, result, discarded);
   }
   else if (discarded)
      record_pyrowave_vulkan_unsubmitted(info->recording_gpu, fence);
   else
   {
      if (result != VK_SUCCESS && !discarded) vk->pyrowave_quiescing = true;
      record_pyrowave_vulkan_submitted(info->recording_gpu, fence, result);
   }
}

static void vulkan_pyrowave_unsubmitted(vk_t *vk,
      const video_frame_info_t *info, VkFence fence, VkResult result)
{
   if (!info->recording_pyrowave) return;
   /* Device loss cannot prove that other submissions stopped using loans. */
   if (result != VK_ERROR_DEVICE_LOST
         && vkResetCommandBuffer(vk->cmd, 0) == VK_SUCCESS)
      vulkan_pyrowave_submitted(vk, info, fence, result, true);
   else
      vulkan_pyrowave_submitted(vk, info, fence, VK_ERROR_DEVICE_LOST, false);
   vk->cmd = VK_NULL_HANDLE;
}
#endif

#ifdef HAVE_MENU
static void vulkan_game_preview(void *data, void *chain,
      unsigned video_dims, unsigned pos, unsigned dims)
{
   vk_t *vk = (vk_t*)data;
   VkViewport vp = vk->video_vp;
   vp.x      = (float)VIDEO_POS_X(pos);
   vp.y      = (float)VIDEO_POS_Y(pos);
   (void)video_dims;
   vp.width  = (float)VIDEO_SCALE_W(dims);
   vp.height = (float)VIDEO_SCALE_H(dims);
   vulkan_filter_chain_build_viewport_pass_again((vulkan_filter_chain_t*)chain,
         vk->cmd, &vp, vk->mvp.data);
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
}
#endif

static bool vulkan_frame(void *data, const void *frame,
      unsigned dims,
      uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   int j, k;
   VkSubmitInfo submit_info;
#ifdef HAVE_TEMPORAL_UPSCALER
   VkCommandBuffer frontend_cmds[2];
   unsigned frontend_count;
#endif
   VkClearValue clear_color;
   VkRenderPassBeginInfo rp_info;
   VkCommandBufferBeginInfo begin_info;
#ifdef HAVE_RECORD_VULKAN
   bool native_recording = false;
#endif
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
   VkFence pyrowave_fence = VK_NULL_HANDLE;
   record_pyrowave_vulkan_image_t pyrowave_image;
   unsigned pyrowave_dims = 0;
   bool pyrowave_ready = false;
#endif
#if defined(ANDROID) && defined(HAVE_RECORD_MEDIACODEC)
   record_android_capture_renderer_t *recording = NULL;
   VkResult recording_result;
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   VkResult android_queue_result;
#endif
   retro_perf_tick_t c_lock                      = 0;
   vk_t *vk                                      = (vk_t*)data;
   vulkan_filter_chain_t *filter_chain           = NULL;
   bool waits_for_semaphores                     = false;
   unsigned width                                = VIDEO_SCALE_W(video_info->dims);
   unsigned height                               = VIDEO_SCALE_H(video_info->dims);
   bool statistics_show                          = video_info->statistics_show;
   const char *stat_text                         = video_info->stat_text;
   unsigned black_frame_insertion                = video_info->black_frame_insertion;
   int bfi_light_frames;
   unsigned n;
   bool input_driver_nonblock_state              = video_info->input_driver_nonblock_state;
   bool runloop_is_slowmotion                    = video_info->runloop_is_slowmotion;
   bool runloop_is_paused                        = video_info->runloop_is_paused;
   struct font_params *osd_params                = (struct font_params*)
      &video_info->osd_stat_params;
#ifdef HAVE_MENU
   bool menu_is_alive                            = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active                           = video_info->widgets_active;
#endif
   unsigned frame_index;
   unsigned swapchain_index;
   unsigned frame_mem_x                          = 0;
   unsigned frame_mem_y                          = 0;
   int frame_mem                                 = -1;
#ifdef HAVE_OVERLAY
   bool overlay_behind_menu                      = video_info->overlay_behind_menu;
#endif
   bool message_visible;
#ifdef HAVE_GFX_WIDGETS
   bool widgets_visible           = video_info->widgets_visible;
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
   bool end_pass;
   bool end_main_pass;
#endif
   struct vk_per_frame *chain;
   struct vk_image *backbuffer;
   struct vk_descriptor_manager *manager;
   struct vk_buffer_chain *buff_chain_vbo;
   struct vk_buffer_chain *buff_chain_ubo;
   unsigned nested                               =
      (vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK) ? 1 : 0;
   VkSemaphore *wait_sems                        = vk->submit_scratch[nested].wait_sems;
   VkSemaphore *signal_semaphores                = vk->submit_scratch[nested].signal_sems;
   VkPipelineStageFlags *wait_stages             = vk->submit_scratch[nested].wait_stages;
   vulkan_filter_chain_t **view_chains           = vk->views.view_chains[nested];
   video_views_rect_t *view_rects                = vk->views.view_rects[nested];
   vulkan_filter_chain_t **image_chains          =
      vk->views.image_chains[nested];
   video_views_rect_t *image_rects               =
      vk->views.image_rects[nested];
   video_views_picks_t *view_picks               = &vk->views.picks[nested];
   vulkan_filter_chain_t **setup_chains          =
      vk->views.setup_chains[nested];
   int *setup_views                              =
      vk->views.setup_views[nested];
   unsigned num_setup_chains, num_setup, c;
   /* The views copied out of the frame. */
   unsigned copy_views                           = 0;
   /* The frontend frame span, or a borrow of this slot's staging
    * texture until the deferred upload below. */
   struct vk_texture *views_buf                  = &vk->views.deferred_src[nested];
   unsigned views_buf_x                          = 0;
   unsigned views_buf_y                          = 0;
   bool views_pending                            = false;
   bool views_written                            = false;
   /* The frame's texture, when stock views draw straight from it. */
   struct vk_texture *views_direct_tex           = NULL;
   const video_views_map_t *views_map            = &video_info->views;
   /* Views drawn straight from it; the main window's views; views
    * through their chains */
   unsigned views_direct                         = 0;
   unsigned views_shown                          = 0;
   unsigned views_chained                        = 0;
   /* Views whose screens have a place, which keep their own chains */
   unsigned views_placed                         = 0;
   unsigned views_images_placed                  = 0;
   /* Image screens drawn through a chain in the main window, and there
    * or in a screen window; placed ones wanting a chain */
   unsigned views_imaged                         = 0;
   unsigned views_images_chained                 = 0;
   unsigned views_images_wanted                  = 0;
   /* What the main window's views are picked and drawn into */
   unsigned views_dims                           = 0;
   bool views_all_areas                          = false;
   bool views_direct_ok                          = false;
   bool views_stock                              = false;
   unsigned views_borrowed                       = 0;
   bool views_in_place                           = false;
   /* Views drawn from copies */
   bool views_copy                               = false;
   bool views_held                               = false;
   bool views                                    = false;
   bool views_blend                              = false;
   bool views_stack                              = false;
   bool views_unorm                              = false;
   bool views_per_eye                            = false;
   bool views_ui                                 = false;
   bool views_ui_menu                            = false;
   unsigned ui_layer_dims                        = 0;
   /* The menu and the notifications are drawn in the main window */
   bool menu_here                                = true;
   bool notes_here                               = true;
#ifdef HAVE_OVERLAY
   bool overlay_here                             = true;
#endif
#ifdef HAVE_OPENXR
   vulkan_filter_chain_t *xr_chains[RETRO_VIDEO_VIEWS_MAX];
   vulkan_filter_chain_t *xr_frame               = NULL;
   vulkan_filter_chain_t *xr_frame_shrink        = NULL;
   unsigned xr_borrowed                          = 0;
   unsigned xr_standalone                        = 0;
   unsigned xr_frame_dims                        = 0;
   unsigned xr_src_dims                          = 0;
   unsigned xr_ui_dims                           = 0;
   bool xr_draw                                  = false;
   bool xr_map                                   = false;
   bool xr_eyes                                  = false;
   bool xr_window_drawn                          = false;
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
   bool use_offscreen_buffer                     = false;
   bool views_hdr_stock                          = false;
#endif
   /* Recording's readback was already taken this frame, before the UI. */
   bool record_readback_done                     = false;
#ifdef HAVE_VIDEO_WINDOWS
   video_views_ui_dims_t window_ui_saved;
   unsigned window_ui_away                       = 0;
   unsigned window_ui_draw                       = 0;
   bool window_ui_main                           = false;
   bool windows_drawn                            = false;
#endif
   bool movie_frame                              = vk->movie_pending;
   bool repeats_interval                         = false;
   /* The retained image holds this frame's picture */
   bool retained_now                             = false;

#ifdef HAVE_OPENXR
   bool xr_window = (vk->flags & VK_FLAG_OPEN_XR) != 0;
   bool xr_inline = xr_window && vk->context->xr
      && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK);
#endif
#ifdef HAVE_PYROWAVE
   if (vk->pyrowave_quiescing)
   {
      video_info->frame_not_consumed = true;
      return true;
   }
#endif
#ifdef HAVE_OPENXR
   if (xr_inline)
      vulkan_openxr_begin_frame(vk->context->xr);
   /* The window's images are always there to draw in. */
   if (xr_window)
      vk->context->flags |= VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN;
#endif

#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   {
      struct vk_texture *texture;
      for (texture = vk->android_textures; texture; texture = texture->android_next)
         if (vulkan_android_cache_poll(texture->android_cache) < 0)
         {
            video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
            return false;
         }
   }
#endif
#ifdef HAVE_WAYLAND
   if ((vk->context->flags & VK_CTX_FLAG_FRAME_SLOT_PENDING)
         && !vulkan_context_continue_frame(
               VULKAN_CTX_DATA_FROM_CONTEXT(vk->context)))
   {
      video_info->frame_not_consumed = true;
      return true;
   }
#endif
   frame = vulkan_movie_prepare(vk, frame);
   vk->movie_pending = false;

   /* The released frame's simulation ends where its Vulkan work begins */
   vulkan_low_latency_frame_begin(VULKAN_CTX_DATA_FROM_CONTEXT(vk->context),
         video_info->driver_pacing_id, video_info->driver_pacing_interval_us);

   /* A swapchain the context makes while this frame draws is made from
    * the frame's settings */
   {
      vulkan_swapchain_settings_t *ss = &vk->context->swapchain_settings;
      ss->display_peak        = video_info->hdr_display_peak;
      ss->hdr_mode            = video_info->hdr_mode;
      ss->bit_depth           = video_info->swapchain_bit_depth;
      ss->max_images          = video_info->max_swapchain_images;
      ss->fse_negotiation     = video_info->fse_negotiation;
      ss->vsync               = video_info->vsync;
      ss->adaptive_vsync      = video_info->adaptive_vsync;
      ss->windowed_fullscreen = video_info->windowed_fullscreen;
   }

   /* A resize known of before this frame is drawn is done now, so
    * that the frame is drawn at the new size. */
   vulkan_apply_pending_resize(vk, video_info);

   /* The context may recreate its swapchain while acquiring the next
    * image. Rebuild driver-owned framebuffers before recording commands
    * against images from the new swapchain. */
   if (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
      vulkan_check_swapchain(vk);

   vk->mesh_frame++;
   frame_index     = vk->context->current_frame_index;
   swapchain_index = vk->context->current_swapchain_index;

   if (     frame_index     >= vk->num_swapchain_images
         || swapchain_index >= vk->num_swapchain_images)
   {
      RARCH_ERR("[Vulkan] Invalid swapchain indices (frame %u, image %u, count %u).\n",
            frame_index, swapchain_index, vk->num_swapchain_images);
      return vulkan_recreate_context_swapchain(vk);
   }

   /* Whether to read frames back travels with the frame, so this thread
    * does not read the recording state the main thread writes. */
   if (video_info->gpu_recording)
      vk->flags |=  VK_FLAG_GPU_RECORDING;
   else
      vk->flags &= ~VK_FLAG_GPU_RECORDING;

   /* Fast toggle shader filter chain logic */
   filter_chain = vk->filter_chain;

   if (!video_info->shader_active && vk->filter_chain != vk->filter_chain_default)
   {
      if (!vk->filter_chain_default)
         vulkan_init_default_filter_chain(vk);

      if (vk->filter_chain_default)
         filter_chain = vk->filter_chain_default;
      else
         return false;
   }

   if (!filter_chain && vk->filter_chain_default)
      filter_chain = vk->filter_chain_default;

#ifdef VULKAN_HDR_SWAPCHAIN
   /* Use the offscreen buffer when the shader's output format doesn't match
    * the swapchain format and the HDR pipeline needs to convert.
    * The default filter chain already contains the internal HDR shader
    * (spirv_hdr_frag) so it renders directly to the swapchain â€” no offscreen needed.
    * Custom shader chains need offscreen unless they emit HDR natively. */
   if ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      && filter_chain != vk->filter_chain_default)
   {
      if (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB)
      {
         /* scRGB: only passthrough if shader emits RGBA16F (scRGB) */
         use_offscreen_buffer = (filter_chain && !vulkan_filter_chain_emits_hdr16(filter_chain))
            && (vk->offscreen_buffer.image != VK_NULL_HANDLE);
      }
      else
      {
         /* HDR10: passthrough if shader emits HDR10 or RGBA16F (PQ at higher precision) */
         use_offscreen_buffer = (filter_chain
            && !vulkan_filter_chain_emits_hdr10(filter_chain)
            && !vulkan_filter_chain_emits_hdr16(filter_chain))
            && (vk->offscreen_buffer.image != VK_NULL_HANDLE);
      }
   }
#endif /* VULKAN_HDR_SWAPCHAIN */

   /* Bookkeeping on start of frame. */
   chain                                         = &vk->swapchain[frame_index];
   chain->texture_read                           = 0;
   /* Its presents are filed under it for the display's reports; a
    * repeat or a dark frame is the same frame presented again */
   if (!(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
      VULKAN_CTX_DATA_FROM_CONTEXT(vk->context)->present_frame++;
   backbuffer                                    = &vk->backbuffers[swapchain_index];
   manager                                       = &chain->descriptor_manager;
   buff_chain_vbo                                = &chain->vbo;
   buff_chain_ubo                                = &chain->ubo;

   vk->chain                                     = chain;
   vk->backbuffer                                = backbuffer;
#ifdef HAVE_OPENXR
   vulkan_xr_recenter(vk, video_info);
   xr_draw                                       = vulkan_xr_ready(vk);
   vulkan_xr_pace_setup(vk, video_info);
#endif

   /* This slot's last frame, and every frame before it, has finished. */
   for (j = 0; j < 2; j++)
      if (chain->bloom_retired[j].image)
         vulkan_destroy_hdr_buffer(vk->context->device,
               &chain->bloom_retired[j]);
   for (j = 0; j < 3; j++)
      if (chain->blur_retired[j].image)
         vulkan_destroy_hdr_buffer(vk->context->device,
               &chain->blur_retired[j]);
   for (j = 0; j < (int)ARRAY_SIZE(chain->view_retired); j++)
      if (chain->view_retired[j].image)
         vulkan_destroy_hdr_buffer(vk->context->device,
               &chain->view_retired[j]);
   vulkan_views_free_retired(chain->chain_retired);
   memset(chain->own_retired_gen, 0, sizeof(chain->own_retired_gen));
   if (chain->hw_level_view != VK_NULL_HANDLE)
   {
      vkDestroyImageView(vk->context->device, chain->hw_level_view, NULL);
      chain->hw_level_view = VK_NULL_HANDLE;
   }

   vulkan_descriptor_manager_reset(vk->context->device, manager);

   buff_chain_vbo->current = buff_chain_vbo->head;
   buff_chain_vbo->offset  = 0;

   buff_chain_ubo->current = buff_chain_ubo->head;
   buff_chain_ubo->offset  = 0;

   /* Start recording the command buffer. */
   vk->cmd                                       = chain->cmd;

   begin_info.sType                              =
      VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext                              = NULL;
   begin_info.flags                              =
      VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo                   = NULL;

   vkResetCommandBuffer(vk->cmd, 0);

   vkBeginCommandBuffer(vk->cmd, &begin_info);

   vk->tracker.dirty                 = 0;
   vk->tracker.scissor.offset.x      = 0;
   vk->tracker.scissor.offset.y      = 0;
   vk->tracker.scissor.extent.width  = 0;
   vk->tracker.scissor.extent.height = 0;
   vk->flags                        &= ~VK_FLAG_TRACKER_USE_SCISSOR;
   vk->tracker.pipeline              = VK_NULL_HANDLE;
   vk->tracker.view                  = VK_NULL_HANDLE;
   vk->tracker.sampler               = VK_NULL_HANDLE;
   memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));

   waits_for_semaphores              =
          (vk->flags & VK_FLAG_HW_ENABLE)
       && frame
       && !vk->hw.num_cmd
       && (vk->flags & VK_FLAG_HW_VALID_SEMAPHORE);

   if (   waits_for_semaphores
       && (vk->hw.src_queue_family != VK_QUEUE_FAMILY_IGNORED)
       && (vk->hw.src_queue_family != vk->context->graphics_queue_index))
   {
      /* Acquire ownership of image from other queue family. */
      VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(vk->cmd,
            vk->hw.image->create_info.image,
            VK_REMAINING_MIP_LEVELS,
            vk->hw.image->image_layout,
            vk->hw.image->image_layout,
            0, 0,
            /* Create a dependency chain from semaphore wait. */
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            vk->hw.src_queue_family, vk->context->graphics_queue_index);
   }

   /* Upload texture. A frame with no extent has nothing to upload
    * and no texture to make for it: creating one asked Vulkan for a
    * zero-sized image and buffer every such frame, which the
    * validation layer rejects, and only kept working because the old
    * texture's memory was silently reused. The texture that is there
    * stays, and draws as it did. */
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
   if (video_info->recording_pyrowave_receive) frame = NULL;
#endif
   if (     vk->tex_fmt == vk->upload.fmt
         && !(vk->flags & VK_FLAG_HW_ENABLE)
         && !vulkan_views_write_wanted(vk, video_info)
         && video_frame_held_is(&vk->upload.held, frame, dims, pitch,
            video_info))
   {
      /* The cached frame redrawn: already in the texture it was
       * uploaded to, which is what gets sampled */
   }
   else if (     frame && VIDEO_SCALE_W(dims) && VIDEO_SCALE_H(dims)
         && !(vk->flags & VK_FLAG_HW_ENABLE)
         && (frame_mem = vulkan_frame_mem_find(vk, frame, dims, pitch,
               &frame_mem_x, &frame_mem_y)) >= 0)
   {
      /* In one of the threaded wrapper's frame buffers: the GPU copies
       * it out from there */
      GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
      views_pending = vulkan_views_write_wanted(vk, video_info);
      vulkan_frame_mem_upload(vk, chain, frame_index, frame_mem, dims,
            pitch, frame_mem_x, frame_mem_y,
            views_pending ? views_buf : NULL);
      views_buf_x          = frame_mem_x;
      views_buf_y          = frame_mem_y;
      vk->last_valid_index = frame_index;
      vk->upload.fmt       = vk->tex_fmt;
      video_frame_held_set(&vk->upload.held, views_pending ? NULL : frame,
            dims, pitch, video_info);
   }
   else if (frame && VIDEO_SCALE_W(dims) && VIDEO_SCALE_H(dims)
         && (!(vk->flags & VK_FLAG_HW_ENABLE)))
   {
      unsigned y;
      unsigned frame_width  = VIDEO_SCALE_W(dims);
      unsigned frame_height = VIDEO_SCALE_H(dims);
      unsigned win_x        = 0;
      unsigned win_y        = 0;
      uint8_t *dst          = NULL;
      const uint8_t *src    = (const uint8_t*)frame;
      unsigned bpp          = vulkan_format_to_bpp(vk->tex_fmt);
      bool retire_cached    = false;
      /* A window into this texture's own loan: the pixels are already
       * where the GPU reads them, and the texture keeps the loan's
       * size for the next lend. The window is cut out on the GPU into
       * texture_optimal, which is what gets sampled. Nothing is
       * recreated per frame, and the mapping the cached frame points
       * into stays mapped. */
      bool window           = vulkan_frame_window(&chain->texture,
            frame, dims, pitch, &win_x, &win_y);

      if (!window && (     chain->texture.dims   != dims
                        || chain->texture.format != vk->tex_fmt))
      {
         /* A frame inside this texture's mapping that is not a window
          * into it (another pitch, or it would not fit) is copied out
          * below before the mapping goes, but the mapping goes only
          * frames later, off the deferred list, and the cached frame
          * still names it until then: a paused redraw would read it
          * after its release. Retire the cached frame once the copy
          * is done. */
         {
            uintptr_t base = (uintptr_t)chain->texture.mapped;
            uintptr_t p    = (uintptr_t)frame;
            retire_cached  = base && p >= base && p - base < chain->texture.size;
         }
         GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
         chain->texture = vulkan_create_texture(vk, &chain->texture,
               frame_width, frame_height, vk->tex_fmt, NULL, NULL,
               chain->texture_optimal.memory
               ? VULKAN_TEXTURE_STAGING : VULKAN_TEXTURE_STREAMED);

         {
            struct vk_texture *texture = &chain->texture;
            VULKAN_MAP_TEXTURE(vk->context->device, texture, texture->mapped);
         }

         if (chain->texture.type == VULKAN_TEXTURE_STAGING)
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
            chain->texture_optimal = vulkan_create_texture(
                  vk,
                  &chain->texture_optimal,
                  frame_width, frame_height,
                  chain->texture.format, /* Ensure we use the original format and not any remapped format. */
                  NULL, NULL, VULKAN_TEXTURE_DYNAMIC);
         }
      }

      if (window)
      {
         GFX_INSTR_INC(GFX_INSTR_FRAME_LENT_WINDOW);
         if (     chain->texture_optimal.memory == VK_NULL_HANDLE
               || chain->texture_optimal.dims   != dims)
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
            chain->texture_optimal = vulkan_create_texture(
                  vk,
                  &chain->texture_optimal,
                  frame_width, frame_height,
                  chain->texture.format,
                  NULL, NULL, VULKAN_TEXTURE_DYNAMIC);
         }
      }
      else
      {
         if (frame != chain->texture.mapped)
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
            vulkan_frame_texture_settle(vk, frame_index);
            dst = (uint8_t*)chain->texture.mapped;
            if (chain->texture.stride == pitch)
               /* Stride matches pitch â€” single contiguous copy regardless
                * of whether pitch == frame_width * bpp (there may be
                * trailing padding per row, but the layout is identical). */
               memcpy(dst, src, (size_t)chain->texture.stride * frame_height);
            else
            {
               /* Stride and pitch differ â€” copy each row.
                * Use the tight pixel width to avoid copying garbage. */
               unsigned row_bytes = frame_width * bpp;
               for (y = 0; y < frame_height; y++,
                     dst += chain->texture.stride, src += pitch)
                  memcpy(dst, src, row_bytes);
            }
         }

         /* texture_optimal is sampled whenever it exists, so it has
          * to be this frame's size. A window earlier left it at the
          * window's: a staging texture is copied into it and gets one
          * at the frame's size, a streamed texture is sampled itself
          * and has no use for it. */
         if (     chain->texture_optimal.memory != VK_NULL_HANDLE
               && chain->texture_optimal.dims   != dims)
         {
            if (chain->texture.type == VULKAN_TEXTURE_STAGING)
            {
               GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
               chain->texture_optimal = vulkan_create_texture(
                     vk,
                     &chain->texture_optimal,
                     frame_width, frame_height,
                     chain->texture.format,
                     NULL, NULL, VULKAN_TEXTURE_DYNAMIC);
            }
            else
               vulkan_texture_defer_copy(vk, &chain->texture_optimal);
         }
      }

      if ((chain->texture.flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT) && chain->texture.memory != VK_NULL_HANDLE)
      {
         VkMappedMemoryRange range;
         range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
         range.pNext  = NULL;
         range.memory = chain->texture.memory;
         range.offset = 0;
         range.size   = VK_WHOLE_SIZE;
         vkFlushMappedMemoryRanges(vk->context->device, 1, &range);
      }

      /* If we have an optimal texture, copy to that now, or once the
       * views are known. */
      if (chain->texture_optimal.memory != VK_NULL_HANDLE)
      {
         struct vk_texture *dynamic = &chain->texture_optimal;
         struct vk_texture *source  = &chain->texture;
         if (     source->type == VULKAN_TEXTURE_STAGING
               && vulkan_views_write_wanted(vk, video_info))
         {
            views_pending = true;
            views_buf     = source;
            views_buf_x   = win_x;
            views_buf_y   = win_y;
         }
         else if (source->type == VULKAN_TEXTURE_STAGING)
            vulkan_copy_staging_to_dynamic(vk, vk->cmd, dynamic, source,
                  win_x, win_y);
         else
            vulkan_copy_linear_to_dynamic(vk, vk->cmd, dynamic, source,
                  win_x, win_y);
      }

      if (retire_cached)
         video_driver_cached_frame_retire();

      vk->last_valid_index = frame_index;
      vk->upload.fmt       = vk->tex_fmt;
      video_frame_held_set(&vk->upload.held,
            (retire_cached || views_pending) ? NULL : frame, dims, pitch,
            video_info);
   }

   vk->views.map      = NULL;
   vk->views.upscaled = false;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (     vk->ngx && !vk->movie_texture
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
         && !video_info->recording_pyrowave_receive
#endif
         && (vk->flags & VK_FLAG_HW_ENABLE)
         && vk->hw.image && vk->hw.image->create_info.image)
   {
      struct vulkan_filter_chain_texture hw_in;
      hw_in.dims        = frame ? dims : vk->hw.last_dims;
      hw_in.padded_dims = 0;
      hw_in.origin      = 0;
      hw_in.image       = vk->hw.image->create_info.image;
      hw_in.view        = vk->hw.image->image_view;
      hw_in.layout      = vk->hw.image->image_layout;
      hw_in.format      = vk->hw.image->create_info.format;
      vulkan_upscale_input(vk, frame, &hw_in);
      if (     vk->views.upscaled && video_info->views.num_views
            && (vk->ngx_in_dims != vk->ngx_out.dims
               || !video_views_fit_frame(&video_info->views, vk->ngx_in_dims)))
      {
         video_views_snapshot(&video_info->views, vk->ngx_in_dims,
               vk->ngx_out.dims, &vk->views.scaled);
         vk->views.map = &vk->views.scaled;
      }
   }
#endif
   views_map = vk->views.map ? vk->views.map : &video_info->views;

#ifdef HAVE_OPENXR
   /* Views kept across a reinit drew only the frame a repeat shows. */
   if (vk->context->xr)
   {
      if ((frame || movie_frame) && !video_info->frame_repeat)
         vulkan_openxr_new_frame(vk->context->xr);
      else
         vulkan_openxr_place_kept(vk->context->xr);
   }
   xr_eyes = xr_draw && vulkan_xr_eye_screens(video_info)
      && vulkan_xr_projection_ok(vk, (frame || movie_frame) && !video_info->frame_repeat,
            (frame || movie_frame));
   /* Each view the headset shows has a chain of its own there. */
   if (xr_draw && views_map->num_views)
   {
      unsigned s, l, i;
      memset(xr_chains, 0, sizeof(xr_chains));
      xr_map = true;
      vulkan_xr_plan(vk, video_info, true, xr_eyes, 0, 0, 0);
      video_xr_placed(&vk->xr.set, &vk->xr.placed, &vk->xr.images_placed);
      vulkan_xr_own_take(vk, &video_info->views);
      vk->xr.chained = vulkan_vv_xr_chained(&video_info->views, &vk->xr.own,
            !vulkan_xr_stock(vk, video_info), video_info->shader_active);
      for (s = 0; s < VIDEO_XR_MAX_SLOTS; s++)
      {
         unsigned root_dims = vulkan_xr_slot_dims(&vk->xr.set.slots[s]);
         unsigned root_rot  = vk->xr.set.slots[s].stack
            ? vk->xr.set.slots[s].turn : vk->rotation_raw;
         for (l = 0; l < vk->xr.set.slots[s].layers; l++)
         {
            int v = vk->xr.set.slots[s].view[l];
            const struct retro_video_view *rv;
            if (v < 0 || vk->xr.set.slots[s].blank)
               continue;
            if (vk->xr.set.slots[s].stack)
               xr_standalone |= 1u << v;
            /* A view larger than its image is shrunk smoothly. */
            rv = &views_map->views[v];
            if (!(xr_chains[v] = vulkan_xr_chain(vk, video_info, v,
                        video_xr_shrinks(root_dims,
                           VIDEO_SCALE_PACK(rv->width, rv->height),
                           root_rot))))
               xr_map = false;
         }
      }
      for (i = 0; i < vk->xr.set.num_insets; i++)
      {
         video_views_rect_t cut;
         const video_xr_inset_t *in = &vk->xr.set.insets[i];
         if (     in->blank
               || !video_xr_inset_px(in, vk->xr.set.slots[in->slot].dims,
                  &cut))
            continue;
         for (l = 0; l < vk->xr.set.slots[in->slot].layers; l++)
         {
            int v = in->view[l];
            const struct retro_video_view *rv;
            if (v < 0)
               continue;
            /* A translucent inset can sample its view image directly. */
            xr_standalone |= 1u << v;
            rv = &views_map->views[v];
            if (!(xr_chains[v] = vulkan_xr_chain(vk, video_info, v,
                        video_xr_shrinks(cut.dims,
                           VIDEO_SCALE_PACK(rv->width, rv->height),
                           in->layer ? in->turn : vk->rotation_raw))))
               xr_map = false;
         }
      }
   }
   else
   {
      /* A headset showing no screens holds none of their chains */
      if (xr_draw)
      {
         vk->xr.placed        = 0;
         vk->xr.images_placed = 0;
      }
      vk->xr.chained = 0;
   }
#endif

   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. It is made again
    * when views.fp16 changes. */
   if (     vk->views.canvas_target.made
         && vk->views.canvas_fp16 != vk->views.fp16)
      vulkan_vv_target_drop(vk, &vk->views.canvas_target,
            &vk->views.canvas);
pick_views:
   if (     video_info->views.stack.count
         && (!vk->views.compose_ready || vk->views.compose_failed))
      video_driver_views_without_blends(video_info, video_info->dims);
   vk->views.shaded_members = 0;
   views_stack = vk->views.compose_ready && video_info->views.stack.count
      && vulkan_views_has_stack(&video_info->views_layout);
   views_unorm = views_stack && !vk->views.compose_direct;
   views_blend = video_info->views.num_views
      && video_info->views_layout.offscreen
      && vk->pipelines.stereo_anaglyph && vk->pipelines.stereo_interlaced;
   if (views_unorm)
   {
      if (!vulkan_views_stack_canvas(vk, views_blend
               ? video_info->views_layout.canvas_dims : vk->context->swapchain_dims))
         goto pick_views;
   }
   else if (views_blend)
      views_blend = vulkan_vv_target_ensure(vk, &vk->views.canvas_target,
            &vk->views.canvas, video_info->views_layout.canvas_dims)
         && vk->views.canvas_fp16 == vk->views.fp16;
   views_direct_ok = vulkan_views_direct_ok(vk, video_info);
   memset(view_chains, 0, sizeof(vk->views.view_chains[nested]));
   views_placed        = vulkan_views_placed(video_info);
   views_images_placed = vulkan_views_images_placed(video_info);
   vk->views.image_stock = vulkan_vv_own_take(vk, &vk->views.own,
         &vk->views.chains, &video_info->views, views_placed,
         views_images_placed);
   views_all_areas = views_blend || !video_info->views_layout.offscreen;
   views_dims      = views_blend ? video_info->views_layout.canvas_dims
                                 : vk->context->swapchain_dims;
   views = views_map->num_views
      && vulkan_views_prepare(vk, video_info, views_all_areas, views_dims,
            views_direct_ok, view_chains, view_rects, view_picks,
            &views_stock);
   if (views_stack && (vk->views.compose_failed
            || (views && !vulkan_views_prepare_members_for(vk, video_info,
                  &video_info->views_layout, view_chains, view_picks,
                  views_direct_ok ? view_picks->stocked : 0,
                  views_all_areas, views_dims, views_unorm,
                  &vk->views.shaded_members))))
   {
      vulkan_views_compose_fail(vk);
      goto pick_views;
   }
   if (views)
      views_imaged = vulkan_vv_imaged(&video_info->views_layout,
            &video_info->views, views_all_areas, views_dims, view_picks,
            image_chains, image_rects);
   views_images_chained = views_imaged;
   {
      unsigned i;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (view_chains[i])
            views_shown |= 1u << i;
   }
   if (views && views_direct_ok)
      views_direct = view_picks->stocked;
#ifdef HAVE_VIDEO_WINDOWS
   /* The screens' own windows' views are this frame's too, their stock
    * views straight from it */
   if (vk->ctx_driver && vk->ctx_driver->windows)
      vulkan_windows_prepare(vk, video_info, frame || movie_frame, views,
            views_stock, views && views_direct_ok, view_chains, view_rects,
            &views_direct, image_chains, image_rects, &views_images_chained);
#endif
   views_images_wanted = (views ? view_picks->images_wanted : 0)
      | vulkan_views_windows_images_wanted(vk, video_info);
   vulkan_views_own_settle(vk, &video_info->views,
         (views ? view_picks->wanted : 0)
         | vulkan_views_windows_wanted(vk, video_info), views_placed,
         views_images_wanted, views_images_placed);
   {
      bool image_built = views && vulkan_vv_image_build(vk,
            &vk->views.own, &vk->views.chains, &video_info->views,
            views_images_wanted, false);
#ifdef HAVE_OPENXR
      /* One a frame, the window's first */
      if (     !image_built && vk->context->xr
            && !vulkan_xr_stock(vk, video_info))
         vulkan_vv_image_build(vk, &vk->views.own, &vk->xr.own,
               &video_info->views, vk->xr.images_placed
               & video_info->views.image & ~video_info->views.unshaded,
               true);
#else
      (void)image_built;
#endif
   }
   {
      unsigned i;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (view_chains[i] && !(views_direct & (1u << i)))
            views_chained |= 1u << i;
   }
   /* Upscaled views share one level. A chain needing a private
    * image need not force its neighbours through copies. Keep the
    * all-or-nothing path for uploads and mip views. */
   views_in_place = views && views_chained
      && (!(vk->flags & VK_FLAG_HW_ENABLE)
         || (vk->hw.image && vk->hw.image->create_info.image));
#ifdef HAVE_OPENXR
   if (xr_map && !vk->views.upscaled)
      views_in_place = false;
#endif
   if (views_in_place)
      views_borrowed = vulkan_views_borrow_mask(view_chains, views_chained,
            views_map->num_views, vk->views.upscaled);
   views_in_place = views_borrowed != 0;
   if (     views_in_place && (vk->flags & VK_FLAG_HW_ENABLE)
         && !vk->views.upscaled
         && vk->hw.image->create_info.subresourceRange.levelCount != 1)
      views_in_place = vulkan_hw_level_view(vk, chain);
   /* Copies for the chained views, a window's views with no free image,
    * and the headset's */
   if (!views_in_place)
      views_borrowed = 0;
   views_copy = views && (views_chained & ~views_borrowed);
#ifdef HAVE_VIDEO_WINDOWS
   if (vk->windows.copy && !(views_stock && views_direct_ok))
      views_copy = views_copy || (views && !views_in_place);
#endif
#ifdef HAVE_OPENXR
   if (xr_map)
      views_copy = views;
#endif
   /* A hardware frame needs the core's image, and to be copied, in a
    * format a view image can take: vulkan_create_texture() widens
    * R5G6B5. A frame without the image keeps the last answer. */
   if (     views && (vk->flags & VK_FLAG_HW_ENABLE)
         && !(vk->hw.image && vk->hw.image->create_info.image))
   {
      views      = false;
      views_held = true;
   }
   else if (views && (vk->flags & VK_FLAG_HW_ENABLE) && views_copy
         && VK_REMAP_TO_TEXFMT(vulkan_views_src_format(vk))
            != vulkan_views_src_format(vk))
      views = false;
   /* The map was checked against the core's frame; threaded video can
    * crop it. A repeat drawn straight from the frame checks it again. */
   if (     views && (frame || movie_frame || views_direct || views_in_place)
         && !video_views_fit_frame(views_map,
            vulkan_views_src_dims(vk, frame, dims)))
      views = false;
   if (views)
   {
      copy_views = views_chained & ~views_borrowed;
#ifdef HAVE_VIDEO_WINDOWS
      copy_views |= vk->windows.copy & ~views_borrowed;
#endif
   }
#ifdef HAVE_OPENXR
   xr_eyes = xr_eyes && views;
   if (xr_eyes)
      copy_views |= vulkan_xr_eye_views(video_info);
   if (views && xr_map)
   {
      xr_borrowed = vulkan_xr_view_inputs(xr_chains, views_map->num_views,
            vk->views.upscaled, xr_standalone, &copy_views);
      if (vk->views.upscaled)
      {
         views_copy     = copy_views != 0;
         views_in_place = views_in_place || xr_borrowed;
      }
   }
#endif
   /* A view image that can't be made draws this frame whole. */
   if (     views && (frame || movie_frame) && views_copy
         && !vulkan_views_images(vk, chain, video_info, copy_views,
            /* Made from the source format, a converting upload can
             * write them */
               views_pending ? views_buf->format
               : vulkan_views_src_format(vk)))
      views = false;
   /* Views that would be copied out of the frame come straight out of
    * the buffer it was put into instead; otherwise the frame goes into
    * texture_optimal now, as it would have. */
   if (views_pending)
   {
      bool upload;
      views_written = views && views_copy;
      if (views_written)
      {
         vulkan_views_write(vk, chain, video_info, copy_views,
               views_buf, views_buf_x, views_buf_y);
         vk->views.copied     = copy_views;
         vk->views.last_index = frame_index;
      }
      /* Views drawn straight from the frame read it there, as may those
       * of a window with no free image on a later repeat */
      upload = !views_written || (views && views_direct);
#ifdef HAVE_VIDEO_WINDOWS
      upload = upload || (views && vk->windows.copy);
#endif
      if (upload)
         vulkan_copy_staging_to_dynamic(vk, vk->cmd,
               &chain->texture_optimal, views_buf,
               views_buf_x, views_buf_y);
   }
   /* A repeat needs every view it draws copied by an earlier frame. */
   if (views && !(frame || movie_frame) && views_copy)
   {
      unsigned i;
      for (i = 0; i < views_map->num_views; i++)
         if (     (views_chained & ~views_borrowed & (1u << i))
               && (!(vk->views.copied & (1u << i))
                  || !vk->swapchain[vk->views.last_index]
                     .view_images[i].image))
         {
#ifdef HAVE_VIDEO_WINDOWS
            /* A window's view the last new frame did not copy: only
             * that window goes without it */
            if (vulkan_windows_drop_view(vk, i, view_chains[i]))
            {
               view_chains[i] = NULL;
               continue;
            }
#endif
            views      = false;
            views_held = true;
         }
   }
#ifdef HAVE_OPENXR
   /* Nor may the headset: a view only it shows waits for a real frame,
    * rather than one eye drawing from nothing. */
   if (views && xr_map && !(frame || movie_frame))
   {
      unsigned i;
      for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
         if (     xr_chains[i] && !(xr_borrowed & (1u << i))
               && (!(vk->views.copied & (1u << i))
                  || !vk->swapchain[vk->views.last_index]
                     .view_images[i].image))
            xr_draw = false;
   }
#endif
   /* A later repeat must not draw view images this frame outdates. */
   if ((frame || movie_frame) && !(views && views_copy))
      vk->views.copied = 0;
   views_direct     = views ? views_direct : 0;
   views_in_place   = views && views_in_place;
   views_copy       = views && views_copy;
   views_blend      = views && views_blend;
   views_stack      = views && views_stack;
   views_unorm      = views && views_unorm;
   vk->views.active = views;
   /* With no map: whether one would be drawn whole. A repeat before its
    * views were copied keeps the last answer. */
   if (     !views_held
         && !video_views_chains_behind(&vk->views.chains, &video_info->views))
      retro_atomic_store_release_int(&vk->views.fallback,
            (video_info->views.num_views ? !views
             : vulkan_views_whole(vk, video_info)) ? 1 : 0);
#ifdef VULKAN_HDR_SWAPCHAIN
   /* Stock views straight from the frame draw into the swapchain,
    * encoded as they go, as the stock chain draws a frame; other views
    * in FP16 go through the HDR game pass, as an SDR preset's frame
    * does, and so does a frame with a translucent placement, to blend
    * on SDR values. The anaglyph and interlaced blends read their
    * canvas. */
   views_hdr_stock = views && !views_imaged && !views_stack
      && vulkan_views_stock_encodes(vk, views_shown, views_direct,
            views_blend, vulkan_views_translucent(&video_info->views_layout));
   if (views_hdr_stock)
      use_offscreen_buffer = false;
   else if (views && vk->views.fp16)
      use_offscreen_buffer = (vk->offscreen_buffer.image != VK_NULL_HANDLE);
#endif
#ifdef HAVE_OPENXR
   /* Without the window's views the headset shows the whole frame. */
   xr_map = xr_map && views;
   /* Without the screens' map the eyes are in the whole frame. */
   xr_eyes = xr_eyes && xr_map;
   if (xr_draw && !xr_map)
   {
      memset(xr_chains, 0, sizeof(xr_chains));
      if (!(xr_frame = vulkan_xr_chain(vk, video_info, -1, false)))
         xr_draw = false;
      /* Whether the frame is larger than its image is known once
       * vulkan_xr_draw() plans it, so the shrinking form is set up too. */
      else if (vulkan_xr_stock(vk, video_info))
         xr_frame_shrink = vulkan_xr_shrink_chain(vk, -1);
   }
#endif

   num_setup_chains = 0;
   if (views)
   {
      for (c = 0; c < views_map->num_views; c++)
      {
         setup_chains[num_setup_chains]  = view_chains[c];
         setup_views[num_setup_chains++] = (int)c;
      }
      for (c = 0; c < RETRO_VIDEO_SCREENS_MAX; c++)
         if (views_images_chained & (1u << c))
         {
            setup_chains[num_setup_chains]  = image_chains[c];
            setup_views[num_setup_chains++] = -2 - (int)c;
         }
   }
   else
   {
      setup_chains[num_setup_chains]  = filter_chain;
      setup_views[num_setup_chains++] = -1;
   }
   num_setup = num_setup_chains;
#ifdef HAVE_OPENXR
   if (xr_draw)
   {
      for (c = 0; c < RETRO_VIDEO_VIEWS_MAX; c++)
         if (xr_chains[c])
         {
            setup_chains[num_setup]  = xr_chains[c];
            setup_views[num_setup++] = (int)c;
         }
      if (xr_frame)
      {
         setup_chains[num_setup]  = xr_frame;
         setup_views[num_setup++] = -1;
      }
      if (xr_frame_shrink)
      {
         setup_chains[num_setup]  = xr_frame_shrink;
         setup_views[num_setup++] = -1;
      }
      for (c = 0; xr_map && c < RETRO_VIDEO_SCREENS_MAX; c++)
         if (     (vk->xr.chained & video_info->views.image & (1u << c))
               && (vk->xr.images_placed & (1u << c)))
         {
            setup_chains[num_setup]  =
               (vulkan_filter_chain_t*)vk->xr.own.image[c];
            setup_views[num_setup++] = -2 - (int)c;
         }
   }
#endif

   vk->media_shader_frame = frame_count;
   vk->media_shader_enabled = video_info->shader_active;
   for (c = 0; c < num_setup; c++)
   {
      vulkan_filter_chain_t *fc = setup_chains[c];
      if (!fc)
         continue;
      /* Notify filter chain about the new sync index. */
      vulkan_filter_chain_notify_sync_index(
            fc, frame_index);
      vulkan_filter_chain_set_frame_count(
            fc, frame_count);
      vulkan_filter_chain_set_swap_count(
            fc,
            video_info->swap_count);

      /* Sub-frame info for multiframe shaders (per real content frame).
         Should always be 1 for non-use of subframes. The headset's
         chains draw once a frame. */
      if (!(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
      {
        if (     c >= num_setup_chains
              || black_frame_insertion
              || input_driver_nonblock_state
              || runloop_is_slowmotion
              || runloop_is_paused
              || (vk->context->swap_interval > 1)
              || (vk->flags & VK_FLAG_MENU_ENABLE))
           vulkan_filter_chain_set_shader_subframes(
              fc, 1);
        else
           vulkan_filter_chain_set_shader_subframes(
              fc, video_info->shader_subframes);

        vulkan_filter_chain_set_current_shader_subframe(
              fc, 1);
      }

#ifdef VULKAN_ROLLING_SCANLINE_SIMULATION
      if (      (c < num_setup_chains)
            &&  (video_info->shader_subframes > 1)
            &&  (video_info->scan_subframes)
            &&  (backbuffer->image != VK_NULL_HANDLE)
            &&  !black_frame_insertion
            &&  !input_driver_nonblock_state
            &&  !runloop_is_slowmotion
            &&  !runloop_is_paused
            &&  (!(vk->flags & VK_FLAG_MENU_ENABLE))
            &&  !(vk->context->swap_interval > 1))
         vulkan_filter_chain_set_simulate_scanline(
               fc, true);
      else
         vulkan_filter_chain_set_simulate_scanline(
               fc, false);
#endif /* VULKAN_ROLLING_SCANLINE_SIMULATION */

#ifdef HAVE_REWIND
      vulkan_filter_chain_set_frame_direction(
            fc,
            state_manager_frame_is_reversed() ? -1 : 1);
#else
      vulkan_filter_chain_set_frame_direction(
            fc,
            1);
#endif
      vulkan_filter_chain_set_frame_time_delta(
            fc, (uint32_t)video_driver_get_frame_time_delta_usec());

      vulkan_filter_chain_set_original_fps(
            fc, video_driver_get_original_fps());
#ifdef VULKAN_HDR_SWAPCHAIN
      /* The headset's chains, after the window's, draw SDR. */
      vulkan_filter_chain_set_passthrough(fc,
            (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) && !vk->movie_texture
            && c < num_setup_chains
            && (vulkan_chain_emits_hdr10(vk, fc) || vulkan_chain_emits_hdr16(vk, fc)));
#else
      vulkan_filter_chain_set_passthrough(fc, 0);
#endif
      vulkan_filter_chain_set_source_hdr(fc,
            !vk->movie_texture && (vk->flags & VK_FLAG_SOURCE_HDR10) ? 1 : 0);

      {
         /* A view's chain sees that view's display aspect, an image
          * screen's its picture's, never turned. */
         uint32_t rot          = (setup_views[c] <= -2)
            ? 0 : vk->rotation_raw;
         float core_aspect     = (setup_views[c] >= 0)
            ? (float)video_views_aspect(
                  &views_map->views[setup_views[c]])
            : (setup_views[c] <= -2)
            ? video_info->views.image_aspect[-2 - setup_views[c]]
            : video_driver_get_core_aspect();
         float core_aspect_rot = core_aspect;

         vulkan_filter_chain_set_rotation(
               fc, rot);

         vulkan_filter_chain_set_core_aspect(
               fc, core_aspect);

         /* OriginalAspectRotated: return 1/aspect for 90 and 270 rotated content */
         if (rot == 1 || rot == 3)
            core_aspect_rot    = 1 / core_aspect_rot;
         vulkan_filter_chain_set_core_aspect_rot(
               fc, core_aspect_rot);
      }

#ifdef VULKAN_HDR_SWAPCHAIN
      {
         unsigned mode = 0;
         float peak    = 0.0f;
         if (     (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
               && c < num_setup_chains)
            mode = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;
         /* The internal stock shader samples native linear input directly.
          * User presets still receive the actual output mode. */
         if (vk->video.source_fp16 && fc == vk->filter_chain_default
               && mode == 2)
            mode = 0;
#ifdef HAVE_VIDEO_WINDOWS
         if (mode && setup_views[c] >= 0)
            peak = vulkan_windows_view_peak(vk, (unsigned)setup_views[c]);
         else if (mode && setup_views[c] <= -2)
            peak = vulkan_windows_image_peak(vk,
                  (unsigned)(-2 - setup_views[c]), views_imaged);
#endif
         if (mode && peak <= 0.0f)
            peak = video_info->hdr_max_nits;
         vulkan_filter_chain_set_hdr_mode(
               fc, mode);
         vulkan_filter_chain_set_peak_nits(
               fc, peak);
      }
#endif /* VULKAN_HDR_SWAPCHAIN */
   }

#ifdef HAVE_RECORD_PYROWAVE_VULKAN
   if (video_info->recording_pyrowave_receive)
      pyrowave_ready = record_pyrowave_receiver_vulkan_frame(video_info->recording_gpu, vk->cmd,
            &pyrowave_image, &pyrowave_fence, &pyrowave_dims,
            video_info->recording_gpu_capture
            && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK), video_info);
#endif

   /* Render offscreen filter chain passes. */
   {
      /* Set the source texture in the filter chain */
      struct vulkan_filter_chain_texture input;

      input.padded_dims = 0;
      input.origin      = 0;

#ifdef HAVE_RECORD_PYROWAVE_VULKAN
      if (video_info->recording_pyrowave_receive)
      {
         if (pyrowave_ready)
         {
            input.dims = pyrowave_dims; input.padded_dims = pyrowave_dims;
            input.image = pyrowave_image.image; input.view = pyrowave_image.view;
            input.layout = pyrowave_image.layout; input.format = VK_FORMAT_R32G32B32A32_SFLOAT;
         }
         else
         {
            input.dims = vk->default_texture.dims; input.image = vk->default_texture.image;
            input.view = vk->default_texture.view; input.layout = vk->default_texture.layout;
            input.format = vk->default_texture.format;
         }
      }
      else
#endif
      if (vk->movie_texture)
         vulkan_movie_input((struct vk_texture*)vk->movie_texture, &input);
      else if (vk->flags & VK_FLAG_HW_ENABLE)
      {
#ifdef HAVE_TEMPORAL_UPSCALER
         if (vk->views.upscaled)
         {
            input.image        = vk->ngx_out.image;
            input.view         = vk->ngx_out.view;
            input.layout       = vk->ngx_out.layout;
            input.format       = vk->ngx_out.format;
            input.dims         = vk->ngx_out.dims;
         }
         else
#endif
         /* Does this make that this can happen at all? */
         if (vk->hw.image && vk->hw.image->create_info.image)
         {
            input.dims         = frame ? dims : vk->hw.last_dims;

            input.image        = vk->hw.image->create_info.image;
            input.view         = vk->hw.image->image_view;
            input.layout       = vk->hw.image->image_layout;

            /* The format can change on a whim. */
            input.format       = vk->hw.image->create_info.format;
         }
         else
         {
            /* Fall back to the default, black texture.
             * This can happen if we restart the video
             * driver while in the menu. */
            input.dims         = vk->default_texture.dims;
            input.image        = vk->default_texture.image;
            input.view         = vk->default_texture.view;
            input.layout       = vk->default_texture.layout;
            input.format       = vk->default_texture.format;
         }

         vk->hw.last_dims      = input.dims;
      }
      else
      {
         struct vk_texture *tex = &vk->swapchain[vk->last_valid_index].texture;
         if (vk->swapchain[vk->last_valid_index].texture_optimal.memory
               != VK_NULL_HANDLE)
            tex = &vk->swapchain[vk->last_valid_index].texture_optimal;
         else
         {
            if (tex->image)
               vulkan_transition_texture(vk, vk->cmd, tex);
            /* Another slot's texture, sampled where the CPU writes it */
            if (vk->last_valid_index != frame_index)
            {
               chain->texture_read = (uint8_t)(vk->last_valid_index + 1);
               vk->swapchain[vk->last_valid_index].texture_reader =
                  (uint8_t)(frame_index + 1);
            }
         }

         /* If the texture hasn't been uploaded yet (e.g. after
          * reinit from HDR toggle with no cached frame),
          * fall back to the default black texture. */
         if (tex->layout == VK_IMAGE_LAYOUT_UNDEFINED)
            tex = &vk->default_texture;

         input.image  = tex->image;
         input.view   = tex->view;
         input.layout = tex->layout;
         input.dims   = tex->dims;
         input.format = tex->format;
      }

#ifdef HAVE_OPENXR
      xr_src_dims = input.dims;
      if (xr_frame)
         vulkan_filter_chain_set_input_texture(xr_frame, &input);
      if (xr_frame_shrink)
         vulkan_filter_chain_set_input_texture(xr_frame_shrink, &input);
#endif
      if (views_direct)
      {
         views_direct_tex = &vk->views.direct_src[nested];
         memset(views_direct_tex, 0, sizeof(*views_direct_tex));
         views_direct_tex->view   = input.view;
         views_direct_tex->layout = input.layout;
         views_direct_tex->dims   = input.dims;
         if (!vk->views.direct_seen)
         {
            vk->views.direct_seen = true;
            RARCH_LOG("[Vulkan] Views drawn straight from the frame.\n");
         }
      }
      if (views_in_place)
      {
         unsigned i;
         unsigned readers = views_borrowed;
#ifdef HAVE_OPENXR
         readers |= xr_borrowed;
#endif
         for (i = 0; i < views_map->num_views; i++)
         {
            const struct retro_video_view *v = &views_map->views[i];
            struct vulkan_filter_chain_texture vin = input;
            if (!(readers & (1u << i)))
               continue;
            vin.dims        = VIDEO_SCALE_PACK(v->width, v->height);
            vin.padded_dims = input.dims;
            vin.origin      = VIDEO_SCALE_PACK(v->x, v->y);
            if (chain->hw_level_view != VK_NULL_HANDLE)
               vin.view     = chain->hw_level_view;
            if (views_borrowed & (1u << i))
               vulkan_filter_chain_set_input_texture(view_chains[i], &vin);
#ifdef HAVE_OPENXR
            if (xr_borrowed & (1u << i))
               vulkan_filter_chain_set_input_texture(xr_chains[i], &vin);
#endif
         }
         if (!vk->views.in_place_seen)
         {
            vk->views.in_place_seen = true;
            RARCH_LOG("[Vulkan] Views' presets read the frame where it "
                  "lies.\n");
         }
      }
      if (views_copy)
      {
         unsigned i;
         struct vk_per_frame *vf;
         if ((frame || movie_frame) && !views_written)
         {
            vk->views.copied     = vulkan_views_copy(vk, chain, video_info,
                  copy_views, input.image, input.layout);
            vk->views.last_index = frame_index;
         }
         vf = &vk->swapchain[vk->views.last_index];
         for (i = 0; i < views_map->num_views; i++)
         {
            struct vulkan_filter_chain_texture vin;
            struct vk_texture *img = &vf->view_images[i];
            if (!(copy_views & (1u << i)))
               continue;
            if (!img->image || !(vk->views.copied & (1u << i)))
               img = &vk->default_texture;
            vin.image       = img->image;
            vin.view        = img->view;
            vin.layout      = img->layout;
            vin.dims        = img->dims;
            vin.padded_dims = 0;
            vin.origin      = 0;
            vin.format      = img->format;
            if (view_chains[i] && !(views_borrowed & (1u << i)))
               vulkan_filter_chain_set_input_texture(view_chains[i], &vin);
#ifdef HAVE_OPENXR
            if (xr_map && xr_chains[i])
               vulkan_filter_chain_set_input_texture(xr_chains[i], &vin);
#endif
         }
      }
      else if (!views)
         vulkan_filter_chain_set_input_texture((vulkan_filter_chain_t*)
               filter_chain, &input);
   }

   /* Views place themselves in the whole window. */
   vulkan_set_viewport(vk, VIDEO_SCALE_PACK(width, height), views, true);
#ifdef HAVE_VIDEO_WINDOWS
   vk->windows.mvp = vk->mvp;
#endif
#ifdef HAVE_OPENXR
   /* The menu and UI set their own before the headset draws. */
   vk->xr.mvp    = vk->mvp;
   xr_frame_dims = vk->vp.dims;
#endif

   if (!views)
      vulkan_filter_chain_build_offscreen_passes(
            (vulkan_filter_chain_t*)filter_chain,
            vk->cmd, &vk->video_vp);
   else
   {
      vulkan_views_offscreen(vk, video_info, view_chains, view_rects,
            views_direct);
      vulkan_views_image_offscreen(vk, &video_info->views, image_chains,
            image_rects, views_images_chained);
   }
   if (views_stack && vk->views.shaded_members)
      vulkan_views_shade_members_for(vk, video_info,
            &video_info->views_layout, view_chains, view_picks,
            vk->views.shaded_members);

#if defined(HAVE_MENU)
   vulkan_menu_upload(vk, frame_index);
#endif

#ifdef VULKAN_HDR_SWAPCHAIN
   if (use_offscreen_buffer)
      backbuffer = &vk->offscreen_buffer;
#endif /* VULKAN_HDR_SWAPCHAIN */

   if (     (backbuffer->image != VK_NULL_HANDLE)
         && (backbuffer->framebuffer == VK_NULL_HANDLE))
   {
      RARCH_ERR("[Vulkan] Swapchain image %u has no framebuffer.\n",
            swapchain_index);
      return vulkan_recreate_context_swapchain(vk);
   }

#ifdef VULKAN_HDR_SWAPCHAIN
   vk->views.encoded = views ? vulkan_views_encoded(vk, filter_chain) : 0;
#endif
   if (views_blend || views_unorm)
      vulkan_views_canvas(vk, video_info, view_chains, view_picks,
            views_direct_tex, views_all_areas, views_dims, views_stack,
            views_unorm);

   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, vulkan_views_allowed(vk));
   ui_layer_dims = views_per_eye ? video_info->views_layout.ui_dims : 0;
#ifdef HAVE_OPENXR
   /* The headset shows the UI as its own quad, so it needs the layer. */
   if (!ui_layer_dims && xr_draw)
      ui_layer_dims = video_info->dims;
#endif
#ifdef HAVE_VIDEO_WINDOWS
   window_ui_away = vulkan_window_ui_prepare(vk, video_info, msg,
         &window_ui_draw, &window_ui_main);
   menu_here      = !(window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU));
   notes_here     = !(window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_NOTIFICATIONS));
#ifdef HAVE_OVERLAY
   overlay_here   = !(window_ui_away
         & VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_OVERLAY));
#endif
#endif
   /* The UI layer is drawn and composited only when there is UI in
    * this window, by the same test the HDR composite makes. Overlays
    * are hidden per eye, and drawn around the layer when it is for a
    * headset. */
   views_ui_menu = menu_here && (vk->flags & VK_FLAG_MENU_ENABLE);
#ifdef HAVE_OPENXR
   /* Edit mode moves the menu's quad: it stays up, empty. */
   if (menu_here && xr_draw && video_info->headset_editing)
      views_ui_menu = true;
#endif
   views_ui = VIDEO_VIEWS_UI_WANTED(ui_layer_dims,
         views_ui_menu, notes_here ? msg : NULL,
         notes_here && statistics_show,
         notes_here && video_info->widgets_visible)
      && vk->pipelines.alpha_premult
      && vulkan_vv_target_ensure(vk, &vk->views.ui_target, &vk->views.ui,
            ui_layer_dims);

   /* A real frame without them frees them. The canvas goes only with
    * the blend modes: it is made before the checks that can turn views
    * off, so freeing it with views would remake it every such frame. */
   if (frame || movie_frame)
   {
      if (!(video_info->views.num_views
               && video_info->views_layout.offscreen))
         vulkan_vv_target_drop(vk, &vk->views.canvas_target,
               &vk->views.canvas);
      if (!ui_layer_dims)
         vulkan_vv_target_drop(vk, &vk->views.ui_target, &vk->views.ui);
      if (     !views_unorm
#ifdef HAVE_OPENXR
            && !(xr_draw && xr_map && vulkan_xr_has_stack(vk)
               && !(vk->views.compose_direct && vk->views.compose_ready
                  && vk->xr.view_format == vk->context->swapchain_format))
#endif
            && vk->views.stack_target.made)
         vulkan_vv_target_drop(vk, &vk->views.stack_target, &vk->views.stack_canvas);
      if (     !views_stack
#ifdef HAVE_VIDEO_WINDOWS
            && !vulkan_windows_has_stack(vk)
#endif
#ifdef HAVE_OPENXR
            && !(xr_draw && xr_map && vulkan_xr_has_stack(vk))
#endif
            && vk->views.member_images)
         vulkan_views_drop_members(vk);
   }

#ifdef HAVE_SHADERPIPELINE
   /* Outside any pass: the glow's small passes split none */
   gfx_display_bloom_prepass(vk, video_info->frame_time);
#endif

   /* Render to backbuffer. */
   if (     (backbuffer->image != VK_NULL_HANDLE)
         && (backbuffer->framebuffer != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
   {
#ifdef HAVE_OPENXR
      xr_window_drawn                  = true;
#endif
      rp_info.sType                    = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      rp_info.pNext                    = NULL;
#ifdef VULKAN_HDR_SWAPCHAIN
      rp_info.renderPass               = use_offscreen_buffer
         ? vk->sdr_render_pass : vk->render_pass;
#else
      rp_info.renderPass               = vk->render_pass;
#endif
      rp_info.framebuffer              = backbuffer->framebuffer;
      rp_info.renderArea.offset.x      = 0;
      rp_info.renderArea.offset.y      = 0;
      rp_info.renderArea.extent.width  = VIDEO_SCALE_W(vk->context->swapchain_dims);
      rp_info.renderArea.extent.height = VIDEO_SCALE_H(vk->context->swapchain_dims);
      rp_info.clearValueCount          = 1;
      rp_info.pClearValues             = &clear_color;

      clear_color.color.float32[0]     = 0.0f;
      clear_color.color.float32[1]     = 0.0f;
      clear_color.color.float32[2]     = 0.0f;
      clear_color.color.float32[3]     = views_stack ? 1.0f : 0.0f;

      /* Begin render pass and set up viewport */
      vkCmdBeginRenderPass(vk->cmd, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

#ifdef VULKAN_HDR_SWAPCHAIN
      /* Views in the FP16 buffer draw with their SDR pipelines */
      if (views && use_offscreen_buffer)
         vk->flags |= VK_FLAG_SDR_PIPELINE;
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
      if (views_hdr_stock)
         vulkan_views_hdr_stock_begin(vk,
               vulkan_hdr_source_mode(vk, NULL, filter_chain));
#endif
      if (views_blend)
         vulkan_views_blend(vk, &video_info->views_layout,
               video_info->dims, views_unorm);
      else if (views_unorm)
         vulkan_views_resolve_stack(vk, views_dims);
      else if (views)
         vulkan_views_draw(vk, video_info, view_chains, view_picks,
               !video_info->views_layout.offscreen,
               vk->context->swapchain_dims, views_direct_tex);
      else
      {
         if (video_info->backdrop_texture)
            vulkan_backdrop_draw(vk, video_info);
         vulkan_filter_chain_build_viewport_pass(
               (vulkan_filter_chain_t*)filter_chain, vk->cmd,
               &vk->video_vp, vk->mvp.data);
      }
#ifdef VULKAN_HDR_SWAPCHAIN
      vk->views.hdr_stock = 0;
      vk->views.encoded   = 0;
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
      vk->flags &= ~VK_FLAG_SDR_PIPELINE;
#endif

      /* Record Game Only: copy the game image out before the UI is
       * drawn, then resume the pass with LOAD. HDR output keeps the
       * end-of-frame readback, which needs its tonemap pass. */
      if (     video_info->record_game_only
            && (vk->flags & VK_FLAG_READBACK_STREAMED)
            && (vk->flags & VK_FLAG_GPU_RECORDING)
#ifdef VULKAN_HDR_SWAPCHAIN
            && !(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
#endif
            && (backbuffer->image != VK_NULL_HANDLE)
            && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      {
         vkCmdEndRenderPass(vk->cmd);

         VULKAN_IMAGE_LAYOUT_TRANSITION(
               vk->cmd,
               backbuffer->image,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);

         vulkan_readback(vk, backbuffer, true);

         VULKAN_IMAGE_LAYOUT_TRANSITION(
               vk->cmd,
               backbuffer->image,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_ACCESS_TRANSFER_READ_BIT,
               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT
               | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

         /* Same framebuffer, LOAD instead of CLEAR. */
         rp_info.renderPass = vk->keep_render_pass;
         vkCmdBeginRenderPass(vk->cmd, &rp_info, VK_SUBPASS_CONTENTS_INLINE);

         record_readback_done = true;
      }

#ifdef VULKAN_HDR_SWAPCHAIN
      end_pass      = true;
      end_main_pass = true;

      /* Copy over back buffer to swap chain render targets */
      if ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) &&
          use_offscreen_buffer)
      {
         if(end_pass)
         {
            vkCmdEndRenderPass(vk->cmd);
            end_pass = false;
         }

         backbuffer = &vk->backbuffers[swapchain_index];
         /* Prepare source buffer for reading */
         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->offscreen_buffer.image,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

         {
            /* Determine HDR pipeline mode for game content conversion.
             * scRGB + HDR10 source -> mode 3 (PQ->scRGB)
             * scRGB + HDR16 source -> mode 0 (passthrough, already scRGB)
             * scRGB + SDR source   -> mode 2 (sRGB->scRGB)
             * HDR10 + SDR source   -> mode 1 (sRGB->HDR10 PQ) */
            unsigned game_hdr_mode = vulkan_hdr_source_mode(vk, NULL,
                  filter_chain);
            vulkan_hdr_log_mode(vk, game_hdr_mode, false);
            vulkan_run_hdr_pipeline(vk->pipelines.hdr_opaque, vk->render_pass,
                  &vk->offscreen_buffer, backbuffer->framebuffer,
                  vk->context->swapchain_dims, vk, game_hdr_mode,
                  vk->hdr.ubo_values.paper_white_nits, vk->hdr.menu_nits,
                  false);
         }

         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->offscreen_buffer.image,
               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);

         end_main_pass = false;
      }

      message_visible = msg && *msg;

      /* views_ui_menu: headset editing keeps the menu's quad up with no
       * other UI, and the UI layer ends this pass. */
      if ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) &&
          ((vk->flags & VK_FLAG_MENU_ENABLE) || (vk->flags & VK_FLAG_OVERLAY_ENABLE)
         || views_ui_menu
         || message_visible
         || statistics_show
#ifdef HAVE_GFX_WIDGETS
         || widgets_visible
#endif
         ) &&
          (vk->offscreen_buffer.image != VK_NULL_HANDLE))
      {
         if(end_pass) vkCmdEndRenderPass(vk->cmd);

         backbuffer = &vk->offscreen_buffer;

         rp_info.renderPass   = vk->sdr_render_pass;
         rp_info.framebuffer  = backbuffer->framebuffer;

         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->offscreen_buffer.image,
                                use_offscreen_buffer ?
                                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                use_offscreen_buffer ?
                                     VK_ACCESS_TRANSFER_WRITE_BIT : 0,
                                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                use_offscreen_buffer ?
                                    VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

         /* Begin render pass and set up viewport */
         vkCmdBeginRenderPass(vk->cmd, &rp_info, VK_SUBPASS_CONTENTS_INLINE);
         end_main_pass = true;

         /* Signal draw functions to use SDR pipeline variants
          * while rendering into the B8G8R8A8 offscreen buffer. */
         vk->flags |= VK_FLAG_SDR_PIPELINE;
      }
#endif /* VULKAN_HDR_SWAPCHAIN */

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_GFX_WIDGETS)
      /* Nothing else to show here: the logo on the cleared black */
      if (views && video_info->windows && video_info->windows->logo)
         gfx_widgets_draw_idle_logo(video_info,
               video_info->windows->logo_texture);
#endif

      vk->bloom.target = backbuffer;

      /* Touch overlays would straddle both eyes, and stay out of the UI
       * layer a headset shows. */
#ifdef HAVE_OVERLAY
      if (     (vk->flags & VK_FLAG_OVERLAY_ENABLE) && overlay_behind_menu
            && !views_per_eye && overlay_here)
         vulkan_render_overlay(vk, video_info->dims);
#endif

#ifdef HAVE_VIDEO_WINDOWS
      /* Layers its window cannot draw in its own pass go into its image
       * first */
      if (window_ui_draw)
      {
         unsigned ui_dims = vk->windows.ui_target.dims;
         vulkan_window_ui_begin(vk, video_info, &window_ui_saved, ui_dims);
         vulkan_window_ui_layers(vk, video_info, msg, window_ui_draw,
               ui_dims);
         vulkan_window_ui_end(vk, video_info, backbuffer, &window_ui_saved,
               window_ui_main);
      }
#endif

      if (views_ui)
      {
         vulkan_views_ui_begin(vk, video_info, ui_layer_dims);
         width  = VIDEO_SCALE_W(ui_layer_dims);
         height = VIDEO_SCALE_H(ui_layer_dims);
      }

#if defined(HAVE_MENU)
      if (vk->flags & VK_FLAG_MENU_ENABLE)
      {
         if (menu_here)
         {
            gfx_display_t *disp = disp_get_ptr();
            gfx_game_preview_t preview;
            if (!views && !views_ui && !views_blend && !views_unorm
                  && filter_chain && video_info->shader_active)
            {
               preview.draw   = vulkan_game_preview;
               preview.driver = vk;
               preview.chain  = filter_chain;
               preview.dims   = vk->vp.dims;
               disp->game_preview = &preview;
            }
            vulkan_draw_menu(vk, video_info, menu_is_alive,
                  VIDEO_SCALE_PACK(width, height));
            disp->game_preview = NULL;
         }
      }
      else if (statistics_show && notes_here)
      {
         if (osd_params)
            font_driver_render_msg(vk,
                  stat_text, video_info->stat_text_len,
                  osd_params, NULL);
      }
#endif

#ifdef HAVE_OVERLAY
      if (     (vk->flags & VK_FLAG_OVERLAY_ENABLE) && !overlay_behind_menu
            && !views_per_eye && !views_ui && overlay_here)
         vulkan_render_overlay(vk, video_info->dims);
#endif

      if (message_visible && notes_here)
          font_driver_render_msg(vk, msg, strlen(msg), NULL, NULL);

#ifdef HAVE_GFX_WIDGETS
      if (widgets_active && notes_here)
         gfx_widgets_frame(video_info);
#endif

      if (views_ui)
      {
         video_views_rect_t whole;
         whole.pos  = 0;
         whole.dims = ui_layer_dims;
         if (views_per_eye)
            vulkan_views_ui_end(vk, video_info, backbuffer, ui_layer_dims,
                  video_info->views_layout.areas,
                  video_info->views_layout.num_areas);
         else
            vulkan_views_ui_end(vk, video_info, backbuffer, ui_layer_dims,
                  &whole, 1);
         width  = VIDEO_SCALE_W(video_info->dims);
         height = VIDEO_SCALE_H(video_info->dims);
#ifdef HAVE_OPENXR
         xr_ui_dims = ui_layer_dims;
#endif
      }

#ifdef HAVE_OVERLAY
      if (     (vk->flags & VK_FLAG_OVERLAY_ENABLE) && !overlay_behind_menu
            && !views_per_eye && views_ui && overlay_here)
         vulkan_render_overlay(vk, video_info->dims);
#endif

      /* End the render pass. We're done rendering to backbuffer now. */
#ifdef VULKAN_HDR_SWAPCHAIN
      vk->flags &= ~VK_FLAG_SDR_PIPELINE;
#endif
      if(end_main_pass) vkCmdEndRenderPass(vk->cmd);

#ifdef VULKAN_HDR_SWAPCHAIN
      /* Copy over back buffer to swap chain render targets */
      if ((vk->context->flags & VK_CTX_FLAG_HDR_ENABLE) &&
          ((vk->flags & VK_FLAG_MENU_ENABLE) || (vk->flags & VK_FLAG_OVERLAY_ENABLE)
         || views_ui_menu
         || message_visible
         || statistics_show
#ifdef HAVE_GFX_WIDGETS
         || widgets_visible
#endif
         ) &&
          (vk->offscreen_buffer.image != VK_NULL_HANDLE))
      {
         backbuffer = &vk->backbuffers[swapchain_index];

         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

         /* Prepare source buffer for reading */
         VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->offscreen_buffer.image,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

         {
            /* The source of this pass is the offscreen buffer, and by this
             * point that holds only the SDR UI: the UI pass above began
             * sdr_render_pass on it, whose loadOp is CLEAR, so anything the
             * filter chain wrote there earlier is gone.  The game reached
             * the swapchain separately -- through the game pass when
             * use_offscreen_buffer is set, directly from the filter chain
             * when it is not -- and this pass alpha-blends the UI over it.
             *
             * Deriving the mode from the game source here is therefore
             * wrong: with a core supplying PQ, or a preset whose last pass
             * emits HDR10, vulkan_hdr_source_mode returns passthrough, the
             * menu-nits PQ encode never runs, and the UI's SDR code values
             * land raw in the PQ swapchain -- where code 1.0 means
             * 10000 nits.  That is the reported symptom: menu brightness
             * pinned at maximum, and the (HDR) Menu Brightness setting
             * doing nothing, as soon as an HDR shader preset is loaded.
             * The buffer is B8G8R8A8_UNORM and cleared every frame; its
             * content is SDR by construction, so encode it as SDR. */
            unsigned composite_hdr_mode =
                  (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;
            vulkan_hdr_log_mode(vk, composite_hdr_mode, true);
            vulkan_run_hdr_pipeline(vk->pipelines.hdr, vk->keep_render_pass,
                  &vk->offscreen_buffer, backbuffer->framebuffer,
                  vk->context->swapchain_dims, vk, composite_hdr_mode,
                  vk->hdr.ubo_values.paper_white_nits, vk->hdr.menu_nits,
                  true);
         }
      }
#endif /* VULKAN_HDR_SWAPCHAIN */
   }
#ifdef HAVE_VIDEO_WINDOWS
   /* The window UI image was not drawn: its window keeps its last
    * image, with the UI */
   else if (vk->windows.ui_window)
   {
      vk->windows.win[vk->windows.ui_window].flags &=
         ~(VK_WINDOW_FLAG_PREPARED | VK_WINDOW_FLAG_SCREENS
            | VK_WINDOW_FLAG_STACK | VK_WINDOW_FLAG_STACK_UNORM);
      vk->windows.ui_window = 0;
      vk->windows.ui_direct = 0;
   }
#endif
#ifdef VULKAN_HDR_SWAPCHAIN
   /* Also when the window's pass was not begun */
   vk->views.encoded = 0;
#endif

#ifdef HAVE_OPENXR
   if (xr_draw)
      vulkan_xr_draw(vk, video_info, (frame || movie_frame) && !video_info->frame_repeat,
            xr_map, xr_eyes, xr_chains, xr_frame, xr_frame_shrink,
            xr_frame_dims, xr_src_dims, xr_ui_dims, xr_window_drawn);
   else
   {
      vk->xr.ui_dims = 0;
      /* A frame the headset is not drawn. */
      if ((frame || movie_frame) && !video_info->frame_repeat)
      {
         unsigned s;
         for (s = 0; s < VIDEO_XR_MENU_SLOT; s++)
            vk->xr.slots[s].stale = 1;
      }
   }
#endif

#ifdef HAVE_VIDEO_WINDOWS
   /* The screens' own windows, from the views this frame set up */
   if (vk->windows.held.live)
   {
      vk->windows.direct = views_direct_tex;
      windows_drawn      = vulkan_windows_draw(vk, video_info);
   }
#endif

   /* End the filter chain frame.
    * This must happen outside a render pass.
    */
   if (!views)
      vulkan_filter_chain_end_frame((vulkan_filter_chain_t*)filter_chain, vk->cmd);
   else
   {
      vulkan_views_end_frame(vk, video_info, view_chains, views_direct);
      for (c = 0; c < RETRO_VIDEO_SCREENS_MAX; c++)
         if (views_images_chained & (1u << c))
            vulkan_filter_chain_end_frame(image_chains[c], vk->cmd);
   }

#if defined(ANDROID) && defined(HAVE_RECORD_MEDIACODEC)
   recording = vulkan_record_gpu(vk, video_info, backbuffer);
#endif
#ifdef HAVE_RECORD_VULKAN
   native_recording = vulkan_record_native(vk, video_info, backbuffer);
#endif
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
   retro_atomic_store_release_int(&vk->pyrowave_format, (int)vk->context->swapchain_format);
   if (video_info->recording_pyrowave && !video_info->recording_pyrowave_receive)
   {
      unsigned mode = 0;
      bool capture = video_info->recording_gpu_capture
         && (!video_info->frame_repeat || video_info->recording_pyrowave_full_output)
         && backbuffer->image && vk->cmd && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK)
         && !(vk->flags & VK_FLAG_OPEN_XR);
#ifdef VULKAN_HDR_SWAPCHAIN
      if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
         mode = vk->context->flags & VK_CTX_FLAG_HDR_SCRGB ? 2 : 1;
#endif
      pyrowave_fence = record_pyrowave_vulkan_frame(video_info->recording_gpu, vk->cmd, backbuffer->image,
            vk->context->swapchain_format, vk->vp.full_dims, vk->vp.pos, vk->vp.dims,
            mode, video_info->recording_gpu_timestamp, video_info->recording_pyrowave_duration, capture);
   }
#endif

   if (
            (backbuffer->image != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
      )
   {
      /* If streamed readback is active but recording has stopped
       * (e.g. auto-terminated on resize), tear down readback to avoid
       * stale readback ops that can cause VK_ERROR_DEVICE_LOST. */
      if (  (vk->flags & VK_FLAG_READBACK_STREAMED)
          && !(vk->flags & VK_FLAG_GPU_RECORDING))
      {
         vulkan_record_release(vk, false);
         vk->flags &= ~VK_FLAG_READBACK_STREAMED;
      }

      if (     (vk->flags & VK_FLAG_READBACK_PENDING)
             || (   (vk->flags & VK_FLAG_READBACK_STREAMED)
                 && !record_readback_done))
      {
         VkImageLayout backbuffer_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
#ifdef VULKAN_HDR_SWAPCHAIN
         struct vk_image* readback_source = backbuffer;
         if(    (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
             && !(vk->flags & VK_FLAG_READBACK_HDR))
         {
            /* Select the inverse conversion the shader should apply.
             * The backbuffer is in one of two HDR encodings:
             *   - scRGB (FP16 linear, 1.0 = 80 nits)    -> pass mode 2
             *   - HDR10 (RGB10A2 PQ, BT.2020)           -> pass mode 1
             * The readback target is B8G8R8A8_UNORM, so the shader
             * converts back to SDR and writes sRGB-encoded bytes.
             * Modes here mirror the forward pipeline naming. */
            unsigned readback_hdr_mode =
                  (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) ? 2 : 1;
            {
               /* Prepare backbuffer for reading */
               backbuffer_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
               VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, backbuffer->image,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, backbuffer_layout,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            }
            vulkan_run_hdr_pipeline(vk->pipelines.hdr_to_sdr, vk->readback_render_pass,
                  readback_source, vk->readback_image.framebuffer,
                  vk->context->swapchain_dims, vk, readback_hdr_mode,
                  vk->hdr.ubo_values.paper_white_nits, vk->hdr.menu_nits,
                  false);

            /* The readback render pass declares its finalLayout as
             * TRANSFER_SRC_OPTIMAL, but with no subpass dependency it
             * does not provide a memory availability guarantee against
             * the subsequent vkCmdCopyImageToBuffer in vulkan_readback().
             * Insert an explicit barrier so color writes from the
             * tonemap pass are visible to the transfer read. */
            {
               VkMemoryBarrier mem_barrier;
               mem_barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
               mem_barrier.pNext         = NULL;
               mem_barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
               mem_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
               vkCmdPipelineBarrier(vk->cmd,
                     VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                     1, &mem_barrier, 0, NULL, 0, NULL);
            }

            readback_source = &vk->readback_image;
         }
#endif /* VULKAN_HDR_SWAPCHAIN */
         /* We cannot safely read back from an image which
          * has already been presented as we need to
          * maintain the PRESENT_SRC_KHR layout.
          *
          * If we're reading back,
          * perform the readback before presenting.
          */
         VULKAN_IMAGE_LAYOUT_TRANSITION(
               vk->cmd,
               backbuffer->image,
               backbuffer_layout,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               VK_ACCESS_TRANSFER_READ_BIT,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_TRANSFER_BIT);

         vulkan_readback(vk, readback_source,
               !(vk->flags & VK_FLAG_READBACK_PENDING));

#ifdef HAVE_OPENXR
         if (vk->flags & VK_FLAG_OPEN_XR)
         {
            /* Nothing presents a headset context's window. */
            VULKAN_IMAGE_LAYOUT_TRANSITION(
                  vk->cmd,
                  backbuffer->image,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  0,
                  VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
         }
         else
#endif
         {
            /* Prepare for presentation after transfers are complete. */
            VULKAN_IMAGE_LAYOUT_TRANSITION(
                  vk->cmd,
                  backbuffer->image,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  vulkan_swapchain_layout(vk->context),
                  0,
                  VK_ACCESS_MEMORY_READ_BIT,
                  VK_PIPELINE_STAGE_TRANSFER_BIT,
                  VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
         }

         vk->flags &= ~VK_FLAG_READBACK_PENDING;
      }
#ifdef HAVE_OPENXR
      else if (vk->flags & VK_FLAG_OPEN_XR)
      {
         /* Nothing presents a headset context's window: it stays
          * drawable. */
      }
#endif
      else
      {
         /* Prepare backbuffer for presentation. */
         VULKAN_IMAGE_LAYOUT_TRANSITION(
               vk->cmd,
               backbuffer->image,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               vulkan_swapchain_layout(vk->context),
               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
               0,
               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
      }
   }

   /* Settled now that a pending resize has set the interval */
   repeats_interval = (vk->context->swap_interval > 1)
         && !(video_info->shader_subframes > 1)
         && !black_frame_insertion
#ifdef HAVE_OPENXR
         && !(vk->flags & VK_FLAG_OPEN_XR)
#endif
         && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK);

   /* Not from the BFI light dupes, which recurse in here with the
    * emulation lock held and would only copy the same image again.
    * An interval's repeats take the copy only from a chain with passes
    * of its own: the stock chain has no history or feedback to move on
    * and draws a repeat from the frame's texture, with no image kept
    * and none copied. */
   if (     (     video_info->retain_output
               || (     repeats_interval
                     && (views || filter_chain != vk->filter_chain_default)))
         && (backbuffer->image != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK)
         && !(vk->flags & VK_FLAG_OPEN_XR)) /* Headset window is never presented. */
   {
      vulkan_retain_backbuffer(vk, backbuffer);
      vk->retained_light = 1;
      vk->retained_dark  = 0;
      retained_now       = vk->retained.image != VK_NULL_HANDLE;
   }

   if (    waits_for_semaphores
       && (vk->hw.src_queue_family != VK_QUEUE_FAMILY_IGNORED)
       && (vk->hw.src_queue_family != vk->context->graphics_queue_index))
   {
      /* Release ownership of image back to other queue family. */
      VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(vk->cmd,
            vk->hw.image->create_info.image,
            VK_REMAINING_MIP_LEVELS,
            vk->hw.image->image_layout,
            vk->hw.image->image_layout,
            0, 0,
            VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            vk->context->graphics_queue_index, vk->hw.src_queue_family);
   }

#ifdef HAVE_RECORD_PYROWAVE_VULKAN
   if (video_info->recording_pyrowave)
   {
      VkResult result = vkEndCommandBuffer(vk->cmd);
      if (result != VK_SUCCESS)
      {
         vulkan_pyrowave_unsubmitted(vk, video_info, pyrowave_fence, result);
         vk->context->swapchain_fences_signalled[frame_index] = false;
         vulkan_check_device_lost(vk, result);
         return !video_info->recording_pyrowave_receive;
      }
   }
   else
#endif
      vkEndCommandBuffer(vk->cmd);

   /* Submit command buffers to GPU. */
   submit_info.sType                 = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                 = NULL;

#ifdef HAVE_TEMPORAL_UPSCALER
   frontend_cmds[0] = vulkan_upscaler_take_commands(vk->ngx);
   frontend_cmds[1] = vk->cmd;
   frontend_count = frontend_cmds[0] ? 2 : 1;
#endif
   if (vk->hw.num_cmd)
   {
      /* vk->hw.cmd has already been allocated for this. */
#ifdef HAVE_TEMPORAL_UPSCALER
      if (frontend_count == 2)
         vk->hw.cmd[vk->hw.num_cmd++] = frontend_cmds[0];
#endif
      vk->hw.cmd[vk->hw.num_cmd]     = vk->cmd;

      submit_info.commandBufferCount = vk->hw.num_cmd + 1;
      submit_info.pCommandBuffers    = vk->hw.cmd;

      vk->hw.num_cmd                 = 0;
   }
   else
   {
#ifdef HAVE_TEMPORAL_UPSCALER
      submit_info.commandBufferCount = frontend_count;
      submit_info.pCommandBuffers    = frontend_cmds + 2 - frontend_count;
#else
      submit_info.commandBufferCount = 1;
      submit_info.pCommandBuffers    = &vk->cmd;
#endif
   }

   if (waits_for_semaphores)
   {
      submit_info.waitSemaphoreCount = vk->hw.num_semaphores;
      submit_info.pWaitSemaphores    = vk->hw.semaphores;
      submit_info.pWaitDstStageMask  = vk->hw.wait_dst_stages;

      /* Consume the semaphores. */
      vk->flags                     &= ~VK_FLAG_HW_VALID_SEMAPHORE;

      /* We allocated space for these. */
      submit_info.waitSemaphoreCount += vulkan_context_take_acquire_waits(
            vk->context, frame_index,
            vk->hw.semaphores      + submit_info.waitSemaphoreCount,
            vk->hw.wait_dst_stages + submit_info.waitSemaphoreCount,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   }
#ifdef HAVE_OPENXR
   else if (!xr_window
         && (submit_info.waitSemaphoreCount = vulkan_context_take_acquire_waits(
            vk->context, frame_index, wait_sems, wait_stages,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)))
   {
      submit_info.pWaitSemaphores    = wait_sems;
      submit_info.pWaitDstStageMask  = wait_stages;
   }
#else
   else if ((submit_info.waitSemaphoreCount = vulkan_context_take_acquire_waits(
         vk->context, frame_index, wait_sems, wait_stages,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT)))
   {
      submit_info.pWaitSemaphores    = wait_sems;
      submit_info.pWaitDstStageMask  = wait_stages;
   }
#endif
   else
   {
      submit_info.waitSemaphoreCount = 0;
      submit_info.pWaitSemaphores    = NULL;
      submit_info.pWaitDstStageMask  = NULL;
   }

   submit_info.signalSemaphoreCount  = 0;

#ifdef HAVE_OPENXR
   if (!xr_window
         && (vk->context->swapchain_semaphores[swapchain_index]
            != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      signal_semaphores[submit_info.signalSemaphoreCount++] =
         vk->context->swapchain_semaphores[swapchain_index];
#else
   if ((vk->context->swapchain_semaphores[swapchain_index]
         != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN))
      signal_semaphores[submit_info.signalSemaphoreCount++] =
         vk->context->swapchain_semaphores[swapchain_index];
#endif

   if (vk->hw.signal_semaphore != VK_NULL_HANDLE)
   {
      signal_semaphores[submit_info.signalSemaphoreCount++] = vk->hw.signal_semaphore;
      vk->hw.signal_semaphore = VK_NULL_HANDLE;
   }
#ifdef HAVE_VIDEO_WINDOWS
   /* Each window's present waits on the frame that drew it */
   if (windows_drawn)
      submit_info.signalSemaphoreCount += vulkan_windows_signals(vk,
            signal_semaphores + submit_info.signalSemaphoreCount);
#endif
   submit_info.pSignalSemaphores = submit_info.signalSemaphoreCount ? signal_semaphores : NULL;

   /* What this frame's textures were loaded with goes ahead of it */
   vulkan_upload_batch_submit(vk);

#ifdef HAVE_THREADS
   c_lock = cpu_features_get_perf_counter();
   slock_lock(vk->context->queue_lock);
   c_lock = cpu_features_get_perf_counter() - c_lock;
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   android_queue_result = vulkan_android_queue_flush(
         &vk->android_submissions, vkQueueSubmit);
   if (android_queue_result != VK_SUCCESS)
   {
#ifdef HAVE_THREADS
      slock_unlock(vk->context->queue_lock);
#endif
#if defined(HAVE_RECORD_MEDIACODEC) && defined(HAVE_THREADS)
      if (recording)
         recording->submitted(recording->context, android_queue_result);
#endif
      vk->context->swapchain_fences_signalled[frame_index] = false;
      video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
      return false;
   }
#endif
#if defined(ANDROID) && defined(HAVE_RECORD_MEDIACODEC)
   vulkan_record_service(video_info);
   recording_result
         = vulkan_record_submit(vk, &submit_info, frame_index, recording);
   if (recording_result != VK_SUCCESS)
   {
      slock_unlock(vk->context->queue_lock);
      return false;
   }
#else
#ifdef HAVE_VAAPI
   {
      VkResult result = vulkan_android_queue_flush(&vk->vaapi_submissions, vkQueueSubmit);
      if (result != VK_SUCCESS)
      {
#ifdef HAVE_THREADS
         slock_unlock(vk->context->queue_lock);
#endif
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
         vulkan_pyrowave_unsubmitted(vk, video_info, pyrowave_fence, result);
#endif
         vk->context->swapchain_fences_signalled[frame_index] = false;
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
   }
#endif
#ifdef HAVE_RECORD_VULKAN
   if (native_recording)
   {
      const VkSubmitInfo *record_submit = record_vulkan_gpu_submission(video_info->recording_gpu, &submit_info);
      VkResult result;
      if (!record_submit)
      {
         /* This primary is detached; its capture can never be submitted. */
         vkResetCommandBuffer(vk->cmd, 0);
         vk->cmd = VK_NULL_HANDLE;
         record_vulkan_gpu_discard(video_info->recording_gpu);
         vk->context->swapchain_fences_signalled[frame_index] = false;
#ifdef HAVE_THREADS
         slock_unlock(vk->context->queue_lock);
#endif
         return false;
      }
      result = vkQueueSubmit(vk->context->queue, 1, record_submit,
            vk->context->swapchain_fences[frame_index]);
      record_vulkan_gpu_submitted(video_info->recording_gpu, result);
      vulkan_check_device_lost(vk, result);
      vk->context->swapchain_fences_signalled[frame_index] = result == VK_SUCCESS;
      if (result != VK_SUCCESS)
      {
#ifdef HAVE_THREADS
         slock_unlock(vk->context->queue_lock);
#endif
         return false;
      }
   }
   else
#endif
   {
      VkFence fence = vk->context->swapchain_fences[frame_index];
      VkResult result;
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
      VkFence capture_fence = pyrowave_fence;
      if (capture_fence) fence = capture_fence;
#endif
      result = vkQueueSubmit(vk->context->queue, 1, &submit_info, fence);
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
      if (video_info->recording_pyrowave)
      {
         if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
         {
            VkResult reset = vkResetCommandBuffer(vk->cmd, 0);
            if (reset != VK_SUCCESS) result = reset == VK_ERROR_DEVICE_LOST
               ? VK_ERROR_DEVICE_LOST : VK_ERROR_INITIALIZATION_FAILED;
            vk->cmd = VK_NULL_HANDLE;
         }
         vulkan_pyrowave_submitted(vk, video_info, capture_fence, result,
               result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY);
         /* The primary's private fence survives renderer frame recycling.
          * Its work also precedes this signal of the ordinary frame fence. */
         if (capture_fence && result == VK_SUCCESS)
         {
            result = vulkan_queue_signal_fence(vk->context->queue, vk->context->swapchain_fences[frame_index]);
            if (result != VK_SUCCESS) vulkan_pyrowave_submitted(vk, video_info, VK_NULL_HANDLE, result, false);
         }
      }
#endif
      vulkan_check_device_lost(vk, result);
      vk->context->swapchain_fences_signalled[frame_index] = true;
#ifdef HAVE_RECORD_PYROWAVE_VULKAN
      if (video_info->recording_pyrowave && result != VK_SUCCESS)
      {
         vk->context->swapchain_fences_signalled[frame_index] = false;
#ifdef HAVE_THREADS
         slock_unlock(vk->context->queue_lock);
#endif
         return !video_info->recording_pyrowave_receive;
      }
#endif
   }
#endif
#ifdef HAVE_TEMPORAL_UPSCALER
   if (vk->ngx)
   {
      vulkan_check_device_lost(vk,
            vulkan_upscaler_signal_reload(vk->ngx, vk->context->queue));
      if (vulkan_upscaler_pending(vk->ngx))
      {
         video_upscaler_async_begin();
         vulkan_upscaler_frame_done(vk->ngx);
         vulkan_context_session_cache_prune(NULL);
         video_upscaler_async_end();
      }
      else
         vulkan_upscaler_frame_done(vk->ngx);
   }
#endif
#ifdef HAVE_OPENXR
   /* The quads with their images, before the XR thread's next frame. */
   if (xr_draw)
   {
      bool proj = vk->xr.slots[OPENXR_PROJECTION_SLOT].drawn;
      vulkan_xr_release(vk);
      vulkan_openxr_publish(vk->context->xr, &vk->xr.set);
      /* The eyes, with the poses the core drew them from. */
      if (proj)
      {
         vulkan_openxr_publish_projection(vk->context->xr,
               VIDEO_SCALE_W(vk->xr.proj_dims),
               VIDEO_SCALE_H(vk->xr.proj_dims));
         vk->xr.proj_shown = true;
      }
      /* The eyes' screen is a quad again: the projection goes with the
       * set that shows it, never before. A repeat may be a video-thread
       * redraw, which names no eyes. */
      else if (vk->xr.proj_shown && !xr_eyes && !video_info->frame_repeat)
      {
         vulkan_openxr_clear_projection(vk->context->xr);
         vulkan_openxr_slot_forget(vk->context->xr, OPENXR_PROJECTION_SLOT);
         vk->xr.proj_shown = false;
      }
   }
#endif
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif

#ifdef HAVE_VIDEO_WINDOWS
   /* Before the main present, the only one that may wait */
   if (windows_drawn)
      vulkan_windows_present(vk, video_info);
#endif

   vulkan_present_wait = 0;
   vulkan_fence_wait   = 0;
   vulkan_lock_wait    = 0;
   vk->presented_at    = 0;
   if (vk->ctx_driver->swap_buffers)
   {
      /* timed: see vulkan_get_last_present_wait() and
       * vulkan_get_last_present_sync() */
      retro_perf_tick_t c0 = cpu_features_get_perf_counter();
      retro_perf_tick_t c1, c2;
      vulkan_await_frame_before_present(vk, frame_index);
      c1 = cpu_features_get_perf_counter();
      vk->ctx_driver->swap_buffers(vk->ctx_data);
      c2 = cpu_features_get_perf_counter();
      if (c2 >= c1 && c1 >= c0)
      {
         vulkan_fence_wait   = cpu_features_perf_to_usec(c1 - c0);
         vulkan_lock_wait    = cpu_features_perf_to_usec(c_lock);
         vulkan_present_wait = cpu_features_perf_to_usec(c2 - c1);
      }
   }
   else
      vulkan_await_frame_before_present(vk, frame_index);

   /* Retire unloaded textures whose deferral window has elapsed. */
   vulkan_deferred_textures_tick(vk);
   vulkan_deferred_cmds_tick(vk);

   if (!(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
   {
      if (vk->ctx_driver->update_window_title)
         vk->ctx_driver->update_window_title(vk->ctx_data);
   }

   /* A resize that came up while this frame was drawn; see
    * vulkan_apply_pending_resize(). */
   vulkan_apply_pending_resize(vk, video_info);

   if (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
      vulkan_check_swapchain(vk);

   /* Disable BFI during fast forward, slow-motion,
    * pause, and menu to prevent flicker. */
   if (
            (backbuffer->image != VK_NULL_HANDLE)
         && (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         && black_frame_insertion
         && !input_driver_nonblock_state
         && !runloop_is_slowmotion
         && !runloop_is_paused
         && !(vk->context->swap_interval > 1)
         && !(video_info->shader_subframes > 1)
#ifdef HAVE_OPENXR
         && !(vk->flags & VK_FLAG_OPEN_XR)
#endif
         && (!(vk->flags & VK_FLAG_MENU_ENABLE)))
   {
      if (video_info->bfi_dark_frames > video_info->black_frame_insertion)
         video_info->bfi_dark_frames = video_info->black_frame_insertion;

      /* BFI now handles variable strobe strength, like on-off-off, vs on-on-off for 180hz.
         This needs to be done with duping frames instead of increased swap intervals for
         a couple reasons. Swap interval caps out at 4 in most all apis as of coding,
         and seems to be flat ignored >1 at least in modern Windows for some older APIs. */
      bfi_light_frames = video_info->black_frame_insertion - video_info->bfi_dark_frames;
      if (bfi_light_frames > 0 && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
      {
         vk->context->flags |= VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
         while (bfi_light_frames > 0)
         {
            if (!(vulkan_frame(vk, NULL, 0, frame_count, 0, msg, video_info)))
            {
               vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
         {
            vulkan_inject_black_frame(vk, video_info);
            if (vk->ctx_driver->swap_buffers)
               vk->ctx_driver->swap_buffers(vk->ctx_data);
         }
      }

      /* The group this frame made, for present_last() to replay. */
      if (     video_info->retain_output
            && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
      {
         vk->retained_light = 1 + (video_info->black_frame_insertion
               - video_info->bfi_dark_frames);
         vk->retained_dark  = video_info->bfi_dark_frames;
      }
   }

   /* Frame duping for Shader Subframes, don't combine with swap_interval > 1, BFI.
      Also, a major logical use of shader sub-frames will still be shader implemented BFI
      or even rolling scan bfi, so we need to protect the menu/ff/etc from bad flickering
      from improper settings, and unnecessary performance overhead for ff, screenshots etc. */
   if (      (video_info->shader_subframes > 1)
         &&  (backbuffer->image != VK_NULL_HANDLE)
         &&  (vk->context->flags & VK_CTX_FLAG_HAS_ACQUIRED_SWAPCHAIN)
         &&  !black_frame_insertion
         &&  !input_driver_nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(vk->flags & VK_FLAG_MENU_ENABLE))
         &&  !(vk->context->swap_interval > 1)
#ifdef HAVE_OPENXR
         &&  !(vk->flags & VK_FLAG_OPEN_XR)
#endif
         &&  (!(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK)))
   {
      vk->context->flags |= VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
      for (j = 1; j < (int) video_info->shader_subframes; j++)
      {
         for (c = 0; c < num_setup_chains; c++)
         {
            if (!setup_chains[c])
               continue;
            vulkan_filter_chain_set_shader_subframes(
                  setup_chains[c], video_info->shader_subframes);
            vulkan_filter_chain_set_current_shader_subframe(
                  setup_chains[c], j+1);
         }
         if (!vulkan_frame(vk, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
            return false;
         }
      }
      vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
   }


   /* Vulkan doesn't directly support swap_interval > 1,
    * so we fake it by duping out more frames. Shader subframes
      uses same concept but split above so sub_frame logic the
      same as the other apis that do support real swap_interval  */
   if (repeats_interval)
   {
      vk->context->flags |= VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
      for (k = 1; k < (int) vk->context->swap_interval; k++)
      {
         /* The same picture again: drawn anew it would run the shaders'
          * history and feedback on by a frame the core never made. Only
          * this frame's picture: one kept from an earlier frame is not
          * what a frame that had no image to draw in shows. */
         if (     !(retained_now && vulkan_present_retained_once(vk))
               && !vulkan_frame(vk, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
            return false;
         }
      }
      vk->context->flags &= ~VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK;
   }

#ifdef HAVE_OPENXR
   if (xr_inline)
      vulkan_openxr_end_frame(vk->context->xr,
            input_driver_nonblock_state ? 0 : video_info->headset_interval);
   else if (vk->context->xr)
      vulkan_openxr_host_poll(vk->context->xr);
   /* In place of the window's vsync: once a core frame, never under
    * fast-forward. */
   if (     vk->xr.paced
         && !(vk->context->flags & VK_CTX_FLAG_SWAP_INTERVAL_EMULATION_LOCK))
   {
      if (input_driver_nonblock_state)
         vulkan_openxr_pace_skip(vk->context->xr);
      else
         vulkan_openxr_pace_wait(vk->context->xr);
   }
#endif

   return true;
}

#ifdef HAVE_OPENXR
/* Tracked content is drawn from the map by the headset's host. */
static bool vulkan_set_vr_content_info(void *data,
      const video_vr_content_info_t *info)
{
   vk_t *vk = (vk_t*)data;
   (void)info;
   return vk && vk->context && vk->context->xr;
}
#endif /* HAVE_OPENXR */

static void vulkan_set_aspect_ratio(void *data, unsigned aspect_ratio_idx)
{
   vk_t *vk = (vk_t*)data;
   if (vk)
      vk->flags |= VK_FLAG_KEEP_ASPECT | VK_FLAG_SHOULD_RESIZE;
}

static void vulkan_apply_state_changes(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk)
      vk->flags |= VK_FLAG_SHOULD_RESIZE;
}

static void vulkan_show_mouse(void *data, bool state)
{
   vk_t                            *vk = (vk_t*)data;

   if (vk && vk->ctx_driver->show_mouse)
      vk->ctx_driver->show_mouse(vk->ctx_data, state);
}

static struct video_shader *vulkan_get_current_shader(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->filter_chain)
      return vulkan_filter_chain_get_preset((vulkan_filter_chain_t*)vk->filter_chain);
   return NULL;
}

static bool vulkan_get_current_sw_framebuffer(void *data,
      struct retro_framebuffer *framebuffer)
{
   struct vk_per_frame *chain = NULL;
   vk_t *vk                   = (vk_t*)data;
   vk->chain                  =
      &vk->swapchain[vk->context->current_frame_index];
   chain                      = vk->chain;

   /* No extent, no texture to lend: the core falls back to its own
    * buffer, and a zero-sized image is never asked for. */
   if (!framebuffer->width || !framebuffer->height)
      return false;

   /* A frame texture in video memory is remade in cached system memory
    * before it is lent: the core may read what it draws, and the frontend
    * reads a lent frame back to redraw it while paused, and reads from
    * write-combined video memory crawl. */
   if (     VIDEO_SCALE_W(chain->texture.dims) != framebuffer->width
         || VIDEO_SCALE_H(chain->texture.dims) != framebuffer->height
         || chain->texture.format != vk->tex_fmt
         || (chain->texture.type == VULKAN_TEXTURE_STAGING
            && vk->tex_fmt == VK_FORMAT_R5G6B5_UNORM_PACK16
            && chain->texture.stride != (size_t)framebuffer->width * 2)
         || (chain->texture.flags & VK_TEX_FLAG_BAR_MAPPED))
   {
      /* vulkan_create_texture() parks the old texture and its mapping
       * on the deferred list. If the core rendered the previous frame
       * through this callback, the cached frame still points at that
       * mapping: retire it first so a later cached re-render cannot
       * pick up a pointer into memory that is about to go. */
      video_driver_cached_frame_retire();
      vk->flags       |=  VK_FLAG_TEXTURE_FOR_LEND;
      chain->texture   = vulkan_create_texture(vk, &chain->texture,
            framebuffer->width, framebuffer->height, vk->tex_fmt,
            NULL, NULL, VULKAN_TEXTURE_STREAMED);
      vk->flags       &= ~VK_FLAG_TEXTURE_FOR_LEND;
      {
         struct vk_texture *texture = &chain->texture;
         VULKAN_MAP_TEXTURE(vk->context->device, texture, texture->mapped);
      }

      if (chain->texture.type == VULKAN_TEXTURE_STAGING)
      {
         chain->texture_optimal = vulkan_create_texture(
               vk,
               &chain->texture_optimal,
               framebuffer->width,
               framebuffer->height,
               chain->texture.format, /* Ensure we use the non-remapped format. */
               NULL, NULL, VULKAN_TEXTURE_DYNAMIC);
      }
      /* Sampled whenever it exists, and of the old format */
      else if (chain->texture_optimal.memory != VK_NULL_HANDLE)
         vulkan_texture_defer_copy(vk, &chain->texture_optimal);
   }

   /* If the driver picked a row pitch wider than width*bpp for this linear
    * image (i.e. the image has trailing per-row padding), decline the
    * direct-write SW framebuffer and let the core fall back to its own
    * tightly packed buffer. vulkan_frame() will then upload it row-by-row
    * via the slow path. We hit this on MoltenVK / Apple GPUs, where
    * buffer-backed MTLTextures require bytesPerRow to be aligned to 64 (or
    * 256 in the simulator), so vkGetImageSubresourceLayout reports a
    * padded rowPitch for "awkward" widths. Spec-correct host writes at the
    * reported rowPitch *should* be readable by the GPU sampler at the same
    * stride on any conformant driver, but in practice this is fragile on
    * Apple platforms and produces sheared output. The check is a pure
    * runtime test, so non-Apple drivers that report rowPitch == width*bpp
    * (the overwhelming majority for retro-friendly widths) keep the
    * direct-write fast path unchanged. */
   {
      unsigned bpp = vulkan_format_to_bpp(chain->texture.format);
      if (chain->texture.stride != (size_t)framebuffer->width * bpp)
         return false;
   }

   /* The core draws in it from here on */
   vulkan_frame_texture_settle(vk, vk->context->current_frame_index);
   framebuffer->data         = chain->texture.mapped;
   framebuffer->pitch        = chain->texture.stride;
   framebuffer->format       = vk->video.source_fp16
      ? RETRO_PIXEL_FORMAT_SCRGB_RGBA16F : (vk->video.source_hdr10
      ? RETRO_PIXEL_FORMAT_HDR10_2101010 : (vk->video.source_10bit
      ? RETRO_PIXEL_FORMAT_XRGB2101010 : (vk->video.rgb32
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565)));
   framebuffer->memory_flags = 0;

   if (vk->context->memory_properties.memoryTypes[
         chain->texture.memory_type].propertyFlags &
         VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
      framebuffer->memory_flags |= RETRO_MEMORY_TYPE_CACHED;

   return true;
}

static bool vulkan_get_hw_render_interface(void *data,
      const struct retro_hw_render_interface **iface)
{
   vk_t *vk = (vk_t*)data;
   *iface   = (const struct retro_hw_render_interface*)&vulkan_hw_iface;
   return ((vk->flags & VK_FLAG_HW_ENABLE) > 0);
}

static void *vulkan_menu_frame(void *data,
      const void *frame, bool rgb32, unsigned dims,
      float alpha, bool lend, size_t *pitch)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   size_t y;
   unsigned stride;
   uint8_t *ptr                          = NULL;
   uint8_t *dst                          = NULL;
   const uint8_t *src                    = NULL;
   vk_t *vk                              = (vk_t*)data;
   unsigned idx                          = 0;
   struct vk_texture *texture            = NULL;
   struct vk_texture *texture_optimal    = NULL;
   VkFormat fmt                          = VK_FORMAT_B8G8R8A8_UNORM;
   bool do_memcpy                        = true;
   bool loaned                           = false;
   const VkComponentMapping *ptr_swizzle = NULL;

   if (!vk || !width || !height || (!lend && !frame))
      return NULL;

   idx = vk->context->current_frame_index;
   if (vk->menu.loan)
   {
      loaned = !lend && frame == vk->menu.loan
         && dims == vk->menu.loan_dims && rgb32 == vk->menu.loan_rgb32
         && idx == vk->menu.loan_index;
      if (!loaned)
      {
         struct vk_texture *old = &vk->menu.textures[vk->menu.loan_index];
         bool stale = frame == vk->menu.loan;
         vkUnmapMemory(vk->context->device, old->memory);
         old->mapped = NULL;
         vk->menu.loan = NULL;
         if (stale)
            return NULL;
      }
   }

   if (!rgb32)
   {
       bool supported = loaned;
       if (!supported)
       {
          VkFormatProperties formatProperties;
          const VkFormatFeatureFlags required =
               VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
             | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
          vkGetPhysicalDeviceFormatProperties(vk->context->gpu,
                VK_FORMAT_B4G4R4A4_UNORM_PACK16, &formatProperties);
          supported = (formatProperties.optimalTilingFeatures & required)
             == required;
       }
       if (supported)
       {
          static const VkComponentMapping br_swizzle =
          {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_A};
          /* B4G4R4A4 must be supported, but R4G4B4A4 is optional,
           * just apply the swizzle in the image view instead. */
          fmt          = VK_FORMAT_B4G4R4A4_UNORM_PACK16;
          ptr_swizzle  = &br_swizzle;
       }
       else
           do_memcpy   = false;
   }

   if (lend && !do_memcpy)
      return NULL;

   idx                 = vk->context->current_frame_index;
   texture             = &vk->menu.textures[idx];
   texture_optimal     = &vk->menu.textures_optimal[idx];

   if (!lend)
   {
      unsigned i;
      if (vk->menu.upload)
      {
         vk->menu.dirty[vk->menu.last_index] = false;
         vk->frame_mem[vk->menu.upload - 1].index = -1;
         vk->menu.upload = 0;
      }
      for (i = 0; do_memcpy && i < VK_FRAME_MEM_MAX; i++)
      {
         struct vk_frame_mem *fm = &vk->frame_mem[i];
         size_t row = (size_t)width * (rgb32 ? 4 : 2);
         if (!fm->menu || frame != fm->tex.mapped || fm->tex.size / height < row)
            continue;
         *texture_optimal = vulkan_create_texture(vk,
               texture_optimal->memory ? texture_optimal : NULL,
               width, height, fmt, NULL, ptr_swizzle, VULKAN_TEXTURE_DYNAMIC);
         if (!texture_optimal->memory)
            return NULL;
         if (fm->tex.flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
         {
            VkMappedMemoryRange range;
            range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
            range.pNext = NULL;
            range.memory = fm->tex.memory;
            range.offset = 0;
            range.size = VK_WHOLE_SIZE;
            vkFlushMappedMemoryRanges(vk->context->device, 1, &range);
         }
         vk->menu.upload_tex = fm->tex;
         vk->menu.upload_tex.dims = dims;
         vk->menu.upload_tex.stride = row;
         vk->menu.upload_tex.format = fmt;
         fm->index = -2;
         vk->menu.upload = i + 1;
         vk->menu.last_index = idx;
         vk->menu.alpha = alpha;
         vk->menu.dirty[idx] = true;
         return NULL;
      }
   }

   if (!loaned)
   {
      *texture         = vulkan_create_texture(vk,
           texture->memory
         ? texture
         : NULL,
         width,
         height,
         fmt,
         NULL,
         ptr_swizzle,
           texture_optimal->memory
         ? VULKAN_TEXTURE_STAGING
         : VULKAN_TEXTURE_STREAMED);

      if (!texture->memory || vkMapMemory(vk->context->device,
               texture->memory, 0, VK_WHOLE_SIZE, 0,
               (void**)&ptr) != VK_SUCCESS)
         return NULL;
      ptr += texture->offset;
   }
   else
      ptr = (uint8_t*)vk->menu.loan;

   if (lend)
   {
      texture->mapped     = ptr;
      vk->menu.loan       = ptr;
      vk->menu.loan_dims  = dims;
      vk->menu.loan_index = idx;
      vk->menu.loan_rgb32 = rgb32;
      *pitch              = texture->stride;
      return ptr;
   }

   dst       = ptr;
   src       = (const uint8_t*)frame;
   stride    = (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t)) * width;

   if (loaned)
      vk->menu.loan = NULL;
   else if (do_memcpy)
   {
      for (y = 0; y < height; y++, dst += texture->stride, src += stride)
         memcpy(dst, src, stride);
   }
   else
   {
      for (y = 0; y < height; y++, dst += texture->stride, src += stride)
      {
         size_t x;
         uint16_t *srcpix = (uint16_t*)src;
         uint32_t *dstpix = (uint32_t*)dst;
         for (x = 0; x < width; x++, srcpix++, dstpix++)
         {
            uint32_t pix = *srcpix;
            *dstpix      = (
                  (pix & 0xf000) >>  8)
               | ((pix & 0x0f00) <<  4)
               | ((pix & 0x00f0) << 16)
               | ((pix & 0x000f) << 28);
         }
      }
   }

   vk->menu.alpha      = alpha;
   vk->menu.last_index = idx;

   if (texture->type == VULKAN_TEXTURE_STAGING)
      *texture_optimal = vulkan_create_texture(vk,
              texture_optimal->memory
            ? texture_optimal
            : NULL,
            width,
            height,
            fmt,
            NULL,
            ptr_swizzle,
            VULKAN_TEXTURE_DYNAMIC);
   if ((texture->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT) && texture->memory != VK_NULL_HANDLE)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = texture->memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkFlushMappedMemoryRanges(vk->context->device, 1, &range);
   }

   vkUnmapMemory(vk->context->device, texture->memory);
   texture->mapped = NULL;
   vk->menu.dirty[idx] = true;
   return NULL;
}

static void vulkan_set_texture_frame(void *data, const void *frame,
      bool rgb32, unsigned dims, float alpha)
{
   vulkan_menu_frame(data, frame, rgb32, dims, alpha, false, NULL);
}

static void *vulkan_get_menu_framebuffer(void *data, bool rgb32,
      unsigned dims, size_t *pitch)
{
   if (!pitch)
      return NULL;
   return vulkan_menu_frame(data, NULL, rgb32, dims, 0.0f, true, pitch);
}

static void vulkan_set_texture_enable(void *data, bool state, bool fullscreen)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return;

   if (state)
      vk->flags        |=  VK_FLAG_MENU_ENABLE;
   else
      vk->flags        &= ~VK_FLAG_MENU_ENABLE;
   if (fullscreen)
      vk->flags        |=  VK_FLAG_MENU_FULLSCREEN;
   else
      vk->flags        &= ~VK_FLAG_MENU_FULLSCREEN;
}

#define VK_T0 0xff000000u
#define VK_T1 0xffffffffu

static uintptr_t vulkan_load_texture_planar(vk_t *vk,
      const struct texture_image *image,
      enum texture_filter_type filter_type);

static void vulkan_media_texture_changed(vk_t *vk, uintptr_t id, bool uploaded)
{
   unsigned i;
   if (!vk) return;
   for (i = 0; i < 2; i++)
      if (vk->media_history_texture[i] == id) vk->media_history[i].copies = 0;
   if (uploaded || vk->media_last_texture == id)
      vk->media_last_texture = uploaded ? id : 0;
}

static void vulkan_set_texture_filter(struct vk_texture *texture,
      enum texture_filter_type filter_type)
{
   bool has_mips = (texture->flags & VK_TEX_FLAG_MIPMAP) != 0;
   texture->flags &= ~(VK_TEX_FLAG_DEFAULT_SMOOTH
                     | VK_TEX_FLAG_MIPMAP);
   if (filter_type == TEXTURE_FILTER_MIPMAP_LINEAR || filter_type ==
         TEXTURE_FILTER_LINEAR)
      texture->flags |= VK_TEX_FLAG_DEFAULT_SMOOTH;
   if (filter_type == TEXTURE_FILTER_MIPMAP_LINEAR && has_mips)
      texture->flags |= VK_TEX_FLAG_MIPMAP;
}

static uintptr_t vulkan_load_texture_internal(vk_t *vk, void *data,
      enum texture_filter_type filter_type)
{
   struct vk_texture *texture  = NULL;
   struct texture_image *image = (struct texture_image*)data;
   if (!image)
      return 0;
   if (image->planar)
      return vulkan_load_texture_planar(vk, image, filter_type);

   if (!(texture = (struct vk_texture*)calloc(1, sizeof(*texture))))
      return 0;

   if (!image->pixels || !image->width || !image->height)
   {
      /* Create a dummy texture instead. */
      static const uint32_t checkerboard[] = {
         VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1,
         VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0,
         VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1,
         VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0,
         VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1,
         VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0,
         VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1,
         VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0, VK_T1, VK_T0,
      };
      *texture                = vulkan_create_texture(vk, NULL,
            8, 8, VK_FORMAT_B8G8R8A8_UNORM,
            checkerboard, NULL, VULKAN_TEXTURE_STATIC);
      texture->flags         &= ~(VK_TEX_FLAG_DEFAULT_SMOOTH
                                | VK_TEX_FLAG_MIPMAP);
   }
   else
   {
      VkFormat        tex_fmt = VK_FORMAT_B8G8R8A8_UNORM;
      VkComponentMapping swz;
      const VkComponentMapping *pswz = NULL;
      if (image->fp16)
         tex_fmt = VK_FORMAT_R16G16B16A16_SFLOAT; /* R,G,B,A as stored */
      else if (image->pix10)
      {
         /* Same portability handling as the source frame: prefer the ARGB
          * ordering, else A2B10G10R10 + red<->blue view swizzle. */
         tex_fmt = vulkan_pick_10bit_sampled_format(vk->context->gpu, &swz);
         pswz    = &swz;
      }
      /* A plain sampler never uses the lower levels. Avoid allocating
       * and blitting them on upload and subsequent media updates. */
      *texture = vulkan_create_texture_ex(vk, NULL,
            image->width, image->height,
            tex_fmt, image->pixels, pswz, VULKAN_TEXTURE_STATIC,
            filter_type == TEXTURE_FILTER_MIPMAP_LINEAR ||
            filter_type == TEXTURE_FILTER_MIPMAP_NEAREST, NULL);
      vulkan_set_texture_filter(texture, filter_type);
   }

   /* Not made, or made and not uploaded: refused, not handed out */
   if (texture->image == VK_NULL_HANDLE)
   {
      free(texture);
      return 0;
   }
   vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   return (uintptr_t)texture;
}

#ifdef HAVE_THREADS
typedef struct
{
   vk_t                            *vk;
   void                            *image;
   const struct texture_compressed *tc;
   uintptr_t                        handle;
   enum texture_filter_type         filter_type;
} vulkan_texture_cmd_t;
#endif

/* Inner unload function.  Parks the texture on the deferred list;
 * actual destruction happens on the frame-recording thread once a
 * full swapchain cycle of submissions has passed, or at the next
 * queue-idle flush point (swapchain recreation, driver teardown). */
static void vulkan_unload_texture_internal(vk_t *vk, uintptr_t handle)
{
   struct vk_texture *texture = (struct vk_texture*)handle;
   if (!texture || !vk || !vk->context)
      return;

   vulkan_media_texture_changed(vk, handle, false);

   /* Parked, never destroyed here: see the deferred list. With no
    * device the texture's GPU objects went with it. */
   if (vk->context->device)
      vulkan_deferred_textures_push(vk, texture);
   else
      free(texture);
}

#ifdef HAVE_THREADS
/* Wrap function invoked on the video thread via
 * CMD_CUSTOM_COMMAND.  Returns 0 (ignored). */
static uintptr_t vulkan_texture_unload_wrap(void *data)
{
   vulkan_texture_cmd_t *cmd = (vulkan_texture_cmd_t*)data;
   vulkan_unload_texture_internal(cmd->vk, cmd->handle);
   return 0;
}
#endif

static void vulkan_unload_texture(void *data,
      bool threaded, uintptr_t handle)
{
   vk_t *vk = (vk_t*)data;
   if (!handle)
      return;

#ifdef HAVE_THREADS
   /* When threaded video is active, dispatch the release to the
    * video thread, as the load and the update are. The inner function
    * only parks the texture, which any thread may do; this keeps the
    * unload in order with the uploads the same caller dispatched
    * before it. */
   if (threaded)
   {
      vulkan_texture_cmd_t cmd;
      cmd.vk     = vk;
      cmd.handle = handle;
      video_thread_texture_handle(&cmd, vulkan_texture_unload_wrap);
      return;
   }
#endif

   vulkan_unload_texture_internal(vk, handle);
}

/* In-place update of a texture vulkan_load_texture made. The image
 * stays; its stream state (created here on the first update) holds
 * two mapped host-visible staging buffers, and each update writes one
 * whose last copy has retired, records a copy into level 0 as a
 * one-shot command buffer and submits it with the slot's own fence.
 * The barrier out of shader read orders the copy after every frame
 * already submitted on the queue, and queue order puts it ahead of
 * the frame recorded next. Neither slot free means the GPU is more
 * than two updates behind: the frame is dropped and the texture keeps
 * what it shows. Frame-recording thread only. */
/* The in-place update state of @texture, made on first use. NULL when
 * the texture cannot be updated in place or its state failed to build;
 * a half-built state stays on the list for the texture's retirement. */
static struct vk_stream_state *vulkan_stream_state_get(vk_t *vk,
      struct vk_texture *texture)
{
   struct vk_stream_state *st = vk->stream_states;
   VkDevice device;
   unsigned i;

   if (     !vk->context || !texture
         || texture->image == VK_NULL_HANDLE
         || texture->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
         || (     vulkan_format_to_bpp(texture->format) != 4
               && vulkan_format_to_bpp(texture->format) != 8))
      return NULL;

   device = vk->context->device;

   while (st && st->texture != texture)
      st = st->next;
   /* A planar texture's slots hold planes, not texels */
   if (st && st->pool != VK_NULL_HANDLE)
      return NULL;
   if (st)
      return (   st->fence[VK_STREAM_SLOTS - 1] == VK_NULL_HANDLE
              || !st->staging[VK_STREAM_SLOTS - 1].mapped
              || st->cmd[0] == VK_NULL_HANDLE) ? NULL : st;
   {
      VkFenceCreateInfo fence_info;
      VkCommandBufferAllocateInfo cmd_info;
      fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
      fence_info.pNext = NULL;
      fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      if (!(st = (struct vk_stream_state*)calloc(1, sizeof(*st))))
         return NULL;
      st->texture = texture;
      cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
      cmd_info.pNext              = NULL;
      cmd_info.commandPool        = vk->staging_pool;
      cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      cmd_info.commandBufferCount = VK_STREAM_SLOTS;
      st->next          = vk->stream_states;
      vk->stream_states = st;
      if (vkAllocateCommandBuffers(device, &cmd_info, st->cmd) != VK_SUCCESS)
      {
         st->cmd[0] = VK_NULL_HANDLE;
         return NULL;
      }
      for (i = 0; i < VK_STREAM_SLOTS; i++)
      {
         st->staging[i] = vulkan_create_texture(vk, NULL,
               VIDEO_SCALE_W(texture->dims), VIDEO_SCALE_H(texture->dims),
               texture->format,
               NULL, NULL, VULKAN_TEXTURE_STAGING);
         if (     st->staging[i].memory == VK_NULL_HANDLE
               || vkCreateFence(device, &fence_info, NULL,
                     &st->fence[i]) != VK_SUCCESS
               || vkMapMemory(device, st->staging[i].memory,
                     st->staging[i].offset, VK_WHOLE_SIZE, 0,
                     &st->staging[i].mapped) != VK_SUCCESS)
            return NULL;
      }
   }
   return st;
}

/* Slot @slot's recorded command buffer submitted with the slot's
 * fence, after any batched upload. */
static enum video_texture_update vulkan_stream_submit(vk_t *vk,
      struct vk_stream_state *st, unsigned slot)
{
   VkSubmitInfo submit_info;
   VkResult res;
   VkDevice device = vk->context->device;

   submit_info.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                = NULL;
   submit_info.waitSemaphoreCount   = 0;
   submit_info.pWaitSemaphores      = NULL;
   submit_info.pWaitDstStageMask    = NULL;
   submit_info.commandBufferCount   = 1;
   submit_info.pCommandBuffers      = &st->cmd[slot];
   submit_info.signalSemaphoreCount = 0;
   submit_info.pSignalSemaphores    = NULL;

   /* The texture's own upload, if still batched, goes first */
   vulkan_upload_batch_submit(vk);
   if (vkResetFences(device, 1, &st->fence[slot]) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   res = vkQueueSubmit(vk->context->queue, 1, &submit_info, st->fence[slot]);
   /* Refused with the fence reset: nothing would signal it and the
    * slot would stay busy, so an empty submission signals it instead;
    * a device that refuses that too is lost. */
   if (res != VK_SUCCESS)
      vulkan_check_device_lost(vk, vulkan_queue_signal_fence(
               vk->context->queue, st->fence[slot]));
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
   if (res != VK_SUCCESS)
   {
      vulkan_check_device_lost(vk, res);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* The planar staging layout: a header of VK_PLANAR_HEADER words the
 * shader reads its parameters from, then luma rows of the width, then
 * the two chroma planes rows of half of it, all tightly packed */
#define VK_PLANAR_HEADER VULKAN_VIDEO_HEADER_WORDS

/* Bytes of a planar staging buffer for a frame of @dims */
static size_t vulkan_planar_size(unsigned dims)
{
   size_t cw = (VIDEO_SCALE_W(dims) + 1) / 2;
   size_t ch = (VIDEO_SCALE_H(dims) + 1) / 2;
   return VK_PLANAR_HEADER * 4 + VIDEO_SCALE_AREA(dims) + 2 * cw * ch;
}

/* The update state of planar @texture, made on first use: two slots,
 * each a mapped staging buffer of planes, a command buffer, a fence
 * and a descriptor set that points the compute shader at that buffer
 * and the texture. NULL when it cannot be built; a half-built state
 * stays on the list for the texture's retirement. */
static struct vk_stream_state *vulkan_planar_state_get(vk_t *vk,
      struct vk_texture *texture)
{
   struct vk_stream_state *st = vk->stream_states;
   VkFenceCreateInfo fence_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkDescriptorPoolSize sizes[4];
   VkDescriptorPoolCreateInfo pool_info;
   VkDescriptorSetAllocateInfo set_info;
   VkDescriptorSetLayout layouts[VK_STREAM_SLOTS];
   VkDevice device = vk->context->device;
   size_t len      = vulkan_planar_size(texture->dims);
   unsigned i;

   while (st && st->texture != texture)
      st = st->next;
   if (st)
      return (   st->pool == VK_NULL_HANDLE || st->import
              || st->set[VK_STREAM_SLOTS - 1] == VK_NULL_HANDLE) ? NULL : st;

   if (!(st = (struct vk_stream_state*)calloc(1, sizeof(*st))))
      return NULL;
   st->texture       = texture;
   st->next          = vk->stream_states;
   vk->stream_states = st;

   fence_info.sType            = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence_info.pNext            = NULL;
   fence_info.flags            = VK_FENCE_CREATE_SIGNALED_BIT;
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.pNext              = NULL;
   cmd_info.commandPool        = vk->staging_pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = VK_STREAM_SLOTS;
   if (vkAllocateCommandBuffers(device, &cmd_info, st->cmd) != VK_SUCCESS)
   {
      st->cmd[0] = VK_NULL_HANDLE;
      return NULL;
   }

   sizes[0].type              = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   sizes[0].descriptorCount   = VK_STREAM_SLOTS;
   sizes[1].type              = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   sizes[1].descriptorCount   = VK_STREAM_SLOTS;
   pool_info.sType            = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool_info.pNext            = NULL;
   pool_info.flags            = 0;
   pool_info.maxSets          = VK_STREAM_SLOTS;
   sizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[2].descriptorCount = 2 * VK_STREAM_SLOTS;
   sizes[3].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   sizes[3].descriptorCount = VK_STREAM_SLOTS;
   pool_info.poolSizeCount    = 4;
   pool_info.pPoolSizes       = sizes;
   if (vkCreateDescriptorPool(device, &pool_info, NULL, &st->pool)
         != VK_SUCCESS)
   {
      st->pool = VK_NULL_HANDLE;
      return NULL;
   }
   for (i = 0; i < VK_STREAM_SLOTS; i++)
      layouts[i]                = vk->pipelines.set_layout;
   set_info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   set_info.pNext              = NULL;
   set_info.descriptorPool     = st->pool;
   set_info.descriptorSetCount = VK_STREAM_SLOTS;
   set_info.pSetLayouts        = layouts;
   if (vkAllocateDescriptorSets(device, &set_info, st->set) != VK_SUCCESS)
   {
      st->set[VK_STREAM_SLOTS - 1] = VK_NULL_HANDLE;
      return NULL;
   }

   for (i = 0; i < VK_STREAM_SLOTS; i++)
   {
      VkDescriptorImageInfo image_info;
      VkDescriptorBufferInfo buffer_info;
      VkWriteDescriptorSet writes[2];
      /* One byte texels, so the buffer is @len bytes */
      st->staging[i] = vulkan_create_texture(vk, NULL,
            (unsigned)len, 1, VK_FORMAT_R8_UNORM,
            NULL, NULL, VULKAN_TEXTURE_STAGING);
      if (     st->staging[i].memory == VK_NULL_HANDLE
            || vkCreateFence(device, &fence_info, NULL,
                  &st->fence[i]) != VK_SUCCESS
            || vkMapMemory(device, st->staging[i].memory,
                  st->staging[i].offset, VK_WHOLE_SIZE, 0,
                  &st->staging[i].mapped) != VK_SUCCESS)
      {
         st->set[VK_STREAM_SLOTS - 1] = VK_NULL_HANDLE;
         return NULL;
      }
      image_info.sampler          = VK_NULL_HANDLE;
      image_info.imageView        = texture->view;
      st->media_target[i] = texture->view;
      image_info.imageLayout      = VK_IMAGE_LAYOUT_GENERAL;
      buffer_info.buffer          = st->staging[i].buffer;
      buffer_info.offset          = 0;
      buffer_info.range           = VK_WHOLE_SIZE;
      writes[0].sType             = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].pNext             = NULL;
      writes[0].dstSet            = st->set[i];
      writes[0].dstBinding        = 3;
      writes[0].dstArrayElement   = 0;
      writes[0].descriptorCount   = 1;
      writes[0].descriptorType    = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[0].pImageInfo        = &image_info;
      writes[0].pBufferInfo       = NULL;
      writes[0].pTexelBufferView  = NULL;
      writes[1]                   = writes[0];
      writes[1].dstBinding        = 4;
      writes[1].descriptorType    = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pImageInfo        = NULL;
      writes[1].pBufferInfo       = &buffer_info;
      vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
   }
   return st;
}

/* A planar frame into @texture: the planes copied once, into a slot's
 * staging buffer whose last conversion has retired, and converted
 * there by yuv420_to_rgba8888 straight into the texture - one copy
 * into memory the GPU reads, no CPU conversion, no intermediate
 * image. Neither slot free: the frame is dropped. */
static enum video_texture_update vulkan_planar_atlas_update(vk_t *vk,
      struct vk_texture *texture, const struct texture_image *image);

static enum video_texture_update vulkan_update_texture_planar(vk_t *vk,
      struct vk_texture *texture, const struct texture_image *image)
{
   enum video_texture_update result;
   const struct texture_planar *tp = image->planar;
   struct vk_stream_state *st;
   struct vk_texture *destination;
   VkCommandBufferBeginInfo begin_info;
   VkCommandBuffer cmd;
   VkDevice device;
   uint32_t *hdr;
   uint8_t *dst;
   float coef[6];
   unsigned w  = image->width;
   unsigned h  = image->height;
   unsigned cw = (w + 1) / 2;
   unsigned ch = (h + 1) / 2;
   unsigned slot, x, y, i;
   size_t y_off, cb_off, cr_off;

   if (     !tp || !tp->planes[0] || !tp->planes[1] || !tp->planes[2]
         || !tp->chroma_step
         || VIDEO_SCALE_W(texture->dims) != w
         || VIDEO_SCALE_H(texture->dims) != h
         || vk->pipelines.yuv420_to_rgba8888 == VK_NULL_HANDLE
         || !(st = vulkan_planar_state_get(vk, texture)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (texture->planar_source
         && (!texture->planar_atlas || !texture->planar_atlas->resolving))
   {
      result = vulkan_planar_atlas_update(vk, texture, image);
      if (result != VIDEO_TEXTURE_UPDATE_REFUSED) return result;
   }

   device = vk->context->device;
   slot   = st->next_slot;
   if (vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
   {
      slot ^= 1;
      if (vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
         return VIDEO_TEXTURE_UPDATE_DROPPED;
   }
   st->next_slot = slot ^ 1;
   destination = vulkan_media_writable(vk, texture);
   if (!destination)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   vulkan_media_storage_target(vk, st, slot, destination);


   y_off  = VK_PLANAR_HEADER * 4;
   cb_off = y_off + (size_t)w * h;
   cr_off = cb_off + (size_t)cw * ch;
   hdr    = (uint32_t*)st->staging[slot].mapped;
   dst    = (uint8_t*)hdr;
   image_yuv_coefficients(tp->yuv, coef);
   hdr[0] = w;
   hdr[1] = h;
   hdr[2] = (uint32_t)y_off;
   hdr[3] = w;
   hdr[4] = (uint32_t)cb_off;
   hdr[5] = (uint32_t)cr_off;
   hdr[6] = cw;
   hdr[7] = 1;
   hdr[14] = 1;
   hdr[15] = !!(tp->yuv & IMAGE_YUV_FLAG_FULL_RANGE);
   memset(&hdr[16], 0, 4 * sizeof(uint32_t));
   for (i = 0; i < 6; i++)
      memcpy(&hdr[8 + i], &coef[i], sizeof(float));
   for (y = 0; y < h; y++)
      memcpy(dst + y_off + (size_t)y * w,
            tp->planes[0] + (size_t)y * tp->strides[0], w);
   for (y = 0; y < ch; y++)
   {
      const uint8_t *cb = tp->planes[1] + (size_t)y * tp->strides[1];
      const uint8_t *cr = tp->planes[2] + (size_t)y * tp->strides[2];
      uint8_t *ob       = dst + cb_off + (size_t)y * cw;
      uint8_t *oc       = dst + cr_off + (size_t)y * cw;
      if (tp->chroma_step == 1)
      {
         memcpy(ob, cb, cw);
         memcpy(oc, cr, cw);
      }
      else
         for (x = 0; x < cw; x++)
         {
            ob[x] = cb[x * tp->chroma_step];
            oc[x] = cr[x * tp->chroma_step];
         }
   }

   if (st->staging[slot].flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = st->staging[slot].memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkFlushMappedMemoryRanges(device, 1, &range);
   }

   cmd = st->cmd[slot];
   begin_info.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext            = NULL;
   begin_info.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo = NULL;
   if (     vkResetCommandBuffer(cmd, 0) != VK_SUCCESS
         || vkBeginCommandBuffer(cmd, &begin_info) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   /* Every texel is written: what the texture held goes */
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         destination->layout, VK_IMAGE_LAYOUT_GENERAL,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_READ_BIT,
         VK_ACCESS_SHADER_WRITE_BIT,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         vk->pipelines.yuv420_to_rgba8888);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         vk->pipelines.layout, 0, 1, &st->set[slot], 0, NULL);
   vkCmdDispatch(cmd, (cw + 7) / 8, (ch + 7) / 8, 1);
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   result = vulkan_stream_submit(vk, st, slot);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
   {
      vulkan_media_publish(texture, destination);
      texture->planar_source = true;
      if (texture->planar_atlas) texture->planar_atlas->pending = false;
      vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   }
   return result;
}

static void vulkan_planar_atlas_free(VkDevice device, struct vk_texture *texture)
{
   struct vk_planar_atlas *atlas = texture->planar_atlas;
   unsigned i;
   if (!atlas)
      return;
   texture->planar_atlas = NULL;
   for (i = 0; i < VK_PLANAR_ATLAS_SLOTS; i++)
      vulkan_destroy_texture(device, &atlas->slots[i].texture);
   free(atlas);
}

/* Host writes require completed readers, not merely queue ordering. The
 * current unsubmitted frame is held by serial even after acquire reset its fence. */
static bool vulkan_planar_atlas_idle(vk_t *vk, struct vk_planar_atlas_slot *slot)
{
   unsigned i;
   if (slot->conversion)
   {
      if (vkGetFenceStatus(vk->context->device, slot->conversion) != VK_SUCCESS)
         return false;
      slot->conversion = VK_NULL_HANDLE;
   }
   if (slot->readers && slot->serial > vk->media_submit_serial)
      return false;
   for (i = 0; i < 64; i++)
   {
      uint64_t bit = ((uint64_t)1) << i;
      if (!(slot->readers & bit))
         continue;
      if (i >= vk->context->num_swapchain_images ||
          (!vk->context->swapchain_fences_signalled[i] && i == vk->context->current_frame_index) ||
          (vk->context->swapchain_fences_signalled[i] &&
           vkGetFenceStatus(vk->context->device, vk->context->swapchain_fences[i]) == VK_SUCCESS))
         slot->readers &= ~bit;
   }
   return !slot->readers;
}

static enum video_texture_update vulkan_planar_atlas_update(vk_t *vk, struct vk_texture *texture,
                                                            const struct texture_image *image)
{
   struct vk_planar_atlas *atlas = texture->planar_atlas;
   struct vk_planar_atlas_slot *slot = NULL;
   const struct texture_planar *planes = image->planar;
   unsigned w = image->width, h = image->height, ch = (h + 1) / 2;
   unsigned i, row, x, index = 0;
   uint8_t *out;
   if (!vk->media_shader_enabled || vk->context->current_frame_index >= 64 ||
       !texture->planar_draw_serial || texture->planar_draw_serial < vk->media_submit_serial ||
       (!vk->media_planar_chain[0] && !vk->media_planar_chain[1]))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!atlas)
   {
      atlas = (struct vk_planar_atlas *)calloc(1, sizeof(*atlas));
      if (!atlas)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      atlas->driver = vk;
      texture->planar_atlas = atlas;
   }
   if (!atlas->tried)
   {
      VkFormatProperties properties;
      unsigned height = h + 2 * ch + 1;
      atlas->tried = true;
      vkGetPhysicalDeviceFormatProperties(vk->context->gpu, VK_FORMAT_R8_UNORM, &properties);
      if (!(properties.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) ||
          height > vk->context->gpu_properties.limits.maxImageDimension2D || height > 65535)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      for (i = 0; i < VK_PLANAR_ATLAS_SLOTS; i++)
      {
         struct vk_texture *t = &atlas->slots[i].texture;
         *t = vulkan_create_texture(vk, NULL, w, height, VK_FORMAT_R8_UNORM, NULL, NULL,
                                    VULKAN_TEXTURE_STREAMED);
         /* CPU planar consumers use unsigned byte strides. Refuse an
          * unrepresentable pitch before accepting the atlas slot. */
         if (!t->image || !t->view || !t->memory || t->stride > UINT_MAX ||
             vkMapMemory(vk->context->device, t->memory, 0, VK_WHOLE_SIZE, 0, &t->mapped) !=
                 VK_SUCCESS)
            break;
      }
      atlas->ready = i == VK_PLANAR_ATLAS_SLOTS;
      if (!atlas->ready)
         for (i = 0; i < VK_PLANAR_ATLAS_SLOTS; i++)
            vulkan_destroy_texture(vk->context->device, &atlas->slots[i].texture);
   }
   if (!atlas->ready)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   for (i = 0; i < VK_PLANAR_ATLAS_SLOTS; i++)
   {
      index = (atlas->current + 1 + i) % VK_PLANAR_ATLAS_SLOTS;
      if (vulkan_planar_atlas_idle(vk, &atlas->slots[index]))
      {
         slot = &atlas->slots[index];
         break;
      }
   }
   if (!slot)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   out = (uint8_t *)slot->texture.mapped + slot->texture.offset;
   for (row = 0; row < h; row++)
      memcpy(out + row * slot->texture.stride, planes->planes[0] + (size_t)row * planes->strides[0],
             w);
   for (row = 0; row < ch; row++)
   {
      const uint8_t *u = planes->planes[1] + (size_t)row * planes->strides[1];
      const uint8_t *v = planes->planes[2] + (size_t)row * planes->strides[2];
      uint8_t *du = out + (h + row) * slot->texture.stride;
      uint8_t *dv = out + (h + ch + row) * slot->texture.stride;
      unsigned cw = (w + 1) / 2;
      if (planes->chroma_step == 1)
      {
         memcpy(du, u, cw);
         memcpy(dv, v, cw);
      }
      else
         for (x = 0; x < cw; x++)
         {
            du[x] = u[(size_t)x * planes->chroma_step];
            dv[x] = v[(size_t)x * planes->chroma_step];
         }
   }
   out[(h + 2 * ch) * slot->texture.stride] = ((planes->yuv & IMAGE_YUV_FLAG_BT709) ? 2 : 0) |
                                              ((planes->yuv & IMAGE_YUV_FLAG_FULL_RANGE) ? 1 : 0);
   if (slot->texture.flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      memset(&range, 0, sizeof(range));
      range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.memory = slot->texture.memory;
      range.size = VK_WHOLE_SIZE;
      if (vkFlushMappedMemoryRanges(vk->context->device, 1, &range) != VK_SUCCESS)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   atlas->current = index;
   atlas->flags = planes->yuv;
   atlas->pending = true;
   vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* Read already uploaded planes in place. Only the first, unsubmitted
 * transition to GENERAL needs the CPU fallback; concurrent reads are safe. */
static enum video_texture_update vulkan_planar_materialize_gpu(vk_t *vk,
      struct vk_texture *texture)
{
   struct vk_planar_atlas *atlas = texture->planar_atlas;
   struct vk_planar_atlas_slot *source = &atlas->slots[atlas->current];
   struct vk_stream_state *st;
   struct vk_texture *destination;
   VkDescriptorImageInfo input;
   VkWriteDescriptorSet write;
   VkCommandBufferBeginInfo begin;
   VkCommandBuffer cmd;
   uint32_t header[VK_PLANAR_HEADER];
   float coef[6];
   unsigned slot, i;
   unsigned w = VIDEO_SCALE_W(texture->dims);
   unsigned h = VIDEO_SCALE_H(texture->dims);
   enum video_texture_update result;
   if (!vk->pipelines.yuv_atlas_to_rgba8888 || !vk->samplers.nearest
         || source->layout_serial > vk->media_submit_serial
         || !(st = vulkan_planar_state_get(vk, texture)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   slot = st->next_slot;
   if (vkGetFenceStatus(vk->context->device, st->fence[slot]) != VK_SUCCESS)
   {
      slot ^= 1;
      if (vkGetFenceStatus(vk->context->device, st->fence[slot]) != VK_SUCCESS)
         return VIDEO_TEXTURE_UPDATE_DROPPED;
   }
   destination = vulkan_media_writable(vk, texture);
   if (!destination)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   vulkan_media_storage_target(vk, st, slot, destination);
   memset(&input, 0, sizeof(input));
   input.sampler = vk->samplers.nearest;
   input.imageView = source->texture.view;
   input.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
   memset(&write, 0, sizeof(write));
   write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   write.dstSet = st->set[slot];
   write.dstBinding = 1;
   write.descriptorCount = 1;
   write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   write.pImageInfo = &input;
   vkUpdateDescriptorSets(vk->context->device, 1, &write, 0, NULL);
   memset(header, 0, sizeof(header));
   header[0] = w;
   header[1] = h;
   image_yuv_coefficients(atlas->flags, coef);
   for (i = 0; i < 6; i++)
      memcpy(&header[8 + i], &coef[i], sizeof(float));
   memset(&begin, 0, sizeof(begin));
   begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   cmd = st->cmd[slot];
   if (vkResetCommandBuffer(cmd, 0) != VK_SUCCESS
         || vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, source->texture.image,
         source->texture.layout, VK_IMAGE_LAYOUT_GENERAL,
         VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         destination->layout, VK_IMAGE_LAYOUT_GENERAL,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_READ_BIT,
         VK_ACCESS_SHADER_WRITE_BIT,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         vk->pipelines.yuv_atlas_to_rgba8888);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         vk->pipelines.layout, 0, 1, &st->set[slot], 0, NULL);
   vkCmdPushConstants(cmd, vk->pipelines.layout, VK_SHADER_STAGE_COMPUTE_BIT,
         0, sizeof(header), header);
   vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   result = vulkan_stream_submit(vk, st, slot);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
   {
      source->texture.layout = VK_IMAGE_LAYOUT_GENERAL;
      source->layout_serial = 0;
      source->conversion = st->fence[slot];
      st->next_slot = slot ^ 1;
      vulkan_media_publish(texture, destination);
      texture->planar_source = true;
      atlas->pending = false;
      vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   }
   return result;
}

/* An incompatible RGB consumer can materialize from the retained mapped
 * atlas. Decoder memory is never retained past its upload callback. */
static void vulkan_planar_materialize(struct vk_texture *texture)
{
   struct vk_planar_atlas *atlas = texture->planar_atlas;
   const struct vk_texture *source;
   struct texture_planar planes;
   struct texture_image image;
   uint8_t *bytes;
   unsigned h;
   if (!atlas || !atlas->pending || atlas->resolving)
      return;
   if (vulkan_planar_materialize_gpu((vk_t*)atlas->driver, texture)
         != VIDEO_TEXTURE_UPDATE_REFUSED)
      return;
   source = &atlas->slots[atlas->current].texture;
   h = VIDEO_SCALE_H(texture->dims);
   bytes = (uint8_t *)source->mapped + source->offset;
   memset(&planes, 0, sizeof(planes));
   memset(&image, 0, sizeof(image));
   planes.planes[0] = bytes;
   planes.planes[1] = bytes + h * source->stride;
   planes.planes[2] = bytes + (h + (h + 1) / 2) * source->stride;
   planes.strides[0] = planes.strides[1] = planes.strides[2] = (unsigned)source->stride;
   planes.chroma_step = 1;
   planes.yuv = atlas->flags;
   image.width = VIDEO_SCALE_W(texture->dims);
   image.height = h;
   image.planar = &planes;
   atlas->resolving = true;
   vulkan_update_texture_planar((vk_t *)atlas->driver, texture, &image);
   atlas->resolving = false;
}
/* A texture for planar frames: RGBA8 the compute shader writes, and
 * the first frame converted into it. */
static uintptr_t vulkan_load_texture_planar(vk_t *vk,
      const struct texture_image *image,
      enum texture_filter_type filter_type)
{
   struct vk_texture *texture;
   if (     vk->pipelines.yuv420_to_rgba8888 == VK_NULL_HANDLE
         || !image->width || !image->height
         || !(texture = (struct vk_texture*)calloc(1, sizeof(*texture))))
      return 0;
   vk->flags |=  VK_FLAG_TEXTURE_FOR_STORAGE;
   *texture   = vulkan_create_texture(vk, NULL, image->width,
         image->height, VK_FORMAT_R8G8B8A8_UNORM, NULL, NULL,
         VULKAN_TEXTURE_DYNAMIC);
   vk->flags &= ~VK_FLAG_TEXTURE_FOR_STORAGE;
   if (texture->image == VK_NULL_HANDLE)
   {
      free(texture);
      return 0;
   }
   texture->flags &= ~(VK_TEX_FLAG_DEFAULT_SMOOTH | VK_TEX_FLAG_MIPMAP);
   if (     filter_type == TEXTURE_FILTER_LINEAR
         || filter_type == TEXTURE_FILTER_MIPMAP_LINEAR)
      texture->flags |= VK_TEX_FLAG_DEFAULT_SMOOTH;
   if (vulkan_update_texture_planar(vk, texture, image)
         != VIDEO_TEXTURE_UPDATE_DONE)
   {
      /* Its state, if any was built, goes with it */
      vulkan_texture_retire(vk, texture);
      return 0;
   }
   vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   return (uintptr_t)texture;
}

/* GPU-owned staging for copied imports. */
/* Only an idle slot may replace its buffer or descriptor. */
static bool vulkan_import_buffer(vk_t *vk, struct vk_stream_state *st,
      unsigned slot, size_t len)
{
   VkBufferCreateInfo info;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo alloc;
   VkDescriptorBufferInfo descriptor;
   VkWriteDescriptorSet write;
   VkBuffer buffer = VK_NULL_HANDLE;
   VkDeviceMemory memory = VK_NULL_HANDLE;
   VkDevice device = vk->context->device;
   if (!len || len > vk->context->gpu_properties.limits.maxStorageBufferRange)
      return false;
   if (st->staging[slot].size >= len) return true;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size = len;
   info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   if (vkCreateBuffer(device, &info, NULL, &buffer) != VK_SUCCESS) return false;
   vkGetBufferMemoryRequirements(device, buffer, &req);
   alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext = NULL;
   alloc.allocationSize = req.size;
   alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
   if (vkAllocateMemory(device, &alloc, NULL, &memory) != VK_SUCCESS
         || vkBindBufferMemory(device, buffer, memory, 0) != VK_SUCCESS)
   {
      vkDestroyBuffer(device, buffer, NULL);
      if (memory) vkFreeMemory(device, memory, NULL);
      return false;
   }
   descriptor.buffer = buffer;
   descriptor.offset = 0;
   descriptor.range = len;
   memset(&write, 0, sizeof(write));
   write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   write.dstSet = st->set[slot];
   write.dstBinding = 4;
   write.descriptorCount = 1;
   write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   write.pBufferInfo = &descriptor;
   vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
   if (st->staging[slot].buffer) vkDestroyBuffer(device, st->staging[slot].buffer, NULL);
   if (st->staging[slot].memory) vkFreeMemory(device, st->staging[slot].memory, NULL);
   st->staging[slot].buffer = buffer;
   st->staging[slot].memory = memory;
   st->staging[slot].size = len;
   return true;
}

static struct vk_stream_state *vulkan_import_state_get(vk_t *vk,
      struct vk_texture *texture, size_t len)
{
   struct vk_stream_state *st = vk->stream_states;
   VkFenceCreateInfo fence_info;
   VkCommandBufferAllocateInfo cmd_info;
   VkDescriptorPoolSize sizes[4];
   VkDescriptorPoolCreateInfo pool_info;
   VkDescriptorSetAllocateInfo set_info;
   VkDescriptorSetLayout layouts[VK_STREAM_SLOTS];
   VkDevice device = vk->context->device;
   unsigned i;

   if (len > vk->context->gpu_properties.limits.maxStorageBufferRange)
      return NULL;
   while (st && st->texture != texture)
      st = st->next;
   if (st)
      return (   !st->import
              || st->set[VK_STREAM_SLOTS - 1] == VK_NULL_HANDLE) ? NULL : st;

   if (!(st = (struct vk_stream_state*)calloc(1, sizeof(*st))))
      return NULL;
   st->texture       = texture;
   st->import        = true;
   st->next          = vk->stream_states;
   vk->stream_states = st;

   fence_info.sType            = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence_info.pNext            = NULL;
   fence_info.flags            = VK_FENCE_CREATE_SIGNALED_BIT;
   cmd_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cmd_info.pNext              = NULL;
   cmd_info.commandPool        = vk->staging_pool;
   cmd_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cmd_info.commandBufferCount = VK_STREAM_SLOTS;
   if (vkAllocateCommandBuffers(device, &cmd_info, st->cmd) != VK_SUCCESS)
   {
      st->cmd[0] = VK_NULL_HANDLE;
      return NULL;
   }

   sizes[0].type              = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   sizes[0].descriptorCount   = VK_STREAM_SLOTS;
   sizes[1].type              = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   sizes[1].descriptorCount   = VK_STREAM_SLOTS;
   pool_info.sType            = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   pool_info.pNext            = NULL;
   pool_info.flags            = 0;
   pool_info.maxSets          = VK_STREAM_SLOTS;
   sizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[2].descriptorCount = 2 * VK_STREAM_SLOTS;
   sizes[3].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
   sizes[3].descriptorCount = VK_STREAM_SLOTS;
   pool_info.poolSizeCount    = 4;
   pool_info.pPoolSizes       = sizes;
   if (vkCreateDescriptorPool(device, &pool_info, NULL, &st->pool)
         != VK_SUCCESS)
   {
      st->pool = VK_NULL_HANDLE;
      return NULL;
   }
   for (i = 0; i < VK_STREAM_SLOTS; i++)
      layouts[i]                = vk->pipelines.set_layout;
   set_info.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   set_info.pNext              = NULL;
   set_info.descriptorPool     = st->pool;
   set_info.descriptorSetCount = VK_STREAM_SLOTS;
   set_info.pSetLayouts        = layouts;
   if (vkAllocateDescriptorSets(device, &set_info, st->set) != VK_SUCCESS)
   {
      st->set[VK_STREAM_SLOTS - 1] = VK_NULL_HANDLE;
      return NULL;
   }

   for (i = 0; i < VK_STREAM_SLOTS; i++)
   {
      VkDescriptorImageInfo image_info;
      VkWriteDescriptorSet write;
      if (vkCreateFence(device, &fence_info, NULL, &st->fence[i]) != VK_SUCCESS)
      {
         st->set[VK_STREAM_SLOTS - 1] = VK_NULL_HANDLE;
         return NULL;
      }
      image_info.sampler          = VK_NULL_HANDLE;
      image_info.imageView        = texture->view;
      st->media_target[i] = texture->view;
      image_info.imageLayout      = VK_IMAGE_LAYOUT_GENERAL;
      write.sType             = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      write.pNext             = NULL;
      write.dstSet            = st->set[i];
      write.dstBinding        = 3;
      write.dstArrayElement   = 0;
      write.descriptorCount   = 1;
      write.descriptorType    = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      write.pImageInfo        = &image_info;
      write.pBufferInfo       = NULL;
      write.pTexelBufferView  = NULL;
      vkUpdateDescriptorSets(device, 1, &write, 0, NULL);
   }
   return st;
}

#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
static void vulkan_android_renderer_destroy_destination(
      VkDevice device, void *destination)
{
   struct vk_texture *texture = (struct vk_texture *)destination;
   bool retained = (texture->flags & VK_TEX_FLAG_RETAIN_HANDLE) != 0;
   vulkan_media_pool_destroy(device, texture);
   if (!retained)
      free(texture);
}
static void vulkan_android_renderer_flush(vk_t *vk)
{
   while (vk->android_textures)
   {
      struct vk_texture *texture = vk->android_textures;
      vulkan_android_cache_t *cache = texture->android_cache;
      vk->android_textures = texture->android_next;
      texture->android_next = NULL;
      texture->android_cache = NULL;
      texture->flags |= VK_TEX_FLAG_RETAIN_HANDLE;
      vulkan_android_cache_close(cache);
      if (!vulkan_android_cache_free(cache))
         vulkan_android_cache_defer(cache);
      else
         vulkan_media_pool_destroy(vk->context->device, texture);
   }
}
static vulkan_android_cache_t *vulkan_android_renderer_cache(
      vk_t *vk, struct vk_texture *texture, bool fp16)
{
   vulkan_android_entry_config_t config;
   VkCommandPoolCreateInfo pool;
   vulkan_android_cache_t *cache;
   VkDevice device = vk->context->device;
   vulkan_android_cache_device_collect(device);
   if (!(vk->context->flags & VK_CTX_FLAG_ANDROID_IMAGES))
      return NULL;
   memset(&config, 0, sizeof(config));
   config.device = device;
   config.queue = vk->context->queue;
   config.family = vk->context->graphics_queue_index;
   config.memory = &vk->context->memory_properties;
   config.destroy_deferred_destination
         = vulkan_android_renderer_destroy_destination;
   config.deferred_destination = texture;
   config.sampler_descriptors = vk->context->android_sampler_descriptors;
#define VK_ANDROID_RESOLVE(field, name)                                        \
   config.field = (PFN_vk##name)vkGetDeviceProcAddr(device, "vk" #name);       \
   if (!config.field)                                                          \
   return NULL
   VK_ANDROID_RESOLVE(
         image.properties, GetAndroidHardwareBufferPropertiesANDROID);
   VK_ANDROID_RESOLVE(image.create_image, CreateImage);
   VK_ANDROID_RESOLVE(image.destroy_image, DestroyImage);
   VK_ANDROID_RESOLVE(image.allocate, AllocateMemory);
   VK_ANDROID_RESOLVE(image.free_memory, FreeMemory);
   VK_ANDROID_RESOLVE(image.bind, BindImageMemory);
   VK_ANDROID_RESOLVE(image.create_conversion, CreateSamplerYcbcrConversion);
   VK_ANDROID_RESOLVE(image.destroy_conversion, DestroySamplerYcbcrConversion);
   VK_ANDROID_RESOLVE(image.create_sampler, CreateSampler);
   VK_ANDROID_RESOLVE(image.destroy_sampler, DestroySampler);
   VK_ANDROID_RESOLVE(image.create_view, CreateImageView);
   VK_ANDROID_RESOLVE(image.destroy_view, DestroyImageView);
   VK_ANDROID_RESOLVE(pipeline.create_set_layout, CreateDescriptorSetLayout);
   VK_ANDROID_RESOLVE(pipeline.destroy_set_layout, DestroyDescriptorSetLayout);
   VK_ANDROID_RESOLVE(pipeline.create_layout, CreatePipelineLayout);
   VK_ANDROID_RESOLVE(pipeline.destroy_layout, DestroyPipelineLayout);
   VK_ANDROID_RESOLVE(pipeline.create_pool, CreateDescriptorPool);
   VK_ANDROID_RESOLVE(pipeline.destroy_pool, DestroyDescriptorPool);
   VK_ANDROID_RESOLVE(pipeline.allocate_sets, AllocateDescriptorSets);
   VK_ANDROID_RESOLVE(pipeline.update_sets, UpdateDescriptorSets);
   VK_ANDROID_RESOLVE(pipeline.create_shader, CreateShaderModule);
   VK_ANDROID_RESOLVE(pipeline.destroy_shader, DestroyShaderModule);
   VK_ANDROID_RESOLVE(pipeline.create_pipeline, CreateComputePipelines);
   VK_ANDROID_RESOLVE(pipeline.destroy_pipeline, DestroyPipeline);
   VK_ANDROID_RESOLVE(sync.create, CreateSemaphore);
   VK_ANDROID_RESOLVE(sync.destroy, DestroySemaphore);
   VK_ANDROID_RESOLVE(sync.import_fd, ImportSemaphoreFdKHR);
   VK_ANDROID_RESOLVE(sync.export_fd, GetSemaphoreFdKHR);
   VK_ANDROID_RESOLVE(submit.fence_status, GetFenceStatus);
   VK_ANDROID_RESOLVE(submit.reset_fences, ResetFences);
   VK_ANDROID_RESOLVE(submit.reset_command, ResetCommandBuffer);
   VK_ANDROID_RESOLVE(submit.begin, BeginCommandBuffer);
   VK_ANDROID_RESOLVE(submit.end, EndCommandBuffer);
   VK_ANDROID_RESOLVE(submit.barrier, CmdPipelineBarrier);
   VK_ANDROID_RESOLVE(submit.bind_pipeline, CmdBindPipeline);
   VK_ANDROID_RESOLVE(submit.bind_sets, CmdBindDescriptorSets);
   VK_ANDROID_RESOLVE(submit.push, CmdPushConstants);
   VK_ANDROID_RESOLVE(submit.dispatch, CmdDispatch);
   VK_ANDROID_RESOLVE(entry.allocate_commands, AllocateCommandBuffers);
   VK_ANDROID_RESOLVE(entry.free_commands, FreeCommandBuffers);
   VK_ANDROID_RESOLVE(entry.create_fence, CreateFence);
   VK_ANDROID_RESOLVE(entry.destroy_fence, DestroyFence);
   VK_ANDROID_RESOLVE(destroy_owned_pool, DestroyCommandPool);
#undef VK_ANDROID_RESOLVE
   config.submit.submit = vulkan_android_queue_push;
   config.submit.submit_context = &vk->android_submissions;
   memset(&pool, 0, sizeof(pool));
   pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
   pool.queueFamilyIndex = config.family;
   if (vkCreateCommandPool(device, &pool, NULL, &config.command_pool)
         != VK_SUCCESS)
      return NULL;
   cache = vulkan_android_cache_new(&config, 32, fp16);
   if (!cache)
      vkDestroyCommandPool(device, config.command_pool, NULL);
   return cache;
}
static bool vulkan_android_renderer_source(struct vk_texture *texture,
      const video_frame_import_t *input, video_hw_frame_t *frame)
{
   android_frame_view_t source;
   bool matches;
   memset(frame, 0, sizeof(*frame));
   frame->image = input->image;
   frame->done = input->done;
   frame->done_value = input->done_value;
   frame->owner = input->owner;
   frame->abandon = input->abandon;
   frame->color = input->color;
   if (!android_frame_claim(frame->owner, frame->done, frame->done_value,
             frame->image, &source))
      return false;
   matches = source.pixfmt == input->pixfmt
         && source.image.right - source.image.left
               == VIDEO_SCALE_W(texture->dims)
         && source.image.bottom - source.image.top
               == VIDEO_SCALE_H(texture->dims)
         && android_frame_resolve_color(&source, &input->color);
   return android_frame_unclaim(frame->owner, frame->done, frame->done_value)
         && matches;
}

static enum video_texture_update vulkan_android_renderer_prepare(
      vk_t *vk, struct vk_texture *texture, const video_frame_import_t *input)
{
   video_hw_frame_t frame;
   int result;
   if (!vulkan_android_renderer_source(texture, input, &frame))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!texture->android_cache)
   {
      texture->android_cache = vulkan_android_renderer_cache(
            vk, texture, texture->format == VK_FORMAT_R16G16B16A16_SFLOAT);
      if (texture->android_cache)
      {
         texture->android_next = vk->android_textures;
         vk->android_textures = texture;
      }
   }
   if (!texture->android_cache)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   result = vulkan_android_cache_prepare(texture->android_cache, &frame);
   return result > 0                   ? VIDEO_TEXTURE_UPDATE_DONE
         : result == 0 || result == -2 ? VIDEO_TEXTURE_UPDATE_DROPPED
                                       : VIDEO_TEXTURE_UPDATE_REFUSED;
}

static enum video_texture_update vulkan_android_renderer_import(
      vk_t *vk, struct vk_texture *texture, const video_frame_import_t *input)
{
   video_hw_frame_t frame;
   struct vk_texture *destination;
   int result;
   if (!texture->android_cache
         || !vulkan_android_renderer_source(texture, input, &frame))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   destination = vulkan_media_writable(vk, texture);
   if (!destination)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   result = vulkan_android_cache_present(texture->android_cache, &frame,
         destination->image, destination->view, destination->layout, NULL);
   if (result == 1)
   {
      vulkan_media_publish(texture, destination);
      vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   return result == 0 || result == -2 ? VIDEO_TEXTURE_UPDATE_DROPPED
                                      : VIDEO_TEXTURE_UPDATE_REFUSED;
}
#endif
#ifdef HAVE_VAAPI
#include "vulkan_vaapi_video.h"
#endif

/* Sample exported planes directly, or copy into a buffer when no views
 * are available. Both paths preserve the producer's layout and lease. */
static enum video_texture_update vulkan_import_convert(vk_t *vk,
      struct vk_texture *texture, const video_frame_import_t *f)
{
   struct vk_stream_state *st;
   struct vk_texture *destination;
#if defined(_WIN32) && !defined(__WINRT__)
   video_frame_import_t imported;
   bool packed = f->pixfmt == IMAGE_PIXFMT_YUV8_FP16
      || f->pixfmt == IMAGE_PIXFMT_YUV10_FP16;
#endif
   VkCommandBufferBeginInfo begin_info;
   VkImageMemoryBarrier bar;
   VkBufferMemoryBarrier bbar;
   VkBufferImageCopy regions[2];
   VkTimelineSemaphoreSubmitInfoKHR tl;
   VkSubmitInfo submit_info;
   VkSemaphore wait, done;
   VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
   VkCommandBuffer cmd;
   VkDevice device;
   VkResult res;
   vulkan_video_layout_t layout;
   unsigned w  = VIDEO_SCALE_W(f->dims);
   unsigned h  = VIDEO_SCALE_H(f->dims);
   unsigned cw = (w + 1) / 2;
   unsigned ch = (h + 1) / 2;
   unsigned slot;
   size_t y_off, c_off, bytes;
   bool fp16 = texture->format == VK_FORMAT_R16G16B16A16_SFLOAT;
   VkPipeline buffer_pipeline = fp16 ? vk->pipelines.yuv420_to_rgba16f
      : vk->pipelines.yuv420_to_rgba8888;
   VkPipeline sampled_pipeline = fp16 ? vk->pipelines.yuv_image_to_rgba16f
      : vk->pipelines.yuv_image_to_rgba8888;
   VkImageLayout transfer_layout = f->layout == VK_IMAGE_LAYOUT_GENERAL
      ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   VkImageLayout sampled_layout = f->layout == VK_IMAGE_LAYOUT_GENERAL
      ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   bool sampled = f->plane_views[0] && f->plane_views[1]
      && sampled_pipeline != VK_NULL_HANDLE;
   unsigned source_pixfmt = f->pixfmt;
#if defined(_WIN32) && !defined(__WINRT__)
   if (packed)
   {
      sampled_pipeline = fp16 ? vk->pipelines.yuv_packed_to_rgba16f
         : vk->pipelines.yuv_packed_to_rgba8888;
      source_pixfmt = f->pixfmt == IMAGE_PIXFMT_YUV10_FP16
         ? IMAGE_PIXFMT_P010 : IMAGE_PIXFMT_NV12;
      sampled = sampled_pipeline != VK_NULL_HANDLE;
      if (!sampled) return VIDEO_TEXTURE_UPDATE_REFUSED;
      transfer_layout = VK_IMAGE_LAYOUT_GENERAL;
      sampled_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   }
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   if (android_frame_callback(f->abandon))
      return vulkan_android_renderer_import(vk, texture, f);
#endif
#ifdef HAVE_VAAPI
   if (vaapi_frame_callback(f->abandon))
      return vulkan_vaapi_renderer_import(vk, texture, f);
#endif

   if (     !vulkan_video_layout(&layout, w, h, source_pixfmt, f->yuv)
         || !vulkan_video_color(&layout, f->yuv, &f->color) || !f->image
         || ((f->crop_x | f->crop_y) & 1)
         || texture->dims != f->dims
         || (f->output_pixfmt && f->output_pixfmt != IMAGE_PIXFMT_8888
            && f->output_pixfmt != IMAGE_PIXFMT_FP16)
         || fp16 != (f->output_pixfmt == IMAGE_PIXFMT_FP16)
         || (!sampled && buffer_pipeline == VK_NULL_HANDLE))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (fp16)
   {
      float output = -1.0f;
      memcpy(&layout.header[19], &output, sizeof(output));
   }
   bytes = sampled ? 0 : layout.bytes;
   if (!(st = vulkan_import_state_get(vk, texture, bytes)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   device = vk->context->device;
   slot   = st->next_slot;
   if (vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
   {
      slot ^= 1;
      if (vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
         return VIDEO_TEXTURE_UPDATE_DROPPED;
   }
   destination = vulkan_media_writable(vk, texture);
   if (!destination)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
#if defined(_WIN32) && !defined(__WINRT__)
   if (packed)
   {
      unsigned cache;
      for (cache = 0; cache < VK_WIN32_VIDEO_IMPORTS; cache++)
         if (vulkan_win32_video_matches(&st->win32_import[slot][cache], f))
            break;
      if (cache == VK_WIN32_VIDEO_IMPORTS)
         cache = st->win32_next[slot]++ % VK_WIN32_VIDEO_IMPORTS;
      if (!vulkan_win32_video_get(vk, &st->win32_import[slot][cache], f, &imported))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      f = &imported;
   }
#endif
   if (!sampled && !vulkan_import_buffer(vk, st, slot, bytes))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   st->next_slot = slot ^ 1;
   vulkan_media_storage_target(vk, st, slot, destination);

   y_off = layout.header[2];
   c_off = layout.header[4];

   cmd = st->cmd[slot];
   begin_info.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext            = NULL;
   begin_info.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo = NULL;
   if (     vkResetCommandBuffer(cmd, 0) != VK_SUCCESS
         || vkBeginCommandBuffer(cmd, &begin_info) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (sampled)
   {
      VkDescriptorImageInfo images[2];
      VkWriteDescriptorSet writes[2];
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         images[i].sampler = vk->samplers.nearest;
         memcpy(&images[i].imageView, &f->plane_views[i], sizeof(VkImageView));
         images[i].imageLayout = sampled_layout;
         memset(&writes[i], 0, sizeof(writes[i]));
         writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
         writes[i].dstSet = st->set[slot]; writes[i].dstBinding = i + 1;
         writes[i].descriptorCount = 1;
         writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
         writes[i].pImageInfo = &images[i];
      }
      vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
      layout.header[2] = f->crop_x; layout.header[3] = f->crop_y;
      wait_stage |= VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
   }
   if (sampled)
      vkCmdPushConstants(cmd, vk->pipelines.layout, VK_SHADER_STAGE_COMPUTE_BIT,
            0, sizeof(layout.header), layout.header);
   else
      vkCmdUpdateBuffer(cmd, st->staging[slot].buffer, 0, sizeof(layout.header), layout.header);

   bar.sType                           = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   bar.pNext                           = NULL;
   bar.srcAccessMask                   = 0;
   bar.dstAccessMask                   = sampled ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
   bar.oldLayout                       = (VkImageLayout)f->layout;
   bar.newLayout                       = sampled ? sampled_layout : transfer_layout;
   bar.srcQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
   bar.dstQueueFamilyIndex             = VK_QUEUE_FAMILY_IGNORED;
#if defined(_WIN32) && !defined(__WINRT__)
   if (packed)
   {
      bar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      bar.dstQueueFamilyIndex = vk->context->graphics_queue_index;
   }
#endif
   /* Non-dispatchable handles are 64 bits wide on every target */
   memcpy(&bar.image, &f->image, sizeof(bar.image));
   bar.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   bar.subresourceRange.baseMipLevel   = 0;
   bar.subresourceRange.levelCount     = 1;
   bar.subresourceRange.baseArrayLayer = f->array_slice;
   bar.subresourceRange.layerCount     = 1;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
         sampled ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
         0, 0, NULL, 0, NULL, 1, &bar);

   regions[0].bufferOffset                    = y_off;
   regions[0].bufferRowLength                 = w;
   regions[0].bufferImageHeight               = 0;
   regions[0].imageSubresource.aspectMask     = VK_IMAGE_ASPECT_PLANE_0_BIT;
   regions[0].imageSubresource.mipLevel       = 0;
   regions[0].imageSubresource.baseArrayLayer = f->array_slice;
   regions[0].imageSubresource.layerCount     = 1;
   regions[0].imageOffset.x                   = f->crop_x;
   regions[0].imageOffset.y                   = f->crop_y;
   regions[0].imageOffset.z                   = 0;
   regions[0].imageExtent.width               = w;
   regions[0].imageExtent.height              = h;
   regions[0].imageExtent.depth               = 1;
   regions[1]                                 = regions[0];
   regions[1].bufferOffset                    = c_off;
   regions[1].bufferRowLength                 = cw;
   regions[1].imageSubresource.aspectMask     = VK_IMAGE_ASPECT_PLANE_1_BIT;
   regions[1].imageExtent.width               = cw;
   regions[1].imageExtent.height              = ch;
   regions[1].imageOffset.x = f->crop_x / 2;
   regions[1].imageOffset.y = f->crop_y / 2;
   if (!sampled) vkCmdCopyImageToBuffer(cmd, bar.image,
         transfer_layout, st->staging[slot].buffer,
         2, regions);

   bbar.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
   bbar.pNext               = NULL;
   bbar.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
   bbar.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT;
   bbar.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   bbar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   bbar.buffer              = st->staging[slot].buffer;
   bbar.offset              = 0;
   bbar.size                = VK_WHOLE_SIZE;
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         destination->layout, VK_IMAGE_LAYOUT_GENERAL,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_READ_BIT,
         VK_ACCESS_SHADER_WRITE_BIT,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
   if (!sampled)
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 1, &bbar, 0, NULL);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         sampled ? sampled_pipeline : buffer_pipeline);
   vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
         vk->pipelines.layout, 0, 1, &st->set[slot], 0, NULL);
   vkCmdDispatch(cmd, sampled ? (w + 7) / 8 : (cw + 7) / 8,
         sampled ? (h + 7) / 8 : (ch + 7) / 8, 1);
   /* The frame back as the producer left it */
   bar.srcAccessMask = sampled ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_TRANSFER_READ_BIT;
   bar.dstAccessMask = 0;
   bar.oldLayout     = sampled ? sampled_layout : transfer_layout;
   bar.newLayout     = (VkImageLayout)f->layout;
#if defined(_WIN32) && !defined(__WINRT__)
   if (packed)
   {
      bar.srcQueueFamilyIndex = vk->context->graphics_queue_index;
      bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
   }
#endif
   if (     bar.newLayout == VK_IMAGE_LAYOUT_UNDEFINED
         || bar.newLayout == VK_IMAGE_LAYOUT_PREINITIALIZED)
      bar.newLayout  = VK_IMAGE_LAYOUT_GENERAL;
   vkCmdPipelineBarrier(cmd, sampled ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &bar);

   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, destination->image,
         VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   memcpy(&wait, &f->wait, sizeof(wait));
   memcpy(&done, &f->done, sizeof(done));
   tl.sType                         =
      VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO_KHR;
   tl.pNext                         = NULL;
   tl.waitSemaphoreValueCount       = wait ? 1 : 0;
   tl.pWaitSemaphoreValues          = &f->wait_value;
   tl.signalSemaphoreValueCount     = done ? 1 : 0;
   tl.pSignalSemaphoreValues        = &f->done_value;
   submit_info.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   submit_info.pNext                = &tl;
   submit_info.waitSemaphoreCount   = wait ? 1 : 0;
   submit_info.pWaitSemaphores      = &wait;
   submit_info.pWaitDstStageMask    = &wait_stage;
   submit_info.commandBufferCount   = 1;
   submit_info.pCommandBuffers      = &cmd;
   submit_info.signalSemaphoreCount = done ? 1 : 0;
   submit_info.pSignalSemaphores    = &done;

   vulkan_upload_batch_submit(vk);
   if (vkResetFences(device, 1, &st->fence[slot]) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#ifdef HAVE_THREADS
   slock_lock(vk->context->queue_lock);
#endif
   res = vkQueueSubmit(vk->context->queue, 1, &submit_info, st->fence[slot]);
   if (res != VK_SUCCESS)
      vulkan_check_device_lost(vk, vulkan_queue_signal_fence(
               vk->context->queue, st->fence[slot]));
#ifdef HAVE_THREADS
   slock_unlock(vk->context->queue_lock);
#endif
   if (res != VK_SUCCESS)
   {
      vulkan_check_device_lost(vk, res);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   vulkan_media_publish(texture, destination);
   vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static enum video_texture_update vulkan_import_texture(void *data,
      uintptr_t *id, const video_frame_import_t *f,
      enum texture_filter_type filter)
{
   vk_t *vk = (vk_t*)data;
   struct vk_texture *texture;
   enum video_texture_update r;
   VkFormat output_format;
   bool opaque_input = false;
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   opaque_input = f && android_frame_callback(f->abandon);
#endif
#ifdef HAVE_VAAPI
   opaque_input = opaque_input || (f && vaapi_frame_callback(f->abandon));
#endif

   if (     !vk || !vk->context || !id || !f
         || (!opaque_input && !(vk->context->flags & VK_CTX_FLAG_TIMELINE_SEMAPHORE))
         || (!opaque_input && vk->pipelines.yuv420_to_rgba8888 == VK_NULL_HANDLE)
         || !VIDEO_SCALE_W(f->dims) || !VIDEO_SCALE_H(f->dims))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (f->output_pixfmt && f->output_pixfmt != IMAGE_PIXFMT_8888
         && f->output_pixfmt != IMAGE_PIXFMT_FP16)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   output_format = f->output_pixfmt == IMAGE_PIXFMT_FP16
      ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
   if (!*id && output_format == VK_FORMAT_R16G16B16A16_SFLOAT)
   {
      VkFormatProperties props;
      vkGetPhysicalDeviceFormatProperties(vk->context->gpu, output_format, &props);
      if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
            || !(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
            || (!opaque_input && vk->pipelines.yuv420_to_rgba16f == VK_NULL_HANDLE))
         return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   if (*id)
   {
      texture = (struct vk_texture*)*id;
      if (texture->format != output_format)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      return vulkan_import_convert(vk, texture, f);
   }

   if (!(texture = (struct vk_texture*)calloc(1, sizeof(*texture))))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   vk->flags |=  VK_FLAG_TEXTURE_FOR_STORAGE;
   *texture   = vulkan_create_texture(vk, NULL, VIDEO_SCALE_W(f->dims),
         VIDEO_SCALE_H(f->dims), output_format, NULL, NULL,
         VULKAN_TEXTURE_DYNAMIC);
   vk->flags &= ~VK_FLAG_TEXTURE_FOR_STORAGE;
   if (texture->image == VK_NULL_HANDLE)
   {
      free(texture);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   texture->flags &= ~(VK_TEX_FLAG_DEFAULT_SMOOTH | VK_TEX_FLAG_MIPMAP);
   if (     filter == TEXTURE_FILTER_LINEAR
         || filter == TEXTURE_FILTER_MIPMAP_LINEAR)
      texture->flags |= VK_TEX_FLAG_DEFAULT_SMOOTH;
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   if (opaque_input && vulkan_android_renderer_prepare(vk, texture, f)
         != VIDEO_TEXTURE_UPDATE_DONE)
   {
      vulkan_texture_retire(vk, texture);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#endif
#ifdef HAVE_VAAPI
   if (vaapi_frame_callback(f->abandon)
         && vulkan_vaapi_renderer_prepare(vk, texture, f)
               != VIDEO_TEXTURE_UPDATE_DONE)
   {
      vulkan_texture_retire(vk, texture);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
#endif
   /* A texture nobody has seen: its first frame or none */
   if ((r = vulkan_import_convert(vk, texture, f))
         != VIDEO_TEXTURE_UPDATE_DONE)
   {
      vulkan_texture_retire(vk, texture);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   *id = (uintptr_t)texture;
   return r;
}

#if defined(HAVE_VAAPI) || (defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC)))
static enum video_texture_update vulkan_prepare_import_texture(void *data,
      uintptr_t handle, const video_frame_import_t *frame)
{
   vk_t *vk = (vk_t*)data;
   struct vk_texture *texture = (struct vk_texture*)handle;
   VkFormat format;
   if (!vk || !texture || !frame)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
#ifdef HAVE_VAAPI
   if (vaapi_frame_callback(frame->abandon))
   {
      format = frame->output_pixfmt == IMAGE_PIXFMT_FP16
            ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
      if (texture->dims != frame->dims || texture->format != format)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      return vulkan_vaapi_renderer_prepare(vk, texture, frame);
   }
#endif
#ifdef ANDROID
   if (!android_frame_callback(frame->abandon))
      return VIDEO_TEXTURE_UPDATE_DONE;
   format = frame->output_pixfmt == IMAGE_PIXFMT_FP16
         ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
   if (texture->dims != frame->dims || texture->format != format)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   return vulkan_android_renderer_prepare(vk, texture, frame);
#else
   return VIDEO_TEXTURE_UPDATE_DONE;
#endif
}
#endif

static bool vulkan_supports_texture_format(void *data,
      enum texture_gpu_format fmt);

/* A movie frame in memory: its planes through the planar upload, which
 * copies them, into a texture of their own; released once copied. */
static enum video_texture_update vulkan_import_movie_planes(vk_t *vk,
      const video_frame_import_t *f)
{
   struct texture_image img;
   enum video_texture_update result = VIDEO_TEXTURE_UPDATE_DONE;
   if (!vulkan_supports_texture_format(vk, TEXTURE_GPU_FORMAT_YUV420))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&img, 0, sizeof(img));
   img.width  = VIDEO_SCALE_W(f->dims);
   img.height = VIDEO_SCALE_H(f->dims);
   img.planar = &f->planar;
   if (vk->movie_texture && !vk->movie_cpu)
      vulkan_import_movie_frame(vk, NULL);
   if (vk->movie_texture)
      result = vulkan_update_texture_internal(vk, vk->movie_texture, &img);
   else if (!(vk->movie_texture = vulkan_load_texture_internal(vk, &img,
               TEXTURE_FILTER_LINEAR)))
      result = VIDEO_TEXTURE_UPDATE_REFUSED;
   if (result != VIDEO_TEXTURE_UPDATE_DONE)
      return result;
   vk->movie_cpu     = true;
   vk->movie_pending = true;
   if (f->abandon)
      f->abandon(f->owner, f->done, f->done_value);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static enum video_texture_update vulkan_import_movie_frame(void *data,
      const video_frame_import_t *f)
{
   vk_t *vk = (vk_t*)data;
   enum video_texture_update result;
   if (!vk)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!f)
   {
      vulkan_unload_texture_internal(vk, vk->movie_texture);
      vk->movie_texture = 0;
      vk->movie_pending = false;
      vk->movie_cpu     = false;
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   if (vk->flags & VK_FLAG_HW_ENABLE)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (vk->movie_texture
         && ((struct vk_texture*)vk->movie_texture)->dims != f->dims)
      vulkan_import_movie_frame(vk, NULL);
   if (VIDEO_FRAME_IMPORT_IS_CPU(f))
      return vulkan_import_movie_planes(vk, f);
   /* a decoder's frame imports into a texture made for it */
   if (vk->movie_texture && vk->movie_cpu)
      vulkan_import_movie_frame(vk, NULL);
#if defined(HAVE_VAAPI) || (defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC)))
   if (vk->movie_texture)
   {
      result = vulkan_prepare_import_texture(vk, vk->movie_texture, f);
      if (result != VIDEO_TEXTURE_UPDATE_DONE)
         return result;
   }
#endif
   result = vulkan_import_texture(vk, &vk->movie_texture, f, TEXTURE_FILTER_LINEAR);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
      vk->movie_pending = true;
   return result;
}

static bool vulkan_get_device(void *data, video_device_info_t *info)
{
   vk_t *vk = (vk_t*)data;
#ifdef HAVE_PYROWAVE
   unsigned format;
#endif
   if (     !vk || !vk->context || !info
         || vk->context->device == VK_NULL_HANDLE)
      return false;
#if defined(HAVE_RMP4) || defined(HAVE_RWEBM)
   info->decode_backends = vulkan_video_decode_available();
#ifdef HAVE_VAAPI
   if (vk->context->prime_import_device && vk->context->drm_identity.valid)
      info->decode_backends |= 1u << VIDEO_HW_DECODE_VAAPI;
#endif
#ifdef VULKAN_ANDROID_DECODERS
   if (vk->context->flags & VK_CTX_FLAG_ANDROID_IMAGES)
      info->decode_backends |= 1u << VIDEO_HW_DECODE_MEDIACODEC;
#endif
#endif
   info->api                    = VIDEO_DEVICE_VULKAN;
   info->instance               = (void*)vk->context->instance;
   info->physical_device        = (void*)vk->context->gpu;
   info->device                 = (void*)vk->context->device;
   info->get_instance_proc_addr = (retro_proc_address_t)
      vulkan_symbol_wrapper_instance_proc_addr();
   info->queue_family           = vk->context->graphics_queue_index;
#ifdef HAVE_PYROWAVE
   format = (unsigned)retro_atomic_load_acquire_int(&vk->pyrowave_format);
   info->output_format = format;
   info->output_bit_depth = format == VK_FORMAT_R16G16B16A16_SFLOAT ? 16
      : format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || format == VK_FORMAT_A2R10G10B10_UNORM_PACK32 ? 10 : 8;
#endif
   info->queue                  = (void*)vk->context->queue;
   info->queue_lock             = NULL;
   info->recording_caps         = 0;
#ifdef HAVE_RECORD_VULKAN
   if (vk->record_device.queue)
   {
      info->recording = &vk->record_device;
      info->recording_caps |= VIDEO_DEVICE_CAP_VULKAN_ENCODE;
   }
#endif
#if defined(ANDROID) && defined(HAVE_THREADS)
   info->queue_lock             = vk->context->queue_lock;
#if defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
      || defined(HAVE_RECORD_MEDIACODEC)
   info->recording_caps         =
         (vk->android_device_support & VK_CTX_FLAG_ANDROID_IMAGES)
         ? VIDEO_DEVICE_CAP_ANDROID_CAPTURE_INTEROP : 0;
#endif
#endif
#if defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC))
   info->import_formats =
         (vk->android_device_support & VK_CTX_FLAG_ANDROID_IMAGES)
               || ((vk->android_device_support & VK_CTX_FLAG_TIMELINE_SEMAPHORE)
                     && vk->pipelines.yuv420_to_rgba8888 != VK_NULL_HANDLE)
         ? (IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010) : 0;
#else
   info->import_formats         =
         (     (vk->context->flags & VK_CTX_FLAG_TIMELINE_SEMAPHORE)
            && vk->pipelines.yuv420_to_rgba8888 != VK_NULL_HANDLE)
      ? (IMAGE_PIXFMT_NV12 | IMAGE_PIXFMT_P010) : 0;
#endif
   /* movie frames in memory, through the planar upload */
   if (vulkan_supports_texture_format(vk, TEXTURE_GPU_FORMAT_YUV420))
      info->import_formats |= IMAGE_PIXFMT_I420;
   return true;
}

static enum video_texture_update vulkan_update_texture_internal(vk_t *vk,
      uintptr_t handle, const struct texture_image *image)
{
   enum video_texture_update result;
   struct vk_texture *texture = (struct vk_texture*)handle;
   struct vk_stream_state *st;
   struct vk_texture *staging;
   struct vk_texture *destination;
   VkCommandBuffer cmd;
   VkCommandBufferBeginInfo begin_info;
   VkBufferImageCopy region;
   VkDevice device;
   const uint8_t *src;
   uint8_t *dst;
   size_t row_bytes;
   unsigned slot, y, k;
   bool lent_src = false;

   if (texture && texture->immutable)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (vk && vk->context && texture && image && image->planar)
      return vulkan_update_texture_planar(vk, texture, image);
   if (     !vk || !vk->context || !texture || !image || !image->pixels
         || VIDEO_SCALE_W(texture->dims) != image->width
         || VIDEO_SCALE_H(texture->dims) != image->height
         || !(st = vulkan_stream_state_get(vk, texture)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   device = vk->context->device;

   /* A lent slot holding the frame already: the producer wrote it
    * where the copy reads from, once the slot's fence had signalled. */
   slot = VK_STREAM_SLOTS;
   for (k = 0; k < VK_STREAM_SLOTS; k++)
      if (     (st->lent & (1u << k))
            && image->pixels == st->staging[k].mapped)
         slot = k;
   if (slot < VK_STREAM_SLOTS)
   {
      if (vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
         /* written early: keep the last frame */
         return VIDEO_TEXTURE_UPDATE_DROPPED;
      lent_src = true;
   }
   else
   {
      /* Otherwise copied into a slot nobody writes but this path. */
      slot = st->next_slot;
      if (     (st->lent & (1u << slot))
            || vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
      {
         slot ^= 1;
         if (     (st->lent & (1u << slot))
               || vkGetFenceStatus(device, st->fence[slot]) != VK_SUCCESS)
            /* none free: keep the last frame */
            return VIDEO_TEXTURE_UPDATE_DROPPED;
      }
      st->next_slot = slot ^ 1;
   }
   destination = vulkan_media_writable(vk, texture);
   if (!destination)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   staging = &st->staging[slot];

   if (!lent_src)
   {
      row_bytes = (size_t)image->width * vulkan_format_to_bpp(texture->format);
      src       = (const uint8_t*)image->pixels;
      dst       = (uint8_t*)staging->mapped;
      if (staging->stride == row_bytes)
         memcpy(dst, src, row_bytes * image->height);
      else
         for (y = 0; y < image->height; y++, dst += staging->stride, src += row_bytes)
            memcpy(dst, src, row_bytes);
   }

   if (staging->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = staging->memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkFlushMappedMemoryRanges(device, 1, &range);
   }

   /* The slot's fence has signalled, so its last copy has run and the
    * command buffer is the slot's to record again. */
   cmd = st->cmd[slot];
   begin_info.sType            = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   begin_info.pNext            = NULL;
   begin_info.flags            = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   begin_info.pInheritanceInfo = NULL;
   /* Refused leaves the slot as it was, its fence signalled, for the
    * next update; the caller loads instead */
   if (     vkResetCommandBuffer(cmd, 0) != VK_SUCCESS
         || vkBeginCommandBuffer(cmd, &begin_info) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(cmd, destination->image,
         destination->levels ? destination->levels : 1,
         destination->layout,
         destination->media_version ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_READ_BIT,
         VK_ACCESS_TRANSFER_WRITE_BIT,
         destination->layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);

   region.bufferOffset                    = 0;
   region.bufferRowLength                 = 0;
   region.bufferImageHeight               = 0;
   region.imageSubresource.mipLevel       = 0;
   region.imageSubresource.baseArrayLayer = 0;
   region.imageOffset.x                   = 0;
   region.imageOffset.y                   = 0;
   region.imageOffset.z                   = 0;
   region.imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   region.imageSubresource.layerCount     = 1;
   region.imageExtent.width               = image->width;
   region.imageExtent.height              = image->height;
   region.imageExtent.depth               = 1;
   vkCmdCopyBufferToImage(cmd, staging->buffer, destination->image,
         destination->media_version ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

   if (destination->media_version)
      vulkan_media_mipmaps(cmd, destination);
   VULKAN_IMAGE_LAYOUT_TRANSITION_LEVELS(cmd, destination->image,
         destination->levels ? destination->levels : 1,
         destination->media_version ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED);

   if (vkEndCommandBuffer(cmd) != VK_SUCCESS)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   result = vulkan_stream_submit(vk, st, slot);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
   {
      vulkan_media_publish(texture, destination);
      vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   }
   return result;
}

#ifdef HAVE_THREADS
static uintptr_t vulkan_texture_update_wrap(void *data)
{
   vulkan_texture_cmd_t *cmd = (vulkan_texture_cmd_t*)data;
   return (uintptr_t)vulkan_update_texture_internal(cmd->vk, cmd->handle,
         (const struct texture_image*)cmd->image);
}
#endif

static enum video_texture_update vulkan_update_texture(void *data,
      uintptr_t id, const struct texture_image *ti, bool threaded)
{
   vk_t *vk = (vk_t*)data;
   if (!id || !ti)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   /* The stream lists and the staging pool are the video thread's. */
   if (threaded)
   {
      vulkan_texture_cmd_t cmd;
      cmd.vk          = vk;
      cmd.image       = (void*)ti;
      cmd.tc          = NULL;
      cmd.handle      = id;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, vulkan_texture_update_wrap);
   }
#endif

   return vulkan_update_texture_internal(vk, id, ti);
}

static float vulkan_get_refresh_rate(void *data)
{
   float refresh_rate;

   if (video_context_driver_get_refresh_rate(&refresh_rate))
       return refresh_rate;

   return 0.0f;
}

#ifdef HAVE_OPENXR
static float vulkan_get_headset_refresh(void *data, float *rates,
      unsigned cap, unsigned *count)
{
   vk_t *vk = (vk_t*)data;
   *count   = 0;
   if (     !vk || !vk->context || !vk->context->xr
         || !vulkan_openxr_alive(vk->context->xr))
      return 0.0f;
   *count   = vulkan_openxr_refresh_rates(vk->context->xr, rates, cap);
   return vulkan_openxr_refresh_rate(vk->context->xr);
}
#endif

static uint32_t vulkan_get_flags(void *data)
{
   uint32_t flags = 0;
   vk_t *vk       = (vk_t*)data;

   BIT32_SET(flags, GFX_CTX_FLAGS_CUSTOMIZABLE_SWAPCHAIN_IMAGES);
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_SUBFRAME_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_FAST_TOGGLE_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);
   if (vk && retro_atomic_load_acquire_int(&vk->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (vk && retro_atomic_load_acquire_int(&vk->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);
#if defined(HAVE_VIDEO_WINDOWS) && !(defined(HAVE_OPENXR) && defined(ANDROID))
   /* Not the Quest's: its window is the headset's, and it has no
    * second display */
   if (     vk && vk->ctx_driver
         && video_windows_usable(vk->ctx_driver->windows)
         && retro_atomic_load_acquire_int(&vk->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS);
#endif
   /* HDR output keeps the end-of-frame readback, for its tonemap */
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk && !retro_atomic_load_acquire_int(&vk->built_hdr_output))
#endif
      BIT32_SET(flags, GFX_CTX_FLAGS_RECORD_GAME_ONLY);

   return flags;
}

static void vulkan_get_video_output_size(void *data,
      unsigned *dims, char *desc, size_t desc_len)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->ctx_driver && vk->ctx_driver->get_video_output_size)
      vk->ctx_driver->get_video_output_size(
            vk->ctx_data, dims, desc, desc_len);
}

static void vulkan_get_video_output_prev(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->ctx_driver && vk->ctx_driver->get_video_output_prev)
      vk->ctx_driver->get_video_output_prev(vk->ctx_data);
}

static void vulkan_get_video_output_next(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->ctx_driver && vk->ctx_driver->get_video_output_next)
      vk->ctx_driver->get_video_output_next(vk->ctx_data);
}

/* --- GPU-native BCn compressed-texture upload (PoC) --- */
static bool vulkan_gpu_format_to_vk(enum texture_gpu_format f, VkFormat *out)
{
   switch (f)
   {
      case TEXTURE_GPU_FORMAT_BC1: *out = VK_FORMAT_BC1_RGBA_UNORM_BLOCK; return true;
      case TEXTURE_GPU_FORMAT_BC2: *out = VK_FORMAT_BC2_UNORM_BLOCK;      return true;
      case TEXTURE_GPU_FORMAT_BC3: *out = VK_FORMAT_BC3_UNORM_BLOCK;      return true;
      case TEXTURE_GPU_FORMAT_BC7: *out = VK_FORMAT_BC7_UNORM_BLOCK;      return true;
      case TEXTURE_GPU_FORMAT_BC4: *out = VK_FORMAT_BC4_UNORM_BLOCK;      return true;
      case TEXTURE_GPU_FORMAT_BC5: *out = VK_FORMAT_BC5_UNORM_BLOCK;      return true;
      default: break;
   }
   return false;
}

static bool vulkan_supports_texture_format(void *data,
      enum texture_gpu_format fmt)
{
   vk_t                *vk = (vk_t*)data;
   VkFormat             vkfmt;
   VkFormatProperties   props;
   /* A pix10 image loads through vulkan_pick_10bit_sampled_format,
    * whose fallback (A2B10G10R10 plus a swizzle) every device samples,
    * and updates as raw 32-bit words into that same format. */
   if (fmt == TEXTURE_GPU_FORMAT_RGB10A2)
      return vk && vk->context;
   /* R16G16B16A16_SFLOAT is a format every device samples, filters
    * and blits. */
   if (fmt == TEXTURE_GPU_FORMAT_RGBA16F)
      return vk && vk->context;
   /* yuv420_to_rgba8888 writes R8G8B8A8, which every device stores to */
   if (fmt == TEXTURE_GPU_FORMAT_YUV420
         || fmt == TEXTURE_GPU_FORMAT_YUV420_STRIDED)
      return vk && vk->context
         && (retro_atomic_load_acquire_int(&vk->texture_format_support)
               & VULKAN_TEXTURE_SUPPORT_YUV420);
#ifdef VULKAN_HDR_SWAPCHAIN
   /* alpha_blend_linear.frag shows such a texture as linear scRGB in the
    * HDR UI layer; in SDR there is no linear light to show it in. */
   if (fmt == TEXTURE_GPU_FORMAT_SCRGB)
      return vk && vk->context
         && (retro_atomic_load_acquire_int(&vk->texture_format_support)
               & VULKAN_TEXTURE_SUPPORT_SCRGB);
#endif
   if (!vk || !vk->context || !vulkan_gpu_format_to_vk(fmt, &vkfmt))
      return false;
   vkGetPhysicalDeviceFormatProperties(vk->context->gpu, vkfmt, &props);
   return (props.optimalTilingFeatures
         & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

static uintptr_t vulkan_load_texture_compressed_internal(vk_t *vk,
      const struct texture_compressed *tc,
      enum texture_filter_type filter_type)
{
   struct vk_texture     *texture = NULL;
   VkDevice                device;
   VkFormat                vkfmt;
   VkImageCreateInfo       info;
   VkImageViewCreateInfo   view;
   VkMemoryRequirements    mem_reqs;
   VkMemoryAllocateInfo    alloc;
   VkBufferCreateInfo      buffer_info;
   VkBufferImageCopy       regions[IMAGE_MAX_MIPS];
   VkBuffer                staging     = VK_NULL_HANDLE;
   VkDeviceMemory          staging_mem = VK_NULL_HANDLE;
   VkCommandBuffer         cmd         = VK_NULL_HANDLE;
   struct vk_deferred_staging *keep    = NULL;
   size_t                  total       = 0;
   size_t                  off         = 0;
   void                   *ptr         = NULL;
   uint8_t                *dst;
   unsigned                i;

   if (!vk || !vk->context || !tc || tc->num_mips == 0)
      return 0;
   if (!vulkan_gpu_format_to_vk(tc->format, &vkfmt))
      return 0;
   device = vk->context->device;

   if (!(texture = (struct vk_texture*)calloc(1, sizeof(*texture))))
      return 0;

   /* Optimal-tiled image with the file's pre-baked mip count (no blit
    * mip generation -- block-compressed images cannot be filtered). */
   info.sType                 = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.pNext                 = NULL;
   info.flags                 = 0;
   info.queueFamilyIndexCount = 0;
   info.pQueueFamilyIndices   = NULL;
   info.imageType             = VK_IMAGE_TYPE_2D;
   info.format                = vkfmt;
   info.extent.width          = tc->mips[0].width;
   info.extent.height         = tc->mips[0].height;
   info.extent.depth          = 1;
   info.mipLevels             = tc->num_mips;
   info.arrayLayers           = 1;
   info.samples               = VK_SAMPLE_COUNT_1_BIT;
   info.tiling                = VK_IMAGE_TILING_OPTIMAL;
   info.usage                 = VK_IMAGE_USAGE_SAMPLED_BIT
                              | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED;
   if (vkCreateImage(device, &info, NULL, &texture->image) != VK_SUCCESS)
   {
      free(texture);
      return 0;
   }
   vkGetImageMemoryRequirements(device, texture->image, &mem_reqs);

   alloc.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   alloc.pNext           = NULL;
   alloc.allocationSize  = mem_reqs.size;
   alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties, mem_reqs.memoryTypeBits,
         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
   if (vkAllocateMemory(device, &alloc, NULL, &texture->memory) != VK_SUCCESS)
   {
      vkDestroyImage(device, texture->image, NULL);
      free(texture);
      return 0;
   }
   vkBindImageMemory(device, texture->image, texture->memory, 0);
   texture->memory_size = alloc.allocationSize;
   texture->memory_type = alloc.memoryTypeIndex;

   /* Host-visible staging buffer sized to the sum of the mip block bytes. */
   for (i = 0; i < tc->num_mips; i++)
      total += tc->mips[i].size;

   buffer_info.sType                 = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   buffer_info.pNext                 = NULL;
   buffer_info.flags                 = 0;
   buffer_info.queueFamilyIndexCount = 0;
   buffer_info.pQueueFamilyIndices   = NULL;
   buffer_info.size                  = total;
   buffer_info.usage                 = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   buffer_info.sharingMode           = VK_SHARING_MODE_EXCLUSIVE;
   vkCreateBuffer(device, &buffer_info, NULL, &staging);
   vkGetBufferMemoryRequirements(device, staging, &mem_reqs);
   alloc.allocationSize  = mem_reqs.size;
   alloc.memoryTypeIndex = vulkan_find_memory_type_fallback(
         &vk->context->memory_properties, mem_reqs.memoryTypeBits,
         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
       | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0);
   vkAllocateMemory(device, &alloc, NULL, &staging_mem);
   vkBindBufferMemory(device, staging, staging_mem, 0);

   vkMapMemory(device, staging_mem, 0, total, 0, &ptr);
   dst = (uint8_t*)ptr;
   for (i = 0; i < tc->num_mips; i++)
   {
      memcpy(dst + off, tc->mips[i].data, tc->mips[i].size);
      regions[i].bufferOffset                    = off;
      regions[i].bufferRowLength                 = 0; /* tightly packed */
      regions[i].bufferImageHeight               = 0;
      regions[i].imageSubresource.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
      regions[i].imageSubresource.mipLevel       = i;
      regions[i].imageSubresource.baseArrayLayer = 0;
      regions[i].imageSubresource.layerCount     = 1;
      regions[i].imageOffset.x                   = 0;
      regions[i].imageOffset.y                   = 0;
      regions[i].imageOffset.z                   = 0;
      regions[i].imageExtent.width               = tc->mips[i].width;
      regions[i].imageExtent.height              = tc->mips[i].height;
      regions[i].imageExtent.depth               = 1;
      off                                       += tc->mips[i].size;
   }
   vkUnmapMemory(device, staging_mem);

   /* The copy: UNDEFINED -> TRANSFER_DST -> SHADER_READ_ONLY. */
   if (!(keep = vulkan_upload_batch_reserve(vk, &cmd)))
   {
      vkDestroyBuffer(device, staging, NULL);
      vkFreeMemory(device, staging_mem, NULL);
      vkFreeMemory(device, texture->memory, NULL);
      vkDestroyImage(device, texture->image, NULL);
      free(texture);
      return 0;
   }

   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, texture->image,
         VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         0, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

   vkCmdCopyBufferToImage(cmd, staging, texture->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tc->num_mips, regions);

   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, texture->image,
         VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
         VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

   vulkan_upload_batch_keep(vk, keep, NULL, staging, staging_mem);

   view.sType                           = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.pNext                           = NULL;
   view.flags                           = 0;
   view.subresourceRange.baseMipLevel   = 0;
   view.subresourceRange.baseArrayLayer = 0;
   view.image                           = texture->image;
   view.viewType                        = VK_IMAGE_VIEW_TYPE_2D;
   view.format                          = vkfmt;
   view.components.r                    = VK_COMPONENT_SWIZZLE_R;
   view.components.g                    = VK_COMPONENT_SWIZZLE_G;
   view.components.b                    = VK_COMPONENT_SWIZZLE_B;
   view.components.a                    = VK_COMPONENT_SWIZZLE_A;
   view.subresourceRange.aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.levelCount     = tc->num_mips;
   view.subresourceRange.layerCount     = 1;
   vkCreateImageView(device, &view, NULL, &texture->view);
   if (tc->num_mips == 1)
      texture->history_view = texture->view;
   else
   {
      view.subresourceRange.levelCount = 1;
      vkCreateImageView(device, &view, NULL, &texture->history_view);
   }

   texture->dims   = VIDEO_SCALE_PACK(tc->mips[0].width,
         tc->mips[0].height);
   texture->format = vkfmt;
   texture->type   = VULKAN_TEXTURE_STATIC;
   texture->immutable = true;
   texture->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   if (     filter_type == TEXTURE_FILTER_MIPMAP_LINEAR
         || filter_type == TEXTURE_FILTER_LINEAR)
      texture->flags |= VK_TEX_FLAG_DEFAULT_SMOOTH;
   if (filter_type == TEXTURE_FILTER_MIPMAP_LINEAR)
      texture->flags |= VK_TEX_FLAG_MIPMAP;
   vulkan_media_texture_changed(vk, (uintptr_t)texture, true);
   return (uintptr_t)texture;
}

#ifdef HAVE_THREADS
/* Both load wraps stash their result in cmd->handle;
 * video_thread_texture_handle() is synchronous, so the caller reads it
 * back once the video thread has run this. */
static uintptr_t vulkan_texture_load_wrap(void *data)
{
   vulkan_texture_cmd_t *cmd = (vulkan_texture_cmd_t*)data;
   cmd->handle               = vulkan_load_texture_internal(
         cmd->vk, cmd->image, cmd->filter_type);
   return 0;
}

static uintptr_t vulkan_texture_load_compressed_wrap(void *data)
{
   vulkan_texture_cmd_t *cmd = (vulkan_texture_cmd_t*)data;
   cmd->handle               = vulkan_load_texture_compressed_internal(
         cmd->vk, cmd->tc, cmd->filter_type);
   return 0;
}
#endif

/* Uploading a texture allocates, records and frees a command buffer on
 * vk->staging_pool.  VkCommandPool is externally synchronised, and the
 * video thread uses the same pool from vulkan_font_render_msg() for its
 * glyph atlas uploads -- the queue_lock around the submit does not cover
 * either end of that.  Dispatch to the video thread so all use of the
 * pool stays on one thread, as the other drivers do. */
static uintptr_t vulkan_load_texture(void *video_data, void *data,
      bool threaded, enum texture_filter_type filter_type)
{
   vk_t *vk = (vk_t*)video_data;

#ifdef HAVE_THREADS
   if (threaded)
   {
      vulkan_texture_cmd_t cmd;
      cmd.vk          = vk;
      cmd.image       = data;
      cmd.tc          = NULL;
      cmd.handle      = 0;
      cmd.filter_type = filter_type;
      video_thread_texture_handle(&cmd, vulkan_texture_load_wrap);
      return cmd.handle;
   }
#endif

   return vulkan_load_texture_internal(vk, data, filter_type);
}

static uintptr_t vulkan_load_texture_compressed(void *video_data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   vk_t *vk = (vk_t*)video_data;

#ifdef HAVE_THREADS
   /* Same reasoning as vulkan_load_texture(). */
   if (threaded)
   {
      vulkan_texture_cmd_t cmd;
      cmd.vk          = vk;
      cmd.image       = NULL;
      cmd.tc          = tc;
      cmd.handle      = 0;
      cmd.filter_type = filter_type;
      video_thread_texture_handle(&cmd,
            vulkan_texture_load_compressed_wrap);
      return cmd.handle;
   }
#endif

   return vulkan_load_texture_compressed_internal(vk, tc, filter_type);
}

/* On the driver's own thread (see texture_lend in video_driver.h): the
 * lent slot's fence is read on the thread that submits its copies. */
static void *vulkan_texture_lend(void *data, uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   vk_t                   *vk = (vk_t*)data;
   struct vk_stream_state *st;
   if (     !vk || slot >= VK_STREAM_SLOTS
         || !(st = vulkan_stream_state_get(vk, (struct vk_texture*)id))
         || (size_t)st->staging[slot].stride < pitch
         || (!out_pitch && (size_t)st->staging[slot].stride != pitch))
      return NULL;
   if (out_pitch)
      *out_pitch = (size_t)st->staging[slot].stride;
   st->lent |= 1u << slot;
   return st->staging[slot].mapped;
}

static bool vulkan_texture_lend_ready(void *data, uintptr_t id,
      unsigned slot)
{
   vk_t                   *vk = (vk_t*)data;
   struct vk_stream_state *st = vk ? vk->stream_states : NULL;
   while (st && st->texture != (struct vk_texture*)id)
      st = st->next;
   if (!st || slot >= VK_STREAM_SLOTS || !(st->lent & (1u << slot)))
      return true;
   return vkGetFenceStatus(vk->context->device, st->fence[slot])
      == VK_SUCCESS;
}

static void vulkan_set_view_count(void *data, unsigned count)
{
   unsigned i, j, had;
   vk_t *vk = (vk_t*)data;
   if (!vk || !vk->context)
      return;
   had                    = vk->views.chains.count;
   vk->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   vulkan_views_free_chains(vk, vk->views.chains.count, false);
   /* Frames in flight may still read the copies. */
   for (i = 0; i < vk->num_swapchain_images; i++)
      for (j = vk->views.chains.count; j < RETRO_VIDEO_VIEWS_MAX; j++)
         vulkan_texture_defer_copy(vk, &vk->swapchain[i].view_images[j]);
   vk->views.copied &= (1u << vk->views.chains.count) - 1u;
   /* The threaded wrapper applies a shrink with the main thread running */
   if (vk->views.chains.count > had)
      vulkan_views_build_chains(vk);
}

#ifdef HAVE_OPENXR
/* The XR thread submits to the queue the core may then wait on
 * without its lock. */
static void vulkan_hw_context_destroying(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->context)
      vulkan_openxr_stop_thread(vk->context->xr);
}
#endif

/* The core's device teardown runs while its library is loaded: the
 * device itself stays, ours to present on and to destroy. */
static void vulkan_hw_context_destroyed(void *data)
{
   vk_t *vk = (vk_t*)data;
   if (vk && vk->context && vk->context->destroy_device)
   {
      vk->context->destroy_device();
      vk->context->destroy_device = NULL;
   }
}

/* Each swapchain image's streamed texture is made at the frame's size
 * already, and is made again in the new format at its next frame. */
static bool vulkan_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   vk_t *vk = (vk_t*)data;

   (void)input_scale;
   if (     !vk
         || (vk->flags & VK_FLAG_HW_ENABLE)
         || vk->video.source_10bit || vk->video.source_fp16)
      return false;
   vk->video.rgb32 = rgb32;
   vk->tex_fmt     = rgb32
      ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R5G6B5_UNORM_PACK16;
   return true;
}

static bool vulkan_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up);
#ifdef VK_RECORD_HOST
static bool vulkan_record_acquire(void *data, unsigned dims,
      const uint8_t **pixels, struct record_video_lease *lease);
#endif

static bool vulkan_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr);

/* A portability device can forbid component mapping. Keep its original
 * BGRA path instead of assuming imageViewFormatSwizzle was enabled. */
static bool vulkan_mask_supported(VkPhysicalDevice gpu)
{
   VkExtensionProperties *props;
   VkFormatProperties format;
   uint32_t i, count = 0;
   bool supported = false;
   const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
         | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
         | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
   vkGetPhysicalDeviceFormatProperties(gpu, VK_FORMAT_R8_UNORM, &format);
   if ((format.optimalTilingFeatures & required) != required
         || vkEnumerateDeviceExtensionProperties(gpu, NULL, &count, NULL) != VK_SUCCESS
         || !count || !(props = (VkExtensionProperties*)malloc(count * sizeof(*props))))
      return false;
   if (vkEnumerateDeviceExtensionProperties(gpu, NULL, &count, props) == VK_SUCCESS)
   {
      for (i = 0; i < count; i++)
         if (!strcmp(props[i].extensionName, "VK_KHR_portability_subset"))
            break;
      supported = i == count;
   }
   free(props);
   return supported;
}

static bool vulkan_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids)
{
   static const VkComponentMapping white = {
      VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE,
      VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R
   };
   vk_t *vk = (vk_t*)data;
   struct vk_mask_batch batch = {0};
   uint8_t *coverage;
   unsigned i, size;
   bool mip = filter == TEXTURE_FILTER_MIPMAP_LINEAR
           || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   if (!vk || !vk->context || !vk->context->gpu || !images || !count)
      return false;
   if (vk->mask_gpu != vk->context->gpu)
   {
      vk->mask_gpu = vk->context->gpu;
      vk->mask_supported = vulkan_mask_supported(vk->mask_gpu);
   }
   if (!vk->mask_supported || (images[0].width & 3)
         || !(coverage = gfx_menu_mask_pack(images, count)))
      return false;
   size = images[0].width;
   batch.count = count;
   for (i = 0; i < count; i++)
   {
      struct vk_texture *texture = (struct vk_texture*)calloc(1, sizeof(*texture));
      if (!texture)
         break;
      *texture = vulkan_create_texture_ex(vk, NULL, size, size, VK_FORMAT_R8_UNORM,
            coverage + i * size * size, &white, VULKAN_TEXTURE_STATIC, mip, &batch);
      if (!texture->image)
      {
         free(texture);
         break;
      }
      vulkan_set_texture_filter(texture, filter);
      ids[i] = (uintptr_t)texture;
      vulkan_media_texture_changed(vk, ids[i], true);
   }
   free(coverage);
   if (i == count)
      return true;
   /* Earlier copies are already recorded. Retire them with the same
    * deferred lifetime as any other immutable texture. */
   while (i)
      vulkan_unload_texture_internal(vk, ids[--i]);
   return false;
}

static const video_poke_interface_t vulkan_poke_interface = {
   vulkan_get_flags,
   vulkan_load_texture,
   vulkan_unload_texture,
   vulkan_set_video_mode,
   vulkan_get_refresh_rate,
   NULL, /* set_filtering */
   vulkan_get_video_output_size,
   vulkan_get_video_output_prev,
   vulkan_get_video_output_next,
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   vulkan_set_aspect_ratio,
   vulkan_apply_state_changes,
   vulkan_set_texture_frame,
   vulkan_set_texture_enable,
   font_driver_render_msg,
   vulkan_show_mouse,
   NULL, /* grab_mouse_toggle */
   vulkan_get_current_shader,
   vulkan_get_current_sw_framebuffer,
   vulkan_get_hw_render_interface,
#ifdef VULKAN_HDR_SWAPCHAIN
   vulkan_set_hdr_menu_nits,
   vulkan_set_hdr_paper_white_nits,
   vulkan_set_hdr_expand_gamut,
   vulkan_set_hdr_scanlines,
   vulkan_set_hdr_subpixel_layout,
#else
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
#endif /* VULKAN_HDR_SWAPCHAIN */
   vulkan_supports_texture_format,
   vulkan_load_texture_compressed,
   vulkan_present_last,
   vulkan_get_last_present_time,
   vulkan_hw_ring_install,
   vulkan_hw_ring_fence_new,
   vulkan_hw_ring_fence_free,
   vulkan_hw_ring_fence_signal,
   vulkan_hw_ring_fence_wait,
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   vulkan_update_texture,
   NULL, /* get_swap_interval_cap */
   vulkan_texture_lend,
   vulkan_texture_lend_ready,
   vulkan_get_last_present_wait,
   vulkan_set_view_count,
#ifdef HAVE_OPENXR
   vulkan_hw_context_destroying,
   vulkan_get_headset_refresh,
#else
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
#endif
   vulkan_set_frame_format,
   vulkan_frame_mem_alloc,
   vulkan_frame_mem_ready,
   vulkan_frame_mem_free,
   vulkan_get_device,
   vulkan_import_texture,
   vulkan_get_last_present_sync,
   vulkan_record_read,
   vulkan_import_movie_frame,
   vulkan_get_menu_framebuffer,
   vulkan_menu_mem_alloc,
   0,     /* menu_mem_pitch_align */
   false, /* texture_lend_per_write */
   vulkan_driver_pacing_set,
   vulkan_driver_pacing_wait,
   vulkan_driver_pacing_mark,
#if defined(HAVE_VAAPI) || (defined(ANDROID) \
      && (defined(HAVE_RMP4) || defined(HAVE_RVP9) || defined(HAVE_RAV1) \
            || defined(HAVE_RECORD_MEDIACODEC)))
   vulkan_prepare_import_texture,
#else
   NULL,
#endif
   NULL, /* frame_mem_map */
   vulkan_present_immediate,
   vulkan_hw_context_destroyed,
   vulkan_get_last_present_frame,
   vulkan_read_viewport_begin,
   vulkan_load_menu_masks,
#ifdef VK_RECORD_HOST
   vulkan_record_acquire
#else
   NULL
#endif
};

static void vulkan_get_poke_interface(void *data,
      const video_poke_interface_t **iface)
{
   (void)data;
   *iface = &vulkan_poke_interface;
}

static void vulkan_viewport_info(void *data, struct video_viewport *vp)
{
   unsigned width, height;
   vk_t *vk = (vk_t*)data;

   if (!vk)
      return;

   width           = VIDEO_SCALE_W(vk->video_dims);
   height          = VIDEO_SCALE_H(vk->video_dims);
   /* Make sure we get the correct viewport. Views fill the window, so
    * a GPU screenshot, and the readback it sizes, must too. */
   vulkan_set_viewport(vk, VIDEO_SCALE_PACK(width, height),
         vk->views.active, true);

   *vp             = vk->vp;
   vp->full_dims   = VIDEO_SCALE_PACK(width, height);
}

/* A recording's copy into its buffer: BGR24 bottom up, or with @bgrx
 * B,G,R,X top down */
static bool vulkan_record_copy(vk_t *vk, unsigned slot, uint8_t *buffer,
      bool bgrx, bool *bottom_up)
{
   struct vk_texture *staging;
   const uint8_t *src;
   uint8_t *dst;
   void *mapped = NULL;
   size_t pitch;
   unsigned width, height, vp_w, vp_h, y;
   VkFormat format;

   format = vk->readback.record[slot].format;
   if (format != VK_FORMAT_B8G8R8A8_UNORM
         && format != VK_FORMAT_R8G8B8A8_UNORM
         && format != VK_FORMAT_A8B8G8R8_UNORM_PACK32)
      return false;
   staging = &vk->readback.record[slot].staging;
   if (staging->mapped)
      return false;
   if (vkMapMemory(vk->context->device, staging->memory,
            0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS)
      return false;
   if (staging->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = staging->memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      if (vkInvalidateMappedMemoryRanges(vk->context->device, 1, &range) != VK_SUCCESS)
      {
         vkUnmapMemory(vk->context->device, staging->memory);
         return false;
      }
   }
   vp_w   = VIDEO_SCALE_W(vk->vp.dims);
   vp_h   = VIDEO_SCALE_H(vk->vp.dims);
   width  = VIDEO_SCALE_W(vk->readback.record[slot].dims);
   height = VIDEO_SCALE_H(vk->readback.record[slot].dims);
   if (width > vp_w)
      width = vp_w;
   if (height > vp_h)
      height = vp_h;
   src = (const uint8_t*)mapped + staging->offset;
   if (bgrx)
   {
      /* B,G,R,X top row first, as the staging copy is: rows are copied
       * as they are when the swapchain is BGRA. */
      *bottom_up = false;
      video_frame_copy_to_bgrx(buffer, vp_w, vp_h, src, staging->stride,
            width, height, format != VK_FORMAT_B8G8R8A8_UNORM);
      vkUnmapMemory(vk->context->device, staging->memory);
      return true;
   }
   *bottom_up = true;
   pitch  = (size_t)vp_w * 3;
   /* BGR24, bottom row first; only what the readback leaves
    * uncovered is cleared. */
   if (height < vp_h)
      memset(buffer, 0, (size_t)(vp_h - height) * pitch);
   if (width < vp_w)
      for (y = 0; y < height; y++)
         memset(buffer + (size_t)(vp_h - 1 - y) * pitch + (size_t)width * 3,
               0, (size_t)(vp_w - width) * 3);
   dst = buffer + (size_t)(vp_h - 1) * pitch;
   if (format == VK_FORMAT_B8G8R8A8_UNORM)
      conv_argb8888_bgr24(dst, src, (int)width, (int)height,
            -(int)pitch, (int)staging->stride);
   else
      conv_abgr8888_bgr24(dst, src, (int)width, (int)height,
            -(int)pitch, (int)staging->stride);
   vkUnmapMemory(vk->context->device, staging->memory);
   return true;
}

static int vulkan_record_latest(vk_t *vk)
{
   record_ring_t *ring = &vk->readback.ring;
   int slot = -1;
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (     ring->reads[i]
            && (  slot < 0
               || (int)(ring->order[i] - ring->order[slot]) > 0)
            && vulkan_record_there(vk, i, false))
         slot = (int)i;
   return slot;
}

#ifdef VK_RECORD_HOST
static bool vulkan_record_acquire(void *data, unsigned dims,
      const uint8_t **pixels, struct record_video_lease *lease)
{
   vk_t *vk = (vk_t*)data;
   struct vk_record_host *host;
   int slot;
   if (vk->vp.dims != dims)
      return false;
   *pixels = NULL;
   if (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
      return true;
   if (     !(vk->flags & VK_FLAG_READBACK_STREAMED)
         || vk->readback.record_dims != dims)
   {
      vulkan_init_readback(vk, true, (vk->flags & VK_FLAG_GPU_RECORDING) != 0);
      return true;
   }
   if (!vk->readback.host_alignment)
      return false;
   vk->readback.ring.shown = false;
   slot = vulkan_record_latest(vk);
   if (slot < 0)
      return true;
   if (!(host = vk->readback.record[slot].host)
         || vk->readback.record[slot].dims != dims
         || vk->readback.record[slot].staging.dims != dims
         || vk->readback.record[slot].format != VK_FORMAT_B8G8R8A8_UNORM)
      return false;

   record_ring_skip(&vk->readback.ring, slot);
   retro_atomic_fetch_add_int(&host->refs, 1);
   lease->owner = host;
   lease->slot  = 0;
   lease->done  = vulkan_record_host_drop;
   GFX_INSTR_INC(GFX_INSTR_RECORD_HOST_LEND);
   *pixels = host->pixels;
   return true;
}
#endif

/* On the wrapper's thread, which has the newest frame that is there: what
 * it does not take in time is as good as never shown */
static bool vulkan_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   vk_t *vk = (vk_t*)data;
   record_ring_t *ring;
   int slot;

   if (!vk || !VIDEO_SCALE_W(vk->vp.dims) || !VIDEO_SCALE_H(vk->vp.dims))
      return false;
   if (vk->context->flags & VK_CTX_FLAG_INVALID_SWAPCHAIN)
      return false;
   if (     !(vk->flags & VK_FLAG_READBACK_STREAMED)
         || vk->readback.record_dims != vk->vp.dims)
   {
      vulkan_init_readback(vk, true,
            (vk->flags & VK_FLAG_GPU_RECORDING) ? true : false);
      return false;
   }

   ring        = &vk->readback.ring;
   ring->shown = false;
   slot        = vulkan_record_latest(vk);
   if (slot < 0)
      return false;
   record_ring_skip(ring, slot);
   return vk->readback.record[slot].staging.dims == vk->vp.dims
      && vulkan_record_copy(vk, (unsigned)slot, buffer, bgrx, bottom_up);
}

/* bgrx: write top-down 32-bit BGRX (read_viewport_bgrx) instead of
 * bottom-up BGR24. */
static bool vulkan_read_viewport_internal(vk_t *vk, uint8_t *buffer,
      bool is_idle, bool bgrx)
{
   VkFormat format;
   unsigned readback_slot;
   unsigned caller_dims;
   struct vk_texture *staging       = NULL;

   if (!vk)
      return false;

   caller_dims = vk->vp.dims;

   /* Lazy init / reinit: (re)initialize streamed readback when recording
    * starts after driver init, or when viewport dimensions change. */
   if (  !(vk->flags & VK_FLAG_READBACK_STREAMED)
       || vk->readback.record_dims != vk->vp.dims)
   {
      if (vk->flags & VK_FLAG_GPU_RECORDING)
      {
         vulkan_init_readback(vk, true, true);
         if (vk->flags & VK_FLAG_READBACK_STREAMED)
            RARCH_LOG("[Vulkan] (Re)initialized async readback for recording.\n");
      }
   }

   readback_slot = vk->context->current_frame_index;
   staging = &vk->readback.staging[readback_slot];
   format  = vk->context->swapchain_format;
#ifdef VULKAN_HDR_SWAPCHAIN
   /* HDR readback is implemented through format conversion on the GPU */
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
      format = VK_FORMAT_B8G8R8A8_UNORM;
#endif /* VULKAN_HDR_SWAPCHAIN */
   if (vk->flags & VK_FLAG_READBACK_STREAMED)
   {
      bool ret;
      bool bottom_up;
      record_ring_t *ring = &vk->readback.ring;
      int slot            = record_ring_next(ring);
      if (     slot < 0
            || !vulkan_record_there(vk, (unsigned)slot,
                  ring->behind >= RECORD_RING_FULL))
         return false;
      ret = vk->readback.record[slot].staging.dims == vk->vp.dims
         && vulkan_record_copy(vk, (unsigned)slot, buffer, bgrx, &bottom_up);
      record_ring_read(ring, slot);
      return ret;
   }
   else
   {
      /* Synchronous path only for now. */
      /* TODO: How will we deal with format conversion?
       * For now, take the simplest route and use image blitting
       * with conversion. */
      vk->flags |= VK_FLAG_READBACK_PENDING;

      if (!is_idle)
         video_driver_cached_frame();

      /* The caller's buffer still has the pre-render dimensions. */
      if (vk->vp.dims != caller_dims)
         return false;

      {
         /* Wait specifically on the frame submission that recorded
          * the readback copy.  vulkan_frame attaches its fence at
          * swapchain_fences[readback_slot] and sets the
          * matching swapchain_fences_signalled[] entry to true. Present
          * may advance current_frame_index before cached_frame returns,
          * so retain the staging slot selected before rendering.
          * Waiting on that fence guarantees the readback copy
          * recorded into vk->cmd has completed -- without draining
          * the entire queue or holding queue_lock across the wait.
          *
          * If the fence is not yet signalled (extremely early in
          * startup, or the is_idle path where no new submission
          * happened on this slot), fall back to a queue drain so
          * synchronisation remains correct. */
         unsigned slot       = readback_slot;
         VkFence frame_fence = vk->context->swapchain_fences[slot];

         if (     frame_fence != VK_NULL_HANDLE
               && vk->context->swapchain_fences_signalled[slot])
            vkWaitForFences(vk->context->device, 1,
                  &frame_fence, VK_TRUE, UINT64_MAX);
         else
            vulkan_wait_own_submissions(vk);
      }

      if (!staging->memory)
      {
         RARCH_ERR(
               "[Vulkan] Attempted to readback synchronously, but no image is present.\n"
               "[Vulkan] This can happen if vsync is disabled on Windows systems due to mailbox emulation.\n");
         return false;
      }

      if (!staging->mapped)
      {
         vkMapMemory(vk->context->device, staging->memory, staging->offset, VK_WHOLE_SIZE, 0, &staging->mapped);
      }

      if (     (staging->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
            && (staging->memory != VK_NULL_HANDLE))
      {
         VkMappedMemoryRange range;
         range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
         range.pNext  = NULL;
         range.memory = staging->memory;
         range.offset = 0;
         range.size   = VK_WHOLE_SIZE;
         vkInvalidateMappedMemoryRanges(vk->context->device, 1, &range);
      }

      {
         int y;
         unsigned vp_width   = MIN(VIDEO_SCALE_W(vk->vp.dims),
               VIDEO_SCALE_W(vk->video_dims));
         unsigned vp_height  = MIN(VIDEO_SCALE_H(vk->vp.dims),
               VIDEO_SCALE_H(vk->video_dims));
         unsigned cp_width   = VIDEO_SCALE_W(vk->readback.copied_dims);
         unsigned cp_height  = VIDEO_SCALE_H(vk->readback.copied_dims);
         const uint8_t *src  = (const uint8_t*)staging->mapped;

         /* Only the region vulkan_readback() actually copied holds valid
          * pixels; anything past it is untouched staging memory. Clamp the
          * walk to it and blank the rest so a clamped extent shows up as
          * black borders rather than uninitialised contents. */
         if (cp_width == 0 || cp_width > vp_width)
            cp_width         = vp_width;
         if (cp_height == 0 || cp_height > vp_height)
            cp_height        = vp_height;

         if (bgrx)
         {
            /* vp_width here is clamped to video_width; keep the
             * recording's vp.width row pitch. */
            video_frame_copy_to_bgrx(buffer, VIDEO_SCALE_W(vk->vp.dims),
                  VIDEO_SCALE_H(vk->vp.dims),
                  src, staging->stride, cp_width, cp_height,
                  format != VK_FORMAT_B8G8R8A8_UNORM);
            format = VK_FORMAT_UNDEFINED; /* skip the BGR24 conversion */
         }
         else
         {
            if (cp_width < vp_width || cp_height < vp_height)
               memset(buffer, 0, (size_t)vp_width * vp_height * 3);

            buffer         += 3 * (vp_height - 1) * vp_width;
         }

         switch (format)
         {
            case VK_FORMAT_B8G8R8A8_UNORM:
               for (y = 0; y < (int) cp_height; y++,
                     src += staging->stride, buffer -= 3 * vp_width)
               {
                  int x;
                  for (x = 0; x < (int) cp_width; x++)
                  {
                     buffer[3 * x + 0] = src[4 * x + 0];
                     buffer[3 * x + 1] = src[4 * x + 1];
                     buffer[3 * x + 2] = src[4 * x + 2];
                  }
               }
               break;

            case VK_FORMAT_R8G8B8A8_UNORM:
            case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
               for (y = 0; y < (int) cp_height; y++,
                     src += staging->stride, buffer -= 3 * vp_width)
               {
                  int x;
                  for (x = 0; x < (int) cp_width; x++)
                  {
                     buffer[3 * x + 2] = src[4 * x + 0];
                     buffer[3 * x + 1] = src[4 * x + 1];
                     buffer[3 * x + 0] = src[4 * x + 2];
                  }
               }
               break;

            case VK_FORMAT_UNDEFINED:
               break;

            default:
               RARCH_ERR("[Vulkan] Unexpected swapchain format.\n");
               break;
         }
      }
      vulkan_destroy_texture(
            vk->context->device, staging);
   }
   return true;
}

static bool vulkan_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return false;
   return vulkan_read_viewport_internal(vk, buffer, is_idle, false);
}

static bool vulkan_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return false;
   /* The staging copy is top row first. */
   *bottom_up = false;
   return vulkan_read_viewport_internal(vk, buffer, is_idle, true);
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* Both encodings are PQ-coded and full range: HDR10 in its BT.2020
 * primaries, scRGB in Rec.709's. The mastering display is the output as
 * it is configured. */
static void vulkan_readback_meta(struct rpng_hdr_metadata *meta,
      const hdr_readback_light_t *light, unsigned dims, bool scrgb,
      float max_nits, float min_nits)
{
   if (scrgb)
      hdr_readback_meta_scrgb(meta, light, VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims));
   else
      hdr_readback_meta_hdr10(meta, light, VIDEO_SCALE_W(dims),
            VIDEO_SCALE_H(dims));
   meta->max_luminance = max_nits;
   meta->min_luminance = min_nits;
}
#endif

/* A screenshot under way (read_viewport_begin): the staging buffer its
 * frame was copied into, taken from the frame's slot, and a fence of its
 * own. The slot's is reset and submitted again by the frames that follow,
 * which nobody may do while another thread waits for it. */
typedef struct
{
   VkDevice device;
   VkFence fence;
   struct vk_texture staging;
   unsigned dims;
   float max_nits, min_nits;
   bool rgba;                    /* the bytes are R,G,B,X */
   bool scrgb;
} vulkan_screenshot_t;

/* The rows as the GPU wrote them */
static uint8_t *vulkan_screenshot_map(vulkan_screenshot_t *shot)
{
   struct vk_texture *staging = &shot->staging;
   if (shot->fence != VK_NULL_HANDLE)
   {
      if (vkWaitForFences(shot->device, 1, &shot->fence, VK_TRUE,
               UINT64_MAX) != VK_SUCCESS)
         return NULL;
   }
   if (     !staging->mapped
         && vkMapMemory(shot->device, staging->memory, staging->offset,
               VK_WHOLE_SIZE, 0, &staging->mapped) != VK_SUCCESS)
   {
      staging->mapped = NULL;
      return NULL;
   }
   if (staging->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = staging->memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkInvalidateMappedMemoryRanges(shot->device, 1, &range);
   }
   return (uint8_t*)staging->mapped;
}

static const void *vulkan_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   vulkan_screenshot_t *shot = (vulkan_screenshot_t*)handle;
   uint8_t *rows             = vulkan_screenshot_map(shot);
   if (rows && shot->rgba)
   {
      /* In place: the buffer is the screenshot's */
      conv_argb8888_abgr8888(rows, rows,
            (int)VIDEO_SCALE_W(shot->dims), (int)VIDEO_SCALE_H(shot->dims),
            (int)shot->staging.stride, (int)shot->staging.stride);
      shot->rgba = false;
   }
   *pitch = (ptrdiff_t)shot->staging.stride;
   return rows;
}

#ifdef VULKAN_HDR_SWAPCHAIN
static bool vulkan_screenshot_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   vulkan_screenshot_t *shot  = (vulkan_screenshot_t*)handle;
   hdr_readback_light_t light = {0};
   const uint8_t *src         = vulkan_screenshot_map(shot);
   unsigned width             = VIDEO_SCALE_W(shot->dims);
   unsigned height            = VIDEO_SCALE_H(shot->dims);
   bool red_high              =
      shot->staging.format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;
   unsigned y;

   if (!src)
      return false;
   if (shot->scrgb)
      hdr_readback_half_rect(rgb, src, shot->staging.stride, width, height,
            false, &light);
   else
      for (y = 0; y < height; y++)
         hdr_readback_row_pq10(rgb + (size_t)y * width * 3,
               (const uint32_t*)(src + (size_t)y * shot->staging.stride),
               width, red_high, &light);
   vulkan_readback_meta(meta, &light, shot->dims, shot->scrgb,
         shot->max_nits, shot->min_nits);
   return true;
}
#endif

static void vulkan_screenshot_release(void *handle)
{
   vulkan_screenshot_t *shot = (vulkan_screenshot_t*)handle;
   if (shot->fence != VK_NULL_HANDLE)
   {
      /* Not waited for: the GPU may be writing yet */
      vkWaitForFences(shot->device, 1, &shot->fence, VK_TRUE, UINT64_MAX);
      vkDestroyFence(shot->device, shot->fence, NULL);
   }
   vulkan_destroy_texture(shot->device, &shot->staging);
   free(shot);
}

static bool vulkan_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   vk_t *vk = (vk_t*)data;
   VkFormat format;
   VkFenceCreateInfo fence_info;
   VkResult res;
   struct vk_texture *staging;
   vulkan_screenshot_t *shot;
   bool scrgb = false;

   if (!vk)
      return false;

   format = vk->context->swapchain_format;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (vk->context->flags & VK_CTX_FLAG_HDR_ENABLE)
   {
      scrgb = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) != 0;
      hdr   = hdr && (scrgb || vulkan_is_hdr10_format(format));
      /* as the frame's tonemap leaves it */
      if (!hdr)
         format = VK_FORMAT_B8G8R8A8_UNORM;
   }
   else
#endif
      hdr = false;
   if (     !hdr
         && format != VK_FORMAT_B8G8R8A8_UNORM
         && format != VK_FORMAT_R8G8B8A8_UNORM
         && format != VK_FORMAT_A8B8G8R8_UNORM_PACK32)
      return false;
   if (!(shot = (vulkan_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;

   /* The frame copies into the slot it is drawn in, and moves on */
   staging    = &vk->readback.staging[vk->context->current_frame_index];
   vk->flags |= VK_FLAG_READBACK_PENDING;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (hdr)
      vk->flags |= VK_FLAG_READBACK_HDR;
#endif

   video_driver_cached_frame();

#ifdef VULKAN_HDR_SWAPCHAIN
   vk->flags &= ~VK_FLAG_READBACK_HDR;
#endif
   /* No frame was drawn, or none that could be read */
   if ((vk->flags & VK_FLAG_READBACK_PENDING) || !staging->memory)
   {
      vk->flags &= ~VK_FLAG_READBACK_PENDING;
      free(shot);
      return false;
   }

   shot->device   = vk->context->device;
   shot->staging  = *staging;
   shot->dims     = vk->readback.copied_dims;
   shot->rgba     = !hdr && format != VK_FORMAT_B8G8R8A8_UNORM;
   shot->scrgb    = scrgb;
#ifdef VULKAN_HDR_SWAPCHAIN
   shot->max_nits = vk->hdr.max_output_nits;
   shot->min_nits = vk->hdr.min_output_nits;
#endif
   memset(staging, 0, sizeof(*staging));

   /* Nothing but a fence, which is reached once all before it is done */
   fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   fence_info.pNext = NULL;
   fence_info.flags = 0;
   res              = vkCreateFence(shot->device, &fence_info, NULL,
         &shot->fence);
   if (res == VK_SUCCESS)
   {
#ifdef HAVE_THREADS
      slock_lock(vk->context->queue_lock);
#endif
      res = vulkan_queue_signal_fence(vk->context->queue, shot->fence);
#ifdef HAVE_THREADS
      slock_unlock(vk->context->queue_lock);
#endif
      if (res != VK_SUCCESS)
         vkDestroyFence(shot->device, shot->fence, NULL);
   }
   if (res != VK_SUCCESS)
   {
      shot->fence = VK_NULL_HANDLE;
      vulkan_wait_own_submissions(vk);
   }

   rb->handle       = shot;
   rb->release      = vulkan_screenshot_release;
   rb->dims         = shot->dims;
   rb->holds_driver = true;
   rb->wait         = hdr ? NULL : vulkan_screenshot_wait;
   rb->wait_hdr     = NULL;
#ifdef VULKAN_HDR_SWAPCHAIN
   if (hdr)
   {
      hdr_readback_light_t light = {0};
      rb->wait_hdr = vulkan_screenshot_wait_hdr;
      /* its table is made here, and not on two threads */
      if (!scrgb)
         hdr_readback_row_pq10(NULL, NULL, 0, false, &light);
   }
#endif
   return true;
}

#ifdef VULKAN_HDR_SWAPCHAIN
/* HDR screenshot read-back. Copies the HDR backbuffer straight into the
 * read-back staging buffer WITHOUT the hdr_to_sdr tone-map that
 * vulkan_read_viewport applies (VK_FLAG_READBACK_HDR tells the frame path to
 * leave readback_source as the backbuffer), then converts each pixel to three
 * uint16_t (R,G,B) and writes them bottom-up like vulkan_read_viewport. Two
 * backbuffer encodings are handled:
 *
 *   - HDR10  (A2B10G10R10 or A2R10G10B10, PQ Rec.2020): unpack the packed
 *     2-10-10-10 word, scale each channel 10->16 bit. Tagged PQ / BT.2100.
 *   - scRGB  (RGBA16F, linear Rec.709, 1.0 = 80 nits): decode the halves,
 *     scale to absolute nits and PQ-encode into 16-bit. Tagged PQ / BT.709,
 *     so no gamut matrix is needed - the values are Rec.709, just PQ-coded.
 *     scRGB's extended range (>1.0, negatives) is clamped to [0,10000] nits,
 *     which is unavoidable for a UNORM PNG.
 *
 * NB: the GPU-side path (skip-tonemap copy) is validated structurally only;
 * the 10->16 bit unpack, the half decode and the PQ encode are unit-tested.
 * On-HDR-hardware verification of the captured pixels is the hand-off. */
static bool vulkan_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
   struct vk_texture *staging = NULL;
   vk_t *vk                   = (vk_t*)data;
   bool is_scrgb;
   unsigned readback_slot;
   unsigned caller_dims;
   unsigned vp_dims;
   hdr_readback_light_t light = {0};

   if (!vk)
      return false;

   /* Need an active HDR swapchain. Two encodings are supported: HDR10
    * (A2B10G10R10 or A2R10G10B10 PQ) and scRGB (RGBA16F). SDR is not
    * handled here. */
   if (!(vk->context->flags & VK_CTX_FLAG_HDR_ENABLE))
      return false;

   is_scrgb = (vk->context->flags & VK_CTX_FLAG_HDR_SCRGB) != 0;

   if (!is_scrgb && !vulkan_is_hdr10_format(vk->context->swapchain_format))
      return false;
   if (!buffer)
      return true;

   caller_dims = vk->vp.dims;

   /* Request a synchronous read-back that skips the tone-map. Reuse the
    * same PENDING machinery; VK_FLAG_READBACK_HDR tells the frame path to
    * copy the backbuffer raw. */
   vk->flags |= VK_FLAG_READBACK_PENDING;
   vk->flags |= VK_FLAG_READBACK_HDR;

   /* Capture the staging slot BEFORE rendering the read-back frame. The
    * frame records its copy into readback.staging[current_frame_index] as it
    * runs and then advances the index for the next frame, so reading the slot
    * afterwards (as an earlier version did) would look at the wrong, empty
    * staging and always fall back to SDR. This mirrors vulkan_read_viewport. */
   readback_slot = vk->context->current_frame_index;
   staging = &vk->readback.staging[readback_slot];

   if (!is_idle)
      video_driver_cached_frame();

   {
      unsigned slot       = readback_slot;
      VkFence frame_fence = vk->context->swapchain_fences[slot];
      if (     frame_fence != VK_NULL_HANDLE
            && vk->context->swapchain_fences_signalled[slot])
         vkWaitForFences(vk->context->device, 1,
               &frame_fence, VK_TRUE, UINT64_MAX);
      else
         vulkan_wait_own_submissions(vk);
   }

   vk->flags &= ~VK_FLAG_READBACK_HDR;

   if (vk->vp.dims != caller_dims)
      return false;

   if (!staging->memory)
   {
      /* No read-back frame has run yet on this slot (e.g. an HDR screenshot
       * requested at content load before the first presented frame, or while
       * idle). Not fatal: return false so the caller falls back to the
       * ordinary SDR read-back. */
      RARCH_LOG("[Vulkan] HDR readback not ready; falling back to SDR.\n");
      return false;
   }

   if (!staging->mapped)
      vkMapMemory(vk->context->device, staging->memory,
            staging->offset, VK_WHOLE_SIZE, 0, &staging->mapped);

   if (     (staging->flags & VK_TEX_FLAG_NEED_MANUAL_CACHE_MANAGEMENT)
         && (staging->memory != VK_NULL_HANDLE))
   {
      VkMappedMemoryRange range;
      range.sType  = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
      range.pNext  = NULL;
      range.memory = staging->memory;
      range.offset = 0;
      range.size   = VK_WHOLE_SIZE;
      vkInvalidateMappedMemoryRanges(vk->context->device, 1, &range);
   }

   {
      int y;
      unsigned vp_width  = MIN(VIDEO_SCALE_W(vk->vp.dims),
            VIDEO_SCALE_W(vk->video_dims));
      unsigned vp_height = MIN(VIDEO_SCALE_H(vk->vp.dims),
            VIDEO_SCALE_H(vk->video_dims));
      const uint8_t *src = (const uint8_t*)staging->mapped;
      /* The copy keeps the swapchain's order: [29:20] is B in
       * A2B10G10R10, R in A2R10G10B10. */
      bool red_high = staging->format == VK_FORMAT_A2R10G10B10_UNORM_PACK32;

      if (is_scrgb)
         hdr_readback_half_rect(buffer, src, staging->stride, vp_width,
               vp_height, true, &light);
      else
         for (y = 0; y < (int)vp_height; y++)
            hdr_readback_row_pq10(buffer + (size_t)3 * (vp_height - 1 - y) * vp_width,
                  (const uint32_t*)(src + (size_t)y * staging->stride),
                  vp_width, red_high, &light);

      /* Stash the derived light levels so the metadata block below (outside
       * this scope) can write the cLLI chunk. */
      vk->hdr.max_cll  = light.max;
      vk->hdr.max_fall = hdr_readback_average(&light, vp_width, vp_height);
      vp_dims          = VIDEO_SCALE_PACK(vp_width, vp_height);
   }

   /* Both encodings are PQ-coded and full range. HDR10 keeps its BT.2100
    * (Rec.2020) primaries; scRGB is Rec.709, so tag primaries=1 and skip any
    * gamut matrix - the stored values are Rec.709, just PQ-coded. */
   if (out_meta)
      vulkan_readback_meta(out_meta, &light, vp_dims, is_scrgb,
            vk->hdr.max_output_nits, vk->hdr.min_output_nits);

   return true;
}
#endif /* VULKAN_HDR_SWAPCHAIN */

#ifdef HAVE_OVERLAY
static void vulkan_overlay_enable(void *data, bool enable)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return;

   if (enable)
      vk->flags |=  VK_FLAG_OVERLAY_ENABLE;
   else
      vk->flags &= ~VK_FLAG_OVERLAY_ENABLE;
   if (vk->ctx_driver->show_mouse)
      vk->ctx_driver->show_mouse(vk->ctx_data, enable);
}

static void vulkan_overlay_full_screen(void *data, bool enable)
{
   vk_t *vk = (vk_t*)data;
   if (!vk)
      return;

   if (enable)
      vk->flags |=  VK_FLAG_OVERLAY_FULLSCREEN;
   else
      vk->flags &= ~VK_FLAG_OVERLAY_FULLSCREEN;
}

static void vulkan_overlay_free(vk_t *vk)
{
   int i;
   if (!vk)
      return;

   free(vk->overlay.vertex);
   if (!vk->overlay.borrowed)
      for (i = 0; i < (int) vk->overlay.count; i++)
         if (vk->overlay.images[i].memory != VK_NULL_HANDLE)
            vulkan_texture_defer_copy(vk, &vk->overlay.images[i]);

   if (vk->overlay.images)
      free(vk->overlay.images);

   memset(&vk->overlay, 0, sizeof(vk->overlay));
}

static void vulkan_overlay_set_alpha(void *data,
      unsigned image, float mod)
{
   int i;
   uint64_t color;
   struct vk_vertex *pv;
   vk_t *vk = (vk_t*)data;

   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!vk || !vk->overlay.vertex || image >= vk->overlay.count)
      return;

   pv    = &vk->overlay.vertex[image * 4];
   color    = rgba16_white(mod);
   for (i = 0; i < 4; i++)
      pv[i].color = color;
}

static void vulkan_render_overlay(vk_t *vk, unsigned dims)
{
   int i;
   struct video_viewport vp;

   if (!vk)
      return;

   vp                       = vk->vp;
   /* Views place themselves in the whole window, and so does the
    * overlay, as the input side hit-tests it. */
   vulkan_set_viewport(vk, dims,
         ((vk->flags & VK_FLAG_OVERLAY_FULLSCREEN) > 0) || vk->views.active,
         false);

   /* One MVP and one vertex range for the page: every image is drawn
    * with the same matrix, and its quad is four vertices of the page's
    * array, drawn at its offset. Each image still gets a descriptor
    * set of its own, for its texture; those are written in batches of
    * 16, the size of the staging arrays. */
   {
      struct vk_buffer_range      ubo;
      struct vk_buffer_range      vbo;
      int total                   = (int)vk->overlay.count;
      int base                    = 0;
      VkDescriptorSet            *sets  = vk->overlay.sets;
      struct vk_descriptor_batch *batch = &vk->overlay.batch;

      if (total <= 0)
      {
         vk->vp = vp;
         return;
      }
      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->ubo,
                  sizeof(vk->mvp), &ubo))
      {
         vk->vp = vp;
         return;
      }
      GFX_INSTR_INC(GFX_INSTR_OVERLAY_DRAW_ALLOC);
      if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo,
                  (size_t)total * 4 * sizeof(struct vk_vertex), &vbo))
      {
         vk->vp = vp;
         return;
      }
      GFX_INSTR_INC(GFX_INSTR_OVERLAY_DRAW_ALLOC);
      GFX_INSTR_INC(GFX_INSTR_OVERLAY_DRAW);
      memcpy(ubo.data, &vk->mvp, sizeof(vk->mvp));
      memcpy(vbo.data, vk->overlay.vertex,
            (size_t)total * 4 * sizeof(struct vk_vertex));

      vkCmdBindVertexBuffers(vk->cmd, 0, 1, &vbo.buffer, &vbo.offset);

      while (base < total)
      {
         int batch_count = total - base;

         if (batch_count > 16)
            batch_count = 16;

         vulkan_descriptor_batch_init(batch);

         /* Phase 1: allocate the batch's descriptor sets and stage
          * their writes. */
         for (i = 0; i < batch_count; i++)
         {
            int idx = base + i;

            sets[i] = vulkan_descriptor_manager_alloc(
                  vk->context->device,
                  &vk->chain->descriptor_manager);

            if (!vulkan_descriptor_batch_add(batch, sets[i],
                     ubo.buffer, ubo.offset, sizeof(vk->mvp),
                     &vk->overlay.images[idx],
                     (vk->overlay.images[idx].flags & VK_TEX_FLAG_MIPMAP)
                        ? vk->samplers.mipmap_linear : vk->samplers.linear))
            {
               /* Batch full â€” flush what we have and add again. */
               vulkan_descriptor_batch_flush(vk->context->device, batch);
               vulkan_descriptor_batch_add(batch, sets[i],
                     ubo.buffer, ubo.offset, sizeof(vk->mvp),
                     &vk->overlay.images[idx],
                     (vk->overlay.images[idx].flags & VK_TEX_FLAG_MIPMAP)
                        ? vk->samplers.mipmap_linear : vk->samplers.linear);
            }
         }

         /* Single batched flush for this batch of overlay descriptors. */
         vulkan_descriptor_batch_flush(vk->context->device, batch);

         /* Phase 2: the draws. */
         for (i = 0; i < batch_count; i++)
         {
            int idx                = base + i;
            struct vk_texture *tex = &vk->overlay.images[idx];
            /* Slot [1] is alpha-blend, TRIANGLE_STRIP (the only
             * topology this driver builds; see display.pipelines). */
#ifdef VULKAN_HDR_SWAPCHAIN
            VkPipeline pipeline    = (vk->flags & VK_FLAG_SDR_PIPELINE)
               ? vk->display.pipelines_sdr[1]
               : vk->display.pipelines[1];
#else
            VkPipeline pipeline    = vk->display.pipelines[1];
#endif

            if (tex->image)
               vulkan_transition_texture(vk, vk->cmd, tex);

            if (pipeline != vk->tracker.pipeline)
            {
               VkRect2D sci;
               vkCmdBindPipeline(vk->cmd,
                     VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
               vk->tracker.pipeline = pipeline;
               vk->tracker.dirty   |= VULKAN_DIRTY_DYNAMIC_BIT;

               if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
                  sci               = vk->tracker.scissor;
               else
               {
                  sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
                  sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
                  sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
                  sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
               }

               vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
               vkCmdSetScissor (vk->cmd, 0, 1, &sci);
               vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
            }
            else if (vk->tracker.dirty & VULKAN_DIRTY_DYNAMIC_BIT)
            {
               VkRect2D sci;
               if (vk->flags & VK_FLAG_TRACKER_USE_SCISSOR)
                  sci               = vk->tracker.scissor;
               else
               {
                  sci.offset.x      = VIDEO_POS_X(vk->vp.pos);
                  sci.offset.y      = VIDEO_POS_Y(vk->vp.pos);
                  sci.extent.width  = VIDEO_SCALE_W(vk->vp.dims);
                  sci.extent.height = VIDEO_SCALE_H(vk->vp.dims);
               }

               vkCmdSetViewport(vk->cmd, 0, 1, &vk->vk_vp);
               vkCmdSetScissor (vk->cmd, 0, 1, &sci);
               vk->tracker.dirty &= ~VULKAN_DIRTY_DYNAMIC_BIT;
            }

            vkCmdBindDescriptorSets(vk->cmd,
                  VK_PIPELINE_BIND_POINT_GRAPHICS,
                  vk->pipelines.layout, 0,
                  1, &sets[i], 0, NULL);

            vkCmdDraw(vk->cmd, 4, 1, (uint32_t)idx * 4, 0);
         }

         base += batch_count;
      }

      vk->tracker.view    = VK_NULL_HANDLE;
      vk->tracker.sampler = VK_NULL_HANDLE;
      memset(vk->tracker.mvp.data, 0, sizeof(vk->tracker.mvp.data));
   }

   /* Restore the viewport so we don't mess with recording. */
   vk->vp = vp;
}

#include "../overlay_rotation.h"

static void vulkan_overlay_vertex_rotate(void *data, unsigned image,
      float x, float y, float w, float h, float radians)
{
   vk_t *vk = (vk_t*)data;
   struct vk_vertex *v;
   if (!vk || !vk->overlay.vertex || image >= vk->overlay.count)
      return;
   v = &vk->overlay.vertex[4 * image];
   overlay_rotate_quad(x, y, w, h, radians, &v[0].x, &v[0].y,
         &v[2].x, &v[2].y, &v[1].x, &v[1].y, &v[3].x, &v[3].y);
}

static void vulkan_overlay_vertex_geom(void *data, unsigned image,
      float x, float y,
      float w, float h)
{
   struct vk_vertex *pv = NULL;
   vk_t             *vk = (vk_t*)data;
   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!vk || !vk->overlay.vertex || image >= vk->overlay.count)
      return;

   pv      = &vk->overlay.vertex[4 * image];

   pv[0].x = x;
   pv[0].y = y;
   pv[1].x = x;
   pv[1].y = y + h;
   pv[2].x = x + w;
   pv[2].y = y;
   pv[3].x = x + w;
   pv[3].y = y + h;
}

static void vulkan_overlay_tex_geom(void *data, unsigned image,
      float x, float y,
      float w, float h)
{
   struct vk_vertex *pv = NULL;
   vk_t *vk             = (vk_t*)data;
   /* Called whenever the frontend likes, not only after a load that
    * worked: no page is a NULL array, and an index off the end of the
    * page is off the end of the allocation. */
   if (!vk || !vk->overlay.vertex || image >= vk->overlay.count)
      return;

   pv          = &vk->overlay.vertex[4 * image];

   pv[0].tex_x = x;
   pv[0].tex_y = y;
   pv[1].tex_x = x;
   pv[1].tex_y = y + h;
   pv[2].tex_x = x + w;
   pv[2].tex_y = y;
   pv[3].tex_x = x + w;
   pv[3].tex_y = y + h;
}

/* A page of the pack's textures: copies of vulkan_load_texture's
 * vk_texture per image to draw from, geometry reset, and no upload,
 * no device object made and no queue wait - the page's previous
 * copies are dropped, and the textures they copied are the pack's
 * until the frontend unloads them, deferred as any unload is. */
static bool vulkan_overlay_load_textures(void *data,
      const uintptr_t *textures, unsigned num_textures)
{
   int i;
   bool old_enabled                   = false;
   vk_t *vk                           = (vk_t*)data;

   if (!vk)
      return false;

   if (vk->flags & VK_FLAG_OVERLAY_ENABLE)
      old_enabled           = true;
   vulkan_overlay_free(vk);

   if (!(vk->overlay.images = (struct vk_texture*)
            calloc(num_textures, sizeof(*vk->overlay.images))))
      goto error;
   vk->overlay.count        = num_textures;
   vk->overlay.borrowed     = true;

   if (!(vk->overlay.vertex = (struct vk_vertex*)
      calloc(4 * num_textures, sizeof(*vk->overlay.vertex))))
      goto error;

   for (i = 0; i < (int) num_textures; i++)
   {
      int j;
      vk->overlay.images[i] = *(const struct vk_texture*)textures[i];
      vk->overlay.images[i].media_owner = (struct vk_texture*)textures[i];

      vulkan_overlay_tex_geom(vk, i, 0, 0, 1, 1);
      vulkan_overlay_vertex_geom(vk, i, 0, 0, 1, 1);
      for (j = 0; j < 4; j++)
         vk->overlay.vertex[4 * i + j].color = RGBA16_WHITE;
   }

   if (old_enabled)
      vk->flags |=  VK_FLAG_OVERLAY_ENABLE;
   else
      vk->flags &= ~VK_FLAG_OVERLAY_ENABLE;

   return true;

error:
   vulkan_overlay_free(vk);
   return false;
}

static bool vulkan_overlay_load(void *data,
      const void *image_data, unsigned num_images)
{
   int i;
   bool old_enabled                   = false;
   const struct texture_image *images =
      (const struct texture_image*)image_data;
   vk_t *vk                           = (vk_t*)data;

   if (!vk)
      return false;

   if (vk->flags & VK_FLAG_OVERLAY_ENABLE)
      old_enabled           = true;
   /* The old images are parked, not destroyed: a frame in flight may
    * still sample them, and nothing needs the queue drained. */
   vulkan_overlay_free(vk);

   if (!(vk->overlay.images = (struct vk_texture*)
            calloc(num_images, sizeof(*vk->overlay.images))))
      goto error;
   vk->overlay.count        = num_images;

   if (!(vk->overlay.vertex = (struct vk_vertex*)
      calloc(4 * num_images, sizeof(*vk->overlay.vertex))))
      goto error;

   for (i = 0; i < (int) num_images; i++)
   {
      int j;
      vk->overlay.images[i] = vulkan_create_texture(vk, NULL,
            images[i].width, images[i].height,
            VK_FORMAT_B8G8R8A8_UNORM, images[i].pixels,
            NULL, VULKAN_TEXTURE_STATIC);

      vulkan_overlay_tex_geom(vk, i, 0, 0, 1, 1);
      vulkan_overlay_vertex_geom(vk, i, 0, 0, 1, 1);
      for (j = 0; j < 4; j++)
         vk->overlay.vertex[4 * i + j].color = RGBA16_WHITE;
   }

   if (old_enabled)
      vk->flags |=  VK_FLAG_OVERLAY_ENABLE;
   else
      vk->flags &= ~VK_FLAG_OVERLAY_ENABLE;

   return true;

error:
   vulkan_overlay_free(vk);
   return false;
}

static const video_overlay_interface_t vulkan_overlay_interface = {
   vulkan_overlay_enable,
   vulkan_overlay_load,
   vulkan_overlay_load_textures,
   vulkan_overlay_tex_geom,
   vulkan_overlay_vertex_geom,
   vulkan_overlay_full_screen,
   vulkan_overlay_set_alpha,
   NULL,
   vulkan_overlay_vertex_rotate,
};

static void vulkan_get_overlay_interface(void *data,
      const video_overlay_interface_t **iface) { *iface = &vulkan_overlay_interface; }
#endif

#ifdef HAVE_GFX_WIDGETS
static bool vulkan_gfx_widgets_enabled(void *data) { return true; }
#endif

static bool vulkan_has_windowed(void *data)
{
   vk_t *vk        = (vk_t*)data;
   if (vk && vk->ctx_driver)
      return vk->ctx_driver->has_windowed;
   return false;
}

static bool vulkan_focus(void *data)
{
   vk_t *vk        = (vk_t*)data;
   if (vk && vk->ctx_driver && vk->ctx_driver->has_focus)
      return vk->ctx_driver->has_focus(vk->ctx_data);
   return true;
}

static font_renderer_t vulkan_raster_font = {
   vulkan_font_init,
   vulkan_font_free,
   vulkan_font_render_msg,
   "vulkan",
   vulkan_font_get_glyph,
   vulkan_font_bind_block,
   vulkan_font_flush_block,
   vulkan_font_get_message_width,
   vulkan_font_get_line_metrics
};

video_driver_t video_vulkan = {
   vulkan_init,
   vulkan_frame,
   vulkan_set_nonblock_state,
   vulkan_alive,
   vulkan_focus,
   vulkan_suppress_screensaver,
   vulkan_has_windowed,
   vulkan_set_shader,
   vulkan_free,
   "vulkan",
   vulkan_set_viewport,
   vulkan_set_rotation,
   vulkan_viewport_info,
   vulkan_read_viewport,
#ifdef HAVE_OVERLAY
   vulkan_get_overlay_interface,
#endif
   vulkan_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   vulkan_shader_load_begin,
   vulkan_shader_load_step,
#ifdef HAVE_GFX_WIDGETS
   vulkan_gfx_widgets_enabled,
#endif
   vulkan_invalidate_hw_render_cache,
#ifdef VULKAN_HDR_SWAPCHAIN
   vulkan_read_viewport_hdr,
#else
   NULL, /* read_viewport_hdr */
#endif
   &vulkan_raster_font,
#ifdef HAVE_OPENXR
   vulkan_set_vr_content_info,
#endif
   vulkan_read_viewport_bgrx,
   true, /* max_geometry_in_place */
   true, /* views_images */
   1u << RARCH_SHADER_SLANG /* screen_presets */
};

#include "../common/hdr_viewer_colour.h"

static void vulkan_media_history_retain(void *owner)
{
   ((struct vk_texture*)owner)->history_refs++;
}

static void vulkan_media_history_release(void *owner)
{
   ((struct vk_texture*)owner)->history_refs--;
}

static bool gfx_display_vk_media_shader_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   vk_t *vk = (vk_t*)data;
   struct vk_texture *texture = (struct vk_texture*)image;
   vulkan_filter_chain_t *chain;
   struct vulkan_filter_chain_texture input;
   VkRenderPassBeginInfo rp;
   VkViewport vp, saved_vp;
   VkRect2D saved_scissor;
   bool sdr, planar = false;
   struct vk_planar_atlas_slot *atlas_slot = NULL;
   unsigned history_index;
   if (texture && texture->media_owner)
      texture = texture->media_owner;
   if (!vk || !texture || !vk->media_shader_enabled || !vk->bloom.target
         || (texture->immutable && !texture->history_view))
      return false;
   sdr = (vk->flags & VK_FLAG_SDR_PIPELINE) != 0;
   chain = texture->planar_source ? vulkan_media_planar_chain(vk, sdr ? 1 : 0) : NULL;
   if (chain && texture->planar_atlas && texture->planar_atlas->pending
         && vk->context->current_frame_index < 64)
   {
      atlas_slot = &texture->planar_atlas->slots[texture->planar_atlas->current];
      planar = true;
   }
   else
   {
      if (chain) texture->planar_draw_serial = vk->media_submit_serial + 1;
      chain = vulkan_media_chain(vk, sdr ? 1 : 0);
   }
   if (planar) texture->planar_draw_serial = vk->media_submit_serial + 1;
   if (!chain || !(sdr ? vk->bloom.keep_sdr_pass : vk->keep_render_pass))
      return false;
   saved_vp = vk->vk_vp;
   saved_scissor = vk->tracker.scissor;
   vp.x = (float)VIDEO_POS_X(pos);
   vp.y = (float)((int)VIDEO_SCALE_H(video_dims) - VIDEO_POS_Y(pos)
         - (int)VIDEO_SCALE_H(dims));
   vp.width = (float)VIDEO_SCALE_W(dims);
   vp.height = (float)VIDEO_SCALE_H(dims);
   vp.minDepth = 0.0f;
   vp.maxDepth = 1.0f;
   if (planar)
   {
      vulkan_movie_input(&atlas_slot->texture, &input);
      input.dims = source_dims;
      input.layout = VK_IMAGE_LAYOUT_GENERAL;
   }
   else vulkan_movie_input(texture, &input);
   vulkan_views_sync_params(vk, chain);
   vulkan_filter_chain_notify_sync_index(chain, vk->context->current_frame_index);
   vulkan_filter_chain_set_frame_count(chain, vk->media_shader_frame);
   vulkan_filter_chain_set_frame_direction(chain, 1);
   vulkan_filter_chain_set_frame_time_delta(chain,
         (uint32_t)video_driver_get_frame_time_delta_usec());
   vulkan_filter_chain_set_original_fps(chain, video_driver_get_original_fps());
   vulkan_filter_chain_set_shader_subframes(chain, 1);
   vulkan_filter_chain_set_current_shader_subframe(chain, 1);
   vulkan_filter_chain_set_rotation(chain, 0);
   vulkan_filter_chain_set_core_aspect(chain,
         (float)VIDEO_SCALE_W(source_dims) / VIDEO_SCALE_H(source_dims));
   vulkan_filter_chain_set_core_aspect_rot(chain,
         (float)VIDEO_SCALE_W(source_dims) / VIDEO_SCALE_H(source_dims));
   memset(&rp, 0, sizeof(rp));
   rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   rp.renderPass = sdr ? vk->bloom.keep_sdr_pass : vk->keep_render_pass;
   rp.framebuffer = vk->bloom.target->framebuffer;
   rp.renderArea.extent.width = VIDEO_SCALE_W(video_dims);
   rp.renderArea.extent.height = VIDEO_SCALE_H(video_dims);
   vkCmdEndRenderPass(vk->cmd);
   if (planar)
   {
      if (atlas_slot->texture.layout != VK_IMAGE_LAYOUT_GENERAL)
         atlas_slot->layout_serial = vk->media_submit_serial + 1;
      VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, atlas_slot->texture.image,
            atlas_slot->texture.layout, VK_IMAGE_LAYOUT_GENERAL,
            VK_ACCESS_HOST_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
      atlas_slot->texture.layout = VK_IMAGE_LAYOUT_GENERAL;
      atlas_slot->readers |= ((uint64_t)1) << vk->context->current_frame_index;
      atlas_slot->serial = vk->media_submit_serial + 1;
   }
   {
      float rows[12];
      bool linear_hdr = false;
      float nits = 80.0f;
      unsigned gamut = 0;
#ifdef VULKAN_HDR_SWAPCHAIN
      linear_hdr = sdr && texture->format == VK_FORMAT_R16G16B16A16_SFLOAT;
      nits = vk->hdr.menu_nits;
      gamut = vk->hdr.ubo_values.expand_gamut;
#endif
#ifndef HAVE_RSLC
      if (linear_hdr)
      {
         vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
         return false;
      }
#endif
      hdr_viewer_colour_rows(rows, linear_hdr, nits, gamut);
      vulkan_filter_chain_set_viewer_colour(chain, rows);
   }
   history_index = sdr ? 1 : 0;
   vk->media_history[history_index].managed = vk->media_last_texture == image;
   if (vk->media_history_texture[history_index] != image)
      vk->media_history[history_index].copies = 0;
   vk->media_history_texture[history_index] = image;
   if (vulkan_filter_chain_uses_history(chain))
      vulkan_media_pool_get(vk, texture);
   if (texture->history_view
         && (texture->immutable || vulkan_filter_chain_uses_history(chain)))
   {
      struct vulkan_filter_chain_texture history = input;
      void *owner = texture->media_version
         ? (void*)&texture->media_version->texture : (void*)texture;
      history.view = texture->history_view;
      vulkan_filter_chain_set_history_lease(chain, &history, owner,
            vulkan_media_history_retain, vulkan_media_history_release);
   }
   else
      vulkan_filter_chain_set_history_lease(chain, NULL, NULL, NULL, NULL);
   vulkan_filter_chain_set_input_texture_history(chain, &input,
         &vk->media_history[history_index]);
   /* The HDR UI compositor performs output conversion after the menu. */
   vulkan_filter_chain_set_source_hdr(chain, 0);
#ifdef VULKAN_HDR_SWAPCHAIN
   if (sdr) vulkan_filter_chain_set_hdr_mode(chain, 0);
#endif
   if (!planar && texture->media_version)
      vulkan_media_read(&texture->media_version->texture);
   vulkan_filter_chain_visit_history(chain, vulkan_media_read);
   vulkan_filter_chain_build_offscreen_passes(chain, vk->cmd, &vp);
   VULKAN_IMAGE_LAYOUT_TRANSITION(vk->cmd, vk->bloom.target->image,
         VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vulkan_filter_chain_build_viewport_pass(chain, vk->cmd, &vp, vk->mvp_no_rot.data);
   vkCmdEndRenderPass(vk->cmd);
   vulkan_filter_chain_end_frame(chain, vk->cmd);
   vkCmdBeginRenderPass(vk->cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
   vk->vk_vp = saved_vp;
   vk->tracker.scissor = saved_scissor;
   vk->tracker.pipeline = VK_NULL_HANDLE;
   vk->tracker.dirty |= VULKAN_DIRTY_DYNAMIC_BIT;
   return true;
}

static enum video_texture_update gfx_display_vk_music_upload(void *data,
      uintptr_t handle, unsigned row, const void *pixels)
{
   vk_t *vk = (vk_t*)data;
   struct vk_texture *texture = (struct vk_texture*)handle;
   struct vk_buffer_range range;
   VkBufferImageCopy copy;
   VkCommandBuffer cmd;
   if (!vk || !vk->chain || !texture || !pixels || !vk->display.music_pipeline
         || texture->dims != VIDEO_SCALE_PACK(484,256) || row >= 256
         || (texture->format != VK_FORMAT_B8G8R8A8_UNORM
            && texture->format != VK_FORMAT_R8G8B8A8_UNORM)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!vulkan_buffer_chain_alloc(vk->context, &vk->chain->vbo, 484 * 4, &range)) return VIDEO_TEXTURE_UPDATE_DROPPED;
   cmd = vulkan_upload_batch_cmd(vk);
   if (!cmd) return VIDEO_TEXTURE_UPDATE_DROPPED;
   memcpy(range.data, pixels, 484 * 4);
   memset(&copy, 0, sizeof(copy)); copy.bufferOffset = range.offset;
   copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; copy.imageSubresource.layerCount = 1;
   copy.imageOffset.y = (int32_t)row; copy.imageExtent.width = 484; copy.imageExtent.height = copy.imageExtent.depth = 1;
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, texture->image, texture->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
   vkCmdCopyBufferToImage(cmd, range.buffer, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
   VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, texture->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
         VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
         VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
   texture->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

gfx_display_ctx_driver_t gfx_display_ctx_vulkan = {
   gfx_display_vk_draw,
#ifdef HAVE_SHADERPIPELINE
   gfx_display_vk_draw_pipeline,
#else
   NULL,                                  /* draw_pipeline */
#endif
   gfx_display_vk_blend_begin,
   gfx_display_vk_blend_end,
   gfx_display_vk_get_default_mvp,
   gfx_display_vk_get_default_vertices,
   gfx_display_vk_get_default_tex_coords,
   &vulkan_raster_font,
   GFX_VIDEO_DRIVER_VULKAN,
   "vulkan",
   false,
   true,
   gfx_display_vk_scissor_begin,
   gfx_display_vk_scissor_end,
   gfx_display_vk_mesh_draw,
   gfx_display_vk_bloom_begin,
   gfx_display_vk_bloom_end,
   gfx_display_vk_bloom_composite,
#ifdef HAVE_SHADERPIPELINE
   gfx_display_vk_effect_install,
#else
   NULL,                                  /* effect_install */
#endif
   gfx_display_vk_media_shader_draw,
   gfx_display_vk_blur_rect,
   gfx_display_vk_music_upload,
};
